/*
 * App Manager + .papp v2 loader.
 *
 * Load:  header → SLOW image (PSRAM, 64 KB pages) + FAST image (executable
 *        internal SRAM, or PSRAM after SLOW if it doesn't fit) → CRC →
 *        relocations → imports → D-cache writeback → executable MMU alias →
 *        I-cache invalidate.
 * Run:   dedicated task (internal or PSRAM stack per manifest).
 * Exit:  app returns (or a thread calls exit) → App Manager stops the main
 *        task and every app thread, frees every tracked resource, unmaps,
 *        reports via exit_cb.
 *
 * The executable alias is the mechanism proven in RetroESP32_P4
 * (psram_app_loader.c); what is new is that the image is relocated to
 * wherever the alias lands instead of assuming 0x4A000000.
 */
#include "lx_app.h"
#include "lx_services.h"
#include "lx_common.h"
#include "papp_abi.h"
#include "lx_usbdisk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>

#include "esp_log.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_mmu_map.h"
#include "esp_cache.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

static const char *TAG = "lx_app";

#define MMU_PAGE_SIZE       0x10000
#define CACHE_LINE          64
#define ALIGN_UP(x, a)      (((x) + (a) - 1) & ~((a) - 1))
#define DEFAULT_STACK       (16 * 1024)
#define MAX_INTERNAL_STACK  (32 * 1024)
#define MAX_IMAGE_SIZE      (24 * 1024 * 1024)
#define APP_TASK_PRIO       5
#define APP_TASK_CORE       0

typedef struct {
    char            path[128];
    papp2_header_t  hdr;
    uint8_t        *buf;          /* data-side view of the image  */
    size_t          alloc;
    void           *exec;         /* executable alias             */
    uint8_t        *fast_buf;     /* FAST region, data-side view  */
    uint8_t        *fast_exec;    /* FAST region, runtime address */
    uint8_t        *fast_sram;    /* internal SRAM block (or NULL: FAST lives in PSRAM) */
    void           *test_pad;     /* CONFIG_LX_APP_TEST_BASE_SHIFT_PAGES mapping */
    void           *test_pad_buf;
    StaticTask_t   *tcb;
    StackType_t    *stack;
    TaskHandle_t    task;
    int             argc;
    char          **argv;         /* one block: pointers + strings */
} app_t;

typedef size_t (*image_read_fn_t)(void *ctx, void *dst, size_t bytes);
typedef struct {
    image_read_fn_t read;
    void *ctx;
} image_source_t;

static size_t image_read_file(void *ctx, void *dst, size_t bytes)
{
    return fread(dst, 1, bytes, (FILE *)ctx);
}

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t offset;
} memory_image_t;

static size_t image_read_memory(void *ctx, void *dst, size_t bytes)
{
    memory_image_t *m = ctx;
    size_t available = m->offset < m->size ? m->size - m->offset : 0;
    size_t count = bytes < available ? bytes : available;
    if (count) memcpy(dst, m->data + m->offset, count);
    m->offset += count;
    return count;
}

typedef enum { MSG_EXITED, MSG_STOP } msg_type_t;
typedef struct { msg_type_t type; int code; uint32_t grace_ms; uint32_t run; } msg_t;

static app_t                    *s_app;
static volatile lx_app_state_t   s_state;
static QueueHandle_t             s_queue;
static lx_app_exit_cb_t          s_exit_cb;
static volatile bool              s_relaunching;  /* between teardown and the relaunch */
/* A Store launch from PSRAM (lx_app_launch_memory): the verified download is kept for the
 * app's run, so PAPP_EXIT_RELAUNCH starts the same build again instead of reading the card
 * (where the app may be missing, or an older copy). Freed when the app is done. */
static void                      *s_mem_image;
static size_t                     s_mem_len;
static bool                       s_keep_mem;     /* teardown before a relaunch keeps it */
static char                      s_cur_path[128];
static volatile uint32_t         s_run;          /* tags MSG_EXITED so a late one can't end the next run */
static char                      s_handoff_path[128];
static EXT_RAM_BSS_ATTR char     s_handoff_arg[256];
static char                      s_store_request_id[32];
static bool                      s_handoff_pending;
static char                      s_handoff_error[192]; /* a hand-off target that failed to start, for home */
static portMUX_TYPE              s_handoff_mux = portMUX_INITIALIZER_UNLOCKED;

/* Survives a panic reboot so the next boot can say which app crashed and where. */
#define CRASH_MAGIC 0xC0DEDEAEu   /* changed with the record's layout */
typedef struct { uint32_t magic; lx_app_crash_ctx_t ctx; } crash_rec_t;
static __NOINIT_ATTR crash_rec_t s_crash_rec;
static lx_app_crash_ctx_t s_last_crash;
static bool s_has_last_crash;

/* ── Loading ────────────────────────────────────────────────────────────── */

static esp_err_t fail(char *err, size_t len, esp_err_t code, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, len, fmt, ap);
    va_end(ap);
    ESP_LOGE(TAG, "%s", err);
    return code;
}

static inline uint32_t rd32(const uint8_t *p)  { uint32_t v; memcpy(&v, p, 4); return v; }
static inline void     wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

/* Cross-region auipc deltas, so PCREL_LO12 records can find their HI part
 * (the packer emits each HI right before its LOs). */
#define PCREL_RING 32
typedef struct {
    struct { uint32_t key, delta; } e[PCREL_RING];
    uint32_t pos;
} pcrel_ring_t;

