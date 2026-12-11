/*
 * USB drives at /usb: espressif/usb_host_msc finds the device and speaks SCSI over bulk-only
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
#include "lx_usbdisk.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <wchar.h>
#include "esp_log.h"
#include "esp_timer.h"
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

typedef enum { EV_CONNECTED, EV_DISCONNECTED, EV_EJECT, EV_FREE } ev_type_t;
typedef struct {
    ev_type_t type;
    uint8_t addr;
    msc_host_device_handle_t dev;
    SemaphoreHandle_t done;         /* EV_EJECT: given when finished */
} ev_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_mx;      /* the state below */
static msc_host_device_handle_t s_dev;
static uint8_t s_addr;
static uint8_t s_waiting[4];        /* addresses of other drives, mounted when s_dev goes */
static volatile bool s_gone;        /* s_dev unplugged or being ejected: disk I/O fails at once */
static bool s_mounted;
static BYTE s_pdrv = 0xFF;
static FATFS *s_fs;
static uint32_t s_block, s_blocks;
static char s_product[32], s_label[24];
static const char *s_error;
static uint64_t s_total, s_free;
static int64_t s_free_at;
static bool s_free_asked;          /* EV_FREE queued */
static volatile uint32_t s_gen;

/* ISO parsing is serialized with other USB MSC requests by s_mx. Keeping one
 * sector buffer here avoids putting a 2 KiB buffer on an HTTP task's stack. */
static uint8_t s_iso_sector[ISO_SECTOR_BYTES];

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
static bool iso_read_sector(uint32_t lba)
{
    if (!s_dev || s_gone || !s_block || ISO_SECTOR_BYTES % s_block) return false;
    const uint32_t sectors_per_block = ISO_SECTOR_BYTES / s_block;
    const uint64_t sector = (uint64_t)lba * sectors_per_block;
    if (sector + sectors_per_block > s_blocks || sector > UINT32_MAX) return false;
    return scsi_cmd_read10(s_dev, s_iso_sector, (uint32_t)sector,
                           sectors_per_block, s_block) == ESP_OK;
}

