/*
 * USB drives: espressif/usb_host_msc finds devices and speaks SCSI over bulk-only
 * transport; the FatFS mount is ours instead of msc_host_vfs_register's, for two reasons:
 *
 *  - its disk read hands FatFS's whole multi-sector read to one USB transfer, whose buffer it
 *    grows to that size in internal DMA RAM (a 1 MB fread = a 1 MB internal allocation, which
 *    fails). Ours splits reads and writes into CHUNK_BYTES pieces: one 16 KB buffer at most.
 *  - a pulled stick must fail at once instead of every request waiting for its 5 s timeout.
 *
 * Tasks: usb_host_msc's own (client events; calls on_msc_event), and "lx_usbdisk", which
 * installs / mounts / unmounts: those need USB transfers, which the event task must keep
 * serving, so they can't run in the callback.
 */
#include "esp_attr.h"
#include "lx_usbdisk.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <wchar.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "usb/usb_host.h"
#include "usb/msc_host.h"
#include "esp_private/msc_scsi_bot.h"
#include "ff.h"
#include "diskio_impl.h"
#include "esp_vfs_fat.h"
#include "soc/usb_dwc_struct.h"

static const char *TAG = "lx_usbdisk";

#define CHUNK_BYTES   (16 * 1024)   /* largest USB transfer: its buffer is internal DMA RAM */
#define MAX_FILES     16
#define FREE_CACHE_US (10 * 1000 * 1000)
#define ISO_SECTOR_BYTES 2048U
#define ISO_PATH_BYTES 256U
#define ISO_NO_DISC_US (10 * 1000 * 1000)   /* a drive without an ISO 9660 disc: probe again after this */
#define MEDIA_POLL_MS 3000

typedef enum { EV_CONNECTED, EV_DISCONNECTED, EV_EJECT, EV_FREE, EV_LEND, EV_RETURN } ev_type_t;
typedef struct {
    ev_type_t type;
    uint8_t addr;
    uint8_t slot;
    msc_host_device_handle_t dev;
    SemaphoreHandle_t done;         /* EV_EJECT, EV_LEND: given when finished */
    bool *result;                   /* EV_LEND: released */
} ev_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_mx;      /* the state below: held briefly (screens read it every frame) */
static SemaphoreHandle_t s_io;      /* SCSI commands outside FatFS (disc reads, the media poll) and
                                     * uninstalling a device: taken before s_mx, never inside it */
typedef struct {
    msc_host_device_handle_t dev;
    uint8_t addr;
    volatile bool gone;             /* unplugged: fail disk I/O immediately */
    bool mounted;
    BYTE pdrv;
    FATFS *fs;
    uint32_t block, blocks;
    uint32_t generation;
    char product[32], label[24], root[8];
    const char *error;
    uint64_t total, free_bytes;
    int64_t free_at;
    bool free_asked;
    int64_t no_disc_until;          /* esp_timer time: no ISO 9660 disc found, don't probe before */
} usb_disk_t;

static EXT_RAM_BSS_ATTR usb_disk_t s_disks[LX_USBDISK_MAX_DEVICES];
static uint8_t s_waiting[8];
static uint8_t s_lent[LX_USBDISK_MAX_DEVICES];   /* addresses lent to an app (0 = none) */
static volatile uint32_t s_gen;

/* ISO parsing is serialized with other USB MSC requests by s_mx. One sector buffer for all
 * drives, in PSRAM (internal RAM is short), allocated on the first disc read and kept. */
static uint8_t *s_iso_sector;

static void make_root(char out[8], unsigned index)
{
    if (index == 0) strlcpy(out, "/usb", 8);
    else snprintf(out, 8, "/usb%u", index);
}

typedef struct {
    uint32_t extent;
    uint32_t size;
    bool is_dir;
} iso_node_t;

static uint32_t iso_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Read one 2048-byte ISO logical block, including on drives with 512-byte
 * physical sectors. The caller must hold s_mx. */
static bool iso_read_sector(usb_disk_t *u, uint32_t lba)
{
    if (!u || !u->dev || u->gone || !u->block || ISO_SECTOR_BYTES % u->block) return false;
    if (!s_iso_sector) s_iso_sector = heap_caps_malloc(ISO_SECTOR_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_iso_sector) return false;
    const uint32_t sectors_per_block = ISO_SECTOR_BYTES / u->block;
    const uint64_t sector = (uint64_t)lba * sectors_per_block;
    if (sector + sectors_per_block > u->blocks || sector > UINT32_MAX) return false;
    return scsi_cmd_read10(u->dev, s_iso_sector, (uint32_t)sector,
                           sectors_per_block, u->block) == ESP_OK;
}

