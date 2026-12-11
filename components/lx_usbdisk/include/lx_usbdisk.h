/* USB drives: a USB stick or card reader on the board's USB host port, mounted at /usb
 * (FAT12/16/32 and exFAT, through the launcher's FatFS copy). One drive at a time: the first
 * one plugged in; others wait until it is removed or ejected.
 *
 * Apps need nothing new: the FS service opens any path, so "/usb/roms/nes/x.nes" just works. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LX_USBDISK_PATH "/usb"

typedef struct {
    bool     present;           /* a mass-storage device is attached */
    bool     mounted;           /* its file system is at /usb */
    bool     high_speed;        /* the port runs at 480 Mbit/s (else 12: a hub is in use) */
    uint64_t total_bytes;       /* file system size (0 if not mounted) */
    uint64_t free_bytes;
    char     label[24];         /* volume label, "" if none */
    char     product[32];       /* the device's product string (ASCII) */
    const char *error;          /* why a present device is not mounted, else NULL */
} lx_usbdisk_info_t;

/* Read-only ISO9660 entries from an unmounted USB optical disc. Names are
 * exposed without ISO version suffixes (for example, FILE.TXT;1 -> FILE.TXT). */
typedef struct {
    char name[96];
    uint32_t size;
    bool is_dir;
} lx_usbdisk_iso_entry_t;

/* Location of a regular file on an ISO9660 disc. */
typedef struct {
    uint32_t extent;
    uint32_t size;
} lx_usbdisk_iso_file_t;

/* After the USB host library is installed (lx_input_init). ESP_ERR_NOT_SUPPORTED without one. */
esp_err_t lx_usbdisk_start(void);

/* Current state; free space is cached (counted again after each mount and every 10 s at most). */
void lx_usbdisk_info(lx_usbdisk_info_t *out);

/* Bumped on every mount / unmount: screens compare it to know when to redraw. */
uint32_t lx_usbdisk_generation(void);

/* Writes everything out and unmounts: the drive can be pulled. It stays unmounted until it is
 * plugged in again. Files still open on it fail from then on. */
esp_err_t lx_usbdisk_eject(void);

/* true if path is on the USB drive ("/usb" or "/usb/...") */
bool lx_usbdisk_is_path(const char *path);

/* List an ISO9660 directory on the unmounted USB drive. Directories are
 * addressed with the existing /usb path, e.g. /usb/ATOMINST. Returns
 * ESP_ERR_NO_MEM when the directory has more entries than capacity. */
esp_err_t lx_usbdisk_iso_list(const char *path, lx_usbdisk_iso_entry_t *entries,
                              size_t capacity, size_t *count);

/* Resolve and read a regular ISO9660 file without mounting or writing to the disc. */
esp_err_t lx_usbdisk_iso_open(const char *path, lx_usbdisk_iso_file_t *file);
esp_err_t lx_usbdisk_iso_read_at(const lx_usbdisk_iso_file_t *file, uint32_t offset,
                                 void *buffer, size_t length, size_t *read_bytes);

#ifdef __cplusplus
}
#endif
