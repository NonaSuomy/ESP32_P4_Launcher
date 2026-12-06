/*
 * On-screen keyboard for the ESP32-P4 launcher's touch screens (NETSURF_PAPP),
 * included by osk.c in place of the upstream one (58 text buttons scaled from a
 * 300x90 layout: tiny labels, icon keys the built-in font can't draw, wrong keys).
 *
 * One fbtk user widget draws the whole keyboard and turns clicks into the key
 * events the upstream one sent (fbtk_input to the widget with input focus):
 *   1 2 3 4 5 6 7 8 9 0 [Bksp]
 *   q w e r t y u i o p /
 *    a s d f g h j k l [ Go ]
 *   [Shift] z x c v b n m , . -
 *   [?123] @ [   space   ] [.com] < > [hide]
 * ?123 swaps the three letter rows for symbols. Shift: a tap = the next letter,
 * a double tap = caps lock. Backspace and the arrows repeat while held.
 *
 * Licensed under the GNU General Public License, version 2, as NetSurf.
 */

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "netsurf/plotters.h"
#include "netsurf/browser.h"
#include "utils/nsoption.h"
#include "framebuffer/font.h"
#include "framebuffer/framebuffer.h"
#include "framebuffer/schedule.h"

#define RGB(r, g, b) (0xFF000000u | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))
#define C_BG     RGB(0x1b, 0x1c, 0x1f)
#define C_KEY    RGB(0x3c, 0x40, 0x43)
#define C_FN     RGB(0x2c, 0x2e, 0x31)
#define C_TEXT   RGB(0xe8, 0xea, 0xed)
#define C_DIM    RGB(0x9a, 0xa0, 0xa6)
#define C_ACC    RGB(0x8a, 0xb4, 0xf8)
#define C_ACCTXT RGB(0x10, 0x14, 0x20)
#define C_DOWN   RGB(0x6f, 0x75, 0x7b)

enum okind { K_CHR, K_SHIFT, K_BKSP, K_ENTER, K_PAGE, K_LEFT, K_RIGHT, K_HIDE, K_STR, K_END };

struct okey {
	const char *label;
	uint8_t kind;
	uint8_t q;		/* width in quarter key units */
};

#define CH(s) { s, K_CHR, 4 }
#define ROW_END { NULL, K_END, 0 }

static const struct okey row_digits[] = {
	CH("1"), CH("2"), CH("3"), CH("4"), CH("5"), CH("6"), CH("7"), CH("8"),
	CH("9"), CH("0"), { "", K_BKSP, 6 }, ROW_END
};
static const struct okey row_l1[] = {
	CH("q"), CH("w"), CH("e"), CH("r"), CH("t"), CH("y"), CH("u"), CH("i"),
	CH("o"), CH("p"), CH("/"), ROW_END
};
static const struct okey row_l2[] = {
	CH("a"), CH("s"), CH("d"), CH("f"), CH("g"), CH("h"), CH("j"), CH("k"),
	CH("l"), { "Go", K_ENTER, 8 }, ROW_END
};
static const struct okey row_l3[] = {
	{ "", K_SHIFT, 6 }, CH("z"), CH("x"), CH("c"), CH("v"), CH("b"), CH("n"),
	CH("m"), CH(","), CH("."), CH("-"), ROW_END
};
static const struct okey row_s1[] = {
	CH("!"), CH("@"), CH("#"), CH("$"), CH("%"), CH("^"), CH("&"), CH("*"),
	CH("("), CH(")"), CH("/"), ROW_END
};
static const struct okey row_s2[] = {
	CH("~"), CH("`"), CH("_"), CH("="), CH("+"), CH("["), CH("]"), CH("{"),
	CH("}"), { "Go", K_ENTER, 8 }, ROW_END
};
static const struct okey row_s3[] = {
	CH(";"), CH(":"), CH("'"), CH("\""), CH("<"), CH(">"), CH("?"), CH("\\"),
	CH("|"), CH(","), CH("."), ROW_END
};
static const struct okey row_bottom[] = {
	{ "?123", K_PAGE, 6 }, CH("@"), { " ", K_CHR, 16 }, { ".com", K_STR, 6 },
	{ "", K_LEFT, 4 }, { "", K_RIGHT, 4 }, { "", K_HIDE, 6 }, ROW_END
};