static bool iso_root(usb_disk_t *u, iso_node_t *root)
{
    for (uint32_t lba = 16; lba < 80; ++lba) {
        if (!iso_read_sector(u, lba)) return false;
        if (memcmp(s_iso_sector + 1, "CD001", 5) != 0 || s_iso_sector[6] != 1) continue;
        if (s_iso_sector[0] == 255) break;
        if (s_iso_sector[0] != 1) continue;

        const uint8_t *record = s_iso_sector + 156;
        if (record[0] < 34 || record[32] > record[0] - 33 || !(record[25] & 0x02)) return false;
        root->extent = iso_le32(record + 2) + record[1];
        root->size = iso_le32(record + 10);
        root->is_dir = true;
        const uint64_t total_iso_sectors = (uint64_t)u->blocks * u->block / ISO_SECTOR_BYTES;
        return root->extent < total_iso_sectors &&
               ((uint64_t)root->size + ISO_SECTOR_BYTES - 1) / ISO_SECTOR_BYTES <=
                   total_iso_sectors - root->extent;
    }
    return false;
}

static void iso_record_name(const uint8_t *record, char *name, size_t capacity)
{
    const size_t name_length = record[32];
    size_t length = name_length;
    for (size_t i = 0; i < name_length; ++i) {
        if (record[33 + i] == ';') { length = i; break; }
    }
    while (length && record[33 + length - 1] == '.') --length;
    if (length >= capacity) length = capacity - 1;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = record[33 + i];
        name[i] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
    name[length] = 0;
}

static bool iso_name_equal(const uint8_t *record, const char *wanted)
{
    char name[96];
    iso_record_name(record, name, sizeof(name));
    return strcasecmp(name, wanted) == 0;
}

static bool iso_find_child(usb_disk_t *u, const iso_node_t *directory, const char *wanted, iso_node_t *child)
{
    uint32_t offset = 0;
    while (offset < directory->size) {
        const uint32_t within = offset % ISO_SECTOR_BYTES;
        if (!iso_read_sector(u, directory->extent + offset / ISO_SECTOR_BYTES)) return false;
        const uint8_t record_length = s_iso_sector[within];
        if (!record_length) {
            offset = ((offset / ISO_SECTOR_BYTES) + 1) * ISO_SECTOR_BYTES;
            continue;
        }
        if (record_length < 34 || record_length > ISO_SECTOR_BYTES - within ||
            record_length > directory->size - offset) return false;
        const uint8_t *record = s_iso_sector + within;
        if (record[32] > record_length - 33) return false;
        if (record[32] > 1 && !(record[25] & 0x80) && iso_name_equal(record, wanted)) {
            child->extent = iso_le32(record + 2) + record[1];
            child->size = iso_le32(record + 10);
            child->is_dir = (record[25] & 0x02) != 0;
            const uint64_t total_iso_sectors = (uint64_t)u->blocks * u->block / ISO_SECTOR_BYTES;
            return child->extent < total_iso_sectors &&
                   ((uint64_t)child->size + ISO_SECTOR_BYTES - 1) / ISO_SECTOR_BYTES <=
                       total_iso_sectors - child->extent;
        }
        offset += record_length;
    }
    return false;
}

static esp_err_t iso_resolve(usb_disk_t *u, const char *path, iso_node_t *node)
{
    if (!path || !node || !u || !lx_usbdisk_is_path(path)) return ESP_ERR_INVALID_ARG;
    /* A drive FatFS couldn't mount (NTFS, unformatted, an empty optical drive) is asked here on
     * every browser listing: after a miss, wait ISO_NO_DISC_US before reading its sectors again
     * (an optical drive still sees a disc put in later) */
    if (u->no_disc_until && esp_timer_get_time() < u->no_disc_until) return ESP_ERR_NOT_SUPPORTED;
    if (!iso_root(u, node)) {
        u->no_disc_until = esp_timer_get_time() + ISO_NO_DISC_US;
        return ESP_ERR_NOT_SUPPORTED;
    }
    u->no_disc_until = 0;

    const char *relative = path + strlen(u->root);
    while (*relative == '/') ++relative;
    char copy[ISO_PATH_BYTES];
    if (strlcpy(copy, relative, sizeof(copy)) >= sizeof(copy)) return ESP_ERR_INVALID_SIZE;
    char *save = NULL;
    for (char *part = strtok_r(copy, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
        if (!part[0] || !strcmp(part, ".") || !strcmp(part, "..") || !node->is_dir)
            return ESP_ERR_INVALID_ARG;
        iso_node_t child;
        if (!iso_find_child(u, node, part, &child)) return ESP_ERR_NOT_FOUND;
        *node = child;
    }
    return ESP_OK;
}

static usb_disk_t *disk_for_path(const char *path)
{
    if (!path || strncmp(path, "/usb", 4)) return NULL;
    const char *p = path + 4;
    unsigned index = 0;
    if (*p >= '1' && *p <= '9') {
        index = (unsigned)(*p++ - '0');
        if (*p >= '0' && *p <= '9') return NULL;
    }
    if ((*p && *p != '/') || index >= LX_USBDISK_MAX_DEVICES) return NULL;
    return &s_disks[index];
}

static usb_disk_t *disk_for_pdrv(BYTE pdrv)
{
    for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i)
        if (s_disks[i].pdrv == pdrv && s_disks[i].dev) return &s_disks[i];
    return NULL;
}

