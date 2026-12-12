#include "cd_audio.h"

#include "papp/papp.h"

#include <stdlib.h>
#include <string.h>

#define CD_MAX_TRACKS 99
#define CD_CFG_DESC_MAX 1024
#define CD_SECTOR_BYTES 2352
#define CD_DATA_SECTOR_BYTES 2048
#define CD_USB_SCAN_MAX 16
#define CD_READ_MAX_SECTORS 16

struct cd_audio {
    const papp_if_usbh_t *host;
    papp_usb_dev_t *dev;
    uint8_t interface, ep_in, ep_out;
    uint32_t tag;
    int count;
    cd_audio_track_t track[CD_MAX_TRACKS];
    cd_audio_toc_t toc_info;
    uint32_t data_lba;
    bool has_data;
    uint8_t *raw;
};

typedef struct {
    uint8_t number;
    uint8_t control;
    uint32_t lba;
} toc_entry_t;

static void log_sense(cd_audio_t *cd);

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void bot_reset(cd_audio_t *cd)
{
    if (!cd || !cd->dev) return;
    /* USB Mass Storage Bulk-Only Transport reset recovery (MSC class request 0xFF), then
     * clear both endpoint halts. Some USB-to-ATAPI bridges retain an old CSW after a stopped
     * app, so the next PAPP must explicitly resynchronize before issuing SCSI commands. */
    int reset = cd->host->control(cd->dev, 0x21, 0xFF, 0, cd->interface, NULL, 0, 1000);
    papp_delay_ms(10);
    int clear_in = cd->host->control(cd->dev, 0x02, 0x01, 0, cd->ep_in, NULL, 0, 1000);
    int host_in = cd->host->clear_halt(cd->dev, cd->ep_in);
    int clear_out = cd->host->control(cd->dev, 0x02, 0x01, 0, cd->ep_out, NULL, 0, 1000);
    int host_out = cd->host->clear_halt(cd->dev, cd->ep_out);
    papp_log("player: BOT recovery reset=%d IN(device=%d host=%d) OUT(device=%d host=%d)\n",
             reset, clear_in, host_in, clear_out, host_out);
}

static bool parse_interface(cd_audio_t *cd, const uint8_t *cfg, size_t len, bool *has_storage)
{
    for (size_t off = 0; off + 2 <= len;) {
        uint8_t n = cfg[off], type = cfg[off + 1];
        if (n < 2 || off + n > len) break;
        if (type == 4 && n >= 9 && cfg[off + 3] == 0 && cfg[off + 5] == 8) {
            if (has_storage) *has_storage = true;
            if ((cfg[off + 6] != 2 && cfg[off + 6] != 5 && cfg[off + 6] != 6) || cfg[off + 7] != 0x50) {
                off += n;
                continue;
            }
            uint8_t intf = cfg[off + 2], in = 0, out = 0;
            for (size_t ep = off + n; ep + 2 <= len && cfg[ep + 1] != 4;) {
                uint8_t en = cfg[ep], et = cfg[ep + 1];
                if (en < 2 || ep + en > len) break;
                if (et == 5 && en >= 7 && (cfg[ep + 3] & 3) == 2) {
                    if (cfg[ep + 2] & 0x80) in = cfg[ep + 2]; else out = cfg[ep + 2];
                }
                ep += en;
            }
            if (in && out) {
                cd->interface = intf; cd->ep_in = in; cd->ep_out = out;
                return true;
            }
        }
        off += n;
    }
    return false;
}

