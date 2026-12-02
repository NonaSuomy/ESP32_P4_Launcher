/*
 * Path plotting for NetSurf's framebuffer frontend (SVG images), which upstream leaves
 * unimplemented. The path (moves, lines, cubic Béziers, closes) is transformed and
 * flattened to polygons; the fill is a scanline fill with the nonzero winding rule (SVG's
 * default) over all subpaths together, so holes in letters and logos stay open; the
 * outline is drawn with libnsfb's polylines.
 * Part of the NetSurf port for the ESP32-P4 Launcher. GPL-2.0, like NetSurf.
 */
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <libnsfb.h>
#include <libnsfb_plot.h>

#include "utils/errors.h"
#include "netsurf/plot_style.h"
#include "netsurf/plotters.h"

#include "fb_path.h"

struct pt { float x, y; };

struct poly {
    struct pt *p;
    int n, cap;
    int *start;                     /* first point of each subpath */
    bool *closed;
    int subs, subcap;
};

static bool add_pt(struct poly *g, float x, float y)
{
    if (g->n == g->cap) {
        int cap = g->cap ? g->cap * 2 : 64;
        struct pt *np = realloc(g->p, cap * sizeof(*np));
        if (!np) return false;
        g->p = np;
        g->cap = cap;
    }
    g->p[g->n].x = x;
    g->p[g->n].y = y;
    g->n++;
    return true;
}

static bool new_sub(struct poly *g)
{
    if (g->subs == g->subcap) {
        int cap = g->subcap ? g->subcap * 2 : 8;
        int *ns = realloc(g->start, cap * sizeof(int));
        if (!ns) return false;
        g->start = ns;
        bool *nc = realloc(g->closed, cap * sizeof(bool));
        if (!nc) return false;
        g->closed = nc;
        g->subcap = cap;
    }
    g->start[g->subs] = g->n;
    g->closed[g->subs] = false;
    g->subs++;
    return true;
}

struct cross { float x; int dir; };

static int cmp_cross(const void *a, const void *b)
{
    const struct cross *ca = a, *cb = b;
    return ca->x < cb->x ? -1 : ca->x > cb->x;
}

/* nonzero winding scanline fill of all subpaths (each one closed implicitly) */
static void fill(nsfb_t *nsfb, const struct poly *g, nsfb_colour_t colour)
{
    nsfb_bbox_t clip;
    nsfb_plot_get_clip(nsfb, &clip);
    float ymin = 1e9f, ymax = -1e9f;
    for (int i = 0; i < g->n; i++) {
        if (g->p[i].y < ymin) ymin = g->p[i].y;
        if (g->p[i].y > ymax) ymax = g->p[i].y;
    }
    int y0 = (int)floorf(ymin), y1 = (int)ceilf(ymax);
    if (y0 < clip.y0) y0 = clip.y0;
    if (y1 > clip.y1) y1 = clip.y1;
    if (y0 >= y1) return;

    struct cross *xs = malloc(g->n * sizeof(*xs));
    if (!xs) return;
    for (int y = y0; y < y1; y++) {
        float sy = y + 0.5f;
        int nx = 0;
        for (int s = 0; s < g->subs; s++) {
            int a = g->start[s], b = s + 1 < g->subs ? g->start[s + 1] : g->n;
            for (int i = a; i < b; i++) {
                const struct pt *p = &g->p[i], *q = &g->p[i + 1 < b ? i + 1 : a];
                if ((p->y <= sy && q->y > sy) || (q->y <= sy && p->y > sy)) {
                    xs[nx].x = p->x + (sy - p->y) * (q->x - p->x) / (q->y - p->y);
                    xs[nx].dir = q->y > p->y ? 1 : -1;
                    nx++;
                }
            }
        }
        if (nx < 2) continue;
        qsort(xs, nx, sizeof(*xs), cmp_cross);
        int wind = 0;
        for (int i = 0; i < nx - 1; i++) {
            wind += xs[i].dir;
            if (!wind) continue;
            int xa = (int)lroundf(xs[i].x), xb = (int)lroundf(xs[i + 1].x);
            if (xa < clip.x0) xa = clip.x0;
            if (xb > clip.x1) xb = clip.x1;
            if (xb > xa) {
                nsfb_bbox_t r = { xa, y, xb, y + 1 };
                nsfb_plot_rectangle_fill(nsfb, &r, colour);
            }
        }
    }
    free(xs);
}

