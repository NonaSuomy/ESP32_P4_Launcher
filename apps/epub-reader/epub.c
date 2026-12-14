/*
 * epub.c — zip + package document + spine, for an EPUB 2 or 3 file.
 *
 * The package document is XML, and a full XML parser would be three times the size of this app.
 * The subset that matters here is flat: one metadata block, one manifest of <item> elements, one
 * spine of <itemref> elements. A scanner over the bytes is enough, and it tolerates the things that
 * actually appear in books: namespaces on any prefix, attributes in any order, self-closing tags,
 * comments, and entities inside text.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"
#include "epub.h"

/* Finds an opening tag by exact name: "<item" must not match "<itemref". The character after
 * the name has to end it (space, '>', '/', newline) or the match is rejected. */
static const char *find_tag(const char *p, const char *name)
{
    size_t n = strlen(name);
    while ((p = strstr(p, name))) {
        char c = p[n];
        if (c == 0 || c == '>' || c == '/' || c == ' ' || c == '\t' || c == '\n' || c == '\r')
            return p;
        p += n;
    }
    return NULL;
}

/* ── Small string helpers ──────────────────────────────────────────────── */

static const char *find(const char *hay, const char *needle)
{
    return strstr(hay, needle);
}

/* Copies the value of attribute `name` in the tag at `p` into out. Returns 1 when found.
 * Handles name="v", name='v' and name=v, and does not run past the tag's closing '>'. */
static int attr(const char *p, const char *name, char *out, size_t cap)
{
    size_t n = strlen(name);
    const char *end = strchr(p, '>');
    if (!end) end = p + strlen(p);
    for (const char *s = p; s < end; s++) {
        if (strncmp(s, name, n) != 0) continue;
        if (s > p && s[-1] != ' ' && s[-1] != '\t' && s[-1] != '\n' && s[-1] != '\r') continue;
        const char *q = s + n;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') continue;
        q++;
        while (*q == ' ' || *q == '\t') q++;
        char quote = (*q == '"' || *q == '\'') ? *q++ : 0;
        size_t i = 0;
        while (*q && (quote ? *q != quote : *q != ' ' && *q != '>')) {
            if (i + 1 < cap) out[i++] = *q;
            q++;
        }
        out[i] = 0;
        return 1;
    }
    return 0;
}

/* Text of the first <tag ...>text</tag>, trimmed, entities left as they are. */
static void element_text(const char *doc, const char *tag, char *out, size_t cap)
{
    char open[64], close[64];
    snprintf(open, sizeof open, "<%s", tag);
    snprintf(close, sizeof close, "</%s>", tag);
    const char *a = strstr(doc, open);
    out[0] = 0;
    if (!a) return;
    a = strchr(a, '>');
    if (!a) return;
    a++;
    const char *b = strstr(a, close);
    if (!b) return;
    while (a < b && (*a == ' ' || *a == '\n' || *a == '\r' || *a == '\t')) a++;
    while (b > a && (b[-1] == ' ' || b[-1] == '\n' || b[-1] == '\r' || b[-1] == '\t')) b--;
    size_t n = (size_t)(b - a);
    if (n >= cap) n = cap - 1;
    memcpy(out, a, n);
    out[n] = 0;
}

/* "OEBPS/content.opf" -> "OEBPS/" ; "content.opf" -> "" */
static void dir_of(const char *path, char *out, size_t cap)
{
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path + 1) : 0;
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Joins a manifest href to the OPF directory into a zip entry name: an href is a URL, so
 * "%20" is a space, a "#fragment" goes, "." segments are dropped and ".." pops one ("../Text/c1.xhtml"
 * from "OEBPS/Content/" is "OEBPS/Text/c1.xhtml"); a leading "/" starts at the zip's root. */
