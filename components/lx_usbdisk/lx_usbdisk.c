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
#define MEDIA_POLL_MS 3000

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
    s_block = s_blocks = 0;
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
            if (fr == FR_NO_FILESYSTEM) {
                if (s_block == 2048) err = "optical disc (read-only)";
                else if ((uint64_t)s_block * s_blocks <= 3500000ULL) err = "unformatted floppy/media";
                else err = "not FAT32 or exFAT";
            } else {
                err = "mount failed";
            }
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

/* An optical drive keeps its USB MSC handle when media is swapped. Refresh
 * the cached capacity so status labels follow the newly inserted disc. */
static void refresh_removable_media_capacity(void)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!s_dev || s_gone || s_mounted ||
        (s_block != 2048 && !((uint64_t)s_block * s_blocks <= 3500000ULL))) {
        xSemaphoreGive(s_mx);
        return;
    }

    uint32_t block_size = 0, block_count = 0;
    const esp_err_t err = scsi_cmd_read_capacity(s_dev, &block_size, &block_count);
    if (err == ESP_OK && block_size >= 512 && block_size <= 4096 &&
        (block_size & (block_size - 1)) == 0 && block_count > 0 &&
        (block_size != s_block || block_count != s_blocks)) {
        const uint32_t old_block = s_block, old_count = s_blocks;
        s_block = block_size;
        s_blocks = block_count;
        s_gen++;
        ESP_LOGI(TAG, "removable media changed: %lu x %lu bytes -> %lu x %lu bytes",
                 (unsigned long)old_count, (unsigned long)old_block,
                 (unsigned long)block_count, (unsigned long)block_size);
    }
    xSemaphoreGive(s_mx);
}

static void disk_task(void *arg)
{
    ev_t ev;
    for (;;) {
        if (!xQueueReceive(s_q, &ev, pdMS_TO_TICKS(MEDIA_POLL_MS))) {
            refresh_removable_media_capacity();
            continue;
        }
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
    out->device_bytes = (uint64_t)s_block * s_blocks;
    if (s_block == 2048) {
        out->media_type = out->device_bytes <= 900000000ULL ?
                          LX_USBDISK_MEDIA_CDROM : LX_USBDISK_MEDIA_DVDROM;
    } else if (s_block == 512 && out->device_bytes >= 700000ULL &&
               out->device_bytes <= 3500000ULL) {
        out->media_type = LX_USBDISK_MEDIA_FLOPPY;
    }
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
