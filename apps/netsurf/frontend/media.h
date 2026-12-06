/*
 * Media player for NetSurf on the launcher: plays MP4 (H.264 + AAC/MP3), M4A, MP3 and
 * AAC (ADTS) from an http(s) URL, streamed with range requests, full screen.
 *
 *   media_net.c  - the byte source: a thread downloading into a ring, seeks = new range requests
 *   media_mp4.c  - MP4 demuxer: sample tables of the H.264 and AAC/MP3 tracks
 *   media_play.c - the player: CODC decoders, DISP blit_yuv, AUDI, A/V sync, controls
 *
 * Part of the NetSurf port for the ESP32-P4 Launcher. GPL-2.0, like NetSurf.
 */
#ifndef NETSURF_PAPP_MEDIA_H
#define NETSURF_PAPP_MEDIA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ── byte source (media_net.c) ── */
typedef struct msrc msrc_t;

/* Connects (follows redirects) and starts downloading from offset 0. NULL: err has why. */
msrc_t *msrc_open(const char *url, char *err, size_t errlen, volatile bool *cancel);
void msrc_close(msrc_t *m);
/* n bytes at off into buf: n (or fewer at the end), 0 = end of file, PAPP_E_TIMEOUT = not here
 * yet (call again), < 0 = error. Data more than 1 MB ahead or behind what is held: a new range
 * request (seek). */
int msrc_read(msrc_t *m, uint64_t off, void *buf, size_t n, int timeout_ms);
uint64_t msrc_size(msrc_t *m);            /* 0: not known */
bool msrc_seekable(msrc_t *m);           /* the server answers range requests */
const char *msrc_mime(msrc_t *m);
/* how far the download has got from off (for the progress bar), 0 if off isn't held */
uint64_t msrc_ahead(msrc_t *m, uint64_t off);
const char *msrc_error(msrc_t *m);       /* the last network error, for messages */

/* ── MP4 (media_mp4.c) ── */
typedef struct {
    uint64_t off;
    uint32_t size;
    uint8_t key;
    int64_t pts;                         /* track timescale, edit list applied */
} m4_sample_t;

enum { M4_NONE, M4_VIDEO, M4_AUDIO };

typedef struct {
    int kind;                            /* M4_* */
    int codec;                           /* PAPP_CODEC_* (0: not one we decode) */
    uint32_t timescale;
    uint8_t *extra;                      /* avcC / AudioSpecificConfig */
    uint32_t extra_len;
    uint16_t w, h;
    m4_sample_t *s;
    uint32_t n;
    double duration;                     /* seconds */
} m4_track_t;

typedef struct {
    m4_track_t video, audio;             /* the first of each that we can decode */
    double duration;
} m4_file_t;

/* Reads the boxes and the sample tables. 0, or < 0 with err set. */
int m4_open(msrc_t *src, m4_file_t *f, char *err, size_t errlen, volatile bool *cancel);
void m4_free(m4_file_t *f);
/* the sample to start from for time t (seconds): the key frame at or before it */
uint32_t m4_find(const m4_track_t *t, double secs, bool key);

/* ── player (media_play.c) ── */
/* a navigation got a media type: play it (scheduled: runs from the main loop) */
bool papp_media_wanted(const char *mime, const char *url);
void papp_media_play_later(const char *url);

#endif