#define ROWS 5
#define ROW_Q 46		/* the widest rows: 11.5 keys */
#define MAXKEYS 64

struct krect {
	int x0, y0, x1, y1;	/* relative to the keyboard widget */
	const struct okey *k;
};

static fbtk_widget_t *osk;		/* the window */
static fbtk_widget_t *osk_keys;		/* the user widget drawing it */
static bool osk_shown;
static struct krect keys[MAXKEYS];
static int nkeys;
static int page;			/* 0 letters, 1 symbols */
static int shift;			/* 0 off, 1 next letter, 2 caps lock */
static int64_t shift_tap_ms;
static int key_down = -1;		/* key held (mouse or pad), lit */
static int key_flash = -1;		/* key just typed (touch), lit briefly */
static int repeats;

static int64_t
osk_now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void
osk_layout(int w, int h)
{
	const struct okey *const *rows;
	static const struct okey *const letters[ROWS] = {
		row_digits, row_l1, row_l2, row_l3, row_bottom
	};
	static const struct okey *const symbols[ROWS] = {
		row_digits, row_s1, row_s2, row_s3, row_bottom
	};
	const int margin = 6, gap = 6;
	int kh = (h - 2 * margin - (ROWS - 1) * gap) / ROWS;
	int unit = (w - 2 * margin) * 4 / ROW_Q;	/* px per key */

	rows = page ? symbols : letters;
	nkeys = 0;
	for (int r = 0; r < ROWS; r++) {
		int q = 0;
		for (const struct okey *k = rows[r]; k->kind != K_END; k++)
			q += k->q;
		int x = margin + (ROW_Q - q) * unit / 8;	/* centred */
		int y = margin + r * (kh + gap);
		for (const struct okey *k = rows[r]; k->kind != K_END && nkeys < MAXKEYS; k++) {
			struct krect *kr = &keys[nkeys++];
			kr->x0 = x + gap / 2;
			kr->x1 = x + k->q * unit / 4 - gap / 2;
			kr->y0 = y;
			kr->y1 = y + kh;
			kr->k = k;
			x += k->q * unit / 4;
		}
	}
}

/* ── drawing ── */

static void
fill(nsfb_t *fb, int x0, int y0, int x1, int y1, uint32_t c)
{
	nsfb_bbox_t r = { x0, y0, x1, y1 };
	nsfb_plot_rectangle_fill(fb, &r, c);
}

static void
rounded(nsfb_t *fb, int x0, int y0, int x1, int y1, uint32_t c)
{
	fill(fb, x0 + 3, y0, x1 - 3, y1, c);
	fill(fb, x0, y0 + 3, x1, y1 - 3, c);
	fill(fb, x0 + 1, y0 + 1, x1 - 1, y1 - 1, c);
}

static void
poly(nsfb_t *fb, const int *p, int n, uint32_t c)
{
	nsfb_plot_polygon(fb, p, n, c);
}

static void
lines(nsfb_t *fb, const int *p, int n, int width, uint32_t c)
{
	nsfb_point_t pt[12];
	nsfb_plot_pen_t pen = {
		.stroke_type = NFSB_PLOT_OPTYPE_SOLID,
		.stroke_width = width,
		.stroke_colour = c,
	};
	for (int i = 0; i < n && i < 12; i++) {
		pt[i].x = p[2 * i];
		pt[i].y = p[2 * i + 1];
	}
	nsfb_plot_polylines(fb, n, pt, &pen);
}

static void
label(int cx, int cy, const char *s, int px, uint32_t fg, uint32_t bg)
{
	struct redraw_context ctx = {
		.interactive = true,
		.background_images = true,
		.plot = &fb_plotters
	};
	plot_font_style_t fs = {
		.family = PLOT_FONT_FAMILY_SANS_SERIF,
		/* px pixels high: points at the browser's dpi */
		.size = px * 72 * PLOT_STYLE_SCALE / browser_get_dpi(),
		.weight = 400,
		.flags = FONTF_NONE,
		.background = bg & 0xFFFFFF,
		.foreground = fg & 0xFFFFFF,
	};
	int w = 0;
	size_t n = strlen(s);

	fb_font_width(&fs, s, n, &w);
	/* baseline: capitals (0.73 em) centred */
	ctx.plot->text(&ctx, &fs, cx - w / 2, cy + px * 36 / 100, s, n);
}

