#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct cd_audio cd_audio_t;

enum {
    CD_AUDIO_ERR_NO_HOST = -100,
    CD_AUDIO_ERR_NO_DEVICE = -101,
    CD_AUDIO_ERR_NO_OPTICAL = -102,
    CD_AUDIO_ERR_BUSY = -103,
    CD_AUDIO_ERR_TOC = -104,
    CD_AUDIO_ERR_NO_TRACKS = -105,
};

typedef struct {
    uint8_t number;
    uint32_t start_lba;
    uint32_t end_lba;
} cd_audio_track_t;

typedef struct {
    uint8_t first_track;
    uint8_t last_track;
    uint32_t leadout_lba;
    uint32_t track_lba[100];
    bool track_present[100];
    bool data_track[100];
} cd_audio_toc_t;

/* Detects a connected optical drive, even if no disc is inserted. */
bool cd_audio_present(void);
/* Opens a USB CD-ROM drive and reads its audio track table. */
int cd_audio_open(cd_audio_t **out);
void cd_audio_close(cd_audio_t *cd);
int cd_audio_track_count(const cd_audio_t *cd);
const cd_audio_track_t *cd_audio_track(const cd_audio_t *cd, int index);
bool cd_audio_has_data(const cd_audio_t *cd);
uint32_t cd_audio_data_lba(const cd_audio_t *cd);
/* Reads 2048-byte ISO data sectors from the first data track. */
int cd_audio_read_data(cd_audio_t *cd, uint32_t lba, uint8_t sectors, void *buf, size_t capacity);
/* The complete disc TOC, including data tracks, for metadata lookup. */
bool cd_audio_toc(const cd_audio_t *cd, cd_audio_toc_t *out);
/* Reads up to `sectors` raw CD-DA sectors as native-endian interleaved S16 stereo. */
int cd_audio_read(cd_audio_t *cd, uint32_t lba, uint8_t sectors, int16_t *pcm, int capacity_frames);