static esp_err_t lx_usbdisk_iso_list_unlocked(const char *path, lx_usbdisk_iso_entry_t *entries,
                              size_t capacity, size_t *count)
{
    if (!path || !entries || !capacity || !count) return ESP_ERR_INVALID_ARG;
    *count = 0;
    if (!lx_usbdisk_is_path(path)) return ESP_ERR_INVALID_ARG;
    usb_disk_t *u = disk_for_path(path);
    if (!u) return ESP_ERR_INVALID_ARG;
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!u->dev || u->gone || u->mounted) {
        xSemaphoreGive(s_mx);
        return ESP_ERR_INVALID_STATE;
    }
    iso_node_t directory;
    esp_err_t err = iso_resolve(u, path, &directory);
    if (err != ESP_OK || !directory.is_dir) {
        xSemaphoreGive(s_mx);
        return err == ESP_OK ? ESP_ERR_INVALID_STATE : err;
    }

    uint32_t offset = 0;
    while (offset < directory.size) {
        const uint32_t within = offset % ISO_SECTOR_BYTES;
        if (!iso_read_sector(u, directory.extent + offset / ISO_SECTOR_BYTES)) {
            err = ESP_FAIL;
            break;
        }
        const uint8_t record_length = s_iso_sector[within];
        if (!record_length) {
            offset = ((offset / ISO_SECTOR_BYTES) + 1) * ISO_SECTOR_BYTES;
            continue;
        }
        if (record_length < 34 || record_length > ISO_SECTOR_BYTES - within ||
            record_length > directory.size - offset) {
            err = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        const uint8_t *record = s_iso_sector + within;
        if (record[32] > record_length - 33) {
            err = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        if (record[32] > 1 && !(record[25] & 0x80)) { /* skip dot records and unsupported multi-extent files */
            if (*count == capacity) { err = ESP_ERR_NO_MEM; break; }
            lx_usbdisk_iso_entry_t *entry = &entries[(*count)++];
            iso_record_name(record, entry->name, sizeof(entry->name));
            entry->size = iso_le32(record + 10);
            entry->is_dir = (record[25] & 0x02) != 0;
        }
        offset += record_length;
    }
    xSemaphoreGive(s_mx);
    return err;
}

static esp_err_t lx_usbdisk_iso_open_unlocked(const char *path, lx_usbdisk_iso_file_t *file)
{
    if (!file) return ESP_ERR_INVALID_ARG;
    memset(file, 0, sizeof(*file));
    if (!path || !lx_usbdisk_is_path(path)) return ESP_ERR_INVALID_ARG;
    usb_disk_t *u = disk_for_path(path);
    if (!u) return ESP_ERR_INVALID_ARG;
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!u->dev || u->gone || u->mounted) {
        xSemaphoreGive(s_mx);
        return ESP_ERR_INVALID_STATE;
    }
    iso_node_t node;
    esp_err_t err = iso_resolve(u, path, &node);
    if (err == ESP_OK && node.is_dir) err = ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        file->extent = node.extent;
        file->size = node.size;
        file->device_index = (uint8_t)(u - s_disks);
        file->device_generation = u->generation;
    }
    xSemaphoreGive(s_mx);
    return err;
}

static esp_err_t lx_usbdisk_iso_read_at_unlocked(const lx_usbdisk_iso_file_t *file, uint32_t offset,
                                 void *buffer, size_t length, size_t *read_bytes)
{
    if (!file || (!buffer && length) || !read_bytes || offset > file->size) return ESP_ERR_INVALID_ARG;
    *read_bytes = 0;
    if (offset == file->size || !length) return ESP_OK;
    if (length > (size_t)(file->size - offset)) length = file->size - offset;
    if (file->device_index >= LX_USBDISK_MAX_DEVICES) return ESP_ERR_INVALID_ARG;
    usb_disk_t *u = &s_disks[file->device_index];
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const uint64_t total_iso_sectors = (uint64_t)u->blocks * u->block / ISO_SECTOR_BYTES;
    if (!u->dev || u->gone || u->mounted || file->device_generation != u->generation ||
        file->extent >= total_iso_sectors ||
        ((uint64_t)file->size + ISO_SECTOR_BYTES - 1) / ISO_SECTOR_BYTES >
            total_iso_sectors - file->extent) {
        xSemaphoreGive(s_mx);
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t *out = buffer;
    uint32_t position = offset;
    while (*read_bytes < length) {
        const uint32_t within = position % ISO_SECTOR_BYTES;
        size_t chunk = ISO_SECTOR_BYTES - within;
        if (chunk > length - *read_bytes) chunk = length - *read_bytes;
        if (!iso_read_sector(u, file->extent + position / ISO_SECTOR_BYTES)) {
            xSemaphoreGive(s_mx);
            return ESP_FAIL;
        }
        memcpy(out + *read_bytes, s_iso_sector + within, chunk);
        position += (uint32_t)chunk;
        *read_bytes += chunk;
    }
    xSemaphoreGive(s_mx);
    return ESP_OK;
}

/* The ISO 9660 entry points: s_io keeps their SCSI reads apart from the media poll and from a
 * device being uninstalled */
esp_err_t lx_usbdisk_iso_list(const char *path, lx_usbdisk_iso_entry_t *entries,
                              size_t capacity, size_t *count)
{
    if (!s_io) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_io, portMAX_DELAY);
    esp_err_t r = lx_usbdisk_iso_list_unlocked(path, entries, capacity, count);
    xSemaphoreGive(s_io);
    return r;
}

