/*
 * lx_mp4: an MP4 file written as it is recorded (the camera's H.264 and the microphone's AAC).
 *
 * Layout: ftyp, a free box up to 4 KB, mdat (64-bit size) from 4 KB on, moov at the end. The samples go
 * through 64 KB blocks in PSRAM to a writer task (internal stack), so every SD write is 64-byte aligned
 * from a 4 KB file position: whole-sector DMA. Adding a sample never blocks: without room it returns
 * LX_MP4_FULL (the card is slower than the encoder) and the caller drops frames up to the next keyframe.
 * The file only plays once lx_mp4_close has written moov.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LX_MP4_OK     0
#define LX_MP4_FULL   1          /* no room in the blocks for this sample: not written */
#define LX_MP4_ERR   -1          /* the file failed (lx_mp4_error has why) */

typedef struct lx_mp4 lx_mp4_t;

/* NULL: out of memory or the file can't be created (*err = PAPP_E_NOMEM / PAPP_E_IO) */
lx_mp4_t *lx_mp4_open(const char *path, int w, int h, int *err);
/* One video frame: Annex-B NAL units (SPS / PPS are taken for the header, AUDs dropped); time_us = when
 * it was taken (esp_timer) */
int       lx_mp4_video(lx_mp4_t *m, const uint8_t *annexb, size_t len, int64_t time_us, bool key);
/* An AAC-LC sound track (raw frames of 1024 samples, no ADTS headers): call before the first sample.
 * lx_mp4_video and lx_mp4_audio may be called from different tasks. */
int       lx_mp4_audio_init(lx_mp4_t *m, int rate, int channels, uint32_t bitrate);
/* One AAC frame; time_us = when its first sample was taken. Frames from before the first video frame are
 * left out (LX_MP4_FULL), the first one kept starts the track (an edit list puts it at its time). */
int       lx_mp4_audio(lx_mp4_t *m, const uint8_t *aac, size_t len, int64_t time_us);
uint32_t  lx_mp4_audio_frames(const lx_mp4_t *m);
/* Writes what is left and moov, closes the file, frees m. PAPP_E_OK or PAPP_E_IO / PAPP_E_NOMEM. */
int       lx_mp4_close(lx_mp4_t *m);
int       lx_mp4_error(const lx_mp4_t *m);       /* PAPP_E_* that stopped the file, 0 */
uint64_t  lx_mp4_bytes(const lx_mp4_t *m);       /* the file so far */
uint32_t  lx_mp4_ms(const lx_mp4_t *m);          /* video recorded so far */
uint32_t  lx_mp4_frames(const lx_mp4_t *m);
