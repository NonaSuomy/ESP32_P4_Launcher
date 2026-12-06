/* zlib stand-in for the launcher build: NetSurf only reads gzip files with it (messages,
 * hash files) and the built-in messages are plain text. gz* = stdio on uncompressed files;
 * inflate reports an error, so compressed inline data is refused cleanly. */
#ifndef PAPP_COMPAT_ZLIB_H
#define PAPP_COMPAT_ZLIB_H
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>

typedef FILE *gzFile;
static inline gzFile gzopen(const char *path, const char *mode) { return fopen(path, mode[0] == 'w' ? "wb" : "rb"); }
static inline char *gzgets(gzFile f, char *buf, int len) { return fgets(buf, len, f); }
static inline int gzclose(gzFile f) { return fclose(f); }
static inline int gzprintf(gzFile f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}

#define Z_NULL 0
#define Z_OK 0
#define Z_STREAM_END 1
#define Z_NO_FLUSH 0
#define Z_DATA_ERROR (-3)
#define MAX_WBITS 15
typedef struct {
    uint8_t *next_in;
    unsigned avail_in;
    uint8_t *next_out;
    unsigned avail_out;
    void *zalloc, *zfree, *opaque;
} z_stream;
static inline int inflateInit2(z_stream *s, int bits) { (void)s; (void)bits; return Z_DATA_ERROR; }
static inline int inflateInit(z_stream *s) { (void)s; return Z_DATA_ERROR; }
static inline int inflate(z_stream *s, int flush) { (void)s; (void)flush; return Z_DATA_ERROR; }
static inline int inflateEnd(z_stream *s) { (void)s; return Z_OK; }
#endif