static void
draw_key(nsfb_t *fb, const struct krect *kr, int ox, int oy, bool lit)
{
	const struct okey *k = kr->k;
	int x0 = ox + kr->x0, y0 = oy + kr->y0, x1 = ox + kr->x1, y1 = oy + kr->y1;
	int cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
	uint32_t bg = (k->kind == K_CHR) ? C_KEY : C_FN;
	uint32_t fg = C_TEXT;
	char up[2];
	int px_big = (y1 - y0) * 50 / 100, px_small = (y1 - y0) * 36 / 100;

	if (k->kind == K_ENTER) {
		bg = C_ACC;
		fg = C_ACCTXT;
	}
	if (k->kind == K_SHIFT && shift) {
		bg = C_ACC;
		fg = C_ACCTXT;
	}
	if (lit)
		bg = C_DOWN;
	rounded(fb, x0, y0, x1, y1, bg);

	switch (k->kind) {
	case K_CHR:
		if (shift && page == 0 && k->label[0] >= 'a' && k->label[0] <= 'z' &&
		    k->label[1] == '\0') {
			up[0] = k->label[0] - 'a' + 'A';
			up[1] = '\0';
			label(cx, cy, up, px_big, fg, bg);
		} else if (strcmp(k->label, " ") == 0) {
			fill(fb, cx - 40, cy + 6, cx + 40, cy + 8, C_DIM);
		} else {
			label(cx, cy, k->label, strlen(k->label) > 1 ? px_small : px_big, fg, bg);
		}
		break;

	case K_STR:
	case K_ENTER:
		label(cx, cy, k->label, strlen(k->label) > 1 ? px_small : px_big, fg, bg);
		break;

	case K_PAGE:
		label(cx, cy, page ? "ABC" : "?123", px_small, fg, bg);
		break;

	case K_BKSP: {
		int p[] = { cx - 16, cy, cx - 6, cy - 11, cx + 16, cy - 11,
			    cx + 16, cy + 11, cx - 6, cy + 11 };
		int a[] = { cx - 1, cy - 5, cx + 9, cy + 5 };
		int b[] = { cx - 1, cy + 5, cx + 9, cy - 5 };
		poly(fb, p, 5, fg);
		lines(fb, a, 2, 2, bg);
		lines(fb, b, 2, 2, bg);
		break;
	}

	case K_SHIFT: {
		int p[] = { cx, cy - 13, cx + 12, cy - 1, cx + 6, cy - 1,
			    cx + 6, cy + 9, cx - 6, cy + 9, cx - 6, cy - 1,
			    cx - 12, cy - 1, cx, cy - 13 };
		if (shift)
			poly(fb, p, 7, fg);
		else
			lines(fb, p, 8, 2, fg);
		if (shift == 2)
			fill(fb, cx - 6, cy + 12, cx + 7, cy + 15, fg);
		break;
	}

	case K_LEFT: {
		int p[] = { cx - 8, cy, cx + 6, cy - 9, cx + 6, cy + 9 };
		poly(fb, p, 3, fg);
		break;
	}

	case K_RIGHT: {
		int p[] = { cx + 8, cy, cx - 6, cy - 9, cx - 6, cy + 9 };
		poly(fb, p, 3, fg);
		break;
	}

	case K_HIDE: {
		/* a small keyboard over a down chevron */
		fill(fb, cx - 14, cy - 13, cx + 14, cy + 1, fg);
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 5; j++)
				fill(fb, cx - 12 + j * 5,
				     cy - 11 + i * 4, cx - 9 + j * 5, cy - 9 + i * 4, bg);
		int v[] = { cx - 7, cy + 5, cx, cy + 11, cx + 7, cy + 5 };
		lines(fb, v, 3, 2, fg);
		break;
	}

	default:
		break;
	}
}

