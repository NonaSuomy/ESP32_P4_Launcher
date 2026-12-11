/*
 * Files — browse the whole SD card and connected USB volumes: open a file with the app that
 * plays it, file details, text preview, delete. Delete always asks first, and
 * defaults to Cancel. "Open with" needs launcher 0.40.1+ (UI v5 open_app).
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include "papp/papp.h"
#include "font8x16.h"

PAPP_MANIFEST(.id = "tool.files", .name = "Files", .version = PAPP_APP_VERSION, .main_stack = 32768);

/* Which app opens which file: by extension, or for a .zip / .bin by the ROM folder it is
 * in (/sd/roms/<folder>/ or /usb/roms/<folder>/). Only apps that take the file as argv[1]. */
typedef struct {
    const char *id, *name, *folder;
    const char *exts;          /* ",.gb," style: matched with the dots and commas */
    bool zip_inside;           /* a .zip in its folder holds the ROM: open "X<first ext>" */
} opener_t;

static const opener_t OPENERS[] = {
    { "emu.nes",      "NES",              "nes",      ",.nes,",                     true },
    { "emu.gb",       "Game Boy",         "gb",       ",.gb,",                      true },
    { "emu.gbc",      "Game Boy Color",   "gbc",      ",.gbc,",                     true },
    { "emu.gba",      "Game Boy Advance", "gba",      ",.gba,.agb,",                true },
    { "emu.sms",      "Master System",    "sms",      ",.sms,",                     true },
    { "emu.gg",       "Game Gear",        "gg",       ",.gg,",                      true },
    { "emu.col",      "ColecoVision",     "col",      ",.col,",                     true },
    { "emu.pce",      "PC Engine",        "pce",      ",.pce,",                     true },
    { "emu.genesis",  "Genesis",          "gen",      ",.md,.gen,",                 true },
    { "emu.snes",     "SNES",             "snes",     ",.smc,.sfc,",                true },
    { "emu.a26",      "Atari 2600",       "a26",      ",.a26,",                     true },
    { "emu.a78",      "Atari 7800",       "a78",      ",.a78,",                     true },
    { "emu.a800",     "Atari 800",        "a800",     ",.xex,.atr,.a52,.car,.cas,", true },
    { "emu.lynx",     "Atari Lynx",       "lynx",     ",.lnx,",                     true },
    { "emu.spectrum", "ZX Spectrum",      "spectrum", ",.z80,.sna,",                true },
    { "emu.neogeo",   "Neo Geo",          "neogeo",   "",                           false },
    { "emu.gw",       "Game & Watch",     "gw",       ",.gw,.lcd,",                 false },
    { "emu.arduboy",  "Arduboy",          "arduboy",  ",.hex,.arduboy,",            false },
    { "tool.player",  "Media Player",     NULL,       ",.mp4,.mov,.m4v,.m4a,.mp3,.aac,", false },
};
#define N_OPENERS (int)(sizeof(OPENERS) / sizeof(OPENERS[0]))
#define MAX_OPEN 3

#define PREVIEW 480
#define FILES_W 480
#define FILES_H 270
#define ROW_H 18
#define ROW_Y 68
#define FOOT_Y 230
#define PANE_ENTRIES 256
#define USB_SLOT_COUNT 4

typedef struct {
    char root[8];
    char path[256];
    papp_dirent_t *entries;
    int count, selected, top;
} pane_t;

static papp_surface_t *s_files_surface;
static uint16_t *s_pixels;
static int s_stride;
static pane_t s_panes[2];
static int s_active_pane;
static bool s_drive_focus;
static char s_status[96];
static const char *base_name(const char *path);
static int find_openers(const char *path, const opener_t **out);
static void open_with(const opener_t *o, const char *path);
static void show_info(const char *path);
static void show_preview(const char *path);
static bool ask_delete(const char *path);

