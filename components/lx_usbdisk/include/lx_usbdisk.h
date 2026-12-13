/* USB mass-storage devices on the board's USB host port are mounted concurrently at
 * /usb, /usb1, /usb2 and /usb3 (FAT12/16/32 and exFAT, through the launcher's FatFS copy).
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
#define LX_USBDISK_MAX_DEVICES 4

typedef enum {
    LX_USBDISK_MEDIA_DISK = 0,
    LX_USBDISK_MEDIA_FLOPPY,
    LX_USBDISK_MEDIA_CDROM,
    LX_USBDISK_MEDIA_DVDROM,
} lx_usbdisk_media_t;

typedef struct {
    bool     present;           /* a mass-storage device is attached */
    bool     mounted;           /* its file system is mounted at its slot's /usb path */
    bool     high_speed;        /* the port runs at 480 Mbit/s (else 12: a hub is in use) */
    uint64_t total_bytes;       /* file system size (0 if not mounted) */
    uint64_t free_bytes;
    uint64_t device_bytes;      /* raw media capacity, even when it has no mountable FS */
    lx_usbdisk_media_t media_type;
    char     label[24];         /* volume label, "" if none */
    char     product[32];       /* the device's product string (ASCII) */
    const char *error;          /* why a present device is not mounted, else NULL */
} lx_usbdisk_info_t;

/* A raw ISO file location is tied to the device that supplied it. */
typedef struct {
    uint32_t extent;
    uint32_t size;
    uint8_t device_index;
    uint32_t device_generation;
} lx_usbdisk_iso_file_t;

/* Read-only ISO9660 entries from an unmounted USB optical disc. Names are
 * exposed without ISO version suffixes (for example, FILE.TXT;1 -> FILE.TXT). */
typedef struct {
    char name[96];
    uint32_t size;
    bool is_dir;
} lx_usbdisk_iso_entry_t;

/* After the USB host library is installed (lx_input_init). ESP_ERR_NOT_SUPPORTED without one. */
esp_err_t lx_usbdisk_start(void);

/* Compatibility view of the first connected USB device (slot 0 is preferred). */
void lx_usbdisk_info(lx_usbdisk_info_t *out);
/* State of a device slot: slot 0 is /usb, slot 1 is /usb1, and so on. */
void lx_usbdisk_info_at(unsigned index, lx_usbdisk_info_t *out);
unsigned lx_usbdisk_count(void);

/* Bumped on every mount / unmount: screens compare it to know when to redraw. */
uint32_t lx_usbdisk_generation(void);

/* Writes everything out and unmounts all connected USB drives so they can be removed. */
esp_err_t lx_usbdisk_eject(void);

/* An app's raw USB access (USBH claim) asks for a drive this driver holds: an unmounted one (an
 * optical drive, an unformatted medium) is let go so the app can claim its interface; a mounted
 * FAT drive is not. True when the drive at addr was released. lx_usbdisk_return_lent() takes
 * every lent drive back (end of the app's run). */
bool lx_usbdisk_lend(uint8_t addr);
void lx_usbdisk_return_lent(void);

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