static int
osk_redraw(fbtk_widget_t *widget, fbtk_callback_info *cbi)
{
	fbtk_widget_t *root = fbtk_get_root_widget(widget);
	nsfb_t *fb = root->u.root.fb;
	nsfb_bbox_t bbox;

	fbtk_get_bbox(widget, &bbox);
	nsfb_claim(fb, &bbox);
	if (nkeys == 0)
		osk_layout(bbox.x1 - bbox.x0, bbox.y1 - bbox.y0);
	nsfb_plot_rectangle_fill(fb, &bbox, C_BG);
	for (int i = 0; i < nkeys; i++)
		draw_key(fb, &keys[i], bbox.x0, bbox.y0, i == key_down || i == key_flash);
	nsfb_update(fb, &bbox);
	return 0;
}

/* ── typing ── */

static void
send_key(fbtk_widget_t *w, int code, bool shifted)
{
	nsfb_event_t ev;

	if (shifted) {
		ev.type = NSFB_EVENT_KEY_DOWN;
		ev.value.keycode = NSFB_KEY_LSHIFT;
		fbtk_input(w, &ev);
	}
	ev.type = NSFB_EVENT_KEY_DOWN;
	ev.value.keycode = code;
	fbtk_input(w, &ev);
	ev.type = NSFB_EVENT_KEY_UP;
	fbtk_input(w, &ev);
	if (shifted) {
		ev.type = NSFB_EVENT_KEY_UP;
		ev.value.keycode = NSFB_KEY_LSHIFT;
		fbtk_input(w, &ev);
	}
}

/* a character as NetSurf's key codes (fbtk_keycode_to_ucs4's keymaps) */
static void
send_char(fbtk_widget_t *w, char ch, bool upper)
{
	if (ch >= 'a' && ch <= 'z') {
		send_key(w, ch, upper);
		return;
	}
	switch (ch) {
	case '%': send_key(w, NSFB_KEY_5, true); break;
	case '^': send_key(w, NSFB_KEY_6, true); break;
	case '{': send_key(w, NSFB_KEY_LEFTBRACKET, true); break;
	case '|': send_key(w, NSFB_KEY_BACKSLASH, true); break;
	case '}': send_key(w, NSFB_KEY_RIGHTBRACKET, true); break;
	case '~': send_key(w, 94, false); break;	/* keymap[94] = '~' */
	default: send_key(w, (unsigned char)ch, false); break;
	}
}

static void osk_repeat(void *p);

static void
osk_flash_off(void *p)
{
	(void)p;
	if (key_flash >= 0) {
		key_flash = -1;
		if (osk_keys != NULL)
			fbtk_request_redraw(osk_keys);
	}
}

/* keys that act when pressed (and repeat while held) */
static bool
repeating(const struct okey *k)
{
	return k->kind == K_BKSP || k->kind == K_LEFT || k->kind == K_RIGHT;
}

static void
osk_act(fbtk_widget_t *w, int i)
{
	const struct okey *k = keys[i].k;

	switch (k->kind) {
	case K_CHR:
		send_char(w, k->label[0], shift != 0);
		if (shift == 1)
			shift = 0;
		break;
	case K_STR:
		for (const char *s = k->label; *s; s++)
			send_char(w, *s, false);
		break;
	case K_BKSP:
		send_key(w, NSFB_KEY_BACKSPACE, false);
		break;
	case K_LEFT:
		send_key(w, NSFB_KEY_LEFT, false);
		break;
	case K_RIGHT:
		send_key(w, NSFB_KEY_RIGHT, false);
		break;
	case K_ENTER:
		send_key(w, NSFB_KEY_RETURN, false);
		break;
	case K_SHIFT: {
		int64_t now = osk_now_ms();
		if (shift == 0)
			shift = 1;
		else if (shift == 1 && now - shift_tap_ms < 450)
			shift = 2;
		else
			shift = 0;
		shift_tap_ms = now;
		break;
	}
	case K_PAGE:
		page = !page;
		shift = 0;
		nkeys = 0;		/* lay out again on the redraw */
		key_down = key_flash = -1;
		break;
	case K_HIDE:
		unmap_osk();
		return;
	default:
		break;
	}
}

