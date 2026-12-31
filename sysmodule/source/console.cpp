#include "console.hpp"
#include "ar_status.hpp"
#include "power.hpp"
#include "util.hpp"
#include <stdio.h>
#include <stdlib.h>

#define UNDERSCAN_FILE STATE_DIR "/underscan.sav"  // the user's TV underscan while AR has it at 0

enum : u32 { OMM_POLICY_AUTO = 0, OMM_POLICY_DOCKED = 2 };

static bool g_forced = false;
static u32 g_restoreFails = 0;
static u32 g_savedUnderscan = 0;  // 0 = nothing to restore

u16 consoleUnsupportedReason(void) {
    if (!firmwareAtLeast(3, 0)) return REASON_FIRMWARE;  // omm SetOperationModePolicy
    SetSysProductModel model = SetSysProductModel_Invalid;
    Result rc = setsysGetProductModel(&model);
    logLine("product model %d rc=0x%x", (int)model, rc);
    return R_SUCCEEDED(rc) && model == SetSysProductModel_Hoag ? REASON_MODEL : REASON_NONE;
}

// omm command 10 = SetOperationModePolicy: 0 auto, 1 force handheld, 2 force docked.
static Result ommSetPolicy(u32 policy) {
    Service omm;
    Result rc = smGetService(&omm, "omm");
    if (R_FAILED(rc)) return rc;
    rc = serviceDispatchIn(&omm, 10, policy);
    serviceClose(&omm);
    return rc;
}

bool consoleIsDocked(void) {
    Service omm;
    if (R_FAILED(smGetService(&omm, "omm"))) return false;
    u8 mode = 0;  // command 0 = GetOperationMode: 0 handheld, 1 docked
    Result rc = serviceDispatchOut(&omm, 0, mode);
    serviceClose(&omm);
    return R_SUCCEEDED(rc) && mode == 1;
}

static void underscanDisable(void) {
    SetSysTvSettings tv;
    if (g_savedUnderscan || R_FAILED(setsysGetTvSettings(&tv)) || tv.underscan == 0) return;
    // Without the file a power loss would make the change permanent, so no file means no change.
    FILE *f = fopen(UNDERSCAN_FILE, "w");
    if (!f) return;
    bool saved = fprintf(f, "%u", tv.underscan) > 0;
    saved = fclose(f) == 0 && saved;
    if (!saved) return;
    g_savedUnderscan = tv.underscan;
    tv.underscan = 0;
    Result rc = setsysSetTvSettings(&tv);
    logLine("underscan %u -> 0 rc=0x%x", g_savedUnderscan, rc);
}

static void underscanRestore(void) {
    if (!g_savedUnderscan) return;
    SetSysTvSettings tv;
    Result rc = setsysGetTvSettings(&tv);
    if (R_SUCCEEDED(rc) && tv.underscan == 0) {
        tv.underscan = g_savedUnderscan;
        rc = setsysSetTvSettings(&tv);
    }
    if (R_SUCCEEDED(rc) || g_restoreFails < 5) logLine("underscan 0 -> %u rc=0x%x", g_savedUnderscan, rc);
    if (R_FAILED(rc)) {
        g_restoreFails++;
        return;
    }
    g_savedUnderscan = 0;
    remove(UNDERSCAN_FILE);
}

void displayRecover(void) {
    FILE *f = fopen(UNDERSCAN_FILE, "r");
    if (!f) return;
    char text[8] = {0};
    size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    unsigned long value = n ? strtoul(text, NULL, 10) : 0;
    if (value > 0 && value <= 100) g_savedUnderscan = (u32)value;
    else remove(UNDERSCAN_FILE);
    underscanRestore();
}

Result displayForceDocked(void) {
    Result rc = ommSetPolicy(OMM_POLICY_DOCKED);
    logLine("omm policy docked rc=0x%x", rc);
    if (R_FAILED(rc)) return rc;
    g_forced = true;
    g_restoreFails = 0;
    // The switch takes about a second, long enough for the console to start sleeping meanwhile.
    if (!powerQuiet()) underscanDisable();
    return rc;
}

void displayRestore(void) {
    if (g_forced) {
        Result rc = ommSetPolicy(OMM_POLICY_AUTO);
        // Fails now and then right after wake (0x258b1 seen). Stay "forced" so the caller tries again;
        // giving up would leave the console docked with its own screen dark.
        if (R_SUCCEEDED(rc) || g_restoreFails < 5) logLine("omm policy auto rc=0x%x", rc);
        if (R_FAILED(rc)) {
            g_restoreFails++;
            return;
        }
        g_forced = false;
    }
    if (!powerQuiet()) underscanRestore();
}

bool displayForced(void) {
    return g_forced || g_savedUnderscan;
}