static bool iso_root(iso_node_t *root)
{
    for (uint32_t lba = 16; lba < 80; ++lba) {
        if (!iso_read_sector(lba)) return false;
        if (memcmp(s_iso_sector + 1, "CD001", 5) != 0 || s_iso_sector[6] != 1) continue;
        if (s_iso_sector[0] == 255) break;
        if (s_iso_sector[0] != 1) continue;

        const uint8_t *record = s_iso_sector + 156;
        if (record[0] < 34 || record[32] > record[0] - 33 || !(record[25] & 0x02)) return false;
        root->extent = iso_le32(record + 2) + record[1];
        root->size = iso_le32(record + 10);
        root->is_dir = true;
        const uint64_t total_iso_sectors = (uint64_t)s_blocks * s_block / ISO_SECTOR_BYTES;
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

static bool iso_find_child(const iso_node_t *directory, const char *wanted, iso_node_t *child)
{
    uint32_t offset = 0;
    while (offset < directory->size) {
        const uint32_t within = offset % ISO_SECTOR_BYTES;
        if (!iso_read_sector(directory->extent + offset / ISO_SECTOR_BYTES)) return false;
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
            const uint64_t total_iso_sectors = (uint64_t)s_blocks * s_block / ISO_SECTOR_BYTES;
            return child->extent < total_iso_sectors &&
                   ((uint64_t)child->size + ISO_SECTOR_BYTES - 1) / ISO_SECTOR_BYTES <=
                       total_iso_sectors - child->extent;
        }
        offset += record_length;
    }
    return false;
}

static esp_err_t iso_resolve(const char *path, iso_node_t *node)
{
    if (!path || !node || !lx_usbdisk_is_path(path)) return ESP_ERR_INVALID_ARG;
    if (!iso_root(node)) return ESP_ERR_NOT_SUPPORTED;

    const char *relative = path + strlen(LX_USBDISK_PATH);
    while (*relative == '/') ++relative;
    char copy[ISO_PATH_BYTES];
    if (strlcpy(copy, relative, sizeof(copy)) >= sizeof(copy)) return ESP_ERR_INVALID_SIZE;
    char *save = NULL;
    for (char *part = strtok_r(copy, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
        if (!part[0] || !strcmp(part, ".") || !strcmp(part, "..") || !node->is_dir)
            return ESP_ERR_INVALID_ARG;
        iso_node_t child;
        if (!iso_find_child(node, part, &child)) return ESP_ERR_NOT_FOUND;
        *node = child;
    }
    return ESP_OK;
}

esp_err_t lx_usbdisk_iso_list(const char *path, lx_usbdisk_iso_entry_t *entries,
                              size_t capacity, size_t *count)
{
    if (!path || !entries || !capacity || !count) return ESP_ERR_INVALID_ARG;
    *count = 0;
    if (!lx_usbdisk_is_path(path)) return ESP_ERR_INVALID_ARG;
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!s_dev || s_gone || s_mounted) {
        xSemaphoreGive(s_mx);
        return ESP_ERR_INVALID_STATE;
    }
    iso_node_t directory;
    esp_err_t err = iso_resolve(path, &directory);
    if (err != ESP_OK || !directory.is_dir) {
        xSemaphoreGive(s_mx);
        return err == ESP_OK ? ESP_ERR_INVALID_STATE : err;
    }

    uint32_t offset = 0;
    while (offset < directory.size) {
        const uint32_t within = offset % ISO_SECTOR_BYTES;
        if (!iso_read_sector(directory.extent + offset / ISO_SECTOR_BYTES)) {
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

esp_err_t lx_usbdisk_iso_open(const char *path, lx_usbdisk_iso_file_t *file)
{
    if (!file) return ESP_ERR_INVALID_ARG;
    memset(file, 0, sizeof(*file));
    if (!path || !lx_usbdisk_is_path(path)) return ESP_ERR_INVALID_ARG;
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!s_dev || s_gone || s_mounted) {
        xSemaphoreGive(s_mx);
        return ESP_ERR_INVALID_STATE;
    }
    iso_node_t node;
    esp_err_t err = iso_resolve(path, &node);
    if (err == ESP_OK && node.is_dir) err = ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        file->extent = node.extent;
        file->size = node.size;
    }
    xSemaphoreGive(s_mx);
    return err;
}

esp_err_t lx_usbdisk_iso_read_at(const lx_usbdisk_iso_file_t *file, uint32_t offset,
                                 void *buffer, size_t length, size_t *read_bytes)
{
    if (!file || (!buffer && length) || !read_bytes || offset > file->size) return ESP_ERR_INVALID_ARG;
    *read_bytes = 0;
    if (offset == file->size || !length) return ESP_OK;
    if (length > (size_t)(file->size - offset)) length = file->size - offset;
    if (!s_mx) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const uint64_t total_iso_sectors = (uint64_t)s_blocks * s_block / ISO_SECTOR_BYTES;
    if (!s_dev || s_gone || s_mounted || file->extent >= total_iso_sectors ||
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
        if (!iso_read_sector(file->extent + position / ISO_SECTOR_BYTES)) {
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

/* ── FatFS disk ─────────────────────────────────────────────────────────────── */

static DSTATUS usbd_init(BYTE pdrv)   { return s_gone ? STA_NOINIT : 0; }
static DSTATUS usbd_status(BYTE pdrv) { return s_gone ? STA_NOINIT : 0; }

static DRESULT usbd_read(BYTE pdrv, BYTE *buff, uint32_t sector, UINT count)
{
    uint32_t per = CHUNK_BYTES / s_block;
    while (count) {
        if (s_gone) return RES_NOTRDY;
        uint32_t n = count < per ? count : per;
        if (scsi_cmd_read10(s_dev, buff, (uint32_t)sector, n, s_block) != ESP_OK) {
            ESP_LOGE(TAG, "read of %lu sectors at %lu failed", (unsigned long)n, (unsigned long)sector);
            return RES_ERROR;
        }
        buff += n * s_block; sector += n; count -= n;
    }
    return RES_OK;
}

static DRESULT usbd_write(BYTE pdrv, const BYTE *buff, uint32_t sector, UINT count)
{
    uint32_t per = CHUNK_BYTES / s_block;
    while (count) {
        if (s_gone) return RES_NOTRDY;
        uint32_t n = count < per ? count : per;
        if (scsi_cmd_write10(s_dev, buff, (uint32_t)sector, n, s_block) != ESP_OK) {
            ESP_LOGE(TAG, "write of %lu sectors at %lu failed", (unsigned long)n, (unsigned long)sector);
            return RES_ERROR;
        }
        buff += n * s_block; sector += n; count -= n;
    }
    return RES_OK;
}

static DRESULT usbd_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    switch (cmd) {
    case CTRL_SYNC:        return s_gone ? RES_NOTRDY : RES_OK;   /* writes are synchronous */
    case GET_SECTOR_COUNT: *(LBA_t *)buff = s_blocks; return RES_OK;
    case GET_SECTOR_SIZE:  *(WORD *)buff = (WORD)s_block; return RES_OK;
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
static void count_free(void)
{
    FATFS *fs; DWORD clusters;
    uint64_t total = 0, free_b = 0;
    char drv[3] = { (char)('0' + s_pdrv), ':', 0 };
    if (f_getfree(drv, &clusters, &fs) == FR_OK) {
        uint64_t csize = (uint64_t)fs->csize * fs->ssize;
        total = (uint64_t)(fs->n_fatent - 2) * csize;
        free_b = (uint64_t)clusters * csize;
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_total = total;
    s_free = free_b;
    s_free_at = esp_timer_get_time();
    s_free_asked = false;
    xSemaphoreGive(s_mx);
}

static void drop_device(void)
{
    s_gone = true;                          /* FatFS calls under way fail at their next transfer */
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_mounted = false;                      /* screens stop showing it */
    s_gen++;
    xSemaphoreGive(s_mx);
    vTaskDelay(pdMS_TO_TICKS(300));         /* let a reader inside FatFS get out before its volume goes */
    if (s_pdrv != 0xFF) {
        char drv[3] = { (char)('0' + s_pdrv), ':', 0 };
        if (s_fs) {
            f_mount(NULL, drv, 0);
            esp_vfs_fat_unregister_path(LX_USBDISK_PATH);   /* files still open on it now fail (EBADF) */
        }
        ff_diskio_unregister(s_pdrv);
    }
    if (s_dev) msc_host_uninstall_device(s_dev);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_pdrv = 0xFF;
    s_fs = NULL;
    s_dev = NULL;
    s_addr = 0;
    s_total = s_free = 0;
    s_label[0] = s_product[0] = 0;
    s_error = NULL;
    s_gen++;
    xSemaphoreGive(s_mx);
}

static void take_device(uint8_t addr)
{
    msc_host_device_handle_t dev;
    esp_err_t e = msc_host_install_device(addr, &dev);
    if (e != ESP_OK) {
        ESP_LOGD(TAG, "device %u: %s", addr, esp_err_to_name(e));   /* not mass storage, or gone */
        return;
    }
    msc_host_device_info_t info;
    msc_host_get_device_info(dev, &info);

    xSemaphoreTake(s_mx, portMAX_DELAY);    /* present, "mounting" */
    s_dev = dev;
    s_addr = addr;
    s_gone = false;
    s_block = info.sector_size;
    s_blocks = info.sector_count;
    wide_to_ascii(s_product, sizeof(s_product), info.iProduct);
    s_error = NULL;
    s_gen++;
    xSemaphoreGive(s_mx);
    ESP_LOGI(TAG, "%s: %lu sectors of %lu bytes (%.1f GB), %s speed", s_product, (unsigned long)s_blocks,
             (unsigned long)s_block, (double)s_blocks * s_block / 1e9,
             USB_DWC_HS.hprt_reg.prtspd == 0 ? "high" : "full");

    const char *err = NULL;
    BYTE pdrv = 0xFF;
    FATFS *fs = NULL;
    FRESULT fr = FR_OK;
    char label[sizeof(s_label)] = "";
    if (s_block < FF_MIN_SS || s_block > FF_MAX_SS || (s_block & (s_block - 1))) {
        err = "unsupported sector size";
    } else if (ff_diskio_get_drive(&pdrv) != ESP_OK) {
        err = "no free FatFS drive";
    } else {
        ff_diskio_register(pdrv, &s_disk);
        char drv[3] = { (char)('0' + pdrv), ':', 0 };
        const esp_vfs_fat_conf_t conf = { .base_path = LX_USBDISK_PATH, .fat_drive = drv, .max_files = MAX_FILES };
        if (esp_vfs_fat_register_cfg(&conf, &fs) != ESP_OK) {
            err = "VFS register failed";
            fs = NULL;
        } else if ((fr = f_mount(fs, drv, 1)) != FR_OK) {
            err = fr == FR_NO_FILESYSTEM ? "not FAT32 or exFAT" : "mount failed";
            f_mount(NULL, drv, 0);
            esp_vfs_fat_unregister_path(LX_USBDISK_PATH);
            fs = NULL;
        } else if (f_getlabel(drv, label, NULL) != FR_OK) {
            label[0] = 0;
        }
        if (!fs) { ff_diskio_unregister(pdrv); pdrv = 0xFF; }
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_pdrv = pdrv;
    s_fs = fs;
    s_mounted = fs != NULL;
    s_error = err;
    strlcpy(s_label, label, sizeof(s_label));
    s_gen++;
    xSemaphoreGive(s_mx);
    if (fs) {
        count_free();
        ESP_LOGI(TAG, "mounted at " LX_USBDISK_PATH " (\"%s\", %llu MB free)", label, (unsigned long long)(s_free >> 20));
    } else {
        ESP_LOGW(TAG, "not mounted: %s (FatFS %d)", err, fr);
    }
}

static void next_waiting(void)
{
    for (int i = 0; i < (int)sizeof(s_waiting) && !s_dev; i++) {
        uint8_t a = s_waiting[i];
        if (!a) continue;
        s_waiting[i] = 0;
        take_device(a);
    }
}

static void wait_for_turn(uint8_t addr)
{
    if (addr == s_addr) return;
    for (int i = 0; i < (int)sizeof(s_waiting); i++) if (s_waiting[i] == addr) return;
    for (int i = 0; i < (int)sizeof(s_waiting); i++)
        if (!s_waiting[i]) {
            s_waiting[i] = addr;
            ESP_LOGI(TAG, "device %u waits until drive %u is removed", addr, s_addr);
            return;
        }
}

static void disk_task(void *arg)
{
    ev_t ev;
    for (;;) {
        if (!xQueueReceive(s_q, &ev, portMAX_DELAY)) continue;
        switch (ev.type) {
        case EV_CONNECTED:
            if (!s_dev) take_device(ev.addr);
            else wait_for_turn(ev.addr);
            break;
        case EV_DISCONNECTED:
            if (ev.dev == s_dev) {
                ESP_LOGI(TAG, "drive removed");
                drop_device();
                next_waiting();
            }
            break;
        case EV_EJECT:
            if (s_dev) {
                ESP_LOGI(TAG, "ejected");   /* closed files are written; nothing is open outside apps */
                drop_device();              /* stays unmounted until plugged in again */
            }
            if (ev.done) xSemaphoreGive(ev.done);
            break;
        case EV_FREE:
            if (s_fs && !s_gone) count_free();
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
        if (ev.dev == s_dev) s_gone = true;
    } else {
        return;
    }
    xQueueSend(s_q, &ev, portMAX_DELAY);
}

/* ── API ────────────────────────────────────────────────────────────────────── */

esp_err_t lx_usbdisk_start(void)
{
    if (s_q) return ESP_OK;
    s_q = xQueueCreate(8, sizeof(ev_t));
    s_mx = xSemaphoreCreateMutex();
    if (!s_q || !s_mx) return ESP_ERR_NO_MEM;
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

    /* A drive already enumerated before this client registered gets no NEW_DEV event */
    uint8_t addrs[8];
    int n = 0;
    if (usb_host_device_addr_list_fill(sizeof(addrs), addrs, &n) == ESP_OK)
        for (int i = 0; i < n; i++) {
            ev_t ev = { .type = EV_CONNECTED, .addr = addrs[i] };
            xQueueSend(s_q, &ev, 0);        /* take_device skips what isn't mass storage */
        }
    return ESP_OK;
}

void lx_usbdisk_info(lx_usbdisk_info_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    out->present = s_dev && !s_gone;
    out->mounted = out->present && s_mounted;
    out->high_speed = USB_DWC_HS.hprt_reg.prtspd == 0;
    if (out->mounted && !s_free_asked && esp_timer_get_time() - s_free_at > FREE_CACHE_US) {
        ev_t ev = { .type = EV_FREE };      /* counted on the disk task; this answer has the last count */
        s_free_asked = xQueueSend(s_q, &ev, 0) == pdTRUE;
    }
    out->total_bytes = s_total;
    out->free_bytes = s_free;
    strlcpy(out->label, s_label, sizeof(out->label));
    strlcpy(out->product, s_product, sizeof(out->product));
    out->error = out->present ? s_error : NULL;
    xSemaphoreGive(s_mx);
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

bool lx_usbdisk_is_path(const char *path)
{
    size_t n = strlen(LX_USBDISK_PATH);
    return path && !strncmp(path, LX_USBDISK_PATH, n) && (path[n] == 0 || path[n] == '/');
}