esp_err_t lx_usbdisk_iso_open(const char *path, lx_usbdisk_iso_file_t *file)
{
    if (!s_io) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_io, portMAX_DELAY);
    esp_err_t r = lx_usbdisk_iso_open_unlocked(path, file);
    xSemaphoreGive(s_io);
    return r;
}

esp_err_t lx_usbdisk_iso_read_at(const lx_usbdisk_iso_file_t *file, uint32_t offset,
                                 void *buffer, size_t length, size_t *read_bytes)
{
    if (!s_io) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_io, portMAX_DELAY);
    esp_err_t r = lx_usbdisk_iso_read_at_unlocked(file, offset, buffer, length, read_bytes);
    xSemaphoreGive(s_io);
    return r;
}

/* ── FatFS disk ─────────────────────────────────────────────────────────────── */

static DSTATUS usbd_init(BYTE pdrv)
{
    usb_disk_t *u = disk_for_pdrv(pdrv);
    return !u || u->gone ? STA_NOINIT : 0;
}

static DSTATUS usbd_status(BYTE pdrv)
{
    usb_disk_t *u = disk_for_pdrv(pdrv);
    return !u || u->gone ? STA_NOINIT : 0;
}

static DRESULT usbd_read(BYTE pdrv, BYTE *buff, uint32_t sector, UINT count)
{
    usb_disk_t *u = disk_for_pdrv(pdrv);
    if (!u || !u->block) return RES_NOTRDY;
    uint32_t per = CHUNK_BYTES / u->block;
    while (count) {
        if (u->gone) return RES_NOTRDY;
        uint32_t n = count < per ? count : per;
        if (scsi_cmd_read10(u->dev, buff, (uint32_t)sector, n, u->block) != ESP_OK) {
            ESP_LOGE(TAG, "read of %lu sectors at %lu failed", (unsigned long)n, (unsigned long)sector);
            return RES_ERROR;
        }
        buff += n * u->block; sector += n; count -= n;
    }
    return RES_OK;
}

static DRESULT usbd_write(BYTE pdrv, const BYTE *buff, uint32_t sector, UINT count)
{
    usb_disk_t *u = disk_for_pdrv(pdrv);
    if (!u || !u->block) return RES_NOTRDY;
    uint32_t per = CHUNK_BYTES / u->block;
    while (count) {
        if (u->gone) return RES_NOTRDY;
        uint32_t n = count < per ? count : per;
        if (scsi_cmd_write10(u->dev, buff, (uint32_t)sector, n, u->block) != ESP_OK) {
            ESP_LOGE(TAG, "write of %lu sectors at %lu failed", (unsigned long)n, (unsigned long)sector);
            return RES_ERROR;
        }
        buff += n * u->block; sector += n; count -= n;
    }
    return RES_OK;
}

static DRESULT usbd_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    usb_disk_t *u = disk_for_pdrv(pdrv);
    if (!u || u->gone) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC:        return RES_OK;                         /* writes are synchronous */
    case GET_SECTOR_COUNT: *(LBA_t *)buff = u->blocks; return RES_OK;
    case GET_SECTOR_SIZE:  *(WORD *)buff = (WORD)u->block; return RES_OK;
    case GET_BLOCK_SIZE:   *(DWORD *)buff = 1; return RES_OK;
    default:               return RES_PARERR;
    }
}

static const ff_diskio_impl_t s_disk = {
    .init = usbd_init, .status = usbd_status, .read = usbd_read, .write = usbd_write, .ioctl = usbd_ioctl,
};

/* ── mount / unmount (task lx_usbdisk only) ─────────────────────────────────── */

static void wide_to_ascii(char *out, size_t n, const wchar_t *w)
{
    size_t i = 0;
    for (; i + 1 < n && w[i]; i++) out[i] = (w[i] >= 0x20 && w[i] < 0x7F) ? (char)w[i] : '?';
    out[i] = 0;
    while (i && out[i - 1] == ' ') out[--i] = 0;
}