#define C_BG       PAPP_RGB565(13, 19, 31)
#define C_HEAD     PAPP_RGB565(24, 45, 74)
#define C_LINE     PAPP_RGB565(42, 57, 78)
#define C_TEXT     PAPP_RGB565(226, 234, 244)
#define C_DIM      PAPP_RGB565(135, 154, 177)
#define C_DIR      PAPP_RGB565(125, 190, 255)
#define C_SEL      PAPP_RGB565(43, 92, 145)
#define C_ACTIVE   PAPP_RGB565(34, 70, 104)
#define C_BUTTON   PAPP_RGB565(37, 53, 77)
#define C_OK       PAPP_RGB565(72, 176, 120)
#define C_WARN     PAPP_RGB565(227, 164, 69)
#define C_CLOSE    PAPP_RGB565(166, 55, 63)

static void fill_rect(uint16_t *fb, int stride, int x, int y, int w, int h, uint16_t color)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > FILES_W) w = FILES_W - x;
    if (y + h > FILES_H) h = FILES_H - y;
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++) fb[yy * stride + xx] = color;
}

static void text_at(uint16_t *fb, int stride, int x, int y, const char *text,
                    int max_chars, uint16_t color)
{
    for (int i = 0; text[i] && i < max_chars && x + i * 8 + 8 <= FILES_W; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c < 32 || c > 126) c = '?';
        const uint8_t *glyph = FONT_8x16[c - 32];
        for (int row = 0; row < 16 && y + row < FILES_H; row++)
            for (int col = 0; col < 8 && x + i * 8 + col < FILES_W; col++)
                if (glyph[row] & (uint8_t)(0x80u >> col))
                    fb[(y + row) * stride + x + i * 8 + col] = color;
    }
}

static void text_clip(uint16_t *fb, int stride, int x, int y, const char *s,
                      int chars, uint16_t color)
{
    char buf[64];
    if (chars > (int)sizeof(buf) - 1) chars = sizeof(buf) - 1;
    snprintf(buf, sizeof(buf), "%.*s", chars, s);
    size_t n = strlen(s);
    if (n > (size_t)chars && chars >= 3) {
        buf[chars - 3] = '.'; buf[chars - 2] = '.'; buf[chars - 1] = '.';
    }
    text_at(fb, stride, x, y, buf, chars, color);
}

static void path_join(char *out, size_t cap, const char *dir, const char *name)
{
    size_t n = strlen(dir);
    snprintf(out, cap, "%s%s%s", dir, n && dir[n - 1] == '/' ? "" : "/", name);
}

static bool path_is_dir(const char *path)
{
    papp_stat_t st;
    return papp_fs()->stat(path, &st) == 0 && st.is_dir;
}

static bool usb_root_available(const char *root);

static bool usb_available(void)
{
    char root[8];
    for (int i = 0; i < USB_SLOT_COUNT; i++) {
        snprintf(root, sizeof(root), i == 0 ? "/usb" : "/usb%d", i);
        if (usb_root_available(root)) return true;
    }
    return false;
}

static bool usb_root_available(const char *root)
{
    papp_stat_t st;
    if (papp_fs()->stat(root, &st) == 0 && st.is_dir) return true;
    papp_dir_t *d = papp_fs()->opendir(root);
    if (!d) return false;
    papp_fs()->closedir(d);
    return true;
}

static void first_usb_root(char *out, size_t capacity)
{
    strlcpy(out, "/usb", capacity);
    for (int i = 0; i < USB_SLOT_COUNT; i++) {
        char candidate[8];
        snprintf(candidate, sizeof(candidate), i == 0 ? "/usb" : "/usb%d", i);
        if (usb_root_available(candidate)) {
            strlcpy(out, candidate, capacity);
            return;
        }
    }
}

static int entry_cmp(const void *a, const void *b)
{
    const papp_dirent_t *x = a, *y = b;
    if (x->is_dir != y->is_dir) return (int)y->is_dir - (int)x->is_dir;
    return strcasecmp(x->name, y->name);
}

