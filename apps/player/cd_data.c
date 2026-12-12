#include "cd_data.h"

#include "papp/papp.h"

#include <stdio.h>
#include <string.h>

#define ISO_SECTOR 2048u
#define ISO_MAX_SECTORS 16u
#define ISO_MAX_DIRS 64
#define ISO_MAX_DEPTH 12
#define ISO_MAX_FILES 512

typedef struct {
    uint32_t lba;
    uint32_t size;
    uint8_t depth;
    char path[256];
} dir_node_t;

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool read_sector(cd_audio_t *cd, uint32_t base, uint32_t lba, uint8_t *out)
{
    return cd_audio_read_data(cd, base + lba, 1, out, ISO_SECTOR) == ISO_SECTOR;
}

static bool find_pvd(cd_audio_t *cd, uint32_t base, uint8_t *sector, uint32_t *root_lba,
                     uint32_t *root_size)
{
    for (uint32_t lba = 16; lba < 48; lba++) {
        if (!read_sector(cd, base, lba, sector)) return false;
        if (memcmp(sector + 1, "CD001", 5) != 0 || sector[6] != 1) return false;
        if (sector[0] == 1) {
            const uint8_t *root = sector + 156;
            if (root[0] < 34 || root[1] != 0) return false;
            *root_lba = le32(root + 2);
            *root_size = le32(root + 10);
            return *root_size != 0;
        }
        if (sector[0] == 255) break;
    }
    return false;
}