/* Free space; f_getfree may read the whole FAT (FAT32 without a valid FSInfo: seconds at full speed),
 * so it runs on this task without s_mx and only the result is published */
static void count_free(usb_disk_t *u)
{
    FATFS *fs; DWORD clusters;
    uint64_t total = 0, free_b = 0;
    if (!u || u->pdrv == 0xFF || !u->fs || u->gone) return;
    BYTE pdrv = u->pdrv;
    char drv[3] = { (char)('0' + pdrv), ':', 0 };
    if (f_getfree(drv, &clusters, &fs) == FR_OK) {
        uint64_t csize = (uint64_t)fs->csize * fs->ssize;
        total = (uint64_t)(fs->n_fatent - 2) * csize;
        free_b = (uint64_t)clusters * csize;
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    u->total = total;
    u->free_bytes = free_b;
    u->free_at = esp_timer_get_time();
    u->free_asked = false;
    xSemaphoreGive(s_mx);
}

static void drop_device(unsigned index)
{
    if (index >= LX_USBDISK_MAX_DEVICES) return;
    usb_disk_t *u = &s_disks[index];
    u->gone = true;                          /* FatFS calls under way fail at their next transfer */
    xSemaphoreTake(s_mx, portMAX_DELAY);
    u->mounted = false;                      /* screens stop showing it */
    s_gen++;
    xSemaphoreGive(s_mx);
    vTaskDelay(pdMS_TO_TICKS(300));         /* let a reader inside FatFS get out before its volume goes */
    if (u->pdrv != 0xFF) {
        char drv[3] = { (char)('0' + u->pdrv), ':', 0 };
        if (u->fs) {
            f_mount(NULL, drv, 0);
            esp_vfs_fat_unregister_path(u->root);   /* files still open on it now fail (EBADF) */
        }
        ff_diskio_unregister(u->pdrv);
    }
    if (u->dev) {
        xSemaphoreTake(s_io, portMAX_DELAY);         /* no disc read is using the handle */
        msc_host_uninstall_device(u->dev);
        xSemaphoreGive(s_io);
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    memset(u, 0, sizeof(*u));
    u->pdrv = 0xFF;
    make_root(u->root, index);
    s_gen++;
    xSemaphoreGive(s_mx);
}

static int free_slot(void)
{
    for (int i = 0; i < LX_USBDISK_MAX_DEVICES; ++i)
        if (!s_disks[i].dev) return i;
    return -1;
}

static bool take_device(uint8_t addr)
{
    int index = free_slot();
    if (index < 0) return false;
    usb_disk_t *u = &s_disks[index];
    msc_host_device_handle_t dev;
    esp_err_t e = msc_host_install_device(addr, &dev);
    if (e != ESP_OK) {
        ESP_LOGD(TAG, "device %u: %s", addr, esp_err_to_name(e));   /* not mass storage, or gone */
        return true;                 /* non-MSC device: don't keep retrying it */
    }
    msc_host_device_info_t info;
    msc_host_get_device_info(dev, &info);

    xSemaphoreTake(s_mx, portMAX_DELAY);    /* present, "mounting" */
    memset(u, 0, sizeof(*u));
    u->dev = dev;
    u->addr = addr;
    u->gone = false;
    u->pdrv = 0xFF;
    make_root(u->root, index);
    u->block = info.sector_size;
    u->blocks = info.sector_count;
    u->generation = ++s_gen;
    wide_to_ascii(u->product, sizeof(u->product), info.iProduct);
    u->error = NULL;
    xSemaphoreGive(s_mx);
    ESP_LOGI(TAG, "%s: %lu sectors of %lu bytes (%.1f GB), %s speed at %s", u->product,
             (unsigned long)u->blocks, (unsigned long)u->block,
             (double)u->blocks * u->block / 1e9,
             USB_DWC_HS.hprt_reg.prtspd == 0 ? "high" : "full", u->root);

    const char *err = NULL;
    BYTE pdrv = 0xFF;
    FATFS *fs = NULL;
    FRESULT fr = FR_OK;
    char label[sizeof(u->label)] = "";
    if (u->block < FF_MIN_SS || u->block > FF_MAX_SS || (u->block & (u->block - 1))) {
        err = "unsupported sector size";
    } else if (ff_diskio_get_drive(&pdrv) != ESP_OK) {
        err = "no free FatFS drive";
    } else {
        u->pdrv = pdrv;                         /* disk callbacks need the slot during mount */
        ff_diskio_register(pdrv, &s_disk);
        char drv[3] = { (char)('0' + pdrv), ':', 0 };
        const esp_vfs_fat_conf_t conf = { .base_path = u->root, .fat_drive = drv, .max_files = MAX_FILES };
        if (esp_vfs_fat_register_cfg(&conf, &fs) != ESP_OK) {
            err = "VFS register failed";
            fs = NULL;
        } else if ((fr = f_mount(fs, drv, 1)) != FR_OK) {
            if (fr == FR_NO_FILESYSTEM) {
                if (u->block == 2048) err = "optical disc (read-only)";
                else if ((uint64_t)u->block * u->blocks <= 3500000ULL) err = "unformatted floppy/media";
                else err = "not FAT12/16/32 or exFAT";
            } else {
                err = "mount failed";
            }
            f_mount(NULL, drv, 0);
            esp_vfs_fat_unregister_path(u->root);
            fs = NULL;
        } else if (f_getlabel(drv, label, NULL) != FR_OK) {
            label[0] = 0;
        }
        if (!fs) { ff_diskio_unregister(pdrv); pdrv = 0xFF; u->pdrv = 0xFF; }
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    u->pdrv = pdrv;
    u->fs = fs;
    u->mounted = fs != NULL;
    u->error = err;
    strlcpy(u->label, label, sizeof(u->label));
    s_gen++;
    xSemaphoreGive(s_mx);
    if (fs) {
        count_free(u);
        ESP_LOGI(TAG, "mounted at %s (\"%s\", %llu MB free)", u->root, label,
                 (unsigned long long)(u->free_bytes >> 20));
    } else {
        ESP_LOGW(TAG, "not mounted: %s (FatFS %d)", err, fr);
    }
    return true;
}

static void next_waiting(void)
{
    for (int i = 0; i < (int)sizeof(s_waiting) && free_slot() >= 0; i++) {
        uint8_t a = s_waiting[i];
        if (!a) continue;
        s_waiting[i] = 0;
        take_device(a);
    }
}

static void wait_for_turn(uint8_t addr)
{
    for (int i = 0; i < LX_USBDISK_MAX_DEVICES; ++i)
        if (s_disks[i].addr == addr) return;
    for (int i = 0; i < (int)sizeof(s_waiting); i++) if (s_waiting[i] == addr) return;
    for (int i = 0; i < (int)sizeof(s_waiting); i++)
        if (!s_waiting[i]) {
            s_waiting[i] = addr;
            ESP_LOGI(TAG, "device %u waits for an available USB volume slot", addr);
            return;
        }
}

/* An optical or floppy drive keeps its USB MSC handle when the disc is swapped: every
 * MEDIA_POLL_MS the disk task asks the unmounted ones for their capacity, so the status follows
 * the disc in the drive. The SCSI commands run under s_io only, so screens reading the state
 * (s_mx) don't wait for a slow drive. Runs on the disk task, which alone uninstalls devices. */
static bool is_removable_media(const usb_disk_t *u)
{
    return u->block == 2048 || (uint64_t)u->block * u->blocks <= 3500000ULL;
}

static void refresh_removable_media(void)
{
    for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i) {
        usb_disk_t *u = &s_disks[i];
        xSemaphoreTake(s_mx, portMAX_DELAY);
        msc_host_device_handle_t dev = u->dev;
        const uint32_t old_block = u->block, old_count = u->blocks;
        const bool want = dev && !u->gone && !u->mounted && is_removable_media(u);
        xSemaphoreGive(s_mx);
        if (!want) continue;

        uint32_t block_size = 0, block_count = 0;
        xSemaphoreTake(s_io, portMAX_DELAY);
        esp_err_t err = scsi_cmd_unit_ready(dev);       /* quick "no disc" answer */
        if (err == ESP_OK) err = scsi_cmd_read_capacity(dev, &block_size, &block_count);
        xSemaphoreGive(s_io);
        if (err != ESP_OK || block_size < 512 || block_size > 4096 ||
            (block_size & (block_size - 1)) || !block_count ||
            (block_size == old_block && block_count == old_count))
            continue;

        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (u->dev == dev) {
            u->block = block_size;
            u->blocks = block_count;
            u->generation = ++s_gen;         /* files open on the old disc fail */
            u->no_disc_until = 0;            /* look for an ISO 9660 disc again now */
        }
        xSemaphoreGive(s_mx);
        ESP_LOGI(TAG, "%s: media changed, %lu x %lu bytes -> %lu x %lu bytes", u->root,
                 (unsigned long)old_count, (unsigned long)old_block,
                 (unsigned long)block_count, (unsigned long)block_size);
    }
}

static void disk_task(void *arg)
{
    ev_t ev;
    for (;;) {
        if (!xQueueReceive(s_q, &ev, pdMS_TO_TICKS(MEDIA_POLL_MS))) {
            refresh_removable_media();
            continue;
        }
        switch (ev.type) {
        case EV_CONNECTED:
            for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i)
                if (s_lent[i] == ev.addr) s_lent[i] = 0;          /* a new device at that address */
            if (free_slot() >= 0) take_device(ev.addr);
            else wait_for_turn(ev.addr);
            break;
        case EV_DISCONNECTED:
            for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i)
                if (ev.dev == s_disks[i].dev) {
                    ESP_LOGI(TAG, "drive removed from %s", s_disks[i].root);
                    drop_device(i);
                    next_waiting();
                    break;
                }
            break;
        case EV_EJECT:
            for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i)
                if (s_disks[i].dev) drop_device(i);
            if (ev.done) xSemaphoreGive(ev.done);
            break;
        case EV_FREE:
            if (ev.slot < LX_USBDISK_MAX_DEVICES) count_free(&s_disks[ev.slot]);
            break;
        case EV_LEND: {
            bool released = false;
            for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i) {
                usb_disk_t *u = &s_disks[i];
                if (!u->dev || u->addr != ev.addr || u->gone) continue;
                if (u->mounted) {
                    ESP_LOGW(TAG, "%s is mounted: not lent to the app", u->root);
                    break;
                }
                for (unsigned k = 0; k < LX_USBDISK_MAX_DEVICES; ++k)
                    if (!s_lent[k]) { s_lent[k] = ev.addr; break; }
                ESP_LOGI(TAG, "%s (%s) lent to the app until it exits", u->root, u->product);
                drop_device(i);
                released = true;
                break;
            }
            if (ev.result) *ev.result = released;
            if (ev.done) xSemaphoreGive(ev.done);
            break;
        }
        case EV_RETURN:
            for (unsigned k = 0; k < LX_USBDISK_MAX_DEVICES; ++k) {
                if (!s_lent[k]) continue;
                const uint8_t addr = s_lent[k];
                s_lent[k] = 0;
                ESP_LOGI(TAG, "taking back the drive at address %u", addr);
                if (free_slot() >= 0) take_device(addr);     /* unplugged meanwhile: install fails */
                else wait_for_turn(addr);
            }
            break;
        }
    }
}

