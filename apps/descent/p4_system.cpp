/*
 * System glue for ChocolateDescent on the ESP32-P4 Launcher (MIT License):
 * timer, file search, disk space, exit.
 *
 * File search: the launcher's FS has no directory listing, so the files Descent
 * searches for (pilots *.plr, saves, missions *.msn, demos *.dem) come from an index,
 * /sd/roms/descent/files.txt, one name per line. Every file the game creates is added
 * to it (fopen is wrapped); add hand-copied missions to it with a text editor.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "papp/papp.h"
#include "p4_glue.h"

#include "platform/timer.h"
#include "platform/findfile.h"
#include "platform/disk.h"
#include "fix/fix.h"

/* ── Timer ──────────────────────────────────────────────────────────────── */
static int64_t s_base_us;
static uint64_t s_mark_us;

void timer_init(void) { s_base_us = papp_time_us(); }

static uint64_t now_us(void) { return (uint64_t)(papp_time_us() - s_base_us); }

fix timer_get_fixed_seconds(void)
{
    uint64_t us = now_us();
    return (fix)((us << 16) / 1000000u);
}

fix timer_get_approx_seconds(void) { return timer_get_fixed_seconds(); }
uint32_t I_GetTicks(void) { return (uint32_t)(now_us() * 18 / 1000000u); }
uint32_t I_GetMS(void) { return (uint32_t)(now_us() / 1000u); }
uint64_t I_GetUS(void) { return (uint64_t)papp_time_us(); }

void I_Delay(int ms)
{
    p4_check_exit();
    papp_delay_ms(ms > 0 ? (uint32_t)ms : 0);
}

void I_DelayUS(uint64_t us)
{
    p4_check_exit();
    if (us >= 1000) papp_delay_ms((uint32_t)(us / 1000));
    else papp_yield();
}

void I_MarkStart(void) { s_mark_us = I_GetUS(); }

void I_MarkEnd(uint64_t num_us)
{
    uint64_t target = s_mark_us + num_us;
    uint64_t now = I_GetUS();
    if (now + 1000 < target) papp_delay_ms((uint32_t)((target - now) / 1000));
    while (I_GetUS() < target) papp_yield();
}

/* ── Exit ───────────────────────────────────────────────────────────────── */
void p4_shutdown(void)
{
    p4_sound_shutdown();
    p4_video_shutdown();
}

void p4_check_exit(void)
{
    if (papp_exit_requested()) {
        p4_shutdown();
        papp_exit(0);
    }
}

/* ── File index ─────────────────────────────────────────────────────────── */
#define INDEX_PATH P4_DATA_DIR "/files.txt"
#define MAX_NAMES 256

static char s_names[MAX_NAMES][FF_PATHSIZE > 64 ? 64 : FF_PATHSIZE];
static int s_count;
static bool s_loaded;