static bool pane_reload(pane_t *pane)
{
    pane->count = pane->selected = pane->top = 0;
    papp_dir_t *d = papp_fs()->opendir(pane->path);
    if (!d) return false;
    papp_dirent_t item;
    while (pane->count < PANE_ENTRIES && papp_fs()->readdir(d, &item) > 0)
        pane->entries[pane->count++] = item;
    papp_fs()->closedir(d);
    qsort(pane->entries, pane->count, sizeof(*pane->entries), entry_cmp);
    return true;
}

static void pane_parent(pane_t *pane)
{
    if (!strcmp(pane->path, pane->root)) return;
    char *slash = strrchr(pane->path, '/');
    if (slash && slash >= pane->path + strlen(pane->root)) {
        *slash = 0;
        pane_reload(pane);
    }
}

static const char *drive_label(const pane_t *pane)
{
    if (!strcmp(pane->root, "/sd")) return "SD CARD";
    uint64_t total = 0, free_bytes = 0;
    if (!papp_fs_space(pane->root, &total, &free_bytes)) return "OPTICAL DISC";
    return total <= 2u * 1024u * 1024u ? "FLOPPY" : "USB DRIVE";
}

static void render_manager(const char *status)
{
    if (!s_files_surface) return;
    s_pixels = papp_disp_lock(s_files_surface, &s_stride);
    if (!s_pixels) return;
    for (int y = 0; y < FILES_H; y++)
        for (int x = 0; x < s_stride; x++) s_pixels[y * s_stride + x] = C_BG;

    for (int pane_i = 0; pane_i < 2; pane_i++) {
        pane_t *pane = &s_panes[pane_i];
        int x = pane_i * (FILES_W / 2), w = FILES_W / 2;
        uint16_t head = pane_i == s_active_pane ? (s_drive_focus ? C_SEL : C_HEAD) : C_BUTTON;
        fill_rect(s_pixels, s_stride, x, 0, w - 2, 27, head);
        if (pane_i == s_active_pane && s_drive_focus)
            fill_rect(s_pixels, s_stride, x, 25, w - 2, 2, C_OK);
        char drive[40];
        if (!strcmp(pane->root, "/sd"))
            snprintf(drive, sizeof(drive), "%c: SD CARD v", pane_i ? 'R' : 'L');
        else
            snprintf(drive, sizeof(drive), "%c: USB%d %s v", pane_i ? 'R' : 'L',
                     pane->root[4] ? atoi(pane->root + 4) + 1 : 1, drive_label(pane));
        text_at(s_pixels, s_stride, x + 6, 5, drive, pane_i ? 25 : 28, C_TEXT);
        fill_rect(s_pixels, s_stride, x, 28, w - 2, 21, C_LINE);
        text_clip(s_pixels, s_stride, x + 6, 30, pane->path, 28, C_DIM);
        fill_rect(s_pixels, s_stride, x, 50, w - 2, 17, C_BG);
        text_at(s_pixels, s_stride, x + 6, 50, "NAME", 20, C_DIM);
        char count[24];
        snprintf(count, sizeof(count), "%d items", pane->count);
        text_clip(s_pixels, s_stride, x + w - 90, 50, count, 10, C_DIM);
        fill_rect(s_pixels, s_stride, x + w - 2, 0, 2, FILES_H, C_LINE);
        for (int row = 0; row < 9; row++) {
            int idx = pane->top + row;
            int y = ROW_Y + row * ROW_H;
            if (idx >= pane->count) break;
            uint16_t bg = (idx == pane->selected) ? (pane_i == s_active_pane ? C_SEL : C_ACTIVE) : C_BG;
            fill_rect(s_pixels, s_stride, x, y, w - 2, ROW_H, bg);
            char name[260];
            snprintf(name, sizeof(name), "%s%s", pane->entries[idx].is_dir ? "[" : "",
                     pane->entries[idx].name);
            if (pane->entries[idx].is_dir) {
                size_t n = strlen(name);
                if (n + 1 < sizeof(name)) { name[n] = ']'; name[n + 1] = 0; }
            }
            text_clip(s_pixels, s_stride, x + 5, y + 1, name, 28, pane->entries[idx].is_dir ? C_DIR : C_TEXT);
        }
    }

    fill_rect(s_pixels, s_stride, 0, FOOT_Y, FILES_W, FILES_H - FOOT_Y, C_HEAD);
    const char *help = s_drive_focus ? "A DRIVE   B FILE LIST   L/R PANE" :
                                      "A OPEN   B UP   X COPY   Y ACTIONS   L/R PANE";
    text_at(s_pixels, s_stride, 8, FOOT_Y + 1, help, 58, C_TEXT);
    if (status && *status) {
        fill_rect(s_pixels, s_stride, 0, FILES_H - 18, FILES_W, 18, C_BG);
        text_clip(s_pixels, s_stride, 8, FILES_H - 17, status, 58, C_WARN);
    }
    fill_rect(s_pixels, s_stride, FILES_W - 26, 0, 24, 27, C_CLOSE);
    text_at(s_pixels, s_stride, FILES_W - 20, 5, "X", 1, C_TEXT);
    papp_disp_present(s_files_surface);
}

