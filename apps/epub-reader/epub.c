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

/* joins a manifest href to the OPF directory, resolving "./" and a leading "/" */
static void resolve(const char *dir, const char *href, char *out, size_t cap)
{
    while (href[0] == '.' && href[1] == '/') href += 2;
    while (href[0] == '/') href++;
    size_t n = strlen(dir);
    if (n >= cap - 1) n = cap - 1;
    memcpy(out, dir, n);
    size_t m = strlen(href);
    if (n + m >= cap) m = cap - 1 - n;
    memcpy(out + n, href, m);
    out[n + m] = 0;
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

/* The spine's idrefs, in reading order. Static because the OPF pass needs them in hand and the
 * app stack is small; the reader is single-threaded. */
static char s_idrefs[EPUB_MAX_SPINE][48];
static int  s_nrefs;

static void parse_spine_refs(epub_t *e, const char *opf)
{
    s_nrefs = 0;
    const char *p = find_tag(opf, "<spine");
    const char *end = p ? find(p, "</spine>") : NULL;
    if (!p || !end) return;

    p = find_tag(p, "<itemref");
    while (p && p < end && s_nrefs < EPUB_MAX_SPINE) {
        char idref[48];
        if (attr(p, "idref", idref, sizeof idref))
            snprintf(s_idrefs[s_nrefs++], sizeof s_idrefs[0], "%s", idref);
        p = find_tag(p + 8, "<itemref");
    }
}

/* One pass over the manifest resolves the spine, and picks up the cover and the nav document
 * wherever they are in it. */
static void parse_manifest(epub_t *e, const char *opf)
{
    const char *p = find_tag(opf, "<manifest");
    const char *end = p ? find(p, "</manifest>") : NULL;
    if (!p || !end) return;

    int found = 0;
    p = find_tag(p, "<item");
    while (p && p < end) {
        char id[48], href[160], media[48], props[96] = "";
        if (attr(p, "id", id, sizeof id) && attr(p, "href", href, sizeof href)) {
            char resolved[160];
            resolve(e->opf_dir, href, resolved, sizeof resolved);

            for (int i = 0; i < s_nrefs; i++) {
                if (strcmp(s_idrefs[i], id)) continue;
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
    parse_spine_refs(e, opf);
    parse_manifest(e, opf);       /* resolves the spine, the cover and the nav */

    if (!e->n_spine) { free(opf); epub_close(e); return -5; }
    free(opf);
    return 0;
}

void epub_close(epub_t *e)
{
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
