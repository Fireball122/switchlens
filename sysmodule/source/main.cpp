// Switchlens sysmodule: resident USB-C display manager (boot2 sysmodule, program id 420000000007E51D).
// Watches the USB-C port, starts DisplayPort Alt Mode on displays the console would ignore, and
// switches the console to docked output while one is connected and the user wants it.
//
// The overlay talks to it through small files, see common/ar_status.hpp.
#include <switch.h>
#include <stdio.h>
#include "ar_status.hpp"
#include "console.hpp"
#include "pd_chip.hpp"
#include "power.hpp"
#include "util.hpp"
#include "vpad.hpp"

#ifndef SWITCHLENS_VERSION
#define SWITCHLENS_VERSION "dev"
#endif

extern "C" {
u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;
}

// libnx's default heap init claims nearly all free system-pool memory, which starves
// am at boot (fatal 2001-0132). A fixed heap is mandatory for a boot2 sysmodule.
#define HEAP_SIZE 0x40000
extern "C" void __libnx_initheap(void) {
    static u8 heap[HEAP_SIZE];
    extern void *fake_heap_start;
    extern void *fake_heap_end;
    fake_heap_start = heap;
    fake_heap_end = heap + sizeof(heap);
}

static Result g_rcSetsys = 0;
static Result g_rcFs = 0;

extern "C" void __appInit(void) {
    Result rc = smInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(rc);

    g_rcSetsys = setsysInitialize();
    if (R_SUCCEEDED(g_rcSetsys)) {
        SetSysFirmwareVersion fw;
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw))) {
            hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        }
    }

    g_rcFs = fsInitialize();
    if (R_SUCCEEDED(g_rcFs)) fsdevMountSdmc();
}

extern "C" void __appExit(void) {
    fsdevUnmountAll();
    fsExit();
    if (R_SUCCEEDED(g_rcSetsys)) setsysExit();
    smExit();
}

// ---------------------------------------------------------------------------
// Timing
// ---------------------------------------------------------------------------
#define TICK_MS            100
#define BOOT_DELAY_MS      15000  // let home menu come up before the first engage
#define PLUG_SETTLE_MS     1000
#define WAKE_SETTLE_MS     2000
#define DOCK_SETTLE_MS     6000   // looks like Nintendo's dock: give the console time to take it
#define CABLE_ON_TICKS     3      // 300 ms present => plugged
#define CABLE_OFF_TICKS    12     // 1.2 s absent => unplugged (single-read glitches seen)
#define ZERO_TICKS         3      // registers reading 0000 for less than this are a glitch, not news
#define LINK_LOST_TICKS    15     // 1.5 s without DP_EN while engaged => re-engage
#define HPD_LOST_TICKS     100    // 10 s with the display gone quiet => give the screen back
#define NO_DP_TICKS        5
#define OS_LINK_TICKS      30     // see portUsedByConsole
#define MAX_RETRIES        3      // then wait for a toggle or a replug
#define LINK_PROVEN_MS     60000  // engaged this long => forget earlier retries
#define CHIP_STABLE_TICKS  10     // status1 steady for 1 s before any engage
#define RETRY_DELAY_MS     3000   // pause after an engage that failed
#define RESTORE_RETRY_MS   1000
#define FLAG_POLL_MS       500
#define ALIVE_LOG_MS       60000

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
static char g_active = '0';   // active.flag
static char g_joyMode = '1';  // controller.flag
static u64 g_flagsReadMs = 0;

static ChipRegs g_regs = {};  // last reading, glitches filtered out
static bool g_cable = false;
static u16 g_reason = REASON_NONE;

static bool g_engaged = false;
static u64 g_engagedMs = 0;
// We put the chip in DP Alt Mode and have not exited it. Exiting (0x3B3B) and re-entering
// leaves HPD low (DP_STATUS 800a, black glasses) until the cable renegotiates, so a user
// toggle-off keeps the chip in DP mode and only gives the screen back to the console.
static bool g_chipInDp = false;
static bool g_portOurs = false;    // we have driven this display since it was plugged in
static bool g_waitForHpd = false;  // the display went quiet; wait for it instead of resetting the link
static int g_retries = 0;
static u64 g_settleUntil = 0;
static u64 g_bootReadyMs = 0;

static u32 currentState(bool negotiating) {
    return g_engaged ? STATE_ACTIVE : negotiating ? STATE_NEGOTIATING : STATE_IDLE;
}