extern "C" FILE *__real_fopen(const char *path, const char *mode);

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static void load_index(void)
{
    if (s_loaded) return;
    s_loaded = true;
    s_count = 0;
    FILE *f = __real_fopen(INDEX_PATH, "r");
    if (!f) return;
    char line[96];
    while (s_count < MAX_NAMES && fgets(line, sizeof(line), f)) {
        char *e = line + strlen(line);
        while (e > line && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        if (line[0] && strlen(line) < sizeof(s_names[0])) strcpy(s_names[s_count++], line);
    }
    fclose(f);
}

static void index_add(const char *path)
{
    /* only files in the data folder itself */
    const char *name = base_name(path);
    size_t dir_len = name - path;
    if (dir_len != strlen(P4_DATA_DIR) + 1 || strncasecmp(path, P4_DATA_DIR, dir_len - 1) != 0) return;
    if (!strcasecmp(name, "files.txt") || strlen(name) >= sizeof(s_names[0])) return;
    load_index();
    for (int i = 0; i < s_count; i++)
        if (!strcasecmp(s_names[i], name)) return;
    if (s_count >= MAX_NAMES) return;
    strcpy(s_names[s_count++], name);
    FILE *f = __real_fopen(INDEX_PATH, "a");
    if (f) {
        fprintf(f, "%s\n", name);
        fclose(f);
    }
}

/* Descent opens files by bare name ("descent.hog", "pilot.plr"): there is no working
 * directory on the board, so a relative path means the data folder. */
static const char *full_path(const char *path, char *buf, size_t n)
{
    if (!path || path[0] == '/') return path;
    if (path[0] == '.' && (path[1] == '/' || path[1] == '\\')) path += 2;
    snprintf(buf, n, "%s/%s", P4_DATA_DIR, path);
    for (char *p = buf; *p; p++)
        if (*p == '\\') *p = '/';
    return buf;
}

extern "C" FILE *__wrap_fopen(const char *path, const char *mode)
{
    char buf[300];
    path = full_path(path, buf, sizeof(buf));
    FILE *f = __real_fopen(path, mode);
    if (f && path && mode && (strchr(mode, 'w') || strchr(mode, 'a'))) index_add(path);
    return f;
}

extern "C" int __real_remove(const char *path);
extern "C" int __wrap_remove(const char *path)
{
    char buf[300];
    return __real_remove(full_path(path, buf, sizeof(buf)));
}

/* Search state: pattern "*.ext" (or a whole name) in the data folder */
static char s_ext[16];
static char s_dir[FF_PATHSIZE];
static int s_next;

static bool matches(const char *name)
{
    if (!s_ext[0]) return true;
    const char *dot = strrchr(name, '.');
    return dot && !strcasecmp(dot + 1, s_ext);
}

static bool exists(const char *name)
{
    char path[FF_PATHSIZE + 70];
    snprintf(path, sizeof(path), "%s/%s", s_dir, name);
    return papp_fs() && papp_fs()->size(path) >= 0;
}

int FileFindNext(FILEFINDSTRUCT *ff)
{
    while (s_next < s_count) {
        const char *n = s_names[s_next++];
        if (matches(n) && exists(n)) {
            strncpy(ff->name, n, FF_PATHSIZE - 1);
            ff->name[FF_PATHSIZE - 1] = 0;
            ff->type = FF_TYPE_FILE;
            char path[FF_PATHSIZE + 70];
            snprintf(path, sizeof(path), "%s/%s", s_dir, n);
            long sz = papp_fs()->size(path);
            ff->size = sz > 0 ? (uint32_t)sz : 0;
            return 0;
        }
    }
    return 1;
}

int FileFindFirst(const char *search, FILEFINDSTRUCT *ff)
{
    /* search: "<dir>/*.ext", "*.ext", "demos\\*.DEM" ... */
    const char *slash = strrchr(search, '/');
    const char *bslash = strrchr(search, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    const char *pat = slash ? slash + 1 : search;
    if (slash && search[0] == '/') {
        size_t n = slash - search;
        if (n >= sizeof(s_dir)) n = sizeof(s_dir) - 1;
        memcpy(s_dir, search, n);
        s_dir[n] = 0;
    } else {
        strcpy(s_dir, P4_DATA_DIR);
    }
    if (strcasecmp(s_dir, P4_DATA_DIR) != 0) return 1;     /* the index covers only the data folder */
    const char *dot = strrchr(pat, '.');
    s_ext[0] = 0;
    if (dot && strcmp(dot + 1, "*") != 0) {
        strncpy(s_ext, dot + 1, sizeof(s_ext) - 1);
        s_ext[sizeof(s_ext) - 1] = 0;
    }
    load_index();
    s_next = 0;
    return FileFindNext(ff);
}

int FileFindClose(void) { return 0; }

/* ── Disk ───────────────────────────────────────────────────────────────── */
unsigned int GetFreeDiskSpace(void) { return 100u * 1024 * 1024; }
bool IsDrivePresent(int id) { (void)id; return false; }