static bool clean_name(const uint8_t *raw, size_t len, char *out, size_t cap)
{
    if (!len || (len == 1 && (raw[0] == 0 || raw[0] == 1)) || !cap) return false;
    size_t end = len;
    for (size_t i = 0; i < len; i++) if (raw[i] == ';') { end = i; break; }
    while (end && raw[end - 1] == '.') end--;
    if (!end || end >= cap) return false;
    for (size_t i = 0; i < end; i++) {
        unsigned char c = raw[i];
        if (c < 0x20 || c >= 0x7f || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') c = '_';
        out[i] = (char)c;
    }
    out[end] = 0;
    return true;
}

static bool join_path(char *out, size_t cap, const char *parent, const char *name)
{
    int n = snprintf(out, cap, "%s/%s", parent, name);
    return n > 0 && (size_t)n < cap;
}

static bool make_dir(const papp_if_fs_t *fs, const char *path)
{
    if (fs->mkdir(path) == 0) return true;
    papp_stat_t st;
    return fs->stat && fs->stat(path, &st) == 0 && st.is_dir;
}

static int write_file(const papp_if_fs_t *fs, cd_audio_t *cd, uint32_t base,
                      uint32_t lba, uint32_t size, const char *path,
                      uint8_t *transfer, size_t transfer_size)
{
    papp_file_t *f = fs->open(path, "wb");
    if (!f) return PAPP_E_IO;
    uint32_t sectors_left = (size + ISO_SECTOR - 1) / ISO_SECTOR;
    uint32_t current_lba = lba;
    uint32_t remaining = size;
    int result = PAPP_E_OK;
    while (sectors_left) {
        uint8_t n = sectors_left > ISO_MAX_SECTORS ? ISO_MAX_SECTORS : (uint8_t)sectors_left;
        if ((size_t)n * ISO_SECTOR > transfer_size ||
            cd_audio_read_data(cd, base + current_lba, n, transfer, transfer_size) != (int)n * ISO_SECTOR) {
            result = PAPP_E_IO;
            break;
        }
        size_t chunk = remaining < (uint32_t)n * ISO_SECTOR ? remaining : (size_t)n * ISO_SECTOR;
        size_t written = 0;
        while (written < chunk) {
            size_t w = fs->write(f, transfer + written, chunk - written);
            if (!w) { result = PAPP_E_IO; break; }
            written += w;
        }
        if (result != PAPP_E_OK) break;
        remaining -= (uint32_t)chunk;
        current_lba += n;
        sectors_left -= n;
    }
    fs->close(f);
    return result;
}

int cd_data_extract(cd_audio_t *cd, const char *destination, uint32_t *files_out, uint64_t *bytes_out)
{
    if (files_out) *files_out = 0;
    if (bytes_out) *bytes_out = 0;
    if (!cd || !destination || !cd_audio_has_data(cd)) return PAPP_E_ARG;
    const papp_if_fs_t *fs = papp_fs();
    if (!fs || !fs->open || !fs->write || !fs->mkdir || !fs->stat) return PAPP_E_UNSUPPORTED;
    dir_node_t *dirs = papp_alloc(sizeof(*dirs) * ISO_MAX_DIRS, PAPP_MEM_LARGE, 16);
    uint8_t *sector = papp_alloc(ISO_SECTOR, PAPP_MEM_LARGE, 16);
    uint8_t *transfer = papp_alloc(ISO_SECTOR * ISO_MAX_SECTORS, PAPP_MEM_LARGE, 16);
    if (!dirs || !sector || !transfer) {
        if (dirs) papp_free(dirs);
        if (sector) papp_free(sector);
        if (transfer) papp_free(transfer);
        return PAPP_E_NOMEM;
    }
    uint32_t base = cd_audio_data_lba(cd), root_lba = 0, root_size = 0;
    int result = PAPP_E_IO;
    if (!find_pvd(cd, base, sector, &root_lba, &root_size)) goto done;
    if (!make_dir(fs, destination)) { result = PAPP_E_IO; goto done; }

    size_t head = 0, tail = 1;
    dirs[0] = (dir_node_t){.lba = root_lba, .size = root_size, .depth = 0};
    snprintf(dirs[0].path, sizeof(dirs[0].path), "%s", destination);
    uint32_t files = 0;
    uint64_t bytes = 0;
    result = PAPP_E_OK;
    while (head < tail && files < ISO_MAX_FILES && result == PAPP_E_OK) {
        dir_node_t dir = dirs[head++];
        uint32_t pos = 0;
        while (pos < dir.size && result == PAPP_E_OK) {
            uint32_t sector_lba = dir.lba + pos / ISO_SECTOR;
            uint32_t in_sector = pos % ISO_SECTOR;
            if (!read_sector(cd, base, sector_lba, sector)) { result = PAPP_E_IO; break; }
            uint8_t rec_len = sector[in_sector];
            if (!rec_len) { pos = ((pos / ISO_SECTOR) + 1) * ISO_SECTOR; continue; }
            if (rec_len < 34 || in_sector + rec_len > ISO_SECTOR) { result = PAPP_E_IO; break; }
            const uint8_t *rec = sector + in_sector;
            uint8_t name_len = rec[32];
            if (33u + name_len > rec_len) { result = PAPP_E_IO; break; }
            char name[128];
            if (clean_name(rec + 33, name_len, name, sizeof(name))) {
                uint32_t extent = le32(rec + 2), data_size = le32(rec + 10);
                bool is_dir = (rec[25] & 0x02) != 0;
                bool multi_extent = (rec[25] & 0x80) != 0;
                char target[256];
                if (join_path(target, sizeof(target), dir.path, name)) {
                    if (is_dir && dir.depth < ISO_MAX_DEPTH && tail < ISO_MAX_DIRS) {
                        if (make_dir(fs, target)) {
                            dirs[tail].lba = extent;
                            dirs[tail].size = data_size;
                            dirs[tail].depth = dir.depth + 1;
                            snprintf(dirs[tail].path, sizeof(dirs[tail].path), "%s", target);
                            tail++;
                        } else {
                            result = PAPP_E_IO;
                        }
                    } else if (!is_dir && !multi_extent && data_size) {
                        result = write_file(fs, cd, base, extent, data_size, target, transfer,
                                            ISO_SECTOR * ISO_MAX_SECTORS);
                        if (result == PAPP_E_OK) {
                            files++;
                            bytes += data_size;
                            if ((files & 15u) == 0)
                                papp_log("player: CD data extraction: %lu files, %llu bytes\n",
                                         (unsigned long)files, (unsigned long long)bytes);
                        }
                    }
                }
            }
            pos += rec_len;
        }
    }
    if (files_out) *files_out = files;
    if (bytes_out) *bytes_out = bytes;
    if (result == PAPP_E_OK && (tail >= ISO_MAX_DIRS || files >= ISO_MAX_FILES)) result = PAPP_E_LIMIT;
done:
    papp_free(transfer);
    papp_free(sector);
    papp_free(dirs);
    return result;
}
