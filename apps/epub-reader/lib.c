/*
 * lib.c — the books on the card.
 *
 * Scans one directory for .epub files. For each one the package document is opened long enough to
 * take the title, the author, the spine length and the cover; the cover is decoded at thumbnail
 * size and kept in RAM (64x92 RGB565, about 11.8 KB each), so the library screen costs nothing to
 * draw after the scan.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "papp/papp.h"

#include "lib.h"
#include "epub.h"
#include "papp/img.h"

#define THUMB_W 50
#define THUMB_H 68

static lib_entry_t s_v[LIB_MAX];
static int s_n;
/* epub_t is 26 KB: too big for the 32 KB app stack, so the scan reuses one here. */
static epub_t s_book;

int lib_count(void) { return s_n; }

const lib_entry_t *lib_at(int i) { return (i >= 0 && i < s_n) ? &s_v[i] : NULL; }

void lib_free(void)
{
    for (int i = 0; i < s_n; i++) free(s_v[i].thumb);
    memset(s_v, 0, sizeof s_v);
    s_n = 0;
}

/* "The_Picture_of_Dorian_Gray.epub" -> "The Picture of Dorian Gray" */
static void name_to_title(const char *name, char *out, size_t cap)
{
    size_t n = 0;
    for (const char *p = name; *p && n + 1 < cap; p++) {
        if (!strcasecmp(p, ".epub")) break;
        out[n++] = (*p == '_') ? ' ' : *p;
    }
    out[n] = 0;
}

static int ends_epub(const char *n)
{
    size_t l = strlen(n);
    return l > 5 && !strcasecmp(n + l - 5, ".epub");
}

static void fill_entry(lib_entry_t *e, const char *dir, const char *name, int bytes)
{
    size_t dl = strlen(dir), nl = strlen(name);
    if (dl + nl + 2 > sizeof e->path) nl = sizeof e->path - dl - 2;
    memcpy(e->path, dir, dl);
    e->path[dl] = '/';
    memcpy(e->path + dl + 1, name, nl);
    e->path[dl + 1 + nl] = 0;
    name_to_title(name, e->title, sizeof e->title);
    e->bytes = bytes;

    epub_t *book = &s_book;
    memset(book, 0, sizeof *book);
    if (epub_open(book, e->path)) return;        /* still listed, by file name */
    if (book->title[0]) {
        char *sep = strstr(book->title, " / ");
        int n = sep ? (int)(sep - book->title) : (int)strlen(book->title);
        if (n > (int)sizeof e->title - 1) n = (int)sizeof e->title - 1;
        snprintf(e->title, sizeof e->title, "%.*s", n, book->title);
    }
    if (book->author[0]) snprintf(e->author, sizeof e->author, "%.*s",
                                     (int)sizeof e->author - 1, book->author);
    e->chapters = book->n_spine;

    char *jpg = NULL; size_t len = 0;
    if (book->cover_href[0] && epub_read(book, book->cover_href, &jpg, &len) == 0) {
        uint16_t *px = NULL; int w = 0, h = 0, stride = 0; 
        if (papp_img_decode(jpg, len, THUMB_W, THUMB_H, &px, &w, &h, &stride) == 0) {
            e->thumb = px; e->tw = w; e->th = h; e->tstride = stride;
        }
        free(jpg);
    }
    epub_close(book);
}

uint16_t *lib_cover(const lib_entry_t *e, int w, int h, int *ow, int *oh, int *ostride)
{
    epub_t *book = &s_book;
    memset(book, 0, sizeof *book);
    if (!e || epub_open(book, e->path)) return NULL;
    uint16_t *out = NULL;
    char *jpg = NULL; size_t len = 0;
    if (book->cover_href[0] && epub_read(book, book->cover_href, &jpg, &len) == 0) {
        if (papp_img_decode(jpg, len, w, h, &out, ow, oh, ostride) != 0) out = NULL;
        free(jpg);
    }
    epub_close(book);
    return out;
}

int lib_scan(const char *dir)
{
    lib_free();
    const papp_if_fs_t *fs = papp_fs();
    if (!fs || !fs->opendir) return -1;

    papp_log("lib: scanning %s", dir);
    papp_dir_t *d = fs->opendir(dir);
    if (!d) return -1;

    papp_dirent_t de;
    while (s_n < LIB_MAX && fs->readdir(d, &de) == 1) {
        if (de.is_dir || !ends_epub(de.name)) continue;
        char full[256];
        size_t dl = strlen(dir), nl = strlen(de.name);
        if (dl + nl + 2 > sizeof full) continue;      /* cannot happen with these names */
        memcpy(full, dir, dl);
        full[dl] = '/';
        memcpy(full + dl + 1, de.name, nl + 1);
        papp_stat_t st;
        int bytes = (fs->stat && fs->stat(full, &st) == 0) ? (int)st.size : 0;
        papp_log("lib: opening %s (%d B)", de.name, bytes);
        fill_entry(&s_v[s_n], dir, de.name, bytes);
        papp_log("lib: ok %s -> %s / %s", de.name, s_v[s_n].title,
                 s_v[s_n].author[0] ? s_v[s_n].author : "(no author)");
        s_n++;
    }
    fs->closedir(d);
    papp_log("lib: %d books", s_n);
    return s_n;
}