/* usb_host_msc's event task */
static void on_msc_event(const msc_host_event_t *event, void *arg)
{
    ev_t ev = { 0 };
    if (event->event == MSC_DEVICE_CONNECTED) {
        ev.type = EV_CONNECTED;
        ev.addr = event->device.address;
    } else if (event->event == MSC_DEVICE_DISCONNECTED) {
        ev.type = EV_DISCONNECTED;
        ev.dev = event->device.handle;
        for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i)
            if (ev.dev == s_disks[i].dev) s_disks[i].gone = true;
    } else {
        return;
    }
    xQueueSend(s_q, &ev, portMAX_DELAY);
}

/* ── API ────────────────────────────────────────────────────────────────────── */

static void on_scan_event(const usb_host_client_event_msg_t *msg, void *arg) { (void)msg; (void)arg; }

/* Whether the device at addr has an interface usb_host_msc drives: mass storage, SCSI or UFI over
 * bulk-only, or UFI over CBI (USB floppy drives); the same test as its own interface search */
static bool is_drive(usb_host_client_handle_t client, uint8_t addr)
{
    usb_device_handle_t dev;
    const usb_config_desc_t *cfg;
    bool drive = false;
    if (usb_host_device_open(client, addr, &dev) != ESP_OK) return false;
    if (usb_host_get_active_config_descriptor(dev, &cfg) == ESP_OK) {
        const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;
        int off = 0;
        while (!drive && (d = usb_parse_next_descriptor_of_type(d, cfg->wTotalLength,
                                                              USB_B_DESCRIPTOR_TYPE_INTERFACE, &off))) {
            const usb_intf_desc_t *in = (const usb_intf_desc_t *)d;
            drive = in->bInterfaceClass == USB_CLASS_MASS_STORAGE &&
                    (((in->bInterfaceSubClass == 0x06 || in->bInterfaceSubClass == 0x04) &&
                      in->bInterfaceProtocol == 0x50) ||
                     (in->bInterfaceSubClass == 0x04 && in->bInterfaceProtocol == 0x00));
        }
    }
    usb_host_device_close(client, dev);
    return drive;
}

