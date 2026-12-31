// The real rail Joy-Cons are readable through hiddbgDumpHdlsStates even while docked (probe
// v3, AR on), and a virtual Bluetooth Pro Controller is accepted on Player 1. A worker thread
// merges the two Joy-Con entries into one Pro Controller state at ~125 Hz, so games see an
// ordinary wireless pad (the case the Handheld->Player 1 swap cannot satisfy: Mario Kart 8).
// All hid calls live in this thread, behind g_padGate (none while the console sleeps).
#include "vpad.hpp"
#include "power.hpp"
#include "util.hpp"
#include <string.h>

#define UPDATE_MS     8
#define SCAN_MS       100   // looking for Joy-Cons on the rails
#define RAIL_ON_SCANS 3
#define RAIL_GONE_MS  3000  // Joy-Cons absent this long => remove the virtual controller
#define RETRY_MS      2000

static std::atomic<char> g_mode{'0'};  // '0' = not wanted
static std::atomic<bool> g_attached{false};

// Everything below belongs to the worker thread.
alignas(0x1000) static u8 g_hdlsBuf[0x1000];
static HiddbgHdlsStateList g_hdlsList;
static HiddbgHdlsSessionId g_session;
static HiddbgHdlsHandle g_handle;
static bool g_dbgInit = false, g_haveBuf = false;
static u32 g_openFails = 0, g_setFails = 0;
static int g_railScans = 0;
static u64 g_railSeenMs = 0;
static u64 g_sent = 0;

// Gyro: hidsysEnableHandheldHids exposes the real rail Joy-Cons on the Handheld npad (JoyDual),
// where hid six-axis data is readable (probe: shake range 20 g vs 0.1 g still). HDLS dump entries carry no motion.
static bool g_hidInit = false, g_hidsysInit = false, g_handheldForced = false, g_gyroTried = false;
static bool g_haveSix = false;
static HidSixAxisSensorHandle g_six[2];
static u64 g_lastSixMs = 0;

bool padSupported(void) {
    return firmwareAtLeast(7, 0);
}

bool padAttached(void) {
    return g_attached;
}

static void gyroStart(void) {
    if (g_gyroTried) return;
    g_gyroTried = true;
    Result r1 = g_hidInit ? 0 : hidInitialize();
    g_hidInit = g_hidInit || R_SUCCEEDED(r1);
    Result r2 = g_hidsysInit ? 0 : hidsysInitialize();
    g_hidsysInit = g_hidsysInit || R_SUCCEEDED(r2);
    if (!g_hidInit || !g_hidsysInit) {
        logLine("vpad: gyro init hid=0x%x hidsys=0x%x", r1, r2);
        return;
    }
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    hidInitializeNpad();
    // Can only be queried on 10.0.0+. Before that, assume off (the normal docked state) so it is undone later.
    bool was = false;
    if (R_FAILED(hidsysIsHandheldHidsEnabled(&was))) was = false;
    Result r3 = hidsysEnableHandheldHids();
    g_handheldForced = R_SUCCEEDED(r3) && !was;
    logLine("vpad: gyro enableHandheld=0x%x (was %d)", r3, was ? 1 : 0);
}

static void gyroStop(void) {
    if (g_handheldForced) {
        Result r = hidsysDisableHandheldHids();
        logLine("vpad: handheld hids restored (was off) rc=0x%x", r);
        g_handheldForced = false;
    }
    g_haveSix = false;
    g_gyroTried = false;
}

static void gyroRead(HiddbgHdlsState *st, char mode) {
    if (!g_hidInit || !g_hidsysInit) return;
    u64 now = nowMs();
    if (!g_haveSix || now - g_lastSixMs > 500) {
        g_lastSixMs = now;
        g_haveSix = R_SUCCEEDED(hidGetSixAxisSensorHandles(g_six, 2, HidNpadIdType_Handheld, HidNpadStyleTag_NpadJoyDual));
        if (g_haveSix) {
            hidStartSixAxisSensor(g_six[0]);
            hidStartSixAxisSensor(g_six[1]);
        }
    }
    HidSixAxisSensorState ss;
    if (g_haveSix && hidGetSixAxisSensorStates(g_six[1], &ss, 1) >= 1) {
        st->six_axis_sensor_acceleration = ss.acceleration;
        st->six_axis_sensor_angle = (mode == '3') ? ss.angle : ss.angular_velocity;
        st->attribute = HiddbgHdlsAttribute_HasVirtualSixAxisSensorAcceleration | HiddbgHdlsAttribute_HasVirtualSixAxisSensorAngle;
    }
}

static bool isLeftJoyCon(u8 deviceType) {
    return deviceType == HidDeviceType_JoyLeft2 || deviceType == HidDeviceType_JoyLeft4 ||
           deviceType == HidDeviceType_LarkHvcLeft || deviceType == HidDeviceType_LarkNesLeft;
}