static void resolve(const char *dir, const char *href, char *out, size_t cap)
{
    char path[320];
    size_t n = 0;
    if (href[0] != '/')
        for (const char *d = dir; *d && n + 1 < sizeof path; d++) path[n++] = *d;
    for (const char *h = href; *h && *h != '#' && n + 1 < sizeof path; h++) {
        int hi, lo;
        if (*h == '%' && (hi = hexval(h[1])) >= 0 && (lo = hexval(h[2])) >= 0 && (hi | lo)) {
            path[n++] = (char)(hi * 16 + lo);
            h += 2;
        } else {
            path[n++] = *h;
        }
    }
    path[n] = 0;

    size_t o = 0;
    const char *p = path;
    out[0] = 0;
    while (*p) {
        while (*p == '/') p++;
        const char *e = p;
        while (*e && *e != '/') e++;
        size_t len = (size_t)(e - p);
        if (len == 0) break;
        if (len == 1 && p[0] == '.') { p = e; continue; }
        if (len == 2 && p[0] == '.' && p[1] == '.') {
            while (o > 0 && out[o - 1] != '/') o--;     /* drop the last segment */
            if (o > 0) o--;                             /* and its slash */
            out[o] = 0;
            p = e;
            continue;
        }
        if (o + len + 2 > cap) break;                   /* too long: keep what fits */
        if (o) out[o++] = '/';
        memcpy(out + o, p, len);
        o += len;
        out[o] = 0;
        p = e;
    }
}

/* ── Zip access ────────────────────────────────────────────────────────── */

static int read_entry(epub_t *e, const char *name, char **out, size_t *len)
{
    mz_zip_archive *zip = (mz_zip_archive *)e->zip;
    int idx = mz_zip_reader_locate_file(zip, name, NULL, 0);
    if (idx < 0) return -2;
    size_t size = 0;
    void *p = mz_zip_reader_extract_to_heap(zip, (mz_uint)idx, &size, 0);
    if (!p) return -3;
    char *s = realloc(p, size + 1);
    if (!s) { mz_free(p); return -4; }
    s[size] = 0;
    *out = s;
    if (len) *len = size;
    return 0;
}

int epub_read(epub_t *e, const char *href, char **out, size_t *len)
{
    return read_entry(e, href, out, len);
}

/* ── Package document ──────────────────────────────────────────────────── */

static void parse_metadata(epub_t *e, const char *opf)
{
    element_text(opf, "dc:title", e->title, sizeof e->title);
    if (!e->title[0]) element_text(opf, "title", e->title, sizeof e->title);
    element_text(opf, "dc:creator", e->author, sizeof e->author);
    if (!e->author[0]) element_text(opf, "creator", e->author, sizeof e->author);

    /* EPUB 2 names the cover in metadata: remember the id, the manifest pass resolves it. */
    const char *m = find_tag(opf, "<meta");
    while (m && *m) {
        char name[32], content[96];
        if (attr(m, "name", name, sizeof name) && !strcmp(name, "cover") &&
            attr(m, "content", content, sizeof content)) {
            snprintf(e->cover_id, sizeof e->cover_id, "%.*s", (int)sizeof e->cover_id - 1, content);
            break;
        }
        m = find_tag(m + 5, "<meta");
    }
}

/* The spine's idrefs, in reading order, for the manifest pass (malloc'd: a spine can run to
 * thousands of documents). The reader is single-threaded. */
typedef char idref_t[48];
static idref_t *s_idrefs;
static int      s_nrefs;

static int parse_spine_refs(epub_t *e, const char *opf)
{
    s_nrefs = 0;
    const char *p = find_tag(opf, "<spine");
    const char *end = p ? find(p, "</spine>") : NULL;
    if (!p || !end) return 0;

    int count = 0;                                      /* size the arrays first */
    for (const char *q = find_tag(p, "<itemref"); q && q < end; q = find_tag(q + 8, "<itemref"))
        count++;
    if (count > EPUB_MAX_SPINE) { count = EPUB_MAX_SPINE; e->truncated = 1; }
    if (!count) return 0;
    s_idrefs = calloc((size_t)count, sizeof *s_idrefs);
    e->item = calloc((size_t)count, sizeof *e->item);
    if (!s_idrefs || !e->item) return -1;

    p = find_tag(p, "<itemref");
    while (p && p < end && s_nrefs < count) {
        char idref[48];
        if (attr(p, "idref", idref, sizeof idref))
            snprintf(s_idrefs[s_nrefs++], sizeof s_idrefs[0], "%s", idref);
        p = find_tag(p + 8, "<itemref");
    }
    return 0;
}

/* One pass over the manifest resolves the spine, and picks up the cover and the nav document
 * wherever they are in it. */
