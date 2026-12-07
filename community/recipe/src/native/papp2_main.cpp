/* Native PAPP2 host for Recipe Installer. The installer logic and LVGL UI
 * remain in main.c; this file binds their services directly to PAPP2 APIs. */
#include "papp/papp.h"
#include "recipe_services.h"
#include "miniz.h"
#include "builtin_recipe_catalog.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>

__attribute__((section(".papp_manifest"), used))
extern const papp_manifest_t __papp_manifest = {
    .magic = PAPP_MANIFEST_MAGIC, .sdk_version = PAPP_SDK_VERSION,
    .id = "tool.recipe", .name = "Recipe Installer",
    .version = PAPP_APP_VERSION, .main_stack = 32768,
};

extern "C" int recipe_ui_run(const recipe_services_t *svc);
static const papp_if_fs_t *s_fs;
static const papp_if_net_t *s_net;
static papp_surface_t *s_surface;
static int s_width = 512, s_height = 300;
static recipe_install_progress_t s_progress{};
static char s_selected_recipe_path[128];

static const recipe_builtin_t *find_builtin_recipe(const char *id)
{
    if (!id || !*id) return nullptr;
    for (size_t i = 0; i < RECIPE_BUILTIN_COUNT; ++i)
        if (std::strcmp(id, s_builtin_recipes[i].id) == 0) return &s_builtin_recipes[i];
    return nullptr;
}

static bool save_builtin_recipe(const recipe_builtin_t *recipe, char *path, size_t capacity)
{
    if (!recipe || !s_fs || !s_fs->mkdir || !s_fs->open || !s_fs->write ||
        !s_fs->close || !s_fs->remove) return false;
    (void)s_fs->mkdir("/sd/roms");
    (void)s_fs->mkdir("/sd/roms/pax");
    const int n = std::snprintf(path, capacity, "/sd/roms/pax/%s.json", recipe->id);
    if (n < 0 || (size_t)n >= capacity) return false;
    papp_file_t *file = s_fs->open(path, "wb");
    if (!file) return false;
    const size_t written = s_fs->write(file, recipe->json, recipe->json_size);
    const int close_result = s_fs->close(file);
    if (written != recipe->json_size || close_result != 0) {
        (void)s_fs->remove(path);
        return false;
    }
    return true;
}

static const recipe_builtin_t *choose_builtin_recipe()
{
    constexpr size_t page_size = 5;
    size_t page_start = 0;
    for (;;) {
        const size_t page_end = std::min(page_start + page_size, (size_t)RECIPE_BUILTIN_COUNT);
        const bool have_previous = page_start != 0;
        const bool have_next = page_end < RECIPE_BUILTIN_COUNT;
        const char *items[7]{};
        int recipe_indices[7]{};
        int item_count = 0;
        int previous_index = -1, next_index = -1;
        if (have_previous) { previous_index = item_count; items[item_count] = "Previous page"; recipe_indices[item_count++] = -1; }
        for (size_t i = page_start; i < page_end; ++i) {
            items[item_count] = s_builtin_recipes[i].title;
            recipe_indices[item_count++] = (int)i;
        }
        if (have_next) { next_index = item_count; items[item_count] = "Next page"; recipe_indices[item_count++] = -1; }
        const int choice = papp_ui_menu("Get game data", items, item_count, have_previous ? 1 : 0);
        if (choice < 0 || choice >= item_count) return nullptr;
        if (choice == previous_index) { page_start = page_start > page_size ? page_start - page_size : 0; continue; }
        if (choice == next_index) { page_start = page_end; continue; }
        const int recipe_index = recipe_indices[choice];
        if (recipe_index >= 0 && recipe_index < RECIPE_BUILTIN_COUNT) return &s_builtin_recipes[recipe_index];
    }
}

static bool resolve_recipe_argument(int argc, char **argv, char **resolved_argv)
{
    const recipe_builtin_t *selected = nullptr;
    if (argc > 1 && argv && argv[1] && std::strncmp(argv[1], "recipe:", 7) == 0) {
        selected = find_builtin_recipe(argv[1] + 7);
        if (!selected) {
            papp_ui_message("Game data recipe", "No built-in recipe matches this game.");
            return false;
        }
    } else if (argc < 2 || !argv || !argv[1] || !argv[1][0]) {
        selected = choose_builtin_recipe();
        if (!selected) return false;
    } else {
        return true;
    }
    if (!save_builtin_recipe(selected, s_selected_recipe_path, sizeof(s_selected_recipe_path))) {
        papp_ui_message("Game data recipe", "Could not save the selected recipe to /sd/roms/pax.");
        return false;
    }
    resolved_argv[0] = argv && argv[0] ? argv[0] : const_cast<char *>("recipe");
    resolved_argv[1] = s_selected_recipe_path;
    resolved_argv[2] = nullptr;
    return true;
}