static void toggle_drive(pane_t *pane)
{
    char roots[USB_SLOT_COUNT + 1][8];
    char labels[USB_SLOT_COUNT + 1][48];
    const char *choices[USB_SLOT_COUNT + 1];
    int count = 1, selected = 0;
    strlcpy(roots[0], "/sd", sizeof(roots[0]));
    strlcpy(labels[0], "SD card", sizeof(labels[0]));
    choices[0] = labels[0];
    if (!strcmp(pane->root, "/sd")) selected = 0;
    for (int i = 0; i < USB_SLOT_COUNT; i++) {
        char root[8];
        snprintf(root, sizeof(root), i == 0 ? "/usb" : "/usb%d", i);
        if (!usb_root_available(root)) continue;
        strlcpy(roots[count], root, sizeof(roots[count]));
        pane_t candidate = { 0 };
        strlcpy(candidate.root, root, sizeof(candidate.root));
        snprintf(labels[count], sizeof(labels[count]), "USB %d - %s", i + 1, drive_label(&candidate));
        choices[count] = labels[count];
        if (!strcmp(pane->root, root)) selected = count;
        count++;
    }
    int choice = papp_ui_menu("Choose drive", choices, count, selected);
    if (choice < 0) return;
    const char *new_root = roots[choice];
    const char *suffix = pane->path + strlen(pane->root);
    char next[256];
    snprintf(next, sizeof(next), "%s%s", new_root, suffix);
    if (!path_is_dir(next)) snprintf(next, sizeof(next), "%s", new_root);
    strlcpy(pane->root, new_root, sizeof(pane->root));
    strlcpy(pane->path, next, sizeof(pane->path));
    if (!pane_reload(pane))
        snprintf(s_status, sizeof(s_status), "Cannot read %s; check the drive or disc", new_root);
    else
        s_status[0] = 0;
}

static bool copy_file(const char *src, const char *dst, uint8_t *buf, size_t buf_size)
{
    papp_stat_t st;
    int64_t total = papp_fs()->stat(src, &st) == 0 ? st.size : -1;
    papp_file_t *in = papp_fs()->open(src, "rb");
    papp_file_t *out = papp_fs()->open(dst, "wb");
    if (!in || !out) {
        if (in) papp_fs()->close(in);
        if (out) papp_fs()->close(out);
        return false;
    }
    int64_t done = 0;
    bool ok = true;
    for (;;) {
        size_t n = papp_fs()->read(in, buf, buf_size);
        if (!n) break;
        size_t wrote = 0;
        while (wrote < n) {
            size_t k = papp_fs()->write(out, buf + wrote, n - wrote);
            if (!k) { ok = false; break; }
            wrote += k;
        }
        if (!ok) break;
        done += (int64_t)n;
        if (total > 0) {
            char progress[80];
            snprintf(progress, sizeof(progress), "Copying %s  %lld / %lld KB",
                     base_name(src), (long long)(done / 1024), (long long)(total / 1024));
            strlcpy(s_status, progress, sizeof(s_status));
            render_manager(s_status);
        }
        if (papp_exit_requested()) { ok = false; break; }
    }
    papp_fs()->close(in);
    if (papp_fs()->close(out) != 0) ok = false;
    if (total >= 0 && done != total) ok = false;
    if (!ok) papp_fs()->remove(dst);
    return ok;
}

