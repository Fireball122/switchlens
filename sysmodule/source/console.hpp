// Console side: what this Switch supports, and switching it between its own screen and docked output.
#pragma once
#include <switch.h>

// REASON_NONE, or why this console can never show AR (REASON_MODEL, REASON_FIRMWARE).
u16 consoleUnsupportedReason(void);

// True if the console currently runs in docked (TV) mode.
bool consoleIsDocked(void);

// Puts the TV setting back if the console lost power while AR was on.
void displayRecover(void);

// Switches the console to docked output, and back.
Result displayForceDocked(void);
void displayRestore(void);

// Something we changed on the console (docked output, underscan) is not undone yet.
bool displayForced(void);
