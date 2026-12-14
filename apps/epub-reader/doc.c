/*
 * doc.c — XHTML in, styled blocks out.
 *
 * Not an HTML parser: a scanner that knows which tags end a paragraph, which text belongs to it,
 * which inline tags change the weight or slant, where a picture sits, and how to turn the handful
 * of entities a book uses into UTF-8. It also reads <style> blocks for the declarations books
 * actually use, and applies them to the blocks whose tag and class match.
 *
 * It tolerates the mess that exists in real files: unclosed <p>, stray <span>, attributes in any
 * order, comments, CDATA, and style rules the reader does not understand (ignored).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "doc.h"

/* ── Growable text, with a style byte per character ─────────────────────── */

typedef struct { char *p; uint8_t *st; int n, cap; } sb_t;

static int sb_put(sb_t *b, const char *s, int n, uint8_t style)
{
    if (b->n + n + 1 > b->cap) {
        int cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->n + n + 1) cap *= 2;
        char *p = realloc(b->p, (size_t)cap);
        if (!p) return -1;
        b->p = p;
        uint8_t *st = realloc(b->st, (size_t)cap);
        if (!st) return -1;
        b->st = st;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, (size_t)n);
    memset(b->st + b->n, style, (size_t)n);
    b->n += n;
    b->p[b->n] = 0;
    b->st[b->n] = 0;
    return 0;
}

static int sb_ch(sb_t *b, char c, uint8_t style) { return sb_put(b, &c, 1, style); }

/* ── Entities ──────────────────────────────────────────────────────────── */

