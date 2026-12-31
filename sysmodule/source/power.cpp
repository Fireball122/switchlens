#include "power.hpp"
#include "ar_status.hpp"
#include "util.hpp"
#include <stdio.h>

#define AR_PSC_MODULE_ID ((PscPmModuleId)126)
#define PARK_TIMEOUT_MS  500   // longest we delay the console's sleep to let running work finish
#define PRE_SLEEP_MS     3000  // quiet time after ReadyAwaken if no sleep request follows
#define MAX_EVENTS       32

WorkGate g_mainGate;
WorkGate g_padGate;

static PscPmModule g_psc;
static Thread g_thread;

static std::atomic<bool> g_asleep{false};
static std::atomic<bool> g_slept{false};
static std::atomic<bool> g_awakePending{false};
static std::atomic<u64> g_quietUntil{0};

// Events are kept in memory and logged after wake: the power thread must not touch the SD card.
static int g_evState[MAX_EVENTS];
static u64 g_evMs[MAX_EVENTS];
static std::atomic<int> g_evCount{0};
static std::atomic<u32> g_ackRc{0};

bool powerQuiet(void) {
    return g_asleep || nowMs() < g_quietUntil;
}

bool WorkGate::enter(void) {
    // Order matters: announce first, then look. The power thread does it the other way round
    // (goes quiet first, then checks busy), so one of the two always sees the other.
    m_busy = true;
    if (!powerQuiet()) return true;
    m_busy = false;
    return false;
}

static void waitForPark(void) {
    const u64 deadline = nowMs() + PARK_TIMEOUT_MS;
    while ((g_mainGate.busy() || g_padGate.busy()) && nowMs() < deadline) sleepMs(5);
}

// Rule: from the first sleep request until Awake, nothing here or behind a WorkGate makes a service
// call. psc waits for our acknowledge of every state, and services that are already asleep (fs, i2c)
// block forever, which froze the console when an earlier version logged to the SD card here.
static void handleRequest(void) {
    PscPmState state;
    u32 flags;
    if (R_FAILED(pscPmModuleGetRequest(&g_psc, &state, &flags))) return;
    int n = g_evCount;
    if (n < MAX_EVENTS) {
        g_evState[n] = (int)state;
        g_evMs[n] = nowMs();
        g_evCount = n + 1;
    }

    switch (state) {
        case PscPmState_ReadySleep:
        case PscPmState_ReadySleepCritical:
        case PscPmState_ReadyShutdown:
            g_slept = true;
            g_asleep = true;
            waitForPark();
            break;
        case PscPmState_ReadyAwaken:
        case PscPmState_ReadyAwakenCritical:
            // Also sent just before sleeping, when omm and i2c are already unusable (a call at
            // this point hung the console). Only go quiet; cleanup runs after wake.
            if (!g_asleep) {
                g_quietUntil = nowMs() + PRE_SLEEP_MS;
                waitForPark();
            }
            break;
        default:
            break;
    }
    g_ackRc = pscPmModuleAcknowledge(&g_psc, state);
    if (state == PscPmState_Awake) {
        g_awakePending = true;
        g_quietUntil = 0;
        g_asleep = false;
    }
}

static void powerThreadFn(void *) {
    while (true) {
        if (R_SUCCEEDED(eventWait(&g_psc.event, UINT64_MAX))) handleRequest();
        else sleepMs(100);
    }
}

void powerSetup(void) {
    // Control switch for isolating sleep/wake problems: create this file to skip psc entirely.
    FILE *nf = fopen(STATE_DIR "/no_psc.flag", "rb");
    if (nf) {
        fclose(nf);
        logLine("no_psc.flag present: psc registration skipped (no sleep handling)");
        return;
    }
    // The thread exists before the registration: once registered, every request must be answered.
    // Higher priority than the main thread (32) and the controller thread (44).
    Result rc = threadCreate(&g_thread, powerThreadFn, NULL, NULL, 0x2000, 28, 3);
    if (R_FAILED(rc)) {
        logLine("power: threadCreate rc=0x%x (no sleep handling)", rc);
        return;
    }
    rc = pscmInitialize();
    // No dependencies: the handler makes no blocking calls, so it needs no ordering, and
    // the dependency ids declared here previously coincided with a wake softlock (HOS 23).
    static const u32 deps[1] = {0};
    if (R_SUCCEEDED(rc)) rc = pscmGetPmModule(&g_psc, AR_PSC_MODULE_ID, deps, 0, true);
    logLine("power: psc registration rc=0x%x%s", rc, R_FAILED(rc) ? " (no sleep handling)" : "");
    if (R_FAILED(rc)) {
        threadClose(&g_thread);
        return;
    }
    rc = threadStart(&g_thread);
    if (R_FAILED(rc)) {
        logLine("power: threadStart rc=0x%x (no sleep handling)", rc);
        pscPmModuleFinalize(&g_psc);
        pscPmModuleClose(&g_psc);
    }
}

bool powerTakeAwake(bool *slept) {
    if (!g_awakePending.exchange(false)) return false;
    *slept = g_slept.exchange(false);
    int n = g_evCount.exchange(0);
    logLine("awake (slept=%d lastAckRc=0x%x), %d psc events:", *slept ? 1 : 0, g_ackRc.load(), n);
    for (int i = 0; i < n; i++) logLine("  psc state=%d at %llu", g_evState[i], (unsigned long long)g_evMs[i]);
    return true;
}
