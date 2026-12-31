#include "util.hpp"
#include "ar_status.hpp"
#include "power.hpp"
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>

#define LOG_FILE STATE_DIR "/log.txt"
#define LOG_PREV STATE_DIR "/log_prev.txt"

#define LOG_MAX_BYTES (512 * 1024)

static Mutex g_logLock;  // the main loop and the controller thread both log
static u64 g_logBytes = 0;

u64 nowMs(void) {
    return armTicksToNs(armGetSystemTick()) / 1000000ULL;
}

void sleepMs(u64 ms) {
    svcSleepThread((s64)(ms * 1000000ULL));
}

void logStart(void) {
    mkdir(SD_SWITCH_DIR, 0777);
    mkdir(STATE_DIR, 0777);
    remove(LOG_PREV);
    rename(LOG_FILE, LOG_PREV);
}

void logLine(const char *fmt, ...) {
    if (powerQuiet()) return;  // a slow call returned after sleep began: the SD card is off limits
    mutexLock(&g_logLock);
    FILE *f = g_logBytes > LOG_MAX_BYTES ? NULL : fopen(LOG_FILE, "a");
    if (f) {
        int n = fprintf(f, "[%8llu] ", (unsigned long long)nowMs());
        va_list ap;
        va_start(ap, fmt);
        n += vfprintf(f, fmt, ap);
        va_end(ap);
        fputc('\n', f);
        fclose(f);
        if (n > 0) g_logBytes += (u64)n + 1;
    }
    mutexUnlock(&g_logLock);
}

char readFlag(const char *path, char def) {
    FILE *f = fopen(path, "rb");
    if (!f) return def;
    int c = fgetc(f);
    fclose(f);
    return (c >= '0' && c <= '9') ? (char)c : def;
}

bool firmwareAtLeast(u8 major, u8 minor) {
    return hosversionGet() == 0 || hosversionAtLeast(major, minor, 0);
}