static int set_canvas(int w, int h) { return (w == s_width && h == s_height) ? 0 : -1; }
static void present(const uint16_t *pixels, uint16_t w, uint16_t h, float scale, bool swap)
{
    (void)scale; (void)swap;
    if (s_surface && pixels && w == s_width && h == s_height) (void)papp_disp_present_ext(s_surface, pixels);
}
static int get_display_size(int *w, int *h)
{
    if (!w || !h) return -1;
    *w = s_width; *h = s_height; return 0;
}
static int read_touch(int *x, int *y)
{
    papp_touch_point_t p{};
    if (!s_surface || papp_disp_touch(s_surface, &p, 1) <= 0) return 0;
    if (x) *x = p.x;
    if (y) *y = p.y;
    return 1;
}
static void read_gamepad(recipe_gamepad_state_t *out)
{
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    papp_gamepad_t pad{}; (void)papp_input_gamepad(0, &pad);
    out->values[RECIPE_INPUT_UP] = !!(pad.buttons & PAPP_BTN_UP);
    out->values[RECIPE_INPUT_RIGHT] = !!(pad.buttons & PAPP_BTN_RIGHT);
    out->values[RECIPE_INPUT_DOWN] = !!(pad.buttons & PAPP_BTN_DOWN);
    out->values[RECIPE_INPUT_LEFT] = !!(pad.buttons & PAPP_BTN_LEFT);
    out->values[RECIPE_INPUT_SELECT] = !!(pad.buttons & PAPP_BTN_SELECT);
    out->values[RECIPE_INPUT_START] = !!(pad.buttons & PAPP_BTN_START);
    out->values[RECIPE_INPUT_A] = !!(pad.buttons & PAPP_BTN_A);
    out->values[RECIPE_INPUT_B] = !!(pad.buttons & PAPP_BTN_B);
    out->values[RECIPE_INPUT_X] = !!(pad.buttons & PAPP_BTN_X);
    out->values[RECIPE_INPUT_Y] = !!(pad.buttons & PAPP_BTN_Y);
    out->values[RECIPE_INPUT_L] = !!(pad.buttons & PAPP_BTN_L1);
    out->values[RECIPE_INPUT_R] = !!(pad.buttons & PAPP_BTN_R1);
    out->values[RECIPE_INPUT_MENU] = !!(pad.buttons & PAPP_BTN_HOME);
}
static void *open_file(const char *p, const char *m) { return s_fs && p && m ? s_fs->open(p, m) : nullptr; }
static int close_file(void *f) { return s_fs && f ? s_fs->close((papp_file_t *)f) : -1; }
static size_t read_file(void *p, size_t z, size_t n, void *f)
{ return s_fs && f && z ? s_fs->read((papp_file_t *)f, p, z * n) / z : 0; }
static size_t write_file(const void *p, size_t z, size_t n, void *f)
{ return s_fs && f && z ? s_fs->write((papp_file_t *)f, p, z * n) / z : 0; }
static int seek_file(void *f, long o, int w) { return s_fs && f ? s_fs->seek((papp_file_t *)f, o, w) : -1; }
static long tell_file(void *f) { return s_fs && f ? s_fs->tell((papp_file_t *)f) : -1; }
static int list_dir(const char *path, char *out, int cap)
{
    if (!s_fs || !s_fs->opendir || !s_fs->readdir || !s_fs->closedir ||
        !path || !out || cap <= 0) return -1;
    papp_dir_t *dir = s_fs->opendir(path);
    if (!dir) return -1;
    size_t used = 0;
    int count = 0;
    papp_dirent_t entry{};
    int result = 0;
    while ((result = s_fs->readdir(dir, &entry)) > 0) {
        const size_t len = strnlen(entry.name, sizeof(entry.name));
        if (len == sizeof(entry.name) || used + len + 1 > (size_t)cap) break;
        std::memcpy(out + used, entry.name, len + 1);
        used += len + 1;
        ++count;
    }
    s_fs->closedir(dir);
    return result < 0 ? -1 : count;
}
static int mkdirs(const char *path)
{
    if (!s_fs || !path || (std::strncmp(path, "/sd/", 4) && std::strncmp(path, "/usb0/", 6))) return -1;
    char p[512]; size_t n=std::strlen(path); if(n>=sizeof(p)) return -1; std::memcpy(p,path,n+1);
    for (size_t i=1; i<n; ++i) if (p[i]=='/') { p[i]=0; (void)s_fs->mkdir(p); p[i]='/'; }
    return s_fs->mkdir(p);
}
static int remove_file(const char *p) { return s_fs && p ? s_fs->remove(p) : -1; }
static int rename_file(const char *a, const char *b) { return s_fs && a && b ? s_fs->rename(a, b) : -1; }
static int stat_file(const char *p, recipe_file_stat_t *out)
{
    if (!s_fs || !s_fs->stat || !p || !out) return -1;
    std::memset(out, 0, sizeof(*out));
    papp_stat_t stat{};
    if (s_fs->stat(p, &stat) != 0) return -1;
    out->size = (uint64_t)stat.size;
    out->mtime = stat.mtime;
    out->is_dir = stat.is_dir;
    return 0;
}
static int ui_call(recipe_ui_call_fn_t cb, void *arg, uint32_t timeout) { (void)timeout; return cb ? cb(arg) : -1; }
static int64_t time_us(void) { return (int64_t)papp_time_us(); }
static void delay_ms(int ms) { if (ms > 0) papp_delay_ms((uint32_t)ms); }
static int input_l3(void)
{
    papp_gamepad_t pad{};
    return papp_exit_requested() ||
           (papp_input_gamepad(0, &pad) && (pad.buttons & PAPP_BTN_L3));
}
static void *alloc_caps(size_t n, uint32_t caps)
{
    uint32_t c = (caps & RECIPE_MEM_CAP_INTERNAL) ? PAPP_MEM_FAST : PAPP_MEM_LARGE;
    if (caps & RECIPE_MEM_CAP_DMA) c |= PAPP_MEM_DMA;
    return papp_alloc(n, c, (c & PAPP_MEM_DMA) ? 64 : 16);
}