static int bot_command(cd_audio_t *cd, const uint8_t *cdb, uint8_t cdb_len, void *data, uint32_t data_len,
                       uint32_t *actual_len)
{
    if (!cd || !cd->dev || cd->host->gone(cd->dev)) return PAPP_E_RESET;
    uint8_t cbw[31] = {0}, csw[13] = {0};
    uint32_t tag = ++cd->tag;
    cbw[0] = 0x55; cbw[1] = 0x53; cbw[2] = 0x42; cbw[3] = 0x43;
    put_le32(cbw + 4, tag);
    put_le32(cbw + 8, data_len);
    cbw[12] = data_len ? 0x80 : 0;
    cbw[13] = 0; /* LUN 0 */
    cbw[14] = cdb_len;
    memcpy(cbw + 15, cdb, cdb_len);
    int r = cd->host->transfer(cd->dev, cd->ep_out, cbw, sizeof(cbw), 2000);
    if (r != (int)sizeof(cbw)) {
        papp_log("player: BOT opcode 0x%02x CBW transfer returned %d/31\n", cdb[0], r);
        bot_reset(cd);
        return r < 0 ? r : PAPP_E_IO;
    }
    uint32_t transferred = 0;
    if (data_len) {
        r = cd->host->transfer(cd->dev, cd->ep_in, data, data_len, 5000);
        if (r < 0 || (uint32_t)r > data_len) {
            papp_log("player: BOT opcode 0x%02x data IN failed: %d (wanted %lu)\n", cdb[0], r,
                     (unsigned long)data_len);
            bot_reset(cd);
            return r < 0 ? r : PAPP_E_IO;
        }
        transferred = (uint32_t)r;
    }
    r = cd->host->transfer(cd->dev, cd->ep_in, csw, sizeof(csw), 2000);
    if (r != (int)sizeof(csw) || csw[0] != 0x55 || csw[1] != 0x53 || csw[2] != 0x42 || csw[3] != 0x53 ||
        get_le32(csw + 4) != tag) {
        papp_log("player: BOT opcode 0x%02x invalid CSW (%d bytes, signature %02x%02x%02x%02x, tag %lu/%lu)\n",
                 cdb[0], r, csw[0], csw[1], csw[2], csw[3], (unsigned long)get_le32(csw + 4),
                 (unsigned long)tag);
        bot_reset(cd);
        return r < 0 ? r : PAPP_E_IO;
    }
    uint32_t residue = get_le32(csw + 8);
    if (csw[12] == 1) {
        /* CHECK CONDITION is a completed SCSI command, not a BOT transport failure. Keep
         * the unit-attention/not-ready sense data intact so the caller can request it. */
        papp_log("player: SCSI opcode 0x%02x failed status=%u transferred=%lu residue=%lu\n", cdb[0], csw[12],
                 (unsigned long)transferred, (unsigned long)residue);
        return PAPP_E_IO;
    }
    if (csw[12] != 0) {
        papp_log("player: SCSI opcode 0x%02x phase/transport status=%u transferred=%lu residue=%lu\n",
                 cdb[0], csw[12], (unsigned long)transferred, (unsigned long)residue);
        bot_reset(cd);
        return PAPP_E_IO;
    }
    if (residue != data_len - transferred) {
        papp_log("player: BOT opcode 0x%02x residue mismatch %lu (expected %lu)\n", cdb[0],
                 (unsigned long)residue, (unsigned long)(data_len - transferred));
        return PAPP_E_IO;
    }
    if (actual_len) *actual_len = transferred;
    return PAPP_E_OK;
}

static int read_toc(cd_audio_t *cd)
{
    uint8_t cdb[10] = {0x43, 0, 0, 0, 0, 0, 0, 0x03, 0x24, 0};
    uint8_t toc[804] = {0};
    uint32_t actual = 0;
    int r = bot_command(cd, cdb, sizeof(cdb), toc, sizeof(toc), &actual);
    if (r != PAPP_E_OK) {
        log_sense(cd);
        return r;
    }
    uint16_t n = (uint16_t)toc[0] << 8 | toc[1];
    if (actual < 4 || n < 10 || n > sizeof(toc) - 2 || (uint32_t)n + 2 > actual) return PAPP_E_IO;
    memset(&cd->toc_info, 0, sizeof(cd->toc_info));
    cd->toc_info.first_track = toc[2];
    cd->toc_info.last_track = toc[3];
    int entries = (n - 2) / 8;
    toc_entry_t parsed[CD_MAX_TRACKS + 1];
    int parsed_count = 0;
    for (int i = 0; i < entries && parsed_count < CD_MAX_TRACKS + 1; i++) {
        const uint8_t *e = toc + 4 + i * 8;
        uint8_t tr = e[2];
        if (tr == 0xAA || (tr >= 1 && tr <= 99))
            parsed[parsed_count++] = (toc_entry_t){.number = tr, .control = e[1] & 0x0F, .lba = be32(e + 4)};
    }
    for (int i = 0; i < parsed_count; i++) {
        if (parsed[i].number == 0xAA) {
            cd->toc_info.leadout_lba = parsed[i].lba;
        } else {
            cd->toc_info.track_lba[parsed[i].number] = parsed[i].lba;
            cd->toc_info.track_present[parsed[i].number] = true;
            cd->toc_info.data_track[parsed[i].number] = (parsed[i].control & 0x04) != 0;
            if (parsed[i].control & 0x04) {
                if (!cd->has_data) cd->data_lba = parsed[i].lba;
                cd->has_data = true;
            }
        }
    }
    cd->count = 0;
    for (int i = 0; i + 1 < parsed_count; i++) {
        toc_entry_t *e = &parsed[i];
        if (e->number == 0xAA || (e->control & 0x04) || parsed[i + 1].lba <= e->lba) continue;
        cd->track[cd->count++] = (cd_audio_track_t){.number = e->number, .start_lba = e->lba,
                                                    .end_lba = parsed[i + 1].lba};
    }
    return cd->count || cd->has_data ? PAPP_E_OK : PAPP_E_UNSUPPORTED;
}

