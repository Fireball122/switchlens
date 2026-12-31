// Time, log and small-file helpers.
#pragma once
#include <switch.h>

u64 nowMs(void);
void sleepMs(u64 ms);

// Starts a new log.txt, keeping the previous boot's as log_prev.txt.
void logStart(void);
void logLine(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Returns the first character of the file if it is a digit ('0'..'9'), else `def`.
char readFlag(const char *path, char def);

// True on firmware major.minor.0 or newer, and when the firmware version could not be read.
bool firmwareAtLeast(u8 major, u8 minor);
