/*
 * Crash reports on the card: after a panic or watchdog reset while an app ran, the next boot
 * writes /sd/crash_reports/<app>_crash_NNN.txt (numbered, earlier ones kept) for people without
 * a PC or DevLink. The same data as `papp_dev.py crash`, plus the free memory when the app
 * started and the app's id/version, with the core dump's addresses turned into addresses
 * of the app's ELF (main image linked at 0, FAST region at 0x10000000: papp.ld).
 * Runs once, after the card is mounted (at boot or by the retry task), never in a panic handler.
 * The flash core dump stays where it is for `papp_dev.py crash`.
 */
#include "crash_report.h"
#include "lx_app.h"
#include "bsp.h"
#include "papp_abi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_core_dump.h"
#include "sdkconfig.h"

static const char *TAG = "crash_report";

#define REPORT_DIR "/sd/crash_reports"
#define FAST_LINK  0x10000000u

static crash_alloc_t s_alloc;
static bool s_have_alloc, s_done;

void crash_report_note_alloc(const crash_alloc_t *a)
{
    if (a) { s_alloc = *a; s_have_alloc = true; }
}

/* addr inside the app = its ELF address, else 0 */
static uint32_t elf_addr(const lx_app_crash_ctx_t *c, uint32_t addr)
{
    if (c->image_size && addr >= c->exec_base && addr - c->exec_base < c->image_size)
        return addr - c->exec_base;
    if (c->fast_size && addr >= c->fast_base && addr - c->fast_base < c->fast_size)
        return FAST_LINK + (addr - c->fast_base);
    return 0;
}

static void put_addr(FILE *f, const char *label, const lx_app_crash_ctx_t *c, uint32_t addr)
{
    uint32_t e = elf_addr(c, addr);
    if (e) fprintf(f, "%-8s0x%08lx = app ELF 0x%08lx\n", label, (unsigned long)addr, (unsigned long)e);
    else   fprintf(f, "%-8s0x%08lx (not in the app: launcher, ROM or data)\n", label, (unsigned long)addr);
}

static const char *reason_text(esp_reset_reason_t rr)
{
    switch (rr) {
    case ESP_RST_PANIC:    return "panic (crash)";
    case ESP_RST_INT_WDT:  return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    default:               return "watchdog";
    }
}

/* <app file name without .papp>, only [A-Za-z0-9_-] */
static void report_name(const char *path, char *out, size_t cap)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *end = strrchr(base, '.');
    if (!end || end == base) end = base + strlen(base);
    size_t n = 0;
    while (base < end && n + 1 < cap) {
        char ch = *base++;
        out[n++] = ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                    ch == '-' || ch == '_') ? ch : '_';
    }
    out[n] = 0;
    if (!n) strlcpy(out, "app", cap);
}