static void parse_manifest(epub_t *e, const char *opf)
{
    const char *p = find_tag(opf, "<manifest");
    const char *end = p ? find(p, "</manifest>") : NULL;
    if (!p || !end) return;

    int found = 0, next = 0;
    p = find_tag(p, "<item");
    while (p && p < end) {
        char id[48], href[256], media[48], props[96] = "";
        if (attr(p, "id", id, sizeof id) && attr(p, "href", href, sizeof href)) {
            char resolved[160];
            resolve(e->opf_dir, href, resolved, sizeof resolved);

            /* Manifests mostly list the spine in order: start after the last match, so a
             * spine of thousands is not a thousands-squared string compare. */
            for (int k = 0; k < s_nrefs; k++) {
                int i = (next + k) % s_nrefs;
                if (strcmp(s_idrefs[i], id)) continue;
                next = i + 1;
                epub_item_t *it = &e->item[i];
                snprintf(it->href, sizeof it->href, "%s", resolved);
                it->media[0] = 0;
                if (attr(p, "media-type", media, sizeof media))
                    snprintf(it->media, sizeof it->media, "%.*s", (int)sizeof it->media - 1, media);
                if (attr(p, "properties", props, sizeof props)) {
                    if (strstr(props, "cover-image")) it->is_cover = 1;
                    if (strstr(props, "nav"))         it->is_nav = 1;
                }
                found++;
                break;
            }

            if (attr(p, "properties", props, sizeof props)) {
                if (strstr(props, "cover-image") && !e->cover_href[0])
                    snprintf(e->cover_href, sizeof e->cover_href, "%s", resolved);
                if (strstr(props, "nav") && !e->nav_href[0])
                    snprintf(e->nav_href, sizeof e->nav_href, "%s", resolved);
            }
            if (e->cover_id[0] && !strcmp(id, e->cover_id) && !e->cover_href[0])
                snprintf(e->cover_href, sizeof e->cover_href, "%s", resolved);
        }
        p = find_tag(p + 5, "<item");
    }

    /* drop spine entries the manifest never resolved, keeping the reading order */
    int w = 0;
    for (int i = 0; i < s_nrefs; i++)
        if (e->item[i].href[0]) e->item[w++] = e->item[i];
    e->n_spine = w;
    (void)found;
}

/* ── Open ──────────────────────────────────────────────────────────────── */

int epub_open(epub_t *e, const char *path)
{
    memset(e, 0, sizeof *e);

    mz_zip_archive *zip = calloc(1, sizeof *zip);
    if (!zip) return -6;
    if (!mz_zip_reader_init_file(zip, path, 0)) { free(zip); return -2; }
    e->zip = zip;

    char *container = NULL;
    if (read_entry(e, "META-INF/container.xml", &container, NULL) != 0) {
        epub_close(e);
        return -3;
    }

    char opf_path[160] = "";
    const char *rf = find_tag(container, "<rootfile");
    if (rf) attr(rf, "full-path", opf_path, sizeof opf_path);
    free(container);
#ifdef EPUB_DEBUG
    fprintf(stderr, "debug: rootfile=[%s]\n", opf_path);
#endif
    if (!opf_path[0]) { epub_close(e); return -4; }

    char *opf = NULL;
    if (read_entry(e, opf_path, &opf, NULL) != 0) { epub_close(e); return -4; }

    dir_of(opf_path, e->opf_dir, sizeof e->opf_dir);
    parse_metadata(e, opf);       /* the cover id, before the manifest pass */
    if (parse_spine_refs(e, opf) != 0) {
        free(s_idrefs); s_idrefs = NULL;
        free(opf); epub_close(e); return -6;
    }
    parse_manifest(e, opf);       /* resolves the spine, the cover and the nav */
    free(s_idrefs); s_idrefs = NULL; s_nrefs = 0;

    if (!e->n_spine) { free(opf); epub_close(e); return -5; }
    free(opf);
    return 0;
}

void epub_close(epub_t *e)
{
    free(e->item);
    e->item = NULL;
    e->n_spine = 0;
    if (e->zip) {
        mz_zip_reader_end((mz_zip_archive *)e->zip);
        free(e->zip);
        e->zip = NULL;
    }
}

const epub_item_t *epub_spine_item(const epub_t *e, int index)
{
    if (index < 0 || index >= e->n_spine) return NULL;
    return &e->item[index];
}
