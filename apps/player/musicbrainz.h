#pragma once

#include "cd_audio.h"

#define MB_TEXT_MAX 64

typedef struct {
    char album[MB_TEXT_MAX];
    char artist[MB_TEXT_MAX];
    char track[100][MB_TEXT_MAX];
    char track_artist[100][MB_TEXT_MAX];
    bool found;
} musicbrainz_metadata_t;

/* One public MusicBrainz fuzzy TOC request. No login or API key is required. */
int musicbrainz_lookup(const cd_audio_toc_t *toc, musicbrainz_metadata_t *out);