static int utf8_put(unsigned cp, char *out, size_t cap)
{
    if (cp < 0x80) { if (cap < 2) return 0; out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        if (cap < 3) return 0;
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        if (cap < 4) return 0;
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cap < 5) return 0;
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

int doc_entity(const char *s, char *out, size_t cap)
{
    if (s[0] != '&') return 0;
    const char *semi = NULL;                 /* within 10 bytes: no scan to the end of the text */
    for (int i = 1; i <= 10 && s[i]; i++)
        if (s[i] == ';') { semi = s + i; break; }
    if (!semi) return 0;

    if (s[1] == '#') {                       /* numeric, decimal or hex */
        unsigned cp = 0;
        const char *p = s + 2;
        int hex = 0;
        if (*p == 'x' || *p == 'X') { hex = 1; p++; }
        if (p >= semi) return 0;
        for (; p < semi; p++) {
            int d;
            if (*p >= '0' && *p <= '9') d = *p - '0';
            else if (hex && *p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
            else if (hex && *p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
            else return 0;
            cp = cp * (hex ? 16 : 10) + (unsigned)d;
            if (cp > 0x10FFFF) return 0;
        }
        /* NUL would end the text there; a surrogate is not a character: both become U+FFFD */
        if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        return utf8_put(cp, out, cap);
    }

    static const struct { const char *name; unsigned cp; } named[] = {
        { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' },
        { "nbsp", 0xA0 }, { "shy", 0xAD },
        { "mdash", 0x2014 }, { "ndash", 0x2013 }, { "hellip", 0x2026 },
        { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D },
        { "bull", 0x2022 }, { "middot", 0xB7 }, { "deg", 0xB0 }, { "eacute", 0xE9 },
        { "egrave", 0xE8 }, { "agrave", 0xE0 }, { "ccedil", 0xE7 }, { "uuml", 0xFC },
        { "ouml", 0xF6 }, { "auml", 0xE4 }, { "szlig", 0xDF }, { "ntilde", 0xF1 },
    };
    size_t n = (size_t)(semi - s - 1);
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
        if (strlen(named[i].name) == n && !strncmp(s + 1, named[i].name, n))
            return utf8_put(named[i].cp, out, cap);
    return 0;
}

/* ── CSS: the declarations a book actually uses ────────────────────────── */

typedef struct {
    char tag[12], cls[32];
    uint8_t bold, ital, centre, justify, upper, new_page;
    uint8_t has_indent, has_before, has_after;
    int8_t size_step;
    int16_t indent, before, after;
} rule_t;

#define MAX_RULES 48

typedef struct {
    rule_t r[MAX_RULES];
    int n;
} css_t;

static void css_reset(css_t *c) { c->n = 0; }

static int px_of(const char *v)
{
    int n = atoi(v);
    if (n < 0) n = 0;
    if (n > 200) n = 200;
    return n;
}

/* Splits "tag.cls" or ".cls" or "tag" into the parts this reader can match. */
static void css_selector(const char *s, size_t len, char *tag, size_t cap_t, char *cls, size_t cap_c)
{
    tag[0] = cls[0] = 0;
    size_t i = 0, t = 0;
    while (i < len && s[i] != '.' && s[i] != ' ' && s[i] != ':' && t + 1 < cap_t)
        tag[t++] = (char)(s[i++] | 0x20);
    tag[t] = 0;
    while (i < len && s[i] != '.') i++;
    if (i < len && s[i] == '.') {
        i++;
        size_t c = 0;
        while (i < len && s[i] != ' ' && s[i] != ',' && s[i] != ':' && c + 1 < cap_c)
            cls[c++] = s[i++];
        cls[c] = 0;
    }
    if (!strcmp(tag, "*")) tag[0] = 0;
}

static void css_rule(css_t *c, const char *sel, size_t sel_len, const char *decl, size_t decl_len)
{
    if (c->n >= MAX_RULES) return;
    rule_t *r = &c->r[c->n];
    memset(r, 0, sizeof *r);
    css_selector(sel, sel_len, r->tag, sizeof r->tag, r->cls, sizeof r->cls);
    if (!r->tag[0] && !r->cls[0]) return;

    const char *p = decl, *e = decl + decl_len;
    while (p < e) {
        const char *colon = memchr(p, ':', (size_t)(e - p));
        if (!colon) break;
        const char *semi = memchr(colon, ';', (size_t)(e - colon));
        if (!semi) semi = e;
        const char *v = colon + 1;
        while (v < semi && (*v == ' ' || *v == '\t')) v++;
        /* the property name often follows a newline or a space: skip it before comparing */
        const char *k = p;
        while (k < colon && (*k == ' ' || *k == '\t' || *k == '\n' || *k == '\r')) k++;
        size_t klen = (size_t)(colon - k);
        while (klen && (k[klen - 1] == ' ' || k[klen - 1] == '\t' || k[klen - 1] == '\n')) klen--;

        if (klen == 11 && !strncasecmp(k, "font-weight", 11)) {
            if (!strncasecmp(v, "bold", 4) || (*v >= '6' && *v <= '9')) r->bold = 1;
        } else if (klen == 10 && !strncasecmp(k, "font-style", 10)) {
            if (!strncasecmp(v, "italic", 6) || !strncasecmp(v, "oblique", 7)) r->ital = 1;
        } else if (klen == 10 && !strncasecmp(k, "text-align", 10)) {
            if (!strncasecmp(v, "center", 6) || !strncasecmp(v, "centre", 6)) r->centre = 1;
            if (!strncasecmp(v, "justify", 7)) r->justify = 1;
        } else if (klen == 15 && !strncasecmp(k, "text-transform", 14)) {
            if (!strncasecmp(v, "uppercase", 9)) r->upper = 1;
        } else if ((klen == 17 && !strncasecmp(k, "page-break-before", 17)) ||
                   (klen == 16 && !strncasecmp(k, "page-break-after", 16))) {
            if (!strncasecmp(v, "always", 6) || !strncasecmp(v, "page", 4)) r->new_page = 1;
        } else if (klen == 9 && !strncasecmp(k, "font-size", 9)) {
            /* keywords and relative units only: the reader has three faces, not a type scale */
            if (!strncasecmp(v, "smaller", 7) || !strncasecmp(v, "small", 5) ||
                !strncasecmp(v, "x-small", 7) || !strncmp(v, "80%", 3) || !strncmp(v, "0.8", 3))
                r->size_step = -1;
            else if (!strncasecmp(v, "larger", 6) || !strncasecmp(v, "large", 5) ||
                     !strncasecmp(v, "x-large", 7) || !strncmp(v, "120%", 4) || !strncmp(v, "1.2", 3))
                r->size_step = 1;
        } else if (klen == 6 && !strncasecmp(k, "margin", 6)) {
            /* one value for every side, or top right bottom left: only the two that matter */
            int vals[4] = { 0 }, nv = 0;
            const char *q = v;
            while (q < semi && nv < 4) {
                while (q < semi && (*q == ' ' || *q == '\t')) q++;
                if (q >= semi) break;
                vals[nv++] = px_of(q);
                while (q < semi && *q != ' ' && *q != '\t') q++;
            }
            if (nv >= 1) { r->has_before = 1; r->before = (int16_t)vals[0]; }
            if (nv >= 3) { r->has_after = 1; r->after = (int16_t)vals[2]; }
            else if (nv >= 1) { r->has_after = 1; r->after = (int16_t)vals[0]; }
        } else if (klen == 11 && !strncasecmp(k, "text-indent", 11)) {
            r->has_indent = 1;
            r->indent = (int16_t)px_of(v);
        } else if (klen == 10 && !strncasecmp(k, "margin-top", 10)) {
            r->has_before = 1;
            r->before = (int16_t)px_of(v);
        } else if (klen == 13 && !strncasecmp(k, "margin-bottom", 13)) {
            r->has_after = 1;
            r->after = (int16_t)px_of(v);
        }
        p = semi + 1;
    }
    c->n++;
}

static void css_parse(css_t *c, const char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        while (i < n && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) i++;
        if (i >= n) break;
        if (s[i] == '/' && i + 1 < n && s[i + 1] == '*') {         /* comment */
            const char *e = strstr(s + i, "*/");
            i = e ? (size_t)(e - s) + 2 : n;
            continue;
        }
        if (s[i] == '@') {                                        /* @media, @font-face */
            const char *b = memchr(s + i, '{', n - i);
            if (!b) break;
            int depth = 1;
            size_t j = (size_t)(b - s) + 1;
            while (j < n && depth) {
                if (s[j] == '{') depth++;
                else if (s[j] == '}') depth--;
                j++;
            }
            i = j;
            continue;
        }
        const char *ob = memchr(s + i, '{', n - i);
        if (!ob) break;
        const char *cb = memchr(ob, '}', (size_t)((s + n) - ob));
        if (!cb) break;
        css_rule(c, s + i, (size_t)(ob - (s + i)), ob + 1, (size_t)(cb - ob) - 1);
        i = (size_t)(cb - s) + 1;
    }
}

/* ── Blocks ────────────────────────────────────────────────────────────── */

static int push_block(doc_t *d, blk_kind_t kind, char *text, uint8_t *style)
{
    if (d->n == d->cap) {
        int cap = d->cap ? d->cap * 2 : 32;
        blk_t *v = realloc(d->v, (size_t)cap * sizeof *v);
        if (!v) return -1;
        d->v = v; d->cap = cap;
    }
    blk_t *b = &d->v[d->n];
    memset(b, 0, sizeof *b);
    b->kind = kind;
    /* Prose is justified unless the sheet says otherwise: that is how a book is set, and most
     * EPUBs say nothing at all. */
    if (kind == BLK_BODY || kind == BLK_QUOTE) b->align = 2;
    b->text = text;
    b->style = style;
    b->style_n = text ? (int)strlen(text) : 0;
    b->indent = -1;
    b->before = -1;
    b->after = -1;
    d->n++;
    return 0;
}

/* Trims, collapses runs of spaces, and drops a block that ended up empty. The style array is
 * trimmed in step with the text, so byte offsets keep pointing at the right character. */
static char *finish(sb_t *b, uint8_t **style_out)
{
    *style_out = NULL;
    if (!b->p) return NULL;
    int n = b->n;
    while (n > 0 && (b->p[n - 1] == ' ' || b->p[n - 1] == '\n')) n--;
    int start = 0;
    while (start < n && (b->p[start] == ' ' || b->p[start] == '\n')) start++;

    char *out = malloc((size_t)(n - start) + 1);
    uint8_t *sty = malloc((size_t)(n - start) + 1);
    if (!out || !sty) { free(out); free(sty); return NULL; }
    int o = 0, space = 0;
    for (int i = start; i < n; i++) {
        char c = b->p[i];
        if (c == ' ' || c == '\t' || c == '\r') { space = 1; continue; }
        if (c == '\n') { out[o] = '\n'; sty[o++] = b->st[i]; space = 0; continue; }
        if (space && o > 0 && out[o - 1] != '\n') { out[o] = ' '; sty[o++] = b->st[i]; }
        space = 0;
        out[o] = c;
        sty[o++] = b->st[i];
    }
    out[o] = 0;
    sty[o] = 0;

    /* a block with one style throughout does not need the array */
    int uniform = 1;
    for (int i = 1; i < o; i++) if (sty[i] != sty[0]) { uniform = 0; break; }
    if (uniform) { free(sty); *style_out = NULL; }
    else *style_out = sty;
    return out;
}

/* Ends the current run: pushes a block when there is text, then applies the sheet to it. */
static void apply_css(const css_t *c, blk_t *b, const char *tag, const char *cls);

static int flush_block(sb_t *b, doc_t *d, blk_kind_t kind, const css_t *css,
                       const char *tag, const char *cls)
{
    uint8_t *sty = NULL;
    char *t = finish(b, &sty);
    b->n = 0;
    if (!t || !*t) { free(t); free(sty); return 0; }
    if (push_block(d, kind, t, sty) < 0) return -1;
    apply_css(css, &d->v[d->n - 1], tag, cls);
    return 0;
}

/* Reads a tag at p (after '<') into name; returns the pointer just past '>'. */
/* strstr inside [p, end): a tag's attributes, not the rest of the chapter */
static const char *find_in(const char *p, const char *end, const char *needle)
{
    size_t n = strlen(needle);
    for (; p + n <= end; p++)
        if (*p == *needle && !memcmp(p, needle, n)) return p;
    return NULL;
}

static const char *tag_at(const char *p, const char *end, char *name, size_t cap,
                          char *cls, size_t cap_cls, int *closing, uint8_t *inline_style)
{
    *closing = 0;
    name[0] = 0; cls[0] = 0;
    if (inline_style) *inline_style = 0;
    if (p < end && *p == '/') { *closing = 1; p++; }
    size_t i = 0;
    while (p < end && ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))) {
        if (i + 1 < cap) name[i++] = (char)(*p | 0x20);
        p++;
    }
    name[i] = 0;
    const char *close = memchr(p, '>', (size_t)(end - p));
    if (!close) close = end;
    const char *c = find_in(p, close, "class=");
    if (c) {
        c += 6;
        char q = (*c == '"' || *c == '\'') ? *c++ : 0;
        size_t j = 0;
        while (c < close && (q ? *c != q : *c != ' ')) {
            if (j + 1 < cap_cls) cls[j++] = *c;
            c++;
        }
        cls[j] = 0;
    }
    if (inline_style) {
        const char *st = find_in(p, close, "style=");
        if (st) {
            st += 6;
            if (*st == '"' || *st == '\'') st++;
            if (!strncasecmp(st, "font-style", 10) && find_in(st, close, "italic")) *inline_style |= STY_ITAL;
            if (!strncasecmp(st, "font-weight", 11) && find_in(st, close, "bold")) *inline_style |= STY_BOLD;
        }
    }
    return close < end ? close + 1 : end;
}

static blk_kind_t kind_of(const char *name, const char *cls)
{
    if (!strcmp(name, "h1")) return BLK_HEAD1;
    if (!strcmp(name, "h2")) return BLK_HEAD2;
    if (!strcmp(name, "h3") || !strcmp(name, "h4") || !strcmp(name, "h5") || !strcmp(name, "h6"))
        return BLK_HEAD3;
    if (strstr(cls, "poem")) return BLK_POEM;
    if (!strcmp(name, "blockquote")) return BLK_QUOTE;
    if (strstr(cls, "small") || strstr(cls, "caption")) return BLK_SMALL;
    return BLK_BODY;
}

/* Applies the rules that match this tag and class. A rule with no class matches any class. */
static void apply_css(const css_t *c, blk_t *b, const char *tag, const char *cls)
{
    for (int i = 0; i < c->n; i++) {
        const rule_t *r = &c->r[i];
        if (r->tag[0] && strcmp(r->tag, tag)) continue;
        if (r->cls[0]) {
            /* the class has to appear as a whole word in cls */
            const char *p = cls;
            int found = 0;
            while (*p) {
                const char *e = p;
                while (*e && *e != ' ') e++;
                if ((size_t)(e - p) == strlen(r->cls) && !strncmp(p, r->cls, (size_t)(e - p))) {
                    found = 1;
                    break;
                }
                p = *e ? e + 1 : e;
            }
            if (!found) continue;
        }
        if (r->bold) b->force_bold = 1;
        if (r->ital) b->force_ital = 1;
        if (r->centre) b->align = 1;
        if (r->justify) b->align = 2;
        if (r->new_page) b->new_page = 1;
        b->size_step = r->size_step;
        if (r->upper && b->text)
            for (char *q = b->text; *q; q++) if (*q >= 'a' && *q <= 'z') *q = (char)(*q - 32);
        if (r->has_indent) b->indent = r->indent;
        if (r->has_before) b->before = r->before;
        if (r->has_after) b->after = r->after;
    }
}

int doc_parse(const char *xhtml, size_t len, doc_t *d)
{
    memset(d, 0, sizeof *d);
    const char *p = xhtml, *end = xhtml + len;
    sb_t b = { 0 };
    css_t css;
    blk_kind_t kind = BLK_BODY;
    uint8_t style = 0;
    int skipping = 0;
    char blk_tag[16] = "p", blk_cls[64] = "";
    css_reset(&css);

    while (p < end) {
        if (*p == '<') {
            if (end - p >= 4 && !strncmp(p, "<!--", 4)) {
                const char *e = strstr(p + 4, "-->");
                p = e ? e + 3 : end;
                continue;
            }
            char name[16], cls[64];
            int closing = 0;
            uint8_t inline_style = 0;
            const char *next = tag_at(p + 1, end, name, sizeof name, cls, sizeof cls, &closing,
                                      &inline_style);
            if (!name[0]) { p = next; continue; }

            if (!strcmp(name, "style") && !closing) {          /* read the sheet, do not skip it */
                const char *e = strstr(next, "</style>");
                if (e) { css_parse(&css, next, (size_t)(e - next)); p = e + 8; continue; }
            }
            if (!strcmp(name, "head") || !strcmp(name, "script")) {
                skipping = !closing;
                p = next;
                continue;
            }
            if (!strcmp(name, "body")) { p = next; continue; }
            if (skipping) { p = next; continue; }

            if (!strcmp(name, "img")) {                        /* a picture ends the text run */
                if (flush_block(&b, d, kind, &css, blk_tag, blk_cls) < 0) return -1;
                char src[192] = "";
                const char *s = strstr(p, "src=");
                const char *close = memchr(p, '>', (size_t)(end - p));
                if (s && (!close || s < close)) {
                    s += 4;
                    char q = (*s == '"' || *s == '\'') ? *s++ : 0;
                    size_t j = 0;
                    while (s < end && (q ? *s != q : *s != ' ' && *s != '>') && j + 1 < sizeof src)
                        src[j++] = *s++;
                    src[j] = 0;
                }
                if (src[0]) {
                    char *href = malloc(strlen(src) + 1);
                    if (href) {
                        strcpy(href, src);
                        if (push_block(d, BLK_IMG, href, NULL) < 0) return -1;
                    }
                }
                p = next;
                continue;
            }

            int bold_tag = !strcmp(name, "b") || !strcmp(name, "strong");
            int ital_tag = !strcmp(name, "i") || !strcmp(name, "em");
            if (bold_tag || ital_tag) {
                int bit = bold_tag ? STY_BOLD : STY_ITAL;
                if (closing) style &= (uint8_t)~bit; else style |= (uint8_t)bit;
                style |= inline_style;
                p = next;
                continue;
            }

            int blockish = !strcmp(name, "p") || !strcmp(name, "div") || !strcmp(name, "li") ||
                           !strcmp(name, "blockquote") || !strcmp(name, "pre") || name[0] == 'h';

            if (!closing) {
                if (blockish) {
                    if (flush_block(&b, d, kind, &css, blk_tag, blk_cls) < 0) return -1;
                    kind = kind_of(name, cls);
                    snprintf(blk_tag, sizeof blk_tag, "%.*s", (int)sizeof blk_tag - 1, name);
                    snprintf(blk_cls, sizeof blk_cls, "%.*s", (int)sizeof blk_cls - 1, cls);
                } else if (!strcmp(name, "br")) {
                    sb_ch(&b, '\n', style);
                }
            } else if (blockish) {
                if (flush_block(&b, d, kind, &css, blk_tag, blk_cls) < 0) return -1;
                kind = BLK_BODY;
                snprintf(blk_tag, sizeof blk_tag, "p");
                blk_cls[0] = 0;
            }
            p = next;
            continue;
        }

        if (skipping) { p++; continue; }

        if (*p == '&') {
            char u[8];
            int n = doc_entity(p, u, sizeof u);
            if (n > 0) { sb_put(&b, u, n, style); p = strchr(p, ';') + 1; continue; }
        }
        sb_ch(&b, (*p == '\n' || *p == '\r' || *p == '\t') ? ' ' : *p, style);
        p++;
    }

    if (flush_block(&b, d, kind, &css, blk_tag, blk_cls) < 0) return -1;
    free(b.p);
    free(b.st);
    return 0;
}

void doc_free(doc_t *d)
{
    for (int i = 0; i < d->n; i++) { free(d->v[i].text); free(d->v[i].style); }
    free(d->v);
    d->v = NULL;
    d->n = d->cap = 0;
}