// Writes state.bin when something changed or the heartbeat is due. In-place, so the overlay never
// finds an empty file and the SD card's file table is left alone.
static void publish(u32 state) {
    static ArGlassesStatus last = {};
    static u64 lastMs = 0;
    static u64 heartbeat = 0;

    ArGlassesStatus s = {};
    s.magic = STATUS_MAGIC;
    s.version = STATUS_VERSION;
    s.state = state;
    s.status1 = (u16)(g_cable ? g_regs.status1 | STATUS1_INSERT : g_regs.status1 & ~STATUS1_INSERT);
    s.dp_status = g_regs.dp;
    s.reason = g_engaged ? (u16)REASON_NONE : g_reason;
    s.flags = (u16)((padAttached() ? FLAG_PAD_ATTACHED : 0) | (padSupported() ? 0 : FLAG_PAD_UNSUPPORTED));
    s.heartbeat = last.heartbeat;

    const u64 now = nowMs();
    if (last.magic && now - lastMs < STATUS_HEARTBEAT_MS && __builtin_memcmp(&s, &last, sizeof(s)) == 0) return;
    s.heartbeat = ++heartbeat;
    FILE *f = fopen(STATUS_FILE, "r+b");
    if (!f) f = fopen(STATUS_FILE, "wb");
    if (!f) return;  // the overlay has it open; next tick tries again
    fwrite(&s, sizeof(s), 1, f);
    fclose(f);
    last = s;
    lastMs = now;
}

static bool v1Selected(void) {
    FILE *f = fopen(V1_BOOT_FLAG, "rb");
    if (f) fclose(f);
    return f != NULL;
}

static void pollFlags(void) {
    const u64 now = nowMs();
    if (now - g_flagsReadMs < FLAG_POLL_MS) return;
    g_flagsReadMs = now;
    char active = v1Selected() ? '0' : readFlag(ACTIVE_FLAG, g_active);
    char joy = readFlag(JOY_FLAG, g_joyMode);
    if (joy != g_joyMode) {
        logLine("controller flag %c->%c", g_joyMode, joy);
        g_joyMode = joy;
        if (g_engaged) padSet(true, g_joyMode);
    }
    if (active != g_active) {
        logLine("active flag %c->%c", g_active, active);
        g_active = active;
        g_retries = 0;
        g_waitForHpd = false;
        g_reason = REASON_NONE;
    }
}

// ---------------------------------------------------------------------------
// Engage / teardown
// ---------------------------------------------------------------------------

// Keeps the overlay informed during a negotiation, which can take several seconds.
static bool negotiationWait(u32 ms) {
    while (ms > 0) {
        u32 part = ms < TICK_MS ? ms : TICK_MS;
        sleepMs(part);
        ms -= part;
        if (powerQuiet()) return false;
        pollFlags();
        publish(STATE_NEGOTIATING);
        if (g_active != '1') return false;
    }
    return true;
}

static void giveUpFor(u16 reason) {
    g_reason = reason;
    g_settleUntil = nowMs() + RETRY_DELAY_MS;
    // A device without DisplayPort will not grow it; anything else deserves a few more tries.
    if (reason == REASON_NO_VIDEO) g_retries = MAX_RETRIES + 1;
    else g_retries++;
    if (g_retries > MAX_RETRIES) logLine("giving up until the overlay toggle is flipped or the cable replugged");
}

// Leaves the console display untouched unless the display is ready for a picture.
static void engage(void) {
    logLine("engage start chipInDp=%d", g_chipInDp ? 1 : 0);
    if (g_chipInDp && dpLinkUp(g_regs.dp)) {
        logLine("chip already in DP with HPD up, skipping chip sequence");
    } else {
        g_chipInDp = g_portOurs = true;
        ConnectResult res = chipConnect(negotiationWait);
        if (res == ConnectResult::Aborted) {
            if (!powerQuiet()) logLine("engage stopped (unplugged or switched off)");
            return;
        }
        if (res != ConnectResult::LinkUp) {
            g_chipInDp = false;
            giveUpFor(res == ConnectResult::NoVideo ? REASON_NO_VIDEO : REASON_NO_SIGNAL);
            return;
        }
    }

    // A slow SD card can hold up the log lines above; the cable may be gone by now. (0 is a glitch.)
    const ChipRegs last = chipReadRegs();
    if (last.status1 != 0 && !(last.status1 & STATUS1_INSERT)) return;

    if (R_FAILED(displayForceDocked())) {
        giveUpFor(REASON_OS);
        return;
    }
    padSet(true, g_joyMode);
    g_engaged = true;
    g_engagedMs = nowMs();
    g_reason = REASON_NONE;
    g_waitForHpd = false;
    logLine("engage done");
}

// Soft off: give the screen back to the console, keep the chip in DP mode with HPD up.
static void disengage(const char *reason) {
    logLine("disengage: %s", reason);
    displayRestore();
    padSet(false, '0');
    g_engaged = false;
}

// Full teardown: soft off plus exit DP Alt Mode on the chip (unplug, sleep, link loss).
static void teardown(const char *reason) {
    disengage(reason);
    if (powerQuiet()) return;  // sleep began meanwhile; the wake cleanup does the rest
    if (g_chipInDp) chipExitDp();
    g_chipInDp = false;
}

