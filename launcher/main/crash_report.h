#pragma once
#include <stdint.h>

/* What main.c's failed-allocation hook saw before a panic (its RTC record, copied at boot) */
typedef struct {
    uint32_t n, size, caps, free_int, largest_int;
    char task[16];
} crash_alloc_t;

void crash_report_note_alloc(const crash_alloc_t *a);

/* After lx_app_init, once the card is mounted: writes /sd/crash_reports/<app>_crash_NNN.txt
 * if the last reset was a crash or watchdog while an app ran. Once per boot. */
void crash_report_save(void);