esp_err_t lx_usbdisk_start(void)
{
    if (s_q) return ESP_OK;
    for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i) {
        s_disks[i].pdrv = 0xFF;
        make_root(s_disks[i].root, i);
    }
    s_q = xQueueCreate(8, sizeof(ev_t));
    s_mx = xSemaphoreCreateMutex();
    s_io = xSemaphoreCreateMutex();
    if (!s_q || !s_mx || !s_io) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCore(disk_task, "lx_usbdisk", 4096, NULL, 6, NULL, 0) != pdPASS) return ESP_ERR_NO_MEM;
    const msc_host_driver_config_t cfg = {
        .create_backround_task = true,
        .task_priority = 7,
        .stack_size = 4096,
        .core_id = 0,
        .callback = on_msc_event,
    };
    esp_err_t e = msc_host_install(&cfg);
    if (e != ESP_OK) { ESP_LOGE(TAG, "msc_host_install: %s", esp_err_to_name(e)); return e; }

    /* A drive already enumerated before this client registered gets no NEW_DEV event. Only
     * drives are queued: msc_host_install_device asserts on a device with no mass-storage
     * interface (a pad, a programmer), which restarted the board on every start-up with
     * such a device plugged in */
    uint8_t addrs[8];
    int n = 0;
    usb_host_client_handle_t scan = NULL;
    const usb_host_client_config_t ccfg = {
        .is_synchronous = false,
        .max_num_event_msg = 4,
        .async = { .client_event_callback = on_scan_event },
    };
    if (usb_host_device_addr_list_fill(sizeof(addrs), addrs, &n) == ESP_OK && n > 0 &&
        usb_host_client_register(&ccfg, &scan) == ESP_OK) {
        for (int i = 0; i < n; i++) {
            if (!is_drive(scan, addrs[i])) continue;
            ev_t ev = { .type = EV_CONNECTED, .addr = addrs[i] };
            xQueueSend(s_q, &ev, 0);
        }
        usb_host_client_deregister(scan);
    }
    return ESP_OK;
}