// ---------------------------------------------------------------------------
// Main loop steps
// ---------------------------------------------------------------------------
static int g_stableTicks = 0;  // consecutive good readings with the same status1
static int g_cableOn = 0, g_cableOff = 0;

static void onAwake(bool slept) {
    if (slept && (g_engaged || g_chipInDp || displayForced())) teardown("wake cleanup");
    g_settleUntil = nowMs() + WAKE_SETTLE_MS;
    if (!slept) return;  // sleep was called off: the cable and the picture are still what they were
    g_cable = false;
    g_cableOn = g_cableOff = 0;
    g_stableTicks = 0;
    g_retries = 0;
    g_waitForHpd = false;
    g_reason = REASON_NONE;
}

static ChipRegs pollChip(void) {
    static int zeroTicks = 0;
    static u16 lastGood = 0;
    // Either register can read 0000 for a moment; DP_STATUS is never 0 with a cable in.
    auto suspicious = [](const ChipRegs &r) { return r.status1 == 0 || ((r.status1 & STATUS1_INSERT) && r.dp == 0); };
    ChipRegs raw = chipReadRegs();
    if (R_SUCCEEDED(raw.rc) && suspicious(raw)) raw = chipReadRegs();

    zeroTicks = suspicious(raw) ? zeroTicks + 1 : 0;
    if (zeroTicks == 0 || zeroTicks >= ZERO_TICKS) {
        if (raw.status1 != g_regs.status1 || raw.dp != g_regs.dp || raw.rc != g_regs.rc)
            logLine("regs status1=%04x dp=%04x rc=0x%x", raw.status1, raw.dp, raw.rc);
        g_regs = raw;
    }

    // Ignore 0000 readings for stability; any other change means the chip renegotiated.
    if (raw.status1 != 0) {
        if (raw.status1 != lastGood) {
            lastGood = raw.status1;
            g_stableTicks = 0;
        } else if (g_stableTicks < CHIP_STABLE_TICKS) {
            g_stableTicks++;
        }
    }
    return raw;
}

static void trackCable(const ChipRegs &raw) {
    if (R_SUCCEEDED(raw.rc) && (raw.status1 & STATUS1_INSERT)) {
        g_cableOff = 0;
        if (!g_cable && ++g_cableOn >= CABLE_ON_TICKS) {
            g_cable = true;
            g_retries = 0;
            g_reason = REASON_NONE;
            g_settleUntil = nowMs() + PLUG_SETTLE_MS;
            if (chipSeesNintendoDock()) g_settleUntil = nowMs() + DOCK_SETTLE_MS;
            logLine("cable plugged");
        }
    } else {
        g_cableOn = 0;
        if (g_cable && ++g_cableOff >= CABLE_OFF_TICKS) {
            g_cable = false;
            logLine("cable unplugged");
            if (g_engaged || g_chipInDp) teardown("unplug");
            g_portOurs = false;
            g_waitForHpd = false;
            g_reason = REASON_NONE;
        }
    }
}

static void superviseLink(u16 dp) {
    static int noDp = 0, noHpd = 0;

    if (g_engaged && g_cable) {
        noDp = (dp & DP_STATUS_DP_EN) ? 0 : noDp + 1;
        if (dpLinkUp(dp)) noHpd = 0;
        else if (dp & DP_STATUS_DP_EN) noHpd++;

        if (noDp >= LINK_LOST_TICKS) {
            teardown("link lost");
            g_settleUntil = nowMs() + PLUG_SETTLE_MS;
            if (++g_retries > MAX_RETRIES) logLine("giving up until the overlay toggle is flipped or the cable replugged");
        } else if (noHpd >= HPD_LOST_TICKS) {
            // Switched off, or on another input. Without this the console's own screen stays dark too.
            disengage("display stopped responding");
            g_waitForHpd = true;
            g_reason = REASON_NO_SIGNAL;
        } else if (nowMs() - g_engagedMs >= LINK_PROVEN_MS) {
            g_retries = 0;
        }
        if (g_engaged) return;
    } else if (!g_engaged && g_chipInDp && !(dp & DP_STATUS_DP_EN) && dp != 0) {
        // The chip can drop out of DP mode on its own (it renegotiates a few seconds after
        // the console stops sending video). Forget our stale belief so the next engage
        // starts from scratch instead of skipping the chip sequence.
        if (++noDp < NO_DP_TICKS) return;
        logLine("chip left DP mode on its own (dp=%04x)", dp);
        g_chipInDp = false;
        g_waitForHpd = false;
    } else if (g_waitForHpd && dpLinkUp(dp)) {
        logLine("display is back");
        g_waitForHpd = false;
    }
    noDp = noHpd = 0;
}