static void stroke(nsfb_t *nsfb, const struct poly *g, nsfb_colour_t colour, int width)
{
    nsfb_plot_pen_t pen = {
        .stroke_type = NFSB_PLOT_OPTYPE_SOLID,
        .stroke_width = width < 1 ? 1 : width,
        .stroke_colour = colour,
    };
    for (int s = 0; s < g->subs; s++) {
        int a = g->start[s], b = s + 1 < g->subs ? g->start[s + 1] : g->n;
        int cnt = b - a + (g->closed[s] ? 1 : 0);
        if (cnt < 2) continue;
        nsfb_point_t *pts = malloc(cnt * sizeof(*pts));
        if (!pts) return;
        for (int i = 0; i < b - a; i++) {
            pts[i].x = (int)lroundf(g->p[a + i].x);
            pts[i].y = (int)lroundf(g->p[a + i].y);
        }
        if (g->closed[s]) pts[cnt - 1] = pts[0];
        nsfb_plot_polylines(nsfb, cnt, pts, &pen);
        free(pts);
    }
}

nserror fb_plot_path(nsfb_t *nsfb, const plot_style_t *pstyle, const float *p, unsigned int n,
                     const float t[6])
{
    struct poly g = { 0 };
    float cx = 0, cy = 0;          /* current point, transformed */
#define TX(x, y) (t[0] * (x) + t[2] * (y) + t[4])
#define TY(x, y) (t[1] * (x) + t[3] * (y) + t[5])
    bool ok = true;
    for (unsigned i = 0; i < n && ok;) {
        switch ((int)p[i]) {
        case PLOTTER_PATH_MOVE:
            if (i + 2 >= n) { ok = false; break; }
            cx = TX(p[i + 1], p[i + 2]);
            cy = TY(p[i + 1], p[i + 2]);
            ok = new_sub(&g) && add_pt(&g, cx, cy);
            i += 3;
            break;
        case PLOTTER_PATH_LINE:
            if (i + 2 >= n) { ok = false; break; }
            if (!g.subs) ok = new_sub(&g) && add_pt(&g, cx, cy);
            cx = TX(p[i + 1], p[i + 2]);
            cy = TY(p[i + 1], p[i + 2]);
            ok = ok && add_pt(&g, cx, cy);
            i += 3;
            break;
        case PLOTTER_PATH_BEZIER: {
            if (i + 6 >= n) { ok = false; break; }
            if (!g.subs) ok = new_sub(&g) && add_pt(&g, cx, cy);
            float x1 = TX(p[i + 1], p[i + 2]), y1 = TY(p[i + 1], p[i + 2]);
            float x2 = TX(p[i + 3], p[i + 4]), y2 = TY(p[i + 3], p[i + 4]);
            float x3 = TX(p[i + 5], p[i + 6]), y3 = TY(p[i + 5], p[i + 6]);
            /* segments by the control polygon's length: about one per 3 pixels */
            float len = hypotf(x1 - cx, y1 - cy) + hypotf(x2 - x1, y2 - y1) + hypotf(x3 - x2, y3 - y2);
            int segs = (int)(len / 3);
            if (segs < 2) segs = 2;
            if (segs > 64) segs = 64;
            for (int k = 1; k <= segs && ok; k++) {
                float u = (float)k / segs, v = 1 - u;
                float a = v * v * v, b = 3 * v * v * u, c = 3 * v * u * u, d = u * u * u;
                ok = add_pt(&g, a * cx + b * x1 + c * x2 + d * x3, a * cy + b * y1 + c * y2 + d * y3);
            }
            cx = x3;
            cy = y3;
            i += 7;
            break;
        }
        case PLOTTER_PATH_CLOSE:
            if (g.subs) {
                g.closed[g.subs - 1] = true;
                int a = g.start[g.subs - 1];
                cx = g.p[a].x;
                cy = g.p[a].y;
            }
            i += 1;
            break;
        default:
            ok = false;            /* unknown element: stop */
            break;
        }
    }
#undef TX
#undef TY
    if (g.n > 1) {
        if (pstyle->fill_colour != NS_TRANSPARENT)
            fill(nsfb, &g, pstyle->fill_colour);
        if (pstyle->stroke_colour != NS_TRANSPARENT && pstyle->stroke_width > 0) {
            float scale = sqrtf(fabsf(t[0] * t[3] - t[1] * t[2]));
            int w = (int)lroundf(plot_style_fixed_to_float(pstyle->stroke_width) * scale);
            stroke(nsfb, &g, pstyle->stroke_colour, w);
        }
    }
    free(g.p);
    free(g.start);
    free(g.closed);
    return NSERROR_OK;
}