struct ZipOut { FILE *f; uint64_t written, limit; recipe_file_progress_fn_t progress; void *context; };
static size_t zip_write(void *opaque, mz_uint64 offset, const void *data, size_t len)
{
    auto *o = (ZipOut *)opaque;
    if (!o || !o->f || offset > o->limit || len > o->limit - offset) return 0;
    if (std::fseek(o->f, (long)offset, SEEK_SET) != 0) return 0;
    size_t n = std::fwrite(data, 1, len, o->f); o->written += n;
    if (o->progress) o->progress(o->context, o->written, o->limit);
    return n;
}
static int extract_index(mz_zip_archive *z, mz_uint index, const char *destination,
                         uint32_t max_bytes, uint32_t *written,
                         recipe_file_progress_fn_t progress, void *context)
{
    mz_zip_archive_file_stat st{};
    if (!mz_zip_reader_file_stat(z, index, &st) || st.m_uncomp_size > max_bytes) return -1;
    FILE *f = std::fopen(destination, "wb"); if (!f) return -1;
    ZipOut out{f, 0, st.m_uncomp_size, progress, context};
    bool ok = mz_zip_reader_extract_to_callback(z, index, zip_write, &out, 0) != 0;
    ok = std::fflush(f) == 0 && ok;
    if (std::fclose(f) != 0) ok = false;
    if (written) *written = (uint32_t)out.written;
    if (!ok || out.written != st.m_uncomp_size) { (void)remove_file(destination); return -1; }
    return 0;
}
static int extract_named(const char *archive, const char *entry, const char *dest,
                          uint32_t max_bytes, uint32_t *written)
{
    if (!archive || !entry || !dest) return -1;
    mz_zip_archive z{}; if (!mz_zip_reader_init_file(&z, archive, 0)) return -1;
    int index = mz_zip_reader_locate_file(&z, entry, nullptr, 0);
    int rc = index >= 0 ? extract_index(&z, (mz_uint)index, dest, max_bytes, written, nullptr, nullptr) : -1;
    (void)mz_zip_reader_end(&z); return rc;
}
static bool extension_match(const char *name, const char *exts)
{
    const char *dot = std::strrchr(name, '.'); if (!dot) return false;
    char ext[24]; size_t n = 0; while (dot[n] && n + 1 < sizeof(ext)) { ext[n] = (char)std::tolower((unsigned char)dot[n]); ++n; } ext[n] = 0;
    const char *p = exts;
    while (p && *p) { const char *end = std::strchr(p, '|'); size_t len = end ? (size_t)(end-p) : std::strlen(p); if (len == n && !std::strncmp(ext, p, n)) return true; p = end ? end + 1 : nullptr; }
    return false;
}
static int extract_first(const char *archive, const char *exts, const char *dir, const char *stem,
                         char *out, size_t out_cap, recipe_file_progress_fn_t progress, void *context)
{
    if (!archive || !exts || !dir || !stem || !out || !out_cap) return -1;
    mz_zip_archive z{}; if (!mz_zip_reader_init_file(&z, archive, 0)) return -1;
    int result = -1;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&z); ++i) {
        mz_zip_archive_file_stat st{}; if (!mz_zip_reader_file_stat(&z, i, &st) || st.m_is_directory) continue;
        char name[512]; if (!mz_zip_reader_get_filename(&z, i, name, sizeof(name)) || !extension_match(name, exts)) continue;
        const char *dot = std::strrchr(name, '.'); if (!dot) continue;
        char lower[24]; size_t n = 0; while (dot[n] && n + 1 < sizeof(lower)) { lower[n] = (char)std::tolower((unsigned char)dot[n]); ++n; } lower[n] = 0;
        int count = std::snprintf(out, out_cap, "%s/%s%s", dir, stem, lower);
        if (count < 0 || (size_t)count >= out_cap) break;
        uint32_t bytes = 0; result = extract_index(&z, i, out, 0xffffffffu, &bytes, progress, context);
        if (result != 0) out[0] = 0;
        break;
    }
    (void)mz_zip_reader_end(&z); return result;
}
static int zip_first(const char *a, const char *e, const char *d, const char *s, char *o, size_t n)
{ return extract_first(a,e,d,s,o,n,nullptr,nullptr); }
static int zip_first_progress(const char *a,const char *e,const char *d,const char *s,char *o,size_t n,recipe_file_progress_fn_t cb,void *ctx)
{ return extract_first(a,e,d,s,o,n,cb,ctx); }
static papp_thread_t *s_download_thread;
static void set_download_error(const char *message)
{
    s_progress = {3, 0, 0, -1, ""};
    if (message) std::strncpy(s_progress.status, message, sizeof(s_progress.status) - 1);
}
static void reap_download(void)
{
    if (!s_download_thread || s_progress.state == 1) return;
    int code = 0;
    if (papp_thread_join(s_download_thread, 0, &code)) s_download_thread = nullptr;
}
static int install_status(recipe_install_progress_t *out) { if (!out) return -1; reap_download(); *out = s_progress; return 0; }
struct DownloadJob { char url[768]; char dest[512]; };
static int download_worker(void *opaque)
{
    DownloadJob *job = (DownloadJob *)opaque;
    papp_http_req_t req{}; req.url = job->url; req.timeout_ms = 30000; req.max_redirects = 5;
    int status = 0; papp_http_t *h = s_net->http_open(&req, &status);
    if (!h || status < 200 || status >= 300) { if (h) s_net->http_close(h); s_progress.state=3; s_progress.result=-1; std::strncpy(s_progress.status,"Download request failed",sizeof(s_progress.status)-1); papp_free(job); return -1; }
    long total = s_net->http_length ? s_net->http_length(h) : -1;
    papp_file_t *f = s_fs->open(job->dest, "wb"); if (!f) { s_net->http_close(h); s_progress.state=3; s_progress.result=-1; std::strncpy(s_progress.status,"Cannot create archive file",sizeof(s_progress.status)-1); papp_free(job); return -1; }
    s_progress.total = total > 0 ? (uint32_t)std::min<long>(total,0xffffffffL) : 0;
    char buf[8192]; int n; bool ok = true;
    while ((n = s_net->http_read(h, buf, sizeof(buf))) > 0) {
        if (s_fs->write(f, buf, (size_t)n) != (size_t)n) { ok = false; break; }
        s_progress.done += (uint32_t)n;
        if (papp_exit_requested()) { ok = false; break; }
    }
    if (n < 0) ok = false;
    if (s_fs->close(f) != 0) ok = false;
    s_net->http_close(h);
    if (!ok) { (void)s_fs->remove(job->dest); s_progress.state = 3; s_progress.result = -1; std::strncpy(s_progress.status,"Download failed",sizeof(s_progress.status)-1); papp_free(job); return -1; }
    s_progress.state = 2; s_progress.result = 0; std::strncpy(s_progress.status,"Download complete",sizeof(s_progress.status)-1); papp_free(job); return 0;
}
static int download_archive(const char *url, const char *dest)
{
    if (!url || !dest) { set_download_error("Invalid download request"); return -1; }
    if (!s_net || !s_net->http_open) {
        set_download_error("This launcher does not provide HTTP downloads");
        return -1;
    }
    reap_download();
    if (s_progress.state == 1) { set_download_error("A download is already running"); return -1; }
    DownloadJob *job=(DownloadJob *)papp_alloc(sizeof(*job),PAPP_MEM_LARGE,16);
    if (!job) { set_download_error("Not enough memory to start the download"); return -1; }
    if (std::strlen(url)>=sizeof(job->url) || std::strlen(dest)>=sizeof(job->dest)) {
        papp_free(job); set_download_error("Download URL or path is too long"); return -1;
    }
    std::strcpy(job->url,url); std::strcpy(job->dest,dest);
    s_progress={1,0,0,0,"Downloading archive"};
    const papp_thread_cfg_t cfg={.name="recipe_dl",.stack_size=24 * 1024,.prio=PAPP_PRIO_NORMAL,.core=-1};
    s_download_thread=papp_thread_create(download_worker,job,&cfg);
    if (!s_download_thread) {
        papp_free(job);
        set_download_error("Could not start the download task (thread service or memory unavailable)");
        return -1;
    }
    return 0;
}
static int app_arg(char *out, int cap)
{
    if (!out || cap <= 0) return 0;
    out[0] = 0;
    extern int papp_native_argc; extern char **papp_native_argv;
    if (papp_native_argc < 2 || !papp_native_argv || !papp_native_argv[1]) return 0;
    const size_t length = std::strlen(papp_native_argv[1]);
    const size_t copied = std::min(length, (size_t)cap - 1);
    std::memcpy(out, papp_native_argv[1], copied);
    out[copied] = 0;
    return (int)copied;
}
static int log_printf(const char *fmt, ...)
{
    char b[256]; va_list ap; va_start(ap, fmt); int n = std::vsnprintf(b,sizeof(b),fmt,ap); va_end(ap);
    if (n > 0) papp_log("%s", b);
    return n;
}