static esp_err_t apply_relocs(app_t *a, const papp2_reloc_t *r, uint32_t n, pcrel_ring_t *ring,
                              char *err, size_t err_len)
{
    const papp2_header_t *h = &a->hdr;
    const uint32_t base = (uint32_t)(uintptr_t)a->exec;
    const uint32_t fast_base = (uint32_t)(uintptr_t)a->fast_exec;

    for (uint32_t i = 0; i < n; i++) {
        uint32_t off = PAPP2_RELOC_OFF(&r[i]);
        uint32_t type = PAPP2_RELOC_TYPE(&r[i]);
        bool site_fast = r[i].off_type & PAPP2_RELOC_SITE_FAST;
        uint32_t val = r[i].value & ~PAPP2_RELOC_VAL_FAST;
        bool val_fast = r[i].value & PAPP2_RELOC_VAL_FAST;
        if (off + 4 > (site_fast ? h->fast_image_size : h->image_size) ||
            (type <= PAPP2_R_PCREL_HI20 &&
             val > (val_fast ? h->fast_image_size + h->fast_bss_size : h->image_size + h->bss_size)))
            return fail(err, err_len, ESP_ERR_INVALID_SIZE, "reloc %lu out of range", (unsigned long)i);

        uint8_t *site = (site_fast ? a->fast_buf : a->buf) + off;
        uint32_t pc = (site_fast ? fast_base : base) + off;
        uint32_t v = (val_fast ? fast_base : base) + val;
        uint32_t insn = rd32(site);

        switch (type) {
        case PAPP2_R_PCREL_HI20:
            v -= pc;
            ring->e[ring->pos % PCREL_RING].key = off | (site_fast ? PAPP2_RELOC_VAL_FAST : 0);
            ring->e[ring->pos++ % PCREL_RING].delta = v;
            type = PAPP2_R_HI20;
            break;
        case PAPP2_R_PCREL_LO12_I:
        case PAPP2_R_PCREL_LO12_S: {
            uint32_t k = 0;
            while (k < PCREL_RING && ring->e[k].key != r[i].value) k++;
            if (k == PCREL_RING)
                return fail(err, err_len, ESP_ERR_INVALID_ARG, "reloc %lu: low part without its auipc",
                            (unsigned long)i);
            v = ring->e[k].delta;
            type = type == PAPP2_R_PCREL_LO12_I ? PAPP2_R_LO12_I : PAPP2_R_LO12_S;
            break;
        }
        case PAPP2_R_DIFF32: {
            uint32_t shift = (fast_base - PAPP2_FAST_LINK_BASE) - base;   /* FAST moved this much more */
            wr32(site, insn + (r[i].value == 1 ? shift : -shift));
            continue;
        }
        }

        uint32_t lo = v & 0xFFF;
        switch (type) {
        case PAPP2_R_ABS32:
            insn = v;
            break;
        case PAPP2_R_HI20:
            insn = (insn & 0xFFF) | ((v + 0x800) & 0xFFFFF000u);
            break;
        case PAPP2_R_LO12_I:
            insn = (insn & 0x000FFFFFu) | (lo << 20);
            break;
        case PAPP2_R_LO12_S:
            insn = (insn & 0x01FFF07Fu) | ((lo >> 5) << 25) | ((lo & 0x1F) << 7);
            break;
        default:
            return fail(err, err_len, ESP_ERR_NOT_SUPPORTED, "unknown reloc type %lu", (unsigned long)type);
        }
        wr32(site, insn);
    }
    return ESP_OK;
}

static esp_err_t resolve_imports(app_t *a, char *err, size_t err_len)
{
    const papp2_header_t *h = &a->hdr;
    if (h->imports_count == 0) return ESP_OK;
    if ((h->imports_off & 3) ||
        h->imports_off + h->imports_count * sizeof(papp_import_t) > h->image_size)
        return fail(err, err_len, ESP_ERR_INVALID_SIZE, "bad import table");

    papp_import_t *imp = (papp_import_t *)(a->buf + h->imports_off);
    for (uint32_t i = 0; i < h->imports_count; i++) {
        const papp_iface_hdr_t *iface = lx_svc_find(imp[i].id, imp[i].min_version);
        if (!iface && !(imp[i].flags & PAPP_IMPORT_OPTIONAL)) {
            char id[5];
            memcpy(id, &imp[i].id, 4);
            id[4] = 0;
            return fail(err, err_len, ESP_ERR_NOT_SUPPORTED,
                        "app requires interface '%s' v%u, not provided by this launcher",
                        id, imp[i].min_version);
        }
        imp[i].iface = iface;
    }
    return ESP_OK;
}

static void app_free(app_t *a)
{
    if (!a) return;
    if (a->exec)  esp_mmu_unmap(a->exec);
    if (a->test_pad) esp_mmu_unmap(a->test_pad);
    if (a->test_pad_buf) heap_caps_free(a->test_pad_buf);
    if (a->buf)   heap_caps_free(a->buf);
    if (a->fast_sram) heap_caps_free(a->fast_sram);
    if (a->stack) heap_caps_free(a->stack);
    if (a->tcb)   heap_caps_free(a->tcb);
    free(a->argv);
    free(a);
}

