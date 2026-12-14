/*
 * epub.h — read an EPUB 2 or 3 container: the zip, the package document, and its spine.
 *
 * Deliberately small and portable: no libxml, no zlib dependency of its own (miniz is vendored),
 * no ESP-IDF headers, so this file also compiles on the host and can be tested without a board.
 *
 * What it does NOT do: render. It hands out hrefs and decompressed documents; the reader decides
 * what a chapter looks like.
 */
#ifndef EPUB_H
#define EPUB_H

#include <stddef.h>

/* Only the spine is kept, not the manifest: an illustrated book has hundreds of manifest items
 * (Pride and Prejudice has 179 for 9 chapters). The spine is resolved in one pass over the
 * manifest, into an array sized for the book's own spine (in PSRAM, freed by epub_close).
 * EPUB_MAX_SPINE only stops a broken file from asking for megabytes; past it, truncated is set. */
#define EPUB_MAX_SPINE  4096

typedef struct {
    char href[160];          /* resolved: OPF directory + manifest href */
    char media[24];          /* application/xhtml+xml, image/jpeg, ...  */
    int  is_cover;           /* properties="cover-image", or the <meta name="cover"> target */
    int  is_nav;             /* properties="nav"                        */
} epub_item_t;

typedef struct {
    void *zip;               /* mz_zip_archive, owned                     */
    char  opf_dir[96];       /* "" or "OEBPS/"                           */
    epub_item_t *item;       /* n_spine entries, in spine order (malloc'd) */
    int   n_spine;
    int   truncated;         /* 1: the spine had more than EPUB_MAX_SPINE itemrefs */
    char  cover_id[48];      /* the manifest id <meta name="cover"> names, if any */
    char  title[160];
    char  author[160];
    char  cover_href[160];   /* "" when the book has no cover            */
    char  nav_href[160];     /* "" when it has only an NCX               */
} epub_t;

/* Opens path and parses META-INF/container.xml -> the OPF -> metadata, manifest, spine.
 * Returns 0, or a negative value: -1 no file, -2 not a zip, -3 no container, -4 no OPF,
 * -5 the package has no spine, -6 out of memory. */
int  epub_open(epub_t *e, const char *path);
void epub_close(epub_t *e);

/* Reads one entry whole. *out is malloc'd and NUL-terminated (so text can be scanned as a string);
 * *len is the real length. Returns 0 or a negative value. */
int  epub_read(epub_t *e, const char *href, char **out, size_t *len);

/* The spine entry as an item, or NULL. */
const epub_item_t *epub_spine_item(const epub_t *e, int index);

#endif
