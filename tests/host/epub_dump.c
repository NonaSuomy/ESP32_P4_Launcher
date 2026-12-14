/*
 * epub_dump — a host harness for the reader's parsing and layout, so a test can assert on it.
 *
 * Prints one record per line:  key|value
 *   title| author| spine| block|kind|text  pages|n  over|px  (px = how far past the box the
 *   widest line ran; 0 means the layout fits)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epub.h"
#include "doc.h"
#include "page.h"

static const char *kname(blk_kind_t k)
{
    switch (k) {
    case BLK_HEAD1: return "h1";
    case BLK_HEAD2: return "h2";
    case BLK_HEAD3: return "h3";
    case BLK_POEM:  return "poem";
    case BLK_QUOTE: return "quote";
    case BLK_SMALL: return "small";
    default:        return "body";
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    epub_t e;
    int rc = epub_open(&e, argv[1]);
    printf("open|%d\n", rc);
    if (rc) return 0;

    printf("title|%s\n", e.title);
    printf("author|%s\n", e.author);
    printf("spine|%d\n", e.n_spine);
    printf("cover|%s\n", e.cover_href[0] ? e.cover_href : "");
    printf("nav|%s\n", e.nav_href[0] ? e.nav_href : "");

    int index = (argc > 2) ? atoi(argv[2]) : 0;
    const epub_item_t *it = epub_spine_item(&e, index);
    if (!it) { printf("nodoc|\n"); return 0; }
    char *html = NULL; size_t len = 0;
    if (epub_read(&e, it->href, &html, &len)) { printf("read|-1\n"); return 0; }

    doc_t d;
    if (doc_parse(html, len, &d)) { printf("parse|-1\n"); return 0; }
    printf("blocks|%d\n", d.n);
    for (int i = 0; i < d.n; i++) {
        printf("block|%s|", kname(d.v[i].kind));
        for (const char *p = d.v[i].text; *p; p++) putchar(*p == '\n' ? '~' : *p);
        putchar('\n');
    }

    static layout_t L;
    const int box = 720;
    int pages = page_layout(&d, box, 328, 1, &L);
    printf("pages|%d\n", pages);
    printf("lines|%d\n", L.n);
    int worst = 0;
    for (int i = 0; i < L.n; i++) {
        char buf[512];
        int n = L.line[i].len < (int)sizeof buf - 1 ? L.line[i].len : (int)sizeof buf - 1;
        memcpy(buf, L.line[i].text, (size_t)n);
        buf[n] = 0;
        int right = L.line[i].x + ui_utf8_w(L.line[i].font, buf);
        if (right > box && right - box > worst) worst = right - box;
    }
    printf("over|%d\n", worst);

    doc_free(&d);
    free(html);
    epub_close(&e);
    return 0;
}