// Merges the controllers on the rails (interface Rail) into one Pro Controller state.
// Returns how many there are.
static int readRails(HiddbgHdlsState *st) {
    const u64 stripSlSr = ~((u64)HidNpadButton_LeftSL | HidNpadButton_LeftSR | HidNpadButton_RightSL | HidNpadButton_RightSR);
    int found = 0;
    memset(&g_hdlsList, 0, sizeof(g_hdlsList));
    if (R_FAILED(hiddbgDumpHdlsStates(g_session, &g_hdlsList))) return 0;
    for (int i = 0; i < g_hdlsList.total_entries && i < 16; i++) {
        const HiddbgHdlsStateListEntry *e = &g_hdlsList.entries[i];
        if (e->device.npadInterfaceType != HidNpadInterfaceType_Rail) continue;
        found++;
        st->buttons |= e->state.buttons & stripSlSr;
        const HidAnalogStickState &l = e->state.analog_stick_l, &r = e->state.analog_stick_r;
        if (isLeftJoyCon(e->device.deviceType)) st->analog_stick_l = (l.x || l.y) ? l : r;
        else st->analog_stick_r = (r.x || r.y) ? r : l;
    }
    return found;
}

static bool openSession(void) {
    if (g_haveBuf) return true;
    Result r = 0;
    if (!g_dbgInit) {
        r = hiddbgInitialize();
        g_dbgInit = R_SUCCEEDED(r);
    }
    if (g_dbgInit) {
        r = hiddbgAttachHdlsWorkBuffer(&g_session, g_hdlsBuf, sizeof(g_hdlsBuf));
        g_haveBuf = R_SUCCEEDED(r);
    }
    if (g_haveBuf) g_openFails = 0;
    else if (g_openFails++ < 5) logLine("vpad: cannot open the controller service rc=0x%x", r);
    return g_haveBuf;
}

static bool attach(void) {
    HiddbgHdlsDeviceInfo info = {};
    info.deviceType = HidDeviceType_FullKey3;
    info.npadInterfaceType = HidNpadInterfaceType_Bluetooth;
    info.singleColorBody = 0xFF303030;
    info.singleColorButtons = 0xFFFFFFFF;
    info.colorLeftGrip = 0xFF303030;
    info.colorRightGrip = 0xFF303030;
    Result r = hiddbgAttachHdlsVirtualDevice(&g_handle, &info);
    if (R_FAILED(r)) {
        if (g_openFails++ < 5) logLine("vpad: AttachHdlsVirtualDevice rc=0x%x", r);
        return false;
    }
    logLine("vpad: virtual Pro Controller attached");
    g_openFails = g_setFails = 0;
    g_sent = 0;
    g_attached = true;
    return true;
}

static void detach(const char *reason) {
    if (!g_attached) return;
    Result r = hiddbgDetachHdlsVirtualDevice(g_handle);
    logLine("vpad: detached, %s rc=0x%x (sent %llu states)", reason, r, (unsigned long long)g_sent);
    g_attached = false;
    g_railScans = 0;
}

// One round of work. Returns how long to sleep before the next one.
static u32 step(void) {
    const char mode = g_mode;
    if (mode == '0') {
        detach("passthrough off");
        if (g_haveBuf) {
            hiddbgReleaseHdlsWorkBuffer(g_session);
            g_haveBuf = false;
        }
        gyroStop();
        g_railScans = 0;
        return 100;
    }
    if (!openSession()) return RETRY_MS;

    HiddbgHdlsState st = {};
    st.battery_level = 4;
    const u64 now = nowMs();
    if (readRails(&st) > 0) {
        g_railSeenMs = now;
        if (g_railScans < RAIL_ON_SCANS) g_railScans++;
    } else if (!g_attached) {
        g_railScans = 0;
    } else if (now - g_railSeenMs >= RAIL_GONE_MS) {
        // With an extra controller connected, games ask who is playing. Without Joy-Cons on the
        // rails it would only be in the way of the user's real wireless controller.
        detach("no Joy-Cons on the rails");
    }
    if (!g_attached) {
        if (g_railScans < RAIL_ON_SCANS) return SCAN_MS;
        if (!attach()) return RETRY_MS;
    }

    if (mode >= '2') {
        gyroStart();
        gyroRead(&st, mode);
    } else {
        gyroStop();
    }
    Result r = hiddbgSetHdlsState(g_handle, &st);
    if (R_SUCCEEDED(r)) {
        g_setFails = 0;
        g_sent++;
    } else if (++g_setFails == 20) {
        logLine("vpad: SetHdlsState failing (rc=0x%x), reattaching", r);
        detach("state updates failed");
    }
    return UPDATE_MS;
}

static void threadFn(void *) {
    while (true) {
        u32 ms = 50;
        if (g_padGate.enter()) {
            ms = step();
            g_padGate.leave();
        }
        sleepMs(ms);
    }
}

void padSet(bool on, char mode) {
    static Thread thread;
    static bool threadUp = false;
    if (!on || mode < '1' || !padSupported()) {
        g_mode = '0';
        return;
    }
    if (!threadUp) {
        Result r = threadCreate(&thread, threadFn, NULL, NULL, 0x4000, 44, 3);
        if (R_SUCCEEDED(r)) {
            r = threadStart(&thread);
            if (R_FAILED(r)) threadClose(&thread);
        }
        logLine("vpad: thread create/start rc=0x%x", r);
        threadUp = R_SUCCEEDED(r);
    }
    g_mode = threadUp ? mode : '0';
}