static void log_sense(cd_audio_t *cd)
{
    uint8_t cdb[6] = {0x03, 0, 0, 0, 18, 0};
    uint8_t sense[18] = {0};
    uint32_t actual = 0;
    if (bot_command(cd, cdb, sizeof(cdb), sense, sizeof(sense), &actual) == PAPP_E_OK && actual >= 14)
        papp_log("player: drive sense key=%u ASC=%02x ASCQ=%02x\n", sense[2] & 0x0F, sense[12], sense[13]);
}

static int scsi_inquiry(cd_audio_t *cd, uint8_t inquiry[36])
{
    uint8_t inquiry_cdb[6] = {0x12, 0, 0, 0, 36, 0};
    uint32_t actual = 0;
    memset(inquiry, 0, 36);
    int r = bot_command(cd, inquiry_cdb, sizeof(inquiry_cdb), inquiry, 36, &actual);
    if (r != PAPP_E_OK || actual < 36) return -1;
    papp_log("player: SCSI inquiry type=%u %.8s %.16s rev %.4s\n", inquiry[0] & 0x1F,
             inquiry + 8, inquiry + 16, inquiry + 32);
    return inquiry[0] & 0x1F;
}

static int probe_drive(cd_audio_t *cd)
{
    uint8_t inquiry[36];
    int peripheral_type = scsi_inquiry(cd, inquiry);
    if (peripheral_type < 0) {
        /* A stopped PAPP can leave a USB-to-ATAPI bridge with an old CSW. BOT recovery runs
         * on that failed command; retry Inquiry once before deciding the device is unreadable. */
        papp_log("player: SCSI inquiry failed; retrying after BOT recovery\n");
        peripheral_type = scsi_inquiry(cd, inquiry);
    }

    uint8_t ready_cdb[6] = {0};
    int r = bot_command(cd, ready_cdb, sizeof(ready_cdb), NULL, 0, NULL);
    if (r == PAPP_E_OK) return peripheral_type;
    log_sense(cd);

    /* Some tray drives take time to spin up after the CD is inserted. */
    uint8_t start_cdb[6] = {0x1B, 0, 0, 0, 1, 0};
    bot_command(cd, start_cdb, sizeof(start_cdb), NULL, 0, NULL);
    for (int i = 0; i < 4 && !cd->host->gone(cd->dev); i++) {
        papp_delay_ms(750);
        r = bot_command(cd, ready_cdb, sizeof(ready_cdb), NULL, 0, NULL);
        if (r == PAPP_E_OK) {
            papp_log("player: optical drive ready after spin-up\n");
            return peripheral_type;
        }
        log_sense(cd);
    }
    return peripheral_type;
}

static bool likely_optical_drive(const papp_usb_info_t *info)
{
    if (!info) return false;
    if (info->vid == 0x152D && info->pid == 0x2338) return true; /* USB-to-ATAPI bridge seen on AIO */
    const char *name = info->product;
    return strstr(name, "ATAPI") || strstr(name, "CD") || strstr(name, "DVD") || strstr(name, "Optical");
}

