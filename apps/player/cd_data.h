#pragma once

#include <stdint.h>

#include "cd_audio.h"

/* Copy the ISO9660 data session from a mixed/data CD to a directory on the SD card. */
int cd_data_extract(cd_audio_t *cd, const char *destination, uint32_t *files_out,
                    uint64_t *bytes_out);
