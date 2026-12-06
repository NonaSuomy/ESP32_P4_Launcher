/* The few POSIX calls NetSurf uses that the SDK's newlib glue does not have. */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <papp/papp.h>

int access(const char *path, int mode)
{
    struct stat st;
    (void)mode;
    return stat(path, &st) == 0 ? 0 : (errno = ENOENT, -1);
}

int clock_gettime(clockid_t clk, struct timespec *ts)
{
    if (clk == CLOCK_MONOTONIC) {
        int64_t us = papp_time_us();
        ts->tv_sec = us / 1000000;
        ts->tv_nsec = (long)(us % 1000000) * 1000;
        return 0;
    }
    int64_t us = papp_time_us();
    ts->tv_sec = time(NULL);                    /* CLOCK_REALTIME: wall clock */
    ts->tv_nsec = (long)(us % 1000000) * 1000;
    return 0;
}

/* Wall-clock time. The SDK's gettimeofday() counts from start-up (fine for NetSurf's
 * scheduler, which only takes differences), but the cache (Date / Expires /
 * Last-Modified) and cookie expiry need real time: the launcher's UTC clock,
 * read once and then advanced with the uptime counter. */
time_t time(time_t *t)
{
    static int64_t offset_s;
    static bool have;
    if (!have) {
        int64_t utc;
        if (papp_utc_time(&utc)) {
            offset_s = utc - papp_time_us() / 1000000;
            have = true;
        }
    }
    time_t now = (time_t)(papp_time_us() / 1000000 + offset_s);
    if (t) *t = now;
    return now;
}

/* expat's hash salt */
void arc4random_buf(void *buf, size_t n)
{
    if (!papp_random(buf, n)) {
        uint8_t *b = buf;
        uint32_t x = (uint32_t)papp_time_us() | 1;
        for (size_t i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; b[i] = (uint8_t)x; }
    }
}