bool cd_audio_present(void)
{
    const papp_if_usbh_t *host = papp_usbh();
    if (!host || host->hdr.version < PAPP_IF_USBH_VER || host->hdr.size < sizeof(*host)) return false;
    papp_usb_info_t infos[CD_USB_SCAN_MAX];
    int count = host->list(infos, CD_USB_SCAN_MAX);
    if (count <= 0) return false;

    /* Product strings and the AIO's known USB-to-ATAPI bridge identify the drive without
     * sending SCSI commands. This also keeps the menu option available with an empty tray. */
    for (int i = 0; i < count; i++)
        if (likely_optical_drive(&infos[i])) return true;

    /* Some generic USB optical drives have no useful product string. Check their SCSI
     * peripheral type without asking the drive to spin up or requiring a disc. */
    for (int i = 0; i < count; i++) {
        int err = 0;
        papp_usb_dev_t *dev = host->open(infos[i].addr, &err);
        if (!dev) continue;
        cd_audio_t probe = {.host = host, .dev = dev};
        uint8_t cfg[CD_CFG_DESC_MAX];
        int n = host->config_descriptor(dev, cfg, sizeof(cfg));
        bool has_storage = false;
        bool parsed = n > 0 && n <= sizeof(cfg) && parse_interface(&probe, cfg, (size_t)n, &has_storage);
        bool found = false;
        if (parsed && host->claim(dev, probe.interface, 0) == PAPP_E_OK) {
            uint8_t inquiry[36];
            found = scsi_inquiry(&probe, inquiry) == 5;
        }
        host->close(dev);
        if (found) return true;
    }
    return false;
}

int cd_audio_open(cd_audio_t **out)
{
    if (!out) return PAPP_E_ARG;
    *out = NULL;
    const papp_if_usbh_t *host = papp_usbh();
    if (!host || host->hdr.version < PAPP_IF_USBH_VER || host->hdr.size < sizeof(*host)) return CD_AUDIO_ERR_NO_HOST;
    /* The host may enumerate several HID devices and storage drives behind a hub. The USBH
     * open-handle limit is four, but list() can return the full address table; inspect that
     * table and open/close candidates one at a time so a CD drive isn't hidden behind a thumb drive. */
    papp_usb_info_t infos[CD_USB_SCAN_MAX];
    int count = host->list(infos, CD_USB_SCAN_MAX);
    if (count < 0) return CD_AUDIO_ERR_NO_HOST;
    if (!count) return CD_AUDIO_ERR_NO_DEVICE;
    bool saw_optical_bot = false, saw_claimed_optical = false, saw_busy = false;
    for (int i = 0; i < count; i++) {
        papp_log("player: USB visible addr=%u %s VID:PID=%04x:%04x class=%02x/%02x/%02x speed=%u\n",
                 infos[i].addr, infos[i].product[0] ? infos[i].product : "(no product string)", infos[i].vid,
                 infos[i].pid, infos[i].dev_class, infos[i].dev_subclass, infos[i].dev_protocol, infos[i].speed);
        int err = 0;
        papp_usb_dev_t *dev = host->open(infos[i].addr, &err);
        if (!dev) {
            papp_log("player: USB open addr=%u failed: %d\n", infos[i].addr, err);
            continue;
        }
        cd_audio_t *cd = calloc(1, sizeof(*cd));
        if (!cd) { host->close(dev); return PAPP_E_NOMEM; }
        cd->host = host; cd->dev = dev;
        uint8_t cfg[CD_CFG_DESC_MAX];
        int n = host->config_descriptor(dev, cfg, sizeof(cfg));
        bool has_storage = false;
        bool parsed = n > 0 && n <= sizeof(cfg) && parse_interface(cd, cfg, (size_t)n, &has_storage);
        if (!parsed) {
            papp_log("player: USB addr=%u has no supported optical BOT interface (config=%d, storage=%d)\n",
                     infos[i].addr, n, has_storage);
            host->close(dev); free(cd); continue;
        }
        bool known_optical = likely_optical_drive(&infos[i]);
        int claim = host->claim(dev, cd->interface, 0);
        if (claim != PAPP_E_OK) {
            papp_log("player: USB optical interface %u claim failed: %d\n", cd->interface, claim);
            if (known_optical) {
                saw_optical_bot = true;
                saw_busy = true;
            }
            host->close(dev); free(cd); continue;
        }
        cd->raw = malloc(CD_SECTOR_BYTES * CD_READ_MAX_SECTORS);
        if (!cd->raw) { host->close(dev); free(cd); return PAPP_E_NOMEM; }
        int peripheral_type = probe_drive(cd);
        if (peripheral_type != 5 && !known_optical) {
            papp_log("player: USB addr=%u is storage, not an optical drive (SCSI type %d)\n",
                     infos[i].addr, peripheral_type);
            free(cd->raw); host->close(dev); free(cd); continue;
        }
        saw_optical_bot = true;
        saw_claimed_optical = true;
        papp_log("player: USB optical drive %s (%04x:%04x), interface %u, SCSI type %d\n",
                 infos[i].product, infos[i].vid, infos[i].pid, cd->interface, peripheral_type);
        int tr = read_toc(cd);
        if (tr == PAPP_E_OK) { *out = cd; return PAPP_E_OK; }
        papp_log("player: optical drive did not return an audio TOC (error %d)\n", tr);
        free(cd->raw); host->close(dev); free(cd);
        if (tr == PAPP_E_RESET) return CD_AUDIO_ERR_TOC;
        if (tr == PAPP_E_UNSUPPORTED) return CD_AUDIO_ERR_NO_TRACKS;
    }
    if (saw_busy && !saw_claimed_optical) return CD_AUDIO_ERR_BUSY;
    if (saw_optical_bot) return CD_AUDIO_ERR_TOC;
    if (saw_busy) return CD_AUDIO_ERR_BUSY;
    return CD_AUDIO_ERR_NO_OPTICAL;
}