static esp_err_t load_image(app_t *a, image_source_t *source, char *err, size_t err_len)
{
    papp2_header_t *h = &a->hdr;

    if (source->read(source->ctx, h, sizeof(*h)) != sizeof(*h))
        return fail(err, err_len, ESP_ERR_INVALID_SIZE, "file too short");
    if (h->magic != PAPP2_MAGIC)
        return fail(err, err_len, ESP_ERR_INVALID_ARG, "not a PAPP v2 image (magic %08lx)",
                    (unsigned long)h->magic);
    if (h->fmt_version != PAPP2_FMT_VERSION || h->header_size != PAPP2_HEADER_SIZE)
        return fail(err, err_len, ESP_ERR_INVALID_VERSION, "unsupported format version %u",
                    h->fmt_version);
    if (h->image_size == 0 || h->image_size + h->bss_size > MAX_IMAGE_SIZE ||
        h->entry_off >= h->image_size || h->fast_image_size + h->fast_bss_size > MAX_IMAGE_SIZE ||
        (h->fast_image_size | h->fast_bss_size) & 3)
        return fail(err, err_len, ESP_ERR_INVALID_SIZE, "bad image sizes");

    /* FAST region: executable internal SRAM if it fits the per-app budget,
     * otherwise right after SLOW in the same PSRAM block (correct, slower). */
    size_t fast_total = ALIGN_UP(h->fast_image_size + h->fast_bss_size, CACHE_LINE);
    size_t slow_total = ALIGN_UP(h->image_size + h->bss_size, CACHE_LINE);
    if (fast_total && fast_total <= CONFIG_LX_APP_FAST_MAX_KB * 1024u)
        a->fast_sram = heap_caps_aligned_alloc(CACHE_LINE, fast_total,
                                               MALLOC_CAP_EXEC | MALLOC_CAP_INTERNAL);   /* not 8BIT: heap refuses EXEC+8BIT */
    if (fast_total && !a->fast_sram)
        ESP_LOGW(TAG, "FAST region (%u B) goes to PSRAM: %s", (unsigned)fast_total,
                 fast_total > CONFIG_LX_APP_FAST_MAX_KB * 1024u ? "over CONFIG_LX_APP_FAST_MAX_KB"
                                                                : "no executable internal SRAM free");

    a->alloc = ALIGN_UP(slow_total + (a->fast_sram ? 0 : fast_total), MMU_PAGE_SIZE);
    a->buf = heap_caps_aligned_alloc(MMU_PAGE_SIZE, a->alloc, MALLOC_CAP_SPIRAM);
    if (!a->buf)
        return fail(err, err_len, ESP_ERR_NO_MEM, "no PSRAM for %u byte image", (unsigned)a->alloc);
    a->fast_buf = a->fast_sram ? a->fast_sram : a->buf + slow_total;

    int64_t t0 = esp_timer_get_time();
    if (source->read(source->ctx, a->buf, h->image_size) != h->image_size ||
        source->read(source->ctx, a->fast_buf, h->fast_image_size) != h->fast_image_size)
        return fail(err, err_len, ESP_ERR_INVALID_SIZE, "short read on image");
    memset(a->buf + h->image_size, 0, slow_total - h->image_size);
    if (fast_total) memset(a->fast_buf + h->fast_image_size, 0, fast_total - h->fast_image_size);
    if (!a->fast_sram) memset(a->buf + slow_total + fast_total, 0, a->alloc - slow_total - fast_total);
    int64_t t1 = esp_timer_get_time();

    if (lx_crc32(lx_crc32(0, a->buf, h->image_size), a->fast_buf, h->fast_image_size) != h->image_crc32)
        return fail(err, err_len, ESP_ERR_INVALID_CRC, "image CRC mismatch (corrupt file?)");

    /* Relocations stream from the file in fixed-size batches; they need the
     * runtime base, so map the executable alias first. */
    esp_paddr_t paddr = 0;
    mmu_target_t target = MMU_TARGET_PSRAM0;
    esp_err_t e = esp_mmu_vaddr_to_paddr(a->buf, &paddr, &target);
    if (e != ESP_OK) return fail(err, err_len, e, "vaddr_to_paddr failed");
#if CONFIG_LX_APP_TEST_BASE_SHIFT_PAGES > 0
    /* Occupy virtual space first so the exec alias lands at a different base */
    {
        size_t pad = CONFIG_LX_APP_TEST_BASE_SHIFT_PAGES * MMU_PAGE_SIZE;
        a->test_pad_buf = heap_caps_aligned_alloc(MMU_PAGE_SIZE, pad, MALLOC_CAP_SPIRAM);
        esp_paddr_t pad_paddr;
        if (a->test_pad_buf && esp_mmu_vaddr_to_paddr(a->test_pad_buf, &pad_paddr, &target) == ESP_OK)
            esp_mmu_map(pad_paddr, pad, MMU_TARGET_PSRAM0, MMU_MEM_CAP_READ | MMU_MEM_CAP_32BIT,
                        ESP_MMU_MMAP_FLAG_PADDR_SHARED, &a->test_pad);
    }
#endif
    e = esp_mmu_map(paddr, a->alloc, MMU_TARGET_PSRAM0,
                    MMU_MEM_CAP_EXEC | MMU_MEM_CAP_READ | MMU_MEM_CAP_32BIT,
                    ESP_MMU_MMAP_FLAG_PADDR_SHARED, &a->exec);
    if (e != ESP_OK) {
        a->exec = NULL;
        return fail(err, err_len, e, "esp_mmu_map(exec) failed: %s", esp_err_to_name(e));
    }
    a->fast_exec = a->fast_sram ? a->fast_sram : (uint8_t *)a->exec + slow_total;

    enum { BATCH = 512 };
    pcrel_ring_t ring;
    memset(&ring, 0xFF, sizeof(ring));      /* no valid key is all ones */
    ring.pos = 0;
    papp2_reloc_t *batch = malloc(BATCH * sizeof(papp2_reloc_t));
    if (!batch) return fail(err, err_len, ESP_ERR_NO_MEM, "no memory for relocations");
    uint32_t crc = 0;
    for (uint32_t done = 0; done < h->relocs_count;) {
        uint32_t n = h->relocs_count - done;
        if (n > BATCH) n = BATCH;
        if (source->read(source->ctx, batch, n * sizeof(papp2_reloc_t)) != n * sizeof(papp2_reloc_t)) {
            free(batch);
            return fail(err, err_len, ESP_ERR_INVALID_SIZE, "short read on relocations");
        }
        crc = lx_crc32(crc, batch, n * sizeof(papp2_reloc_t));
        e = apply_relocs(a, batch, n, &ring, err, err_len);
        if (e != ESP_OK) { free(batch); return e; }
        done += n;
    }
    free(batch);
    if (crc != h->relocs_crc32)
        return fail(err, err_len, ESP_ERR_INVALID_CRC, "relocation CRC mismatch");

    e = resolve_imports(a, err, err_len);
    if (e != ESP_OK) return e;

    esp_cache_msync(a->buf, a->alloc, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
    esp_cache_msync(a->exec, a->alloc, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST);
    if (a->fast_sram) {
        /* Internal SRAM is reached through the L1 caches too: write the data
         * side back, drop stale instruction lines (both cores) */
        esp_cache_msync(a->fast_sram, fast_total, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA);
        esp_cache_msync(a->fast_sram, fast_total, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST);
        __asm__ volatile("fence.i" ::: "memory");
    }
    int64_t t2 = esp_timer_get_time();

    ESP_LOGI(TAG, "loaded %s: image=%lu bss=%lu relocs=%lu imports=%lu exec=%p (read %lld ms, fixup %lld ms)",
             a->path, (unsigned long)h->image_size, (unsigned long)h->bss_size,
             (unsigned long)h->relocs_count, (unsigned long)h->imports_count, a->exec,
             (t1 - t0) / 1000, (t2 - t1) / 1000);
    if (fast_total)
        ESP_LOGI(TAG, "FAST region: %lu + bss %lu B at %p (%s)", (unsigned long)h->fast_image_size,
                 (unsigned long)h->fast_bss_size, a->fast_exec, a->fast_sram ? "internal SRAM" : "PSRAM");
    return ESP_OK;
}

static const papp_manifest_t *app_manifest(const app_t *a)
{
    const papp2_header_t *h = &a->hdr;
    if (h->manifest_off == 0 || (h->manifest_off & 3) ||
        h->manifest_off + sizeof(papp_manifest_t) > h->image_size)
        return NULL;
    const papp_manifest_t *m = (const papp_manifest_t *)(a->buf + h->manifest_off);
    return m->magic == PAPP_MANIFEST_MAGIC ? m : NULL;
}

/* ── Modules (codec modules from the SD card, lx_svc_codec.c) ───────────── */

/* A module is loaded like an app image, into the launcher's memory, but runs on the app's threads. Loading
 * maps memory (esp_mmu_map, which turns the caches off for a moment): it runs on a helper task with an
 * internal stack, as app threads may have PSRAM stacks. */
typedef struct {
    const char *path;
    app_t *a;
    char *err;
    size_t err_len;
    esp_err_t e;
    SemaphoreHandle_t done;
} module_job_t;

static void module_load_task(void *p)
{
    module_job_t *j = p;
    j->e = ESP_ERR_NO_MEM;
    app_t *a = calloc(1, sizeof(*a));
    if (a) {
        strlcpy(a->path, j->path, sizeof(a->path));
        FILE *f = fopen(j->path, "rb");
        if (!f) j->e = fail(j->err, j->err_len, ESP_ERR_NOT_FOUND, "cannot open %s", j->path);
        else {
            void *iobuf = lx_file_fast_io(f);
            image_source_t source = { image_read_file, f };
            j->e = load_image(a, &source, j->err, j->err_len);
            fclose(f);
            heap_caps_free(iobuf);
        }
        if (j->e != ESP_OK) { app_free(a); a = NULL; }
    } else fail(j->err, j->err_len, ESP_ERR_NO_MEM, "out of memory");
    j->a = a;
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

static void module_free_task(void *p)
{
    module_job_t *j = p;
    app_free(j->a);
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

static bool module_job(TaskFunction_t fn, module_job_t *j)
{
    j->done = xSemaphoreCreateBinary();
    bool ok = j->done && xTaskCreate(fn, "lx_module", 8192, j, uxTaskPriorityGet(NULL), NULL) == pdPASS;
    if (ok) xSemaphoreTake(j->done, portMAX_DELAY);
    if (j->done) vSemaphoreDelete(j->done);
    return ok;
}

esp_err_t lx_module_load(const char *path, lx_module_t **out, papp_start_fn_t *entry, char *err, size_t err_len)
{
    module_job_t j = { .path = path, .err = err, .err_len = err_len };
    if (!module_job(module_load_task, &j))
        return fail(err, err_len, ESP_ERR_NO_MEM, "no memory for the loading task");
    if (j.e != ESP_OK) return j.e;
    *out = (lx_module_t *)j.a;
    *entry = (papp_start_fn_t)((uint8_t *)j.a->exec + j.a->hdr.entry_off);
    return ESP_OK;
}

void lx_module_unload(lx_module_t *m)
{
    if (!m) return;
    module_job_t j = { .a = (app_t *)m };
    if (!module_job(module_free_task, &j)) app_free(j.a);     /* (no memory for a task: unmap from here) */
}

/* ── Running ────────────────────────────────────────────────────────────── */

static void app_task(void *arg)
{
    app_t *a = arg;
    papp_start_fn_t start = (papp_start_fn_t)((uint8_t *)a->exec + a->hdr.entry_off);
    /* Register before any app code runs: a launcher task on this core with a
     * lower priority is preempted inside xTaskCreate, before it could do so */
    lx_thrd_begin_run(xTaskGetCurrentTaskHandle());
    lx_app_post_exit(start(a->argc, a->argv));
    for (;;) vTaskSuspend(NULL);    /* the App Manager deletes us (and may resume us meanwhile) */
}

void lx_app_post_exit(int code)
{
    msg_t m = { .type = MSG_EXITED, .code = code, .run = s_run };
    xQueueSend(s_queue, &m, portMAX_DELAY);
}

static char **build_argv(const char *path, int argc, const char *const *argv, int *out_argc)
{
    size_t bytes = (argc + 2) * sizeof(char *) + strlen(path) + 1;
    for (int i = 0; i < argc; i++) bytes += strlen(argv[i]) + 1;
    char **v = malloc(bytes);
    if (!v) return NULL;
    char *s = (char *)(v + argc + 2);
    v[0] = s; strcpy(s, path); s += strlen(path) + 1;
    for (int i = 0; i < argc; i++) {
        v[i + 1] = s; strcpy(s, argv[i]); s += strlen(argv[i]) + 1;
    }
    v[argc + 1] = NULL;
    *out_argc = argc + 1;
    return v;
}

/* The task watchdog's idle-task check is off while an app runs: an app may keep a core busy for good
 * (a game drawing as fast as it can, PAPP_IRQ_AWAKE's spinner). Left on, it fired every 5 s and printed
 * its warning and both cores' backtraces to the 115200 baud UART from its ISR: ~100 ms with interrupts off
 * on both cores, a 100 ms hold of the app every 5 s (Space Karting's ESP-NOW race on the v3.2 7" and Tab5). */
static void watch_idle(bool on)
{
#if CONFIG_ESP_TASK_WDT_INIT
    uint32_t mask = 0;
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
    mask |= 1u << 0;
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
    mask |= 1u << 1;
#endif
    const esp_task_wdt_config_t c = {
        .timeout_ms = CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000,
        .idle_core_mask = on ? mask : 0,
#if CONFIG_ESP_TASK_WDT_PANIC
        .trigger_panic = true,
#endif
    };
    esp_err_t e = esp_task_wdt_reconfigure(&c);
    if (e != ESP_OK) ESP_LOGW(TAG, "task watchdog: %s", esp_err_to_name(e));
#else
    (void)on;
#endif
}

static esp_err_t start_loaded_app(app_t *a, const char *path, int argc, const char *const *argv,
                                  char *err, size_t err_len)
{
    const papp_manifest_t *mf = app_manifest(a);
    uint32_t stack = (mf && mf->main_stack) ? mf->main_stack : DEFAULT_STACK;
    bool psram_stack = stack > MAX_INTERNAL_STACK || (mf && (mf->flags & PAPP_MF_STACK_PSRAM));
    if (mf) ESP_LOGI(TAG, "app '%s' (%s) v%s, stack %lu (%s)", mf->name, mf->id, mf->version,
                     (unsigned long)stack, psram_stack ? "PSRAM" : "internal");

    a->argv = build_argv(path, argc, argv, &a->argc);
    a->stack = heap_caps_malloc(stack, psram_stack ? MALLOC_CAP_SPIRAM : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    a->tcb = heap_caps_calloc(1, sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!a->argv || !a->stack || !a->tcb) {
        app_free(a);
        return fail(err, err_len, ESP_ERR_NO_MEM, "no memory for app stack (%lu bytes)", (unsigned long)stack);
    }

    lx_svc_begin_run();
    s_run++;
    snprintf(s_cur_path, sizeof(s_cur_path), "%s", a->path);
    s_app = a;
    s_state = LX_APP_RUNNING;

    s_crash_rec.magic = 0;      /* valid again once complete */
    strlcpy(s_crash_rec.ctx.path, a->path, sizeof(s_crash_rec.ctx.path));
    s_crash_rec.ctx.exec_base = (uint32_t)(uintptr_t)a->exec;
    s_crash_rec.ctx.image_size = a->hdr.image_size + a->hdr.bss_size;
    s_crash_rec.ctx.fast_base = (uint32_t)(uintptr_t)a->fast_exec;
    s_crash_rec.ctx.fast_size = a->hdr.fast_image_size + a->hdr.fast_bss_size;
    s_crash_rec.ctx.launch_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_crash_rec.ctx.launch_dma = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    s_crash_rec.ctx.launch_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    s_crash_rec.magic = CRASH_MAGIC;

    watch_idle(false);
    a->task = xTaskCreateStaticPinnedToCore(app_task, "papp_main", stack / sizeof(StackType_t),
                                            a, APP_TASK_PRIO, a->stack, a->tcb, APP_TASK_CORE);
    return ESP_OK;
}

esp_err_t lx_app_launch(const char *path, int argc, const char *const *argv,
                        char *err, size_t err_len)
{
    if (s_state != LX_APP_IDLE)
        return fail(err, err_len, ESP_ERR_INVALID_STATE, "an app is already running");
    heap_caps_free(s_mem_image);                      /* a card app: no PSRAM build to keep */
    s_mem_image = NULL;
    lx_lpram_sweep();
    app_t *a = calloc(1, sizeof(*a));
    if (!a) return fail(err, err_len, ESP_ERR_NO_MEM, "out of memory");
    strlcpy(a->path, path, sizeof(a->path));
    FILE *f = fopen(path, "rb");
    if (!f) { free(a); return fail(err, err_len, ESP_ERR_NOT_FOUND, "cannot open %s", path); }
    void *iobuf = lx_file_fast_io(f);
    image_source_t source = { image_read_file, f };
    esp_err_t e = load_image(a, &source, err, err_len);
    fclose(f);
    heap_caps_free(iobuf);
    if (e != ESP_OK) { app_free(a); return e; }
    return start_loaded_app(a, path, argc, argv, err, err_len);
}

esp_err_t lx_app_launch_memory(const char *path, void *image, size_t image_len,
                               int argc, const char *const *argv,
                               char *err, size_t err_len)
{
    if (!image) return fail(err, err_len, ESP_ERR_INVALID_ARG, "no downloaded app image");
    if (s_state != LX_APP_IDLE) {
        if (image != s_mem_image) heap_caps_free(image);
        return fail(err, err_len, ESP_ERR_INVALID_STATE, "an app is already running");
    }
    if (image != s_mem_image) {                       /* a new download: it is kept for the run */
        heap_caps_free(s_mem_image);
        s_mem_image = image;
        s_mem_len = image_len;
    }
    lx_lpram_sweep();
    app_t *a = calloc(1, sizeof(*a));
    if (!a) {
        heap_caps_free(s_mem_image);
        s_mem_image = NULL;
        return fail(err, err_len, ESP_ERR_NO_MEM, "out of memory");
    }
    strlcpy(a->path, path, sizeof(a->path));
    memory_image_t memory = { .data = image, .size = image_len, .offset = 0 };
    image_source_t source = { image_read_memory, &memory };
    esp_err_t e = load_image(a, &source, err, err_len);
    bool complete = memory.offset == image_len;
    if (e == ESP_OK && !complete)
        e = fail(err, err_len, ESP_ERR_INVALID_SIZE, "unexpected data after the PAPP2 image");
    if (e != ESP_OK) {
        app_free(a);
        heap_caps_free(s_mem_image);
        s_mem_image = NULL;
        return e;
    }
    ESP_LOGI(TAG, "loaded %s directly from PSRAM download (%u bytes)", path, (unsigned)image_len);
    return start_loaded_app(a, path, argc, argv, err, err_len);
}

bool lx_app_fast_sram(uintptr_t *base, size_t *size)
{
    app_t *a = s_app;
    if (!a || !a->fast_sram) return false;
    *base = (uintptr_t)a->fast_sram;
    *size = ALIGN_UP(a->hdr.fast_image_size + a->hdr.fast_bss_size, CACHE_LINE);
    return true;
}

/* ── Teardown (App Manager task) ────────────────────────────────────────── */

/* Delete the app's tasks (main + threads), but never while one of them is
 * inside a service call (it might hold the heap or VFS lock) or still on the
 * other core's CPU (the busy count could still change, and the kernel would
 * finish the delete after we free the TCB and stack). Returns false if they
 * could not be stopped. */
static bool kill_app_tasks(app_t *a, int *threads)
{
    for (int tries = 0; tries < 400; tries++) {
        vTaskSuspend(a->task);
        lx_thrd_suspend_all(true);
        lx_task_wait_off_cpu(a->task);
        if (lx_svc_busy() == 0) {
            *threads = lx_thrd_kill_all();
            vTaskDelete(a->task);
            return true;
        }
        lx_thrd_suspend_all(false);
        vTaskResume(a->task);
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return false;
}

static void teardown(int code, bool forced)
{
    app_t *a = s_app;
    /* The hand-off target was copied out before this; a Store request survives only a clean
     * hand-off exit (code 0 from the manager), not a crash, a forced stop or another exit. */
    taskENTER_CRITICAL(&s_handoff_mux);
    __atomic_store_n(&s_handoff_pending, false, __ATOMIC_RELEASE);
    s_handoff_path[0] = s_handoff_arg[0] = 0;
    if (forced || code != 0) s_store_request_id[0] = 0;
    taskEXIT_CRITICAL(&s_handoff_mux);
    int threads = 0;
    lx_svc_request_exit();          /* blocking service calls (audio write) give up */
    if (!kill_app_tasks(a, &threads)) {
        ESP_LOGE(TAG, "app stuck inside a service call; rebooting");
        esp_restart();
    }
    if (threads) ESP_LOGW(TAG, "stopped %d app thread(s) still running at exit", threads);
    watch_idle(true);

    uint32_t na, nb, nf;
    lx_svc_end_run(&na, &nb, &nf);
    if (na || nf)
        ESP_LOGW(TAG, "reclaimed %lu allocations (%lu bytes) and %lu files left by the app",
                 (unsigned long)na, (unsigned long)nb, (unsigned long)nf);

    char path[sizeof(a->path)];
    strlcpy(path, a->path, sizeof(path));
    app_free(a);
    s_app = NULL;
    s_cur_path[0] = 0;
    if (!s_keep_mem && s_mem_image) {                 /* the PSRAM build's run is over */
        heap_caps_free(s_mem_image);
        s_mem_image = NULL;
    }
    s_crash_rec.magic = 0;
    s_state = LX_APP_IDLE;

    ESP_LOGI(TAG, "%s exited with %d%s; free: internal %u, PSRAM %u", path, code,
             forced ? " (forced)" : "",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (s_exit_cb) s_exit_cb(path, code, forced, na, nf);
}

/* PAPP_EXIT_RELAUNCH: start the app again (no arguments). lx_app_state()
 * keeps reporting RUNNING meanwhile, so the home screen doesn't take over. */
static void relaunch(const char *path)
{
    char err[96];
    ESP_LOGI(TAG, "relaunching %s%s", path, s_mem_image ? " from its PSRAM download" : "");
    esp_err_t e = s_mem_image
        ? lx_app_launch_memory(path, s_mem_image, s_mem_len, 0, NULL, err, sizeof(err))
        : lx_app_launch(path, 0, NULL, err, sizeof(err));
    if (e != ESP_OK)
        ESP_LOGE(TAG, "relaunch failed: %s", err);
}

static void manager_task(void *arg)
{
    msg_t m;
    for (;;) {
        xQueueReceive(s_queue, &m, portMAX_DELAY);
        if (!s_app || (m.type == MSG_EXITED && m.run != s_run)) continue;
        if (m.type == MSG_EXITED) {
            if (m.code == PAPP_EXIT_RELAUNCH) {
                char path[sizeof(s_app->path)];
                strlcpy(path, s_app->path, sizeof(path));
                s_relaunching = true;
                s_keep_mem = true;                  /* a PSRAM build relaunches from its download */
                teardown(m.code, false);
                s_keep_mem = false;
                relaunch(path);
                s_relaunching = false;
            } else if (m.code == PAPP_EXIT_OPEN_APP) {
                /* A hand-off reports a clean exit (0) to DevLink and the home screen. */
                if (__atomic_exchange_n(&s_handoff_pending, false, __ATOMIC_ACQ_REL)) {
                    char path[sizeof(s_handoff_path)];
                    char arg[sizeof(s_handoff_arg)];
                    strlcpy(path, s_handoff_path, sizeof(path));
                    strlcpy(arg, s_handoff_arg, sizeof(arg));
                    s_relaunching = true;           /* home stays away until the next app runs */
                    teardown(0, false);
                    char err[128];
                    const char *argv[] = { arg };
                    esp_err_t e = lx_app_launch(path, arg[0] ? 1 : 0,
                                                arg[0] ? argv : NULL,
                                                err, sizeof(err));
                    if (e != ESP_OK) {
                        ESP_LOGE(TAG, "app hand-off to %s failed: %s", path, err);
                        taskENTER_CRITICAL(&s_handoff_mux);
                        strlcpy(s_handoff_error, err, sizeof(s_handoff_error));
                        taskEXIT_CRITICAL(&s_handoff_mux);
                    }
                    s_relaunching = false;
                } else {
                    teardown(s_store_request_id[0] ? 0 : m.code, false);
                }
            } else {
                teardown(m.code, false);
            }
        } else if (m.type == MSG_STOP) {
            s_state = LX_APP_STOPPING;
            lx_svc_request_exit();
            msg_t r;
            TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(m.grace_ms);
            bool exited = false;
            for (;;) {
                TickType_t now = xTaskGetTickCount();
                if ((int32_t)(until - now) <= 0 ||
                    xQueueReceive(s_queue, &r, until - now) != pdTRUE) break;
                if (r.type == MSG_EXITED && r.run == s_run) { exited = true; break; }
            }
            teardown(exited ? r.code : -1, !exited);
        }
    }
}

/* ── Public API ─────────────────────────────────────────────────────────── */

esp_err_t lx_app_init(lx_app_log_sink_t log_sink, lx_app_exit_cb_t exit_cb)
{
    esp_reset_reason_t rr = esp_reset_reason();
    if (s_crash_rec.magic == CRASH_MAGIC &&
        (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT)) {
        s_last_crash = s_crash_rec.ctx;
        s_last_crash.path[sizeof(s_last_crash.path) - 1] = 0;
        s_has_last_crash = true;
        ESP_LOGW(TAG, "previous reset: crash in %s (exec base 0x%08lx)", s_last_crash.path,
                 (unsigned long)s_last_crash.exec_base);
    }
    s_crash_rec.magic = 0;

    s_exit_cb = exit_cb;
    lx_svc_init(log_sink);
    s_queue = xQueueCreate(4, sizeof(msg_t));
    BaseType_t ok = xTaskCreatePinnedToCore(manager_task, "app_mgr", 4096, NULL, 6, NULL, 1);
    return (s_queue && ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t lx_app_stop(uint32_t grace_ms)
{
    if (s_state != LX_APP_RUNNING) return ESP_ERR_INVALID_STATE;
    msg_t m = { .type = MSG_STOP, .grace_ms = grace_ms };
    return xQueueSend(s_queue, &m, 0) == pdTRUE ? ESP_OK : ESP_FAIL;
}

/* An app in <root>/<dir>/ or <root>/<folder>/<dir>/ whose manifest id is id (as the home screen
 * and the Store find them). Hidden apps count: the caller asked for this one by name. */
static bool find_in_dir(const char *dir, const char *id, char *out, size_t out_size)
{
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *fe;
    bool found = false;
    while (!found && (fe = readdir(d))) {
        size_t n = strlen(fe->d_name);
        if (n < 6 || strcasecmp(fe->d_name + n - 5, ".papp") != 0) continue;
        char path[160];
        if (snprintf(path, sizeof(path), "%s/%s", dir, fe->d_name) >= (int)sizeof(path)) continue;
        papp_manifest_t m;
        if (lx_app_read_manifest(path, &m) == ESP_OK && strcmp(m.id, id) == 0 &&
            strlen(path) < out_size) {
            strlcpy(out, path, out_size);
            found = true;
        }
    }
    closedir(d);
    return found;
}

static bool find_app_in_root(const char *root, const char *id, char *out, size_t out_size)
{
    DIR *d = opendir(root);
    if (!d) return false;
    struct dirent *fe;
    bool found = false;
    char dir[128];
    while (!found && (fe = readdir(d))) {
        if (fe->d_name[0] == '.' || fe->d_type == DT_REG) continue;
        if (snprintf(dir, sizeof(dir), "%s/%s", root, fe->d_name) >= (int)sizeof(dir)) continue;
        if (find_in_dir(dir, id, out, out_size)) { found = true; break; }
        DIR *f = opendir(dir);                         /* a folder of apps: one level more */
        if (!f) continue;
        struct dirent *ie;
        while (!found && (ie = readdir(f))) {
            if (ie->d_name[0] == '.' || ie->d_type == DT_REG) continue;
            char inner[160];
            if (snprintf(inner, sizeof(inner), "%s/%s", dir, ie->d_name) >= (int)sizeof(inner)) continue;
            found = find_in_dir(inner, id, out, out_size);
        }
        closedir(f);
    }
    closedir(d);
    return found;
}

/* "/usb/apps/" .. "/usb3/apps/" for drive slot i */
static void usb_apps_root(unsigned i, char *buf, size_t n)
{
    if (i == 0) snprintf(buf, n, "/usb/apps");
    else snprintf(buf, n, "/usb%u/apps", i);
}

/* The card first, then the mounted USB drives in slot order (the home screen's order) */
static bool find_app_by_id(const char *id, char *out, size_t out_size)
{
    if (find_app_in_root("/sd/apps", id, out, out_size)) return true;
    for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; i++) {
        lx_usbdisk_info_t usb;
        lx_usbdisk_info_at(i, &usb);
        if (!usb.mounted) continue;
        char root[16];
        usb_apps_root(i, root, sizeof(root));
        if (find_app_in_root(root, id, out, out_size)) return true;
    }
    return false;
}

/* A path in /sd/apps/ or a USB drive's apps/ */
static bool in_apps_root(const char *path)
{
    if (strncmp(path, "/sd/apps/", 9) == 0) return true;
    for (unsigned i = 0; i < LX_USBDISK_MAX_DEVICES; i++) {
        char root[16];
        usb_apps_root(i, root, sizeof(root));
        size_t n = strlen(root);
        if (strncmp(path, root, n) == 0 && path[n] == '/') return true;
    }
    return false;
}

static bool valid_app_id(const char *id, size_t max)
{
    if (!id || !id[0] || strnlen(id, max) >= max) return false;
    for (const char *p = id; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == '_'))
            return false;
    return true;
}

int lx_app_request_handoff(const char *target, const char *arg)
{
    if (s_state != LX_APP_RUNNING || !s_app) return PAPP_E_UNSUPPORTED;
    if (!target || !target[0]) return PAPP_E_ARG;
    const size_t arg_len = arg ? strnlen(arg, sizeof(s_handoff_arg)) : 0;
    if (arg_len >= sizeof(s_handoff_arg)) return PAPP_E_ARG;

    char path[sizeof(s_handoff_path)];
    if (target[0] == '/') {                            /* a path: an app on the card or a USB drive */
        const size_t len = strnlen(target, sizeof(path));
        if (len >= sizeof(path) || !in_apps_root(target) || strstr(target, "..") ||
            len < 6 || strcasecmp(target + len - 5, ".papp") != 0) return PAPP_E_ARG;
        strlcpy(path, target, sizeof(path));
        FILE *f = fopen(path, "rb");
        if (!f) return PAPP_E_NOT_FOUND;
        fclose(f);
    } else {                                           /* an app id, e.g. "emu.nes" */
        if (!valid_app_id(target, sizeof(((papp_manifest_t *)0)->id))) return PAPP_E_ARG;
        if (!find_app_by_id(target, path, sizeof(path))) return PAPP_E_NOT_FOUND;
    }

    taskENTER_CRITICAL(&s_handoff_mux);
    if (__atomic_load_n(&s_handoff_pending, __ATOMIC_ACQUIRE) || s_store_request_id[0]) {
        taskEXIT_CRITICAL(&s_handoff_mux);
        return PAPP_E_LIMIT;
    }
    strlcpy(s_handoff_path, path, sizeof(s_handoff_path));
    strlcpy(s_handoff_arg, arg ? arg : "", sizeof(s_handoff_arg));
    __atomic_store_n(&s_handoff_pending, true, __ATOMIC_RELEASE);
    taskEXIT_CRITICAL(&s_handoff_mux);
    ESP_LOGI(TAG, "hand-off queued: %s%s%s", path, arg_len ? " " : "", arg_len ? arg : "");
    return PAPP_E_OK;
}

int lx_app_request_store_open(const char *app_id)
{
    if (s_state != LX_APP_RUNNING || !s_app) return PAPP_E_UNSUPPORTED;
    if (!valid_app_id(app_id, sizeof(s_store_request_id))) return PAPP_E_ARG;
    taskENTER_CRITICAL(&s_handoff_mux);
    if (s_handoff_pending || s_store_request_id[0]) {
        taskEXIT_CRITICAL(&s_handoff_mux);
        return PAPP_E_LIMIT;
    }
    strlcpy(s_store_request_id, app_id, sizeof(s_store_request_id));
    taskEXIT_CRITICAL(&s_handoff_mux);
    return PAPP_E_OK;
}

bool lx_app_take_store_request(char *out, size_t out_size)
{
    if (!out || out_size == 0 || s_state != LX_APP_IDLE) return false;
    bool have_request = false;
    taskENTER_CRITICAL(&s_handoff_mux);
    if (s_store_request_id[0]) {
        strlcpy(out, s_store_request_id, out_size);
        s_store_request_id[0] = '\0';
        have_request = true;
    }
    taskEXIT_CRITICAL(&s_handoff_mux);
    return have_request;
}

bool lx_app_take_handoff_error(char *out, size_t out_size)
{
    if (!out || out_size == 0 || lx_app_state() != LX_APP_IDLE) return false;
    bool have = false;
    taskENTER_CRITICAL(&s_handoff_mux);
    if (s_handoff_error[0]) {
        strlcpy(out, s_handoff_error, out_size);
        s_handoff_error[0] = 0;
        have = true;
    }
    taskEXIT_CRITICAL(&s_handoff_mux);
    return have;
}

lx_app_state_t lx_app_state(void)
{
    if (s_relaunching) return LX_APP_RUNNING;
    return s_state;
}

const char *lx_app_path(void)
{
    return s_cur_path;          /* a copy: the app record is freed at exit, under readers' feet */
}

uint32_t lx_app_exec_base(void)
{
    return s_app ? (uint32_t)(uintptr_t)s_app->exec : 0;
}

esp_err_t lx_app_read_manifest(const char *path, papp_manifest_t *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return ESP_ERR_NOT_FOUND;
    papp2_header_t h;
    esp_err_t e = ESP_ERR_INVALID_ARG;
    if (fread(&h, 1, sizeof(h), f) == sizeof(h) && h.magic == PAPP2_MAGIC && h.manifest_off &&
        h.manifest_off + sizeof(*out) <= h.image_size &&
        fseek(f, sizeof(h) + h.manifest_off, SEEK_SET) == 0 &&
        fread(out, 1, sizeof(*out), f) == sizeof(*out) && out->magic == PAPP_MANIFEST_MAGIC) {
        out->id[sizeof(out->id) - 1] = 0;
        out->name[sizeof(out->name) - 1] = 0;
        out->version[sizeof(out->version) - 1] = 0;
        e = ESP_OK;
    }
    fclose(f);
    return e;
}

bool lx_app_last_crash(lx_app_crash_ctx_t *out)
{
    if (s_has_last_crash && out) *out = s_last_crash;
    return s_has_last_crash;
}