// DP mode that we did not start belongs to the console: a dock. Driving the chip then would fight
// the console's own USB service. The one exception is a running link while the console is in handheld
// mode, left over from before this module was restarted; that one is ours to take.
static bool portUsedByConsole(u16 dp) {
    static int orphanTicks = 0;
    if (g_chipInDp || !(dp & DP_STATUS_DP_EN) || (g_portOurs && !consoleIsDocked())) {
        orphanTicks = 0;
        return false;
    }
    if (!dpLinkUp(dp) || consoleIsDocked()) orphanTicks = 0;
    else if (++orphanTicks >= OS_LINK_TICKS) {
        logLine("taking over a DisplayPort link nobody uses");
        orphanTicks = 0;
        g_chipInDp = g_portOurs = true;
        return false;
    }
    return true;
}

static void tick(void) {
    bool slept;
    if (powerTakeAwake(&slept)) onAwake(slept);
    // Switching the display can take seconds. If the console began to sleep meanwhile, stop at once.
    if (powerQuiet()) return;

    pollFlags();
    const ChipRegs raw = pollChip();
    trackCable(raw);
    if (powerQuiet()) return;
    superviseLink(g_regs.dp);
    if (powerQuiet()) return;

    static u64 restoreMs = 0;
    if (!g_engaged && displayForced() && nowMs() - restoreMs >= RESTORE_RETRY_MS) {
        restoreMs = nowMs();
        displayRestore();
        if (powerQuiet()) return;
    }

    const u64 now = nowMs();
    bool want = g_active == '1' && g_cable && !g_cableOff && !g_waitForHpd && g_retries <= MAX_RETRIES;
    if (g_engaged) {
        if (g_active != '1') disengage("toggled off");
    } else if (want && now >= g_bootReadyMs && now >= g_settleUntil && g_stableTicks >= CHIP_STABLE_TICKS) {
        if (portUsedByConsole(g_regs.dp)) {
            g_reason = REASON_DOCK;
            want = false;
        } else {
            if (g_reason == REASON_DOCK) g_reason = REASON_NONE;
            publish(STATE_NEGOTIATING);
            engage();
            g_stableTicks = g_engaged ? g_stableTicks : 0;
            want = !g_engaged && g_retries <= MAX_RETRIES;
        }
    }
    if (powerQuiet()) return;  // sleep began during the negotiation
    publish(currentState(want && g_reason != REASON_DOCK));

    static u64 aliveMs = 0;
    if (nowMs() - aliveMs >= ALIVE_LOG_MS) {
        aliveMs = nowMs();
        logLine("alive: cable=%d engaged=%d vpad=%d active=%c joycon=%c status1=%04x dp=%04x reason=%u", g_cable ? 1 : 0,
                g_engaged ? 1 : 0, padAttached() ? 1 : 0, g_active, g_joyMode, g_regs.status1, g_regs.dp, g_reason);
    }
}

// Runs `work` every `ms` for as long as it returns true, pausing while the console sleeps.
static void repeat(u32 ms, bool (*work)(void)) {
    bool more = true;
    while (more) {
        if (g_mainGate.enter()) {
            more = work();
            g_mainGate.leave();
        }
        if (more) sleepMs(ms);
    }
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    g_bootReadyMs = nowMs() + BOOT_DELAY_MS;
    logStart();
    logLine("=== Switchlens " SWITCHLENS_VERSION " start: setsys=0x%x fs=0x%x hos=%u.%u.%u ===", g_rcSetsys, g_rcFs,
            HOSVER_MAJOR(hosversionGet()), HOSVER_MINOR(hosversionGet()), HOSVER_MICRO(hosversionGet()));

    // Before any console service: a 1.x install needs the sleep service slot and the USB-C controller.
    if (v1Selected()) {
        logLine("an old 1.x install is set to start at boot, so this one stops here");
        return 0;
    }

    displayRecover();
    powerSetup();

    g_reason = consoleUnsupportedReason();
    if (g_reason != REASON_NONE) {
        logLine("this console cannot send video over USB-C (reason %u), nothing to do", g_reason);
        repeat(STATUS_HEARTBEAT_MS, [] { publish(STATE_IDLE); return true; });
    }

    g_reason = REASON_CHIP;
    repeat(STATUS_HEARTBEAT_MS, [] {
        static Result lastRc = 1;
        Result rc = chipOpen();
        if (rc != lastRc) logLine("open USB-C controller rc=0x%x", rc);
        lastRc = rc;
        if (R_FAILED(rc)) publish(STATE_IDLE);
        return R_FAILED(rc);
    });
    g_reason = REASON_NONE;

    pollFlags();
    logLine("flags: active=%c controller=%c", g_active, g_joyMode);
    repeat(TICK_MS, [] { tick(); return true; });
    return 0;  // not reached
}
