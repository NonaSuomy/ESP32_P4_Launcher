/* Internal: service implementations exported to apps + per-app resource tracking. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "papp_abi.h"
#include "lx_app.h"

void lx_svc_init(lx_app_log_sink_t log_sink);
void lx_svc_mic_init(void);

/* Low-power RAM, kept out of the heap (lx_lpram.c): PAPP_MEM_LPRAM */
void   lx_lpram_sweep(void);               /* before each app: pieces IDF gave back since */
bool   lx_lpram_owns(const void *p);
void  *lx_lpram_alloc(size_t size, size_t align);
void  *lx_lpram_realloc(void *p, size_t size);
void   lx_lpram_free(void *p);
size_t lx_lpram_size(const void *p);
size_t lx_lpram_free_size(void);

/* Interface registry lookup: NULL if the id is unknown or too old. */
const papp_iface_hdr_t *lx_svc_find(uint32_t id, uint16_t min_version);

/* Per-run bookkeeping */
void     lx_svc_begin_run(void);
void     lx_svc_end_run(uint32_t *leaked_allocs, uint32_t *leaked_bytes, uint32_t *leaked_files);
void     lx_svc_request_exit(void);
#define LX_FILE_BUF_SIZE (16 * 1024)
void    *lx_file_fast_io(FILE *f);  /* DMA-aligned stdio buffer, free after fclose */
uint32_t lx_svc_busy(void);   /* >0 while the app is inside a service call */

/* Every service entry point brackets its work with these (see lx_services.c). */
extern volatile uint32_t lx_svc_busy_count;
#define SVC_ENTER()  __atomic_add_fetch(&lx_svc_busy_count, 1, __ATOMIC_SEQ_CST)
#define SVC_LEAVE()  __atomic_sub_fetch(&lx_svc_busy_count, 1, __ATOMIC_SEQ_CST)

extern volatile bool lx_svc_exit_flag;     /* set by lx_svc_request_exit() */

extern const papp_if_disp_t lx_if_disp;
extern const papp_if_audi_t lx_if_audi;
extern const papp_if_micr_t lx_if_micr;
extern const papp_if_inpt_t lx_if_inpt;
extern const papp_if_thrd_t lx_if_thrd;
extern const papp_if_ui_t lx_if_ui;
extern const papp_if_net_t lx_if_net;
extern const papp_if_ble_t lx_if_ble;     /* only on boards with BLE (lx_svc_ble_present) */
extern const papp_if_usbh_t lx_if_usbh;

/* USBH bookkeeping (lx_svc_usbh.c) */
int  lx_svc_usbh_end_run(void);             /* -> devices the app left open */
extern const papp_if_pwr_t lx_if_pwr;
void lx_svc_pwr_end_run(void);              /* lx_svc_pwr.c: charging back on */
extern const papp_if_irq_t lx_if_irq;
extern const papp_if_codc_t lx_if_codc;
extern const papp_if_cam_t lx_if_cam;
extern const papp_if_espn_t lx_if_espn;
void lx_svc_espn_end_run(void);              /* lx_svc_espn.c: ESP-NOW stopped on the C6, peers forgotten */
void lx_svc_cam_end_run(void);               /* lx_svc_cam.c: recording finished, stream stopped */
void lx_svc_mic_end_run(void);               /* microphone capture closed */
bool lx_svc_mic_claim(void);                  /* exclusive BSP RX channel, shared with camera audio */
void lx_svc_mic_release(void);
/* Continuous isochronous IN stream on a claimed endpoint, for launcher services (the USB mic):
 * ISO_STREAM_URBS transfers stay queued, each requeued from its completion, so no frame is
 * missed between them. cb runs on the lx_usbh task for every completed packet; once with
 * data NULL when the stream ends by itself (unplug, error). One stream per device. */
typedef void (*lx_usbh_iso_cb_t)(void *ctx, const uint8_t *data, size_t bytes);
bool lx_svc_usbh_iso_start(papp_usb_dev_t *d, uint8_t ep, uint16_t packet_bytes,
                           uint16_t packets_per_transfer, lx_usbh_iso_cb_t cb, void *ctx);
bool lx_svc_usbh_iso_stop(papp_usb_dev_t *d);   /* false: a transfer did not come back in 2 s */

bool   lx_svc_usb_mic_open(int gain_db, uint32_t *rate);
size_t lx_svc_usb_mic_read(int16_t *mono, size_t frames, uint32_t timeout_ms);
void   lx_svc_usb_mic_close(void);
void lx_svc_codec_init(void);                /* lx_svc_codec.c: the hardware JPEG engine */
void lx_svc_codec_end_run(void);
void lx_svc_irq_init(void);                 /* lx_svc_irq.c: GPIO pins and timers for apps */
void lx_svc_irq_begin_run(void);
int  lx_svc_irq_end_run(void);              /* -> interrupts the app left attached */
/* The running app's FAST region when it is in internal SRAM (lx_app.c): false if none or in PSRAM */
bool lx_app_fast_sram(uintptr_t *base, size_t *size);

/* NET bookkeeping (lx_svc_net.c) */
void lx_svc_net_init(void);
int  lx_svc_net_end_run(void);              /* -> sockets / requests the app left open */
int  lx_svc_net_hold(void);                 /* Wi-Fi for the run (UI's picker): PAPP_E_* */

/* BLE bookkeeping (lx_svc_ble.c): the host runs only during a BLE app's run */
void lx_svc_ble_init(void);
int  lx_svc_ble_end_run(void);              /* -> 1 if the host was running */
bool lx_svc_ble_present(void);

/* THRD bookkeeping (lx_svc_thrd.c), driven by the App Manager */
void lx_thrd_begin_run(void *main_task);
void lx_thrd_suspend_all(bool suspend);    /* app threads only, not the main task; suspend waits until off the CPU */
void lx_task_wait_off_cpu(void *task);     /* spin until a (suspended) task has left the CPU */
int  lx_thrd_kill_all(void);               /* -> threads that were still alive */
int  lx_thrd_end_run(void);                /* -> sync objects freed */

/* In-game overlay (lx_svc_ui.c): presents open it when HOME asked for it */
void lx_overlay_poll(void);
void lx_overlay_reset(void);
bool lx_ui_owns_touch(void);                /* a launcher screen is over the app: touches are not the app's */

/* Ends the run from any app thread with `code` (lx_app.c). */
void lx_app_post_exit(int code);
