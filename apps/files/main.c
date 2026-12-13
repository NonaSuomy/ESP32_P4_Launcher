/*
 * Files — browse the whole SD card (and a USB drive): open a file with the app that
 * plays it, file details, text preview, delete. Delete always asks first, and
 * defaults to Cancel. "Open with" needs launcher 0.40.1+ (UI v5 open_app).
 */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "papp/papp.h"

PAPP_MANIFEST(.id = "tool.files", .name = "Files", .version = PAPP_APP_VERSION, .main_stack = 16384);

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
    char arg[256];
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
    /* A surface keeps a picture behind the menus */
    papp_surface_cfg_t cfg = { .width = 320, .height = 240, .format = PAPP_PIXFMT_RGB565,
                               .scale = PAPP_SCALE_STRETCH, .buffers = 1 };
    papp_surface_t *s = papp_disp_surface_create(&cfg);
    if (s) {
        int stride;
        uint16_t *px = papp_disp_lock(s, &stride);
        for (int i = 0; i < 240 * stride; i++) px[i] = PAPP_RGB565(6, 12, 28);
        papp_disp_present(s);
    }
    papp_pick_cfg_t pick = { .title = "Files", .root = "/sd", .extensions = NULL,
                             .flags = PAPP_PICK_FILES_F };
    static const char *const actions[] = { "Details", "Preview text", "Delete", "Back" };
    papp_pick_result_t r;
    while (!papp_exit_requested() && papp_ui_pick_file(&pick, &r) != PAPP_PICK_CANCEL) {
        const opener_t *open[MAX_OPEN];
        int n_open = find_openers(r.path, open);
        static char labels[MAX_OPEN][48];
        const char *items[MAX_OPEN + 4];
        for (int i = 0; i < n_open; i++) {
            snprintf(labels[i], sizeof(labels[i]), "Open with %s", open[i]->name);
            items[i] = labels[i];
        }
        for (int i = 0; i < 4; i++) items[n_open + i] = actions[i];
        for (bool stay = true; stay && !papp_exit_requested();) {
            char title[64];
            snprintf(title, sizeof(title), "%.60s", base_name(r.path));
            int pick_i = papp_ui_menu(title, items, n_open + 4, 0);
            if (pick_i >= 0 && pick_i < n_open) { open_with(open[pick_i], r.path); continue; }
            switch (pick_i - n_open) {
            case 0: show_info(r.path); break;
            case 1: show_preview(r.path); break;
            case 2: stay = !ask_delete(r.path); break;
            default: stay = false; break;
            }
        }
    }
    if (s) papp_disp_surface_destroy(s);
    return 0;
}