static void
osk_repeat(void *p)
{
	(void)p;
	if (key_down < 0 || key_down >= nkeys || !repeating(keys[key_down].k) ||
	    !osk_shown || ++repeats > 400)
		return;
	osk_act(osk_keys, key_down);
	framebuffer_schedule(70, osk_repeat, NULL);
}

static int
osk_hit(int x, int y)
{
	for (int i = 0; i < nkeys; i++) {
		/* the gaps count for the nearest key: half a gap around each */
		if (x >= keys[i].x0 - 3 && x < keys[i].x1 + 3 &&
		    y >= keys[i].y0 - 3 && y < keys[i].y1 + 3)
			return i;
	}
	return -1;
}

static int
osk_click_papp(fbtk_widget_t *widget, fbtk_callback_info *cbi)
{
	int i = osk_hit(cbi->x, cbi->y);

	if (cbi->event->type == NSFB_EVENT_KEY_DOWN) {
		key_down = i;
		repeats = 0;
		if (i >= 0 && repeating(keys[i].k)) {
			osk_act(widget, i);
			framebuffer_schedule(450, osk_repeat, NULL);
		}
		fbtk_request_redraw(widget);
		return 0;
	}
	if (cbi->event->type != NSFB_EVENT_KEY_UP)
		return 0;

	/* release: type the key pressed (on the same key) */
	if (i >= 0 && i == key_down && !repeating(keys[i].k)) {
		const struct okey *k = keys[i].k;
		key_down = -1;
		osk_act(widget, i);
		if (k->kind == K_HIDE)
			return 0;
		if (nkeys > 0) {
			key_flash = i;		/* touch: down and up come together */
			framebuffer_schedule(120, osk_flash_off, NULL);
		}
	}
	key_down = -1;
	fbtk_request_redraw(widget);
	return 0;
}

static int
osk_leave(fbtk_widget_t *widget, fbtk_callback_info *cbi)
{
	(void)cbi;
	if (key_down >= 0) {
		key_down = -1;
		fbtk_request_redraw(widget);
	}
	return 0;
}

/* exported function documented in fbtk.h */
void
fbtk_enable_oskb(fbtk_widget_t *fbtk)
{
	fbtk_widget_t *root = fbtk_get_root_widget(fbtk);
	int ww = fbtk_get_width(root);
	int rh = fbtk_get_height(root);
	int kh = rh * 78 / 1000;
	int wh;

	if (kh < 34)
		kh = 34;
	if (kh > 48)
		kh = 48;
	wh = 2 * 6 + ROWS * kh + (ROWS - 1) * 6;

	/* above the browser's bottom bar (status text, scroll bar): it drew
	 * over the keyboard */
	osk = fbtk_create_window(root, 0,
			rh - wh - nsoption_int(fb_furniture_size), ww, wh, C_BG);
	osk_keys = fbtk_create_user(osk, 0, 0, ww, wh, NULL);
	fbtk_set_handler(osk_keys, FBTK_CBT_REDRAW, osk_redraw, NULL);
	fbtk_set_handler(osk_keys, FBTK_CBT_CLICK, osk_click_papp, NULL);
	fbtk_set_handler(osk_keys, FBTK_CBT_POINTERLEAVE, osk_leave, NULL);
	nkeys = 0;
}

/* exported function documented in fbtk.h */
void
map_osk(void)
{
	if (osk == NULL)
		return;
	fbtk_set_zorder(osk, INT_MIN);
	fbtk_set_mapping(osk, true);
	osk_shown = true;
}

/* hide it (an address was entered, the hide key, the pad's keyboard button) */
void
unmap_osk(void)
{
	bool was = osk_shown;

	if (osk != NULL)
		fbtk_set_mapping(osk, false);
	osk_shown = false;
	key_down = key_flash = -1;
	shift = 0;
	if (was)
		fb_osk_unmapped();
}

bool
osk_mapped(void)
{
	return osk_shown;
}

/* the keyboard's height while it is shown, else 0 */
int
osk_height(void)
{
	return (osk_shown && osk != NULL) ? fbtk_get_height(osk) : 0;
}

/* its top edge on the screen while it is shown, else INT_MAX */
int
osk_top(void)
{
	return (osk_shown && osk != NULL) ? fbtk_get_absy(osk) : INT_MAX;
}