void cd_audio_close(cd_audio_t *cd)
{
    if (!cd) return;
    if (cd->dev) cd->host->close(cd->dev);
    free(cd->raw);
    free(cd);
}

int cd_audio_track_count(const cd_audio_t *cd) { return cd ? cd->count : 0; }
bool cd_audio_has_data(const cd_audio_t *cd) { return cd && cd->has_data; }
uint32_t cd_audio_data_lba(const cd_audio_t *cd) { return cd ? cd->data_lba : 0; }
const cd_audio_track_t *cd_audio_track(const cd_audio_t *cd, int i)
{
    return cd && i >= 0 && i < cd->count ? &cd->track[i] : NULL;
}

bool cd_audio_toc(const cd_audio_t *cd, cd_audio_toc_t *out)
{
    if (!cd || !out || !cd->toc_info.first_track || !cd->toc_info.last_track || !cd->toc_info.leadout_lba)
        return false;
    *out = cd->toc_info;
    return true;
}

int cd_audio_read(cd_audio_t *cd, uint32_t lba, uint8_t sectors, int16_t *pcm, int capacity_frames)
{
    if (!cd || !pcm || !sectors || sectors > CD_READ_MAX_SECTORS ||
        capacity_frames < (int)sectors * 588) return PAPP_E_ARG;
    uint8_t cdb[12] = {0xBE, 0x04}; /* READ CD, CD-DA sectors */
    put_be32(cdb + 2, lba);
    cdb[6] = 0; cdb[7] = 0; cdb[8] = sectors;
    cdb[9] = 0x10; /* user data: the 2352-byte audio payload */
    uint32_t actual = 0;
    int r = bot_command(cd, cdb, sizeof(cdb), cd->raw, (uint32_t)sectors * CD_SECTOR_BYTES, &actual);
    if (r != PAPP_E_OK) {
        log_sense(cd);
        return r;
    }
    if (actual != (uint32_t)sectors * CD_SECTOR_BYTES) return PAPP_E_IO;
    const uint8_t *src = cd->raw;
    int samples = (int)sectors * 588 * 2;
    /* MMC CD-DA samples are little-endian in the returned sector: low byte, then high byte. */
    for (int i = 0; i < samples; i++) pcm[i] = (int16_t)((uint16_t)src[i * 2] | (uint16_t)src[i * 2 + 1] << 8);
    return (int)sectors * 588;
}

int cd_audio_read_data(cd_audio_t *cd, uint32_t lba, uint8_t sectors, void *buf, size_t capacity)
{
    if (!cd || !cd->has_data || !buf || !sectors || sectors > CD_READ_MAX_SECTORS ||
        capacity < (size_t)sectors * CD_DATA_SECTOR_BYTES) return PAPP_E_ARG;
    uint8_t cdb[10] = {0x28}; /* READ(10), user data in 2048-byte logical blocks */
    put_be32(cdb + 2, lba);
    cdb[7] = 0;
    cdb[8] = sectors;
    uint32_t actual = 0;
    uint32_t bytes = (uint32_t)sectors * CD_DATA_SECTOR_BYTES;
    int r = bot_command(cd, cdb, sizeof(cdb), cd->raw, bytes, &actual);
    if (r != PAPP_E_OK) {
        log_sense(cd);
        return r;
    }
    if (actual != bytes) return PAPP_E_IO;
    memcpy(buf, cd->raw, bytes);
    return (int)bytes;
}
