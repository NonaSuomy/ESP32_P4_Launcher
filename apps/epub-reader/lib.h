/*
 * lib.h — the books found on the card.
 */
#ifndef LIB_H
#define LIB_H

#include <stdint.h>

#define LIB_MAX 32

typedef struct {
    char path[192];
    char title[96];
    char author[64];
    int  bytes;
    int  chapters;
    uint16_t *thumb;          /* 64x92 RGB565, NULL when the book has no cover */
    int  tw, th, tstride;
} lib_entry_t;

int  lib_scan(const char *dir);      /* returns the count, or -1 when the directory cannot be opened */
void lib_free(void);
/* Decodes one book's cover at the requested size; the caller frees the result. */
uint16_t *lib_cover(const lib_entry_t *e, int w, int h, int *ow, int *oh, int *ostride);

int  lib_count(void);
const lib_entry_t *lib_at(int i);

#endif