static bool copy_tree(const char *src, const char *dst, uint8_t *buf, size_t buf_size, int depth)
{
    if (depth > 6) return false; /* keep nested directory handles within the FS service limit */
    papp_stat_t st;
    if (papp_fs()->stat(src, &st) != 0) return false;
    if (!st.is_dir) {
        papp_stat_t existing;
        if (papp_fs()->stat(dst, &existing) == 0) {
            static const char *const replace[] = { "Cancel", "Replace" };
            if (existing.is_dir || papp_ui_menu("File exists", replace, 2, 0) != 1) return false;
        }
        return copy_file(src, dst, buf, buf_size);
    }

    papp_stat_t existing;
    if (papp_fs()->stat(dst, &existing) != 0) {
        if (papp_fs()->mkdir(dst) != 0) return false;
    } else if (!existing.is_dir) return false;
    papp_dir_t *d = papp_fs()->opendir(src);
    if (!d) return false;
    bool ok = true;
    papp_dirent_t e;
    while (papp_fs()->readdir(d, &e) > 0) {
        char from[520], to[520];
        path_join(from, sizeof(from), src, e.name);
        path_join(to, sizeof(to), dst, e.name);
        if (!copy_tree(from, to, buf, buf_size, depth + 1)) { ok = false; break; }
    }
    papp_fs()->closedir(d);
    return ok;
}

static void copy_selected(void)
{
    pane_t *src = &s_panes[s_active_pane], *dst = &s_panes[1 - s_active_pane];
    if (src->selected < 0 || src->selected >= src->count) return;
    uint64_t total_bytes = 0, free_bytes = 0;
    if (!strncmp(dst->root, "/usb", 4) &&
        !papp_fs_space(dst->root, &total_bytes, &free_bytes)) {
        papp_ui_message("Copy", "Optical discs are read-only. Choose writable media as the destination.");
        return;
    }
    char from[520], to[520];
    path_join(from, sizeof(from), src->path, src->entries[src->selected].name);
    path_join(to, sizeof(to), dst->path, src->entries[src->selected].name);
    if (!strcmp(from, to)) { papp_ui_message("Copy", "Choose a different destination pane."); return; }
    papp_stat_t selected_stat;
    if (papp_fs()->stat(from, &selected_stat) == 0 && selected_stat.is_dir &&
        strncmp(to, from, strlen(from)) == 0 && to[strlen(from)] == '/') {
        papp_ui_message("Copy", "A folder cannot be copied into itself.");
        return;
    }
    uint8_t *buf = papp_alloc(32 * 1024, PAPP_MEM_LARGE, 16);
    if (!buf) { papp_ui_message("Copy", "Not enough memory for the copy buffer."); return; }
    bool ok = copy_tree(from, to, buf, 32 * 1024, 0);
    papp_free(buf);
    if (ok) {
        pane_reload(dst);
        strlcpy(s_status, "Copy complete", sizeof(s_status));
    } else {
        strlcpy(s_status, "Copy failed or cancelled; check destination and media.", sizeof(s_status));
    }
}

