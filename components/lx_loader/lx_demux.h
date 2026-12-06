/*
 * lx_demux: media file reader for CODC v2 (MP4 / MOV / M4A, MP3, AAC in ADTS). See papp_abi.h's demux_*.
 * Plain C and stdio: the launcher's service wraps it (lx_svc_codec.c), one caller at a time per handle.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "papp_abi.h"

typedef struct lx_demux lx_demux_t;

int  lx_demux_open(const char *path, lx_demux_t **out, papp_demux_info_t *info);
int  lx_demux_read(lx_demux_t *d, uint32_t tracks, papp_demux_packet_t *pkt);
int  lx_demux_seek(lx_demux_t *d, int64_t us, int64_t *landed);
int  lx_demux_cover(lx_demux_t *d, void *buf, size_t len);
void lx_demux_close(lx_demux_t *d);