extern "C" int main(int argc, char **argv)
{
    extern int papp_native_argc; extern char **papp_native_argv;
    s_fs = papp_fs(); s_net = papp_net();
    char *resolved_argv[3] = {nullptr, nullptr, nullptr};
    if (!resolve_recipe_argument(argc, argv, resolved_argv)) return 0;
    if (resolved_argv[1]) { argc = 2; argv = resolved_argv; }
    papp_native_argc = argc; papp_native_argv = argv;
    papp_disp_info_t di{}; if (papp_disp_info(&di) && di.width >= 320 && di.height >= 240) { s_width = di.width; s_height = di.height; }
    const papp_surface_cfg_t cfg = { .width=(uint16_t)s_width, .height=(uint16_t)s_height, .format=PAPP_PIXFMT_RGB565, .scale=PAPP_SCALE_FIT_ASPECT, .buffers=1 };
    s_surface = papp_disp_surface_create(&cfg);
    if (!s_fs || !s_surface) { papp_ui_message("Recipe Installer","PAPP2 filesystem or display service is unavailable."); return -1; }
    recipe_services_t svc{};
    svc.abi_version=RECIPE_SERVICES_VERSION; svc.display_set_canvas=set_canvas; svc.display_write_frame_custom=present;
    svc.input_gamepad_read=read_gamepad; svc.file_open=open_file; svc.file_close=close_file; svc.file_read=read_file; svc.file_write=write_file;
    svc.file_seek=seek_file; svc.file_tell=tell_file; svc.file_list_dir=list_dir; svc.file_mkdir=mkdirs; svc.file_remove=remove_file;
    svc.file_rename=rename_file; svc.file_stat=stat_file; svc.file_zip_extract_first=zip_first; svc.file_zip_extract_first_progress=zip_first_progress;
    svc.file_zip_extract_named=extract_named; svc.ui_call_sync=ui_call; svc.store_install_status=install_status; svc.archive_download_start=download_archive;
    svc.mem_alloc=[](size_t n)->void*{return papp_alloc(n,PAPP_MEM_LARGE,16);}; svc.mem_caps_alloc=alloc_caps; svc.mem_free=papp_free;
    svc.delay_ms=delay_ms; svc.get_time_us=time_us; svc.touch_read=read_touch; svc.input_l3_read=input_l3; svc.display_get_size=get_display_size;
    svc.app_get_arg=app_arg; svc.log_printf=log_printf;
    int result=recipe_ui_run(&svc);
    papp_disp_surface_destroy(s_surface); s_surface=nullptr;
    return result;
}

int papp_native_argc;
char **papp_native_argv;