static void selected_action(void)
{
    pane_t *pane = &s_panes[s_active_pane];
    if (pane->selected < 0 || pane->selected >= pane->count) return;
    papp_dirent_t *entry = &pane->entries[pane->selected];
    char path[520];
    path_join(path, sizeof(path), pane->path, entry->name);
    if (entry->is_dir) {
        strlcpy(pane->path, path, sizeof(pane->path));
        pane_reload(pane);
        return;
    }
    const opener_t *open[MAX_OPEN];
    int n_open = find_openers(path, open);
    static const char *const actions[] = { "Details", "Preview text", "Delete", "Back" };
    static char labels[MAX_OPEN][48];
    const char *items[MAX_OPEN + 4];
    for (int i = 0; i < n_open; i++) {
        snprintf(labels[i], sizeof(labels[i]), "Open with %s", open[i]->name);
        items[i] = labels[i];
    }
    for (int i = 0; i < 4; i++) items[n_open + i] = actions[i];
    int pick = papp_ui_menu(base_name(path), items, n_open + 4, 0);
    if (pick >= 0 && pick < n_open) open_with(open[pick], path);
    else switch (pick - n_open) {
        case 0: show_info(path); break;
        case 1: show_preview(path); break;
        case 2:
            if (ask_delete(path)) pane_reload(pane);
            break;
        default: break;
    }
}

static void move_selection(pane_t *pane, int delta)
{
    if (!pane->count) return;
    pane->selected += delta;
    if (pane->selected < 0) pane->selected = 0;
    if (pane->selected >= pane->count) pane->selected = pane->count - 1;
    if (pane->selected < pane->top) pane->top = pane->selected;
    if (pane->selected >= pane->top + 9) pane->top = pane->selected - 8;
}

static void do_more(void)
{
    pane_t *p = &s_panes[s_active_pane];
    if (p->selected < 0 || p->selected >= p->count) return;
    papp_dirent_t *e = &p->entries[p->selected];
    if (e->is_dir) { selected_action(); return; }
    char path[520];
    path_join(path, sizeof(path), p->path, e->name);
    static const char *const actions[] = { "Details", "Preview text", "Delete", "Back" };
    int action = papp_ui_menu(base_name(path), actions, 4, 0);
    if (action == 0) show_info(path);
    else if (action == 1) show_preview(path);
    else if (action == 2 && ask_delete(path)) pane_reload(p);
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* Is the file in <anything>/roms/<folder>/ ? */
static bool in_folder(const char *path, const char *folder)
{
    const char *r = strstr(path, "/roms/");
    if (!r || !folder) return false;
    r += 6;
    size_t n = strlen(folder);
    return strncasecmp(r, folder, n) == 0 && r[n] == '/';
}

static bool has_ext(const char *exts, const char *ext)
{
    char key[16];
    if (strlen(ext) > 12) return false;
    snprintf(key, sizeof(key), ",%s,", ext);
    for (char *k = key; *k; k++) if (*k >= 'A' && *k <= 'Z') *k += 32;
    return strstr(exts, key) != NULL;
}

/* The apps that open this file, at most MAX_OPEN */
static int find_openers(const char *path, const opener_t **out)
{
    const char *dot = strrchr(base_name(path), '.');
    int n = 0;
    if (!dot) return 0;
    bool loose = !strcasecmp(dot, ".zip") || !strcasecmp(dot, ".bin") || !strcasecmp(dot, ".rom");
    for (int i = 0; i < N_OPENERS && n < MAX_OPEN; i++) {
        const opener_t *o = &OPENERS[i];
        if (loose ? in_folder(path, o->folder) : has_ext(o->exts, dot)) out[n++] = o;
    }
    return n;
}

static void open_with(const opener_t *o, const char *path)
{
    char arg[520];
    snprintf(arg, sizeof(arg), "%s", path);
    /* A zipped ROM: ask for "X.nes"; the launcher hands over the .nes inside X.zip */
    const char *dot = strrchr(arg, '.');
    if (o->zip_inside && dot && !strcasecmp(dot, ".zip")) {
        const char *first = o->exts + 1;
        size_t len = strcspn(first, ",");
        size_t at = (size_t)(dot - arg);
        if (at + len < sizeof(arg)) snprintf(arg + at, sizeof(arg) - at, "%.*s", (int)len, first);
    }
    papp_log("files: open %s with %s\n", arg, o->id);
    int err = papp_ui_open_app(o->id, arg);      /* does not return when it works */
    if (err == PAPP_E_NOT_FOUND) {
        static const char *const items[] = { "Cancel", "Get it in the Store" };
        char title[64];
        snprintf(title, sizeof(title), "%s isn't installed", o->name);
        if (papp_ui_menu(title, items, 2, 1) == 1) papp_ui_open_store(o->id);
    } else if (err == PAPP_E_UNSUPPORTED) {
        papp_ui_message("Open with", "This needs a newer launcher (0.40.1 or later).");
    } else if (err < 0) {
        papp_ui_message("Open with", "Could not open this file.");
    }
}

static void show_info(const char *path)
{
    long size = papp_fs()->size(path);
    char text[300];
    if (size >= 1024 * 1024)
        snprintf(text, sizeof(text), "%s\n\n%.1f MB", path, size / (1024.0 * 1024.0));
    else if (size >= 1024)
        snprintf(text, sizeof(text), "%s\n\n%.1f KB", path, size / 1024.0);
    else
        snprintf(text, sizeof(text), "%s\n\n%ld bytes", path, size);
    papp_ui_message("File details", text);
}

static void show_preview(const char *path)
{
    static char text[PREVIEW + 1];
    papp_file_t *f = papp_fs()->open(path, "rb");
    if (!f) {
        papp_ui_message("Preview", "Cannot open this file.");
        return;
    }
    size_t n = papp_fs()->read(f, text, PREVIEW);
    papp_fs()->close(f);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == 0 || (c < 32 && c != '\n' && c != '\r' && c != '\t') || c >= 127) {
            papp_ui_message("Preview", "This isn't a text file.");
            return;
        }
        if (c == '\r' || c == '\t') text[i] = ' ';
    }
    text[n] = 0;
    papp_ui_message(base_name(path), text);
}

