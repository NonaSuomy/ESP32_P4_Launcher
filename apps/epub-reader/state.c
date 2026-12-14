/*
 * state.c — where the reader left off, one line per book.
 *
 *   /sd/books/.reader.state
 *   path<TAB>chapter<TAB>percent<TAB>text size<TAB>rotation
 *
 * Rewritten whole on each save: a handful of books, a few hundred bytes, and it keeps the reader
 * simple. A file that cannot be written is not an error worth stopping for; the next save tries
 * again.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "state.h"

#define STATE_FILE "/sd/books/.reader.state"
#define MAX_ENTRIES 64

typedef struct {
    char path[192];
    int chapter, page, pages, font, rot;
} entry_t;

static int read_all(entry_t *v, int cap)
{
    FILE *f = fopen(STATE_FILE, "r");
    if (!f) return 0;
    int n = 0;
    char line[320];
    while (n < cap && fgets(line, sizeof line, f)) {
        char *p = line;
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *tab = strchr(p, '\t');
        if (!tab) continue;
        *tab++ = 0;
        snprintf(v[n].path, sizeof v[n].path, "%.*s", (int)sizeof v[n].path - 1, p);
        v[n].chapter = atoi(tab);
        tab = strchr(tab, '\t'); if (tab) { tab++; v[n].page = atoi(tab); }
        tab = strchr(tab ? tab : "", '\t'); if (tab) { tab++; v[n].pages = atoi(tab); }
        tab = strchr(tab ? tab : "", '\t'); if (tab) { tab++; v[n].font = atoi(tab); }
        tab = strchr(tab ? tab : "", '\t'); if (tab) { tab++; v[n].rot = atoi(tab); }
        n++;
    }
    fclose(f);
    return n;
}

int state_get(const char *path, int *chapter, int *page, int *pages, int *font, int *rot)
{
    entry_t v[MAX_ENTRIES];
    int n = read_all(v, MAX_ENTRIES);
    for (int i = 0; i < n; i++)
        if (!strcmp(v[i].path, path)) {
            if (chapter) *chapter = v[i].chapter;
            if (page) *page = v[i].page;
            if (pages) *pages = v[i].pages;
            if (font) *font = v[i].font;
            if (rot) *rot = v[i].rot;
            return 1;
        }
    return 0;
}

void state_put(const char *path, int chapter, int page, int pages, int font, int rot)
{
    entry_t v[MAX_ENTRIES];
    int n = read_all(v, MAX_ENTRIES);
    int at = -1;
    for (int i = 0; i < n; i++) if (!strcmp(v[i].path, path)) { at = i; break; }
    if (at < 0) {
        if (n >= MAX_ENTRIES) {          /* drop the oldest line */
            memmove(&v[0], &v[1], sizeof v[0] * (size_t)(n - 1));
            n--;
        }
        at = n++;
    }
    snprintf(v[at].path, sizeof v[at].path, "%.*s", (int)sizeof v[at].path - 1, path);
    v[at].chapter = chapter;
    v[at].page = page;
    v[at].pages = pages;
    v[at].font = font;
    v[at].rot = rot;

    FILE *f = fopen(STATE_FILE, "w");
    if (!f) return;
    for (int i = 0; i < n; i++)
        fprintf(f, "%s\t%d\t%d\t%d\t%d\t%d\n", v[i].path, v[i].chapter, v[i].page, v[i].pages,
                v[i].font, v[i].rot);
    fclose(f);
}