void crash_report_save(void)
{
    lx_app_crash_ctx_t c;
    if (s_done || !lx_app_last_crash(&c)) return;
    s_done = true;                        /* one try per boot, written or not */

    if (mkdir(REPORT_DIR, 0775) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "can't create %s: errno %d", REPORT_DIR, errno);
        return;
    }
    char name[48], path[128], tmp[128];
    report_name(c.path, name, sizeof(name));
    struct stat st;
    unsigned i;
    for (i = 1; i <= 999; i++) {
        snprintf(path, sizeof(path), REPORT_DIR "/%s_crash_%03u.txt", name, i);
        if (stat(path, &st) != 0) break;
    }
    if (i > 999) {
        ESP_LOGW(TAG, "999 reports for %s already, none written", name);
        return;
    }
    snprintf(tmp, sizeof(tmp), REPORT_DIR "/report.tmp");
    FILE *f = fopen(tmp, "w");
    if (!f) {
        ESP_LOGW(TAG, "can't write %s: errno %d", tmp, errno);
        return;
    }

    esp_reset_reason_t rr = esp_reset_reason();
    fprintf(f, "Launcher crash report\n\n");
    time_t now = time(NULL);
    if (now > 1700000000) {               /* clock set (NTP or RTC) */
        struct tm tm;
        gmtime_r(&now, &tm);           /* the time zone isn't set this early */
        char ts[32];
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M", &tm);
        fprintf(f, "Written:  %s UTC (at the start after the crash)\n", ts);
    }
    fprintf(f, "Launcher: %s (ESP-IDF %s)\n", esp_app_get_description()->version, esp_get_idf_version());
    fprintf(f, "Board:    %s\n", bsp_info()->name);
    fprintf(f, "Reset:    %s (reason %d)\n\n", reason_text(rr), (int)rr);

    fprintf(f, "App:      %s\n", c.path);
    papp_manifest_t m;
    if (lx_app_read_manifest(c.path, &m) == ESP_OK) {
        m.id[sizeof(m.id) - 1] = m.name[sizeof(m.name) - 1] = m.version[sizeof(m.version) - 1] = 0;
        fprintf(f, "          %s, id %s, version %s (the file there now)\n", m.name, m.id,
                m.version[0] ? m.version : "?");
    }
    fprintf(f, "Image:    0x%08lx, %lu bytes\n", (unsigned long)c.exec_base, (unsigned long)c.image_size);
    if (c.fast_size)
        fprintf(f, "FAST:     0x%08lx, %lu bytes\n", (unsigned long)c.fast_base, (unsigned long)c.fast_size);
    fprintf(f, "Free memory when the app started: internal %lu KB (DMA-capable %lu KB), PSRAM %lu KB\n",
            (unsigned long)(c.launch_internal / 1024), (unsigned long)(c.launch_dma / 1024),
            (unsigned long)(c.launch_psram / 1024));
    if (s_have_alloc && rr == ESP_RST_PANIC)
        fprintf(f, "Before the crash: %lu failed allocation(s), the last %lu bytes (caps 0x%lx) in task %.16s; "
                "internal free %lu, largest block %lu\n",
                (unsigned long)s_alloc.n, (unsigned long)s_alloc.size, (unsigned long)s_alloc.caps, s_alloc.task,
                (unsigned long)s_alloc.free_int, (unsigned long)s_alloc.largest_int);

#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    esp_core_dump_summary_t *sum = heap_caps_malloc(sizeof(*sum), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (sum && esp_core_dump_image_check() == ESP_OK && esp_core_dump_get_summary(sum) == ESP_OK) {
        fprintf(f, "\nCore dump (flash; can be from an earlier crash if this reset wrote none)\n");
        fprintf(f, "Task:   %.16s\n", sum->exc_task);
        put_addr(f, "PC:", &c, sum->exc_pc);
        put_addr(f, "RA:", &c, sum->ex_info.ra);
        fprintf(f, "SP:     0x%08lx\nmcause: 0x%08lx\nmtval:  0x%08lx\n", (unsigned long)sum->ex_info.sp,
                (unsigned long)sum->ex_info.mcause, (unsigned long)sum->ex_info.mtval);
        /* return addresses left on the stack (some are stale): the app's, as ELF addresses */
        uint32_t words = sum->exc_bt_info.dump_size / 4, shown = 0;
        for (uint32_t w = 0; w < words && shown < 24; w++) {
            uint32_t v;
            memcpy(&v, sum->exc_bt_info.stackdump + w * 4, 4);
            uint32_t e = elf_addr(&c, v);
            if (!e) continue;
            fprintf(f, "%s 0x%08lx", shown ? "" : "App addresses on the stack (ELF; some are old values):", (unsigned long)e);
            shown++;
        }
        if (shown) fputc('\n', f);
        fprintf(f, "\nOn a PC, with the app's .elf from its build:\n"
                   "  riscv32-esp-elf-addr2line -pfiaC -e %s.elf <ELF address>\n"
                   "or with the board on USB: python tools/papp_dev.py crash --elf %s.elf\n", name, name);
    } else {
        fprintf(f, "\nCore dump: none in flash\n");
    }
    free(sum);
#else
    fprintf(f, "\nCore dump: not in this firmware\n");
#endif

    bool ok = !ferror(f);
    if (fclose(f) != 0) ok = false;
    if (ok && rename(tmp, path) == 0) {
        ESP_LOGW(TAG, "crash report: %s", path);
    } else {
        unlink(tmp);
        ESP_LOGW(TAG, "crash report not written (errno %d)", errno);
    }
}