/* Returns true if the file is gone */
static bool ask_delete(const char *path)
{
    static const char *const items[] = { "Cancel", "Delete" };
    char title[64];
    snprintf(title, sizeof(title), "Delete %.50s?", base_name(path));
    if (papp_ui_menu(title, items, 2, 0) != 1) return false;
    if (papp_fs()->remove(path) != 0) {
        papp_ui_message("Delete", "Could not delete this file.");
        return false;
    }
    papp_log("files: deleted %s\n", path);
    return true;
}

int main(int argc, char **argv)
{
    papp_surface_cfg_t cfg = { .width = FILES_W, .height = FILES_H, .format = PAPP_PIXFMT_RGB565,
                               .scale = PAPP_SCALE_STRETCH, .buffers = 1 };
    s_files_surface = papp_disp_surface_create(&cfg);
    if (!s_files_surface) { papp_ui_message("Files", "Could not create the file manager screen."); return 1; }
    for (int i = 0; i < 2; i++) {
        s_panes[i].entries = papp_alloc(PANE_ENTRIES * sizeof(papp_dirent_t), PAPP_MEM_LARGE, 16);
        if (!s_panes[i].entries) {
            papp_ui_message("Files", "Not enough memory for the two file lists.");
            goto done;
        }
        strlcpy(s_panes[i].root, "/sd", sizeof(s_panes[i].root));
        strlcpy(s_panes[i].path, "/sd", sizeof(s_panes[i].path));
    }
    if (usb_available()) first_usb_root(s_panes[1].root, sizeof(s_panes[1].root));
    strlcpy(s_panes[1].path, s_panes[1].root, sizeof(s_panes[1].path));
    pane_reload(&s_panes[0]);
    pane_reload(&s_panes[1]);
    papp_input_flush();
    uint32_t previous_buttons = 0;
    uint32_t previous_keys = 0;
    bool touch_latched = false;
    int last_touch_pane = -1, last_touch_row = -1;
    int64_t last_touch_us = 0;
    bool quit = false;
    while (!papp_exit_requested() && !quit) {
        render_manager(s_status);
        papp_gamepad_t pad = {0};
        (void)papp_input_gamepad(0, &pad);
        uint32_t pressed = pad.buttons & ~previous_buttons;
        previous_buttons = pad.buttons;
        uint32_t keys = 0;
        if (papp_input_key_down(0x52)) keys |= 1u << 0; /* Up */
        if (papp_input_key_down(0x51)) keys |= 1u << 1; /* Down */
        if (papp_input_key_down(0x50)) keys |= 1u << 2; /* Left */
        if (papp_input_key_down(0x4F)) keys |= 1u << 3; /* Right */
        if (papp_input_key_down(0x28)) keys |= 1u << 4; /* Enter */
        if (papp_input_key_down(0x2B)) keys |= 1u << 5; /* Tab */
        if (papp_input_key_down(0x2A)) keys |= 1u << 6; /* Backspace */
        uint32_t key_pressed = keys & ~previous_keys;
        previous_keys = keys;
        pane_t *active = &s_panes[s_active_pane];
        if ((pressed & PAPP_BTN_UP) || (key_pressed & (1u << 0))) {
            if (s_drive_focus) {
                /* Stay on the drive selector until Down, B or A changes focus. */
            } else if (active->selected == 0 && active->top == 0) {
                s_drive_focus = true;
            } else {
                move_selection(active, -1);
            }
        }
        if ((pressed & PAPP_BTN_DOWN) || (key_pressed & (1u << 1))) {
            if (s_drive_focus) s_drive_focus = false;
            else move_selection(active, 1);
        }
        if ((pressed & (PAPP_BTN_LEFT | PAPP_BTN_L1)) || (key_pressed & (1u << 2))) s_active_pane = 0;
        if ((pressed & (PAPP_BTN_RIGHT | PAPP_BTN_R1)) || (key_pressed & ((1u << 3) | (1u << 5)))) s_active_pane = 1;
        active = &s_panes[s_active_pane];
        if ((pressed & PAPP_BTN_A) || (key_pressed & (1u << 4))) {
            if (s_drive_focus) toggle_drive(active);
            else selected_action();
        }
        if ((pressed & PAPP_BTN_B) || (key_pressed & (1u << 6))) {
            if (s_drive_focus) s_drive_focus = false;
            else pane_parent(active);
        }
        if (pressed & PAPP_BTN_X) copy_selected();
        if (pressed & PAPP_BTN_Y) do_more();
        if (pressed & PAPP_BTN_START) quit = true;

        papp_touch_point_t touch[2];
        int touch_count = papp_disp_touch(s_files_surface, touch, 2);
        bool touching = touch_count > 0 && touch[0].size > 0;
        if (touching && !touch_latched) {
            int x = touch[0].x, y = touch[0].y;
            if (y < 28) {
                if (x >= FILES_W - 28) quit = true;
                else {
                    s_active_pane = x >= FILES_W / 2;
                    toggle_drive(&s_panes[s_active_pane]);
                }
            } else if (y >= FOOT_Y) {
                if (x < 120) selected_action();
                else if (x < 240) copy_selected();
                else if (x < 360) do_more();
                else quit = true;
            } else if (y >= ROW_Y && y < FOOT_Y) {
                int pane_i = x >= FILES_W / 2;
                int row = (y - ROW_Y) / ROW_H;
                pane_t *p = &s_panes[pane_i];
                int idx = p->top + row;
                s_active_pane = pane_i;
                if (idx < p->count) {
                    p->selected = idx;
                    int64_t now = papp_time_us();
                    if (last_touch_pane == pane_i && last_touch_row == idx && now - last_touch_us < 500000)
                        selected_action();
                    last_touch_pane = pane_i; last_touch_row = idx; last_touch_us = now;
                }
            } else if (y >= 28 && y < 50) {
                pane_parent(&s_panes[x >= FILES_W / 2]);
            }
        }
        touch_latched = touching;
        papp_delay_ms(30);
    }
done:
    for (int i = 0; i < 2; i++) papp_free(s_panes[i].entries);
    papp_disp_surface_destroy(s_files_surface);
    s_files_surface = NULL;
    return 0;
}