void lx_usbdisk_info_at(unsigned index, lx_usbdisk_info_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s_mx || index >= LX_USBDISK_MAX_DEVICES) return;
    usb_disk_t *u = &s_disks[index];
    xSemaphoreTake(s_mx, portMAX_DELAY);
    out->present = u->dev && !u->gone;
    out->mounted = out->present && u->mounted;
    out->high_speed = USB_DWC_HS.hprt_reg.prtspd == 0;
    if (out->mounted && !u->free_asked && esp_timer_get_time() - u->free_at > FREE_CACHE_US) {
        ev_t ev = { .type = EV_FREE, .slot = (uint8_t)index };
        u->free_asked = xQueueSend(s_q, &ev, 0) == pdTRUE;
    }
    out->total_bytes = u->total;
    out->free_bytes = u->free_bytes;
    if (out->present) {
        out->device_bytes = (uint64_t)u->block * u->blocks;
        if (u->block == 2048)
            out->media_type = out->device_bytes <= 900000000ULL ? LX_USBDISK_MEDIA_CDROM : LX_USBDISK_MEDIA_DVDROM;
        else if (u->block == 512 && out->device_bytes >= 700000ULL && out->device_bytes <= 3500000ULL)
            out->media_type = LX_USBDISK_MEDIA_FLOPPY;
    }
    strlcpy(out->label, u->label, sizeof(out->label));
    strlcpy(out->product, u->product, sizeof(out->product));
    out->error = out->present ? u->error : NULL;
    xSemaphoreGive(s_mx);
}

void lx_usbdisk_info(lx_usbdisk_info_t *out)
{
    unsigned primary = 0;
    if (s_mx) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i) {
            if (s_disks[i].dev && !s_disks[i].gone) {
                primary = i;
                break;
            }
        }
        xSemaphoreGive(s_mx);
    }
    lx_usbdisk_info_at(primary, out);
}

unsigned lx_usbdisk_count(void)
{
    unsigned count = 0;
    if (!s_mx) return 0;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i)
        if (s_disks[i].dev && !s_disks[i].gone) ++count;
    xSemaphoreGive(s_mx);
    return count;
}

uint32_t lx_usbdisk_generation(void) { return s_gen; }

esp_err_t lx_usbdisk_eject(void)
{
    if (!s_q) return ESP_ERR_INVALID_STATE;
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    if (!done) return ESP_ERR_NO_MEM;
    ev_t ev = { .type = EV_EJECT, .done = done };
    xQueueSend(s_q, &ev, portMAX_DELAY);
    bool ok = xSemaphoreTake(done, pdMS_TO_TICKS(10000));
    if (ok) vSemaphoreDelete(done);          /* else the task still holds it: leave it */
    return ok ? ESP_OK : ESP_ERR_TIMEOUT;
}

bool lx_usbdisk_lend(uint8_t addr)
{
    if (!s_q || !addr) return false;
    bool owned = false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; ++i)
        if (s_disks[i].dev && s_disks[i].addr == addr && !s_disks[i].gone) owned = true;
    xSemaphoreGive(s_mx);
    if (!owned) return false;
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    if (!done) return false;
    static bool s_released;                  /* written by the disk task before it gives done */
    s_released = false;
    ev_t ev = { .type = EV_LEND, .addr = addr, .done = done, .result = &s_released };
    xQueueSend(s_q, &ev, portMAX_DELAY);
    bool ok = xSemaphoreTake(done, pdMS_TO_TICKS(10000));
    if (ok) vSemaphoreDelete(done);          /* else the task still holds it: leave it */
    return ok && s_released;
}

void lx_usbdisk_return_lent(void)
{
    if (!s_q) return;
    bool any = false;
    for (unsigned k = 0; k < LX_USBDISK_MAX_DEVICES; ++k) if (s_lent[k]) any = true;
    if (!any) return;
    ev_t ev = { .type = EV_RETURN };
    xQueueSend(s_q, &ev, portMAX_DELAY);
}

bool lx_usbdisk_is_path(const char *path)
{
    return disk_for_path(path) != NULL;
}
