#include "sim.hpp"
#include <condition_variable>
#include <mutex>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <unistd.h>
#include <vector>

Sim sim;
int moduleMain(int, char **);
extern "C" void __appInit(void);
void *fake_heap_start, *fake_heap_end;
extern "C" FILE *__real_fopen(const char *path, const char *mode);

// ---------------------------------------------------------------------------
// Clock and threads: exactly one thread runs at a time, the one with the earliest wake-up time.
// ---------------------------------------------------------------------------
static const u64 NEVER = UINT64_MAX;
struct Task { u64 wake; std::condition_variable cv; };
static std::mutex g_m;
static std::vector<Task *> g_tasks;
static Task *g_running;
static thread_local Task *t_self;
static u64 g_now = 13'000'000'000ull;  // sysmodules start ~13 s after power-on

u64 simNowMs(void) { return g_now / 1000000; }

static void switchFrom(std::unique_lock<std::mutex> &lk) {
    Task *next = nullptr;
    for (Task *t : g_tasks)
        if (t->wake != NEVER && (!next || t->wake < next->wake)) next = t;
    if (!next) { fprintf(stderr, "deadlock\n"); _exit(3); }
    if (next->wake > g_now) g_now = next->wake;
    g_running = next;
    next->cv.notify_one();
    t_self->cv.wait(lk, [] { return g_running == t_self; });
}

static void sleepUntil(u64 when) {
    std::unique_lock<std::mutex> lk(g_m);
    t_self->wake = when;
    switchFrom(lk);
}

static Task *spawn(void (*fn)(void *), void *arg) {
    Task *t = new Task;
    t->wake = g_now;
    { std::unique_lock<std::mutex> lk(g_m); g_tasks.push_back(t); }
    std::thread([=] {
        t_self = t;
        { std::unique_lock<std::mutex> lk(g_m); t->cv.wait(lk, [=] { return g_running == t; }); }
        fn(arg);
        if (!sim.mayExit) fail("a module thread returned");
        sleepUntil(NEVER);
    }).detach();
    return t;
}

void svcSleepThread(s64 ns) { sleepUntil(g_now + (ns > 0 ? ns : 1)); }
u64 armGetSystemTick(void) { return g_now; }
u64 armTicksToNs(u64 t) { return t; }
void mutexLock(Mutex *m) { while (*m) svcSleepThread(1000000); *m = 1; }
void mutexUnlock(Mutex *m) { *m = 0; }
Result threadCreate(Thread *t, void (*fn)(void *), void *arg, void *, size_t, int, int) { *t = {fn, arg}; return 0; }
Result threadClose(Thread *) { return 0; }

// ---------------------------------------------------------------------------
// Rules every service call must respect
// ---------------------------------------------------------------------------
static Task *g_powerTask;
static bool g_servicesDown = false;  // from the acknowledged sleep request until Awake

void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "    [%llu ms] ", (unsigned long long)simNowMs());
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    fprintf(stderr, "--- log.txt ---\n%s", logText().c_str());
    _exit(1);
}

static void service(const char *what) {
    if (g_powerTask && t_self == g_powerTask) fail("%s called from the power thread", what);
    if (g_servicesDown) fail("%s called while the console sleeps", what);
}

extern "C" FILE *__wrap_fopen(const char *path, const char *mode) {
    service(path);
    if (t_self != g_tasks[0]) svcSleepThread((s64)sim.fsCostMs * 1000000);  // task 0 is the test itself
    if (sim.fsBlockMs) {
        u32 ms = sim.fsBlockMs;
        sim.fsBlockMs = 0;
        svcSleepThread((s64)ms * 1000000);
        service(path);  // still allowed when it finishes?
    }
    return __real_fopen(path, mode);
}

// ---------------------------------------------------------------------------
// System services
// ---------------------------------------------------------------------------
static u32 g_hosver;
u32 hosversionGet(void) { return g_hosver; }
void hosversionSet(u32 v) { g_hosver = v; }
Result smInitialize(void) { return 0; }
void smExit(void) {}
Result smGetService(Service *, const char *name) { service(name); return 0; }
void serviceClose(Service *) {}
Result fsInitialize(void) { return 0; }
void fsExit(void) {}
Result fsdevMountSdmc(void) { return 0; }
void fsdevUnmountAll(void) {}
void diagAbortWithResult(Result) { fail("diagAbort"); }
Result setsysInitialize(void) { return 0; }
void setsysExit(void) {}
Result setsysGetFirmwareVersion(SetSysFirmwareVersion *v) { *v = {(u8)HOSVER_MAJOR(sim.fw), (u8)HOSVER_MINOR(sim.fw), (u8)HOSVER_MICRO(sim.fw)}; return 0; }
Result setsysGetProductModel(SetSysProductModel *m) { *m = sim.model; return 0; }
Result setsysGetTvSettings(SetSysTvSettings *s) { service("set:sys"); *s = {0, sim.underscan}; return 0; }
Result setsysSetTvSettings(const SetSysTvSettings *s) { service("set:sys"); sim.underscan = s->underscan; return 0; }

// ---------------------------------------------------------------------------
// USB-C controller
// ---------------------------------------------------------------------------
struct Chip {
    bool present = false;
    Device dev;
    u64 pluggedAt = 0;
    bool host = true;
    u64 swapAt = NEVER;
    u8 last = 0;         // result of the last command
    u64 capsAt = NEVER;  // capabilities readable from here on
    u8 cfg[6] = {0};
    bool dpEn = false;
    u64 hpdAt = NEVER;
    u8 reg = 0;
};
static Chip chip;
static u8 g_message[5];  // incoming message register: keeps its content across replugs

static bool dockActive(void) {
    return chip.present && chip.dev.dock && g_now >= chip.pluggedAt + chip.dev.dockDelayMs * 1000000ull;
}
static bool hpd(void) { return chip.dpEn && chip.dev.ready && g_now >= chip.hpdAt; }

static u16 regStatus1(void) {
    if (!chip.present) return 0x0020;
    bool host = chip.host || g_now >= chip.swapAt;
    // Real values: glasses 9680, charger 4e80 (or 4de0 while the console is the USB device).
    return (u16)((chip.dev.powersConsole ? 0x4c80 : 0x9480) | (host ? 0x0200 : 0x0100) | (chip.last << 4));
}
static u16 regDp(void) {
    if (!chip.present) return 0;
    if (dockActive()) return chip.dev.dockTv ? 0x808a : 0x800a;
    if (!chip.dpEn) return 0x4000;
    return hpd() ? 0x808a : 0x800a;
}

void plug(const Device &d) {
    chip = Chip();
    chip.present = true;
    chip.dev = d;
    chip.pluggedAt = g_now;
    chip.host = !d.powersConsole || d.consoleSwapsRole;
    static const u8 identity[5] = {0x14, 0x41, 0xa0, 0x00, 0xff};
    if (d.identity) memcpy(g_message, identity, sizeof(identity));
}
void unplug(void) { chip = Chip(); }
Device *plugged(void) { return &chip.dev; }

static void chipCommand(u16 cmd) {
    sim.chipCommands++;
    if (!chip.present) { chip.last = 4; return; }
    if (chip.dev.dock) fail("module sent command %04x to a dock the console is using", cmd);
    chip.last = 0;
    switch (cmd) {
        case 0x3131:
            sim.dpEnters++;
            if (chip.dev.video && (chip.host || g_now >= chip.swapAt)) chip.capsAt = g_now + chip.dev.capsDelayMs * 1000000ull;
            else chip.last = 6;
            break;
        case 0x3636:
            if (!chip.dev.video) { chip.last = 7; break; }
            if (g_now < chip.capsAt || chip.cfg[1] != 4 || chip.cfg[2] != 6) { chip.last = 4; break; }
            sim.lastPin = chip.cfg[3];
            if (chip.cfg[3] & chip.dev.accepts) {
                chip.dpEn = true;
                chip.hpdAt = g_now + chip.dev.hpdDelayMs * 1000000ull;
            } else chip.last = 6;
            break;
        case 0x3434: break;
        case 0x3B3B:
            chip.dpEn = false;
            chip.capsAt = chip.hpdAt = NEVER;
            break;
        case 0x1818:
            if (chip.dev.canSwapRole) chip.swapAt = g_now + 300000000ull;
            else chip.last = 6;
            break;
        default: fail("unknown chip command %04x", cmd);
    }
}

static void chipReadReg(u8 reg, u8 *out, size_t size) {
    u8 v[16] = {0};
    auto put16 = [&](u16 x) { v[0] = (u8)x; v[1] = (u8)(x >> 8); };
    auto put32 = [&](int at, u32 x) { memcpy(v + at, &x, 4); };
    u64 glitchClock = simNowMs() + sim.glitchOffsetMs;
    bool glitch = sim.glitches && glitchClock % sim.glitchEveryMs < 150;
    u64 round = glitchClock / sim.glitchEveryMs % 3;  // both registers, STATUS1 only, DP_STATUS only
    if (reg == 0x03 && !(glitch && round != 2)) put16(regStatus1());
    if (reg == 0x18 && !(glitch && round != 1)) put16(regDp());
    if (reg == 0x08 && chip.present && (chip.dev.powersConsole || chip.dev.dock)) {
        v[0] = 8;
        put32(1, (100u << 10) | (chip.dev.nintendoPdos ? 50 : 300) | (chip.dev.canSwapRole ? 1u << 25 : 0));
        put32(5, (300u << 10) | 260);
    }
    if (reg == 0x50) {
        if (g_now >= chip.capsAt) {
            memset(g_message, 0, sizeof(g_message));
            g_message[0] = 4;
            memcpy(g_message + 1, chip.dev.caps, 3);
        }
        memcpy(v, g_message, sizeof(g_message));
    }
    if ((reg == 0x08 || reg == 0x50) && glitch && round != 1) memset(v, 0, sizeof(v));
    memcpy(out, v, size);
}

Result i2cInitialize(void) { return 0; }
void i2cExit(void) {}
Result i2cOpenSession(I2cSession *, I2cDevice d) {
    CHECK(d == I2cDevice_Bm92t30mwv);
    return sim.i2cOpenFailNext > 0 ? (sim.i2cOpenFailNext--, 0x272) : 0;
}
Result i2csessionSendAuto(I2cSession *, const void *buf, size_t size, I2cTransactionOption) {
    service("i2c");
    const u8 *b = (const u8 *)buf;
    chip.reg = b[0];
    if (size == 3 && b[0] == 0x05) chipCommand((u16)(b[1] | (b[2] << 8)));
    else if (size == 6 && b[0] == 0x60) memcpy(chip.cfg, b, 6);
    else if (size != 1) fail("unexpected i2c write to %02x, %zu bytes", b[0], size);
    return 0;
}
Result i2csessionReceiveAuto(I2cSession *, void *buf, size_t size, I2cTransactionOption) {
    service("i2c");
    chipReadReg(chip.reg, (u8 *)buf, size);
    return 0;
}
Result i2csessionExecuteCommandList(I2cSession *, void *dst, size_t dstSize, const void *list, size_t listSize) {
    service("i2c");
    const u8 *l = (const u8 *)list;
    if (listSize != 5 || l[0] != 0x40 || l[1] != 1 || l[3] != 0xC1 || l[4] != dstSize) fail("bad i2c command list");
    if (sim.atomicReadsBroken) memset(dst, 0, dstSize);
    else chipReadReg(l[2], (u8 *)dst, dstSize);
    return 0;
}

// ---------------------------------------------------------------------------
// omm (operation mode)
// ---------------------------------------------------------------------------
Result fakeDispatch(Service *, u32 cmd, const u32 *in, u8 *out) {
    service("omm");
    if (cmd == 0) { *out = sim.ommPolicy == 2 || dockActive(); return 0; }
    CHECK(cmd == 10);
    if (sim.ommBlockMs) {
        u32 ms = sim.ommBlockMs;
        sim.ommBlockMs = 0;
        svcSleepThread((s64)ms * 1000000);
    }
    if (sim.ommFailNext > 0) { sim.ommFailNext--; return 0x258b1; }
    if (*in == 2 && !hpd()) fail("console docked before the display was ready");
    sim.ommPolicy = (int)*in;
    svcSleepThread(*in == 2 ? 1'100'000'000 : 560'000'000);  // measured in log.txt
    return 0;
}

// ---------------------------------------------------------------------------
// psc (sleep)
// ---------------------------------------------------------------------------
static int g_request = -1;
static bool g_registered = false;
static u64 g_beatAt = 0;  // when the heartbeat last moved, 0 = start over

Result pscmInitialize(void) { return 0; }
Result pscmGetPmModule(PscPmModule *, PscPmModuleId id, const u32 *, size_t n, bool) { CHECK(id == 126 && n == 0); g_registered = true; return 0; }
Result pscPmModuleFinalize(PscPmModule *) { return 0; }
void pscPmModuleClose(PscPmModule *) {}
Result eventWait(Event *, u64) {
    g_powerTask = t_self;
    while (g_request < 0) sleepUntil(NEVER);
    return 0;
}
Result pscPmModuleGetRequest(PscPmModule *, PscPmState *s, u32 *flags) { *s = (PscPmState)g_request; *flags = 0; return 0; }
Result pscPmModuleAcknowledge(PscPmModule *, PscPmState s) {
    CHECK((int)s == g_request);
    g_servicesDown = s != PscPmState_Awake;
    g_request = -1;
    return 0;
}

u32 psc(PscPmState state) {
    if (!g_registered || !g_powerTask) fail("psc module not ready");
    if (state == PscPmState_Awake) g_servicesDown = false;
    g_beatAt = 0;
    u64 start = g_now;
    g_request = (int)state;
    g_powerTask->wake = g_now;
    while (g_request >= 0) {
        if (g_now - start > 5000000000ull) fail("no answer to power state %d", state);
        svcSleepThread(1000000);
    }
    return (u32)((g_now - start) / 1000000);
}

void sleepConsole(u32 asleepMs) {
    for (PscPmState s : {PscPmState_ReadyAwaken, PscPmState_ReadySleep, PscPmState_ReadySleepCritical}) {
        u32 took = psc(s);
        if (took > 550) fail("power state %d held up for %u ms", s, took);
    }
    svcSleepThread((s64)asleepMs * 1000000);
    for (PscPmState s : {PscPmState_ReadyAwakenCritical, PscPmState_ReadyAwaken, PscPmState_Awake}) psc(s);
}

// ---------------------------------------------------------------------------
// Controllers
// ---------------------------------------------------------------------------
Result hidInitialize(void) { service("hid"); return 0; }
void hidInitializeNpad(void) {}
void padConfigureInput(u32, u32) {}
Result hidGetSixAxisSensorHandles(HidSixAxisSensorHandle *, s32, u32, u32) { service("hid"); return 0; }
Result hidStartSixAxisSensor(HidSixAxisSensorHandle) { service("hid"); return 0; }
size_t hidGetSixAxisSensorStates(HidSixAxisSensorHandle, HidSixAxisSensorState *s, size_t) { *s = {}; s->angular_velocity.x = 1; return 1; }
Result hidsysInitialize(void) { service("hid:sys"); return 0; }
Result hidsysIsHandheldHidsEnabled(bool *on) { service("hid:sys"); if (sim.fw < MAKEHOSVERSION(10, 0, 0)) return 1; *on = sim.handheldHids; return 0; }
Result hidsysEnableHandheldHids(void) { service("hid:sys"); sim.handheldHids = true; return 0; }
Result hidsysDisableHandheldHids(void) { service("hid:sys"); sim.handheldHids = false; return 0; }

static void hdls(void) {
    service("hid:dbg");
    if (sim.fw < MAKEHOSVERSION(7, 0, 0)) fail("hdls used on firmware below 7.0.0");
}
Result hiddbgInitialize(void) { hdls(); return 0; }
Result hiddbgAttachHdlsWorkBuffer(HiddbgHdlsSessionId *, void *, size_t) { hdls(); CHECK(!sim.padWorkBuffer); sim.padWorkBuffer = true; return 0; }
Result hiddbgReleaseHdlsWorkBuffer(HiddbgHdlsSessionId) { hdls(); CHECK(sim.padWorkBuffer && !sim.padAttached); sim.padWorkBuffer = false; return 0; }
Result hiddbgAttachHdlsVirtualDevice(HiddbgHdlsHandle *, const HiddbgHdlsDeviceInfo *) { hdls(); CHECK(sim.padWorkBuffer && !sim.padAttached); sim.padAttached = true; return 0; }
Result hiddbgDetachHdlsVirtualDevice(HiddbgHdlsHandle) { hdls(); CHECK(sim.padAttached); sim.padAttached = false; return 0; }
Result hiddbgSetHdlsState(HiddbgHdlsHandle, const HiddbgHdlsState *s) { hdls(); CHECK(sim.padAttached); sim.padStates++; sim.padLast = *s; return 0; }
Result hiddbgDumpHdlsStates(HiddbgHdlsSessionId, HiddbgHdlsStateList *l) {
    hdls();
    CHECK(sim.padWorkBuffer);
    l->total_entries = 0;
    auto add = [&](u8 type, u8 iface, HiddbgHdlsState st) {
        HiddbgHdlsStateListEntry &e = l->entries[l->total_entries++];
        e.device.deviceType = type;
        e.device.npadInterfaceType = iface;
        e.state = st;
    };
    HiddbgHdlsState left = {}, right = {};
    left.buttons = 0x100 | HidNpadButton_LeftSL;
    left.analog_stick_l = {111, 0};
    right.buttons = HidNpadButton_A;
    right.analog_stick_r = {0, 222};
    if (sim.railLeft) add(HidDeviceType_JoyLeft2, HidNpadInterfaceType_Rail, left);
    if (sim.railRight) add(HidDeviceType_JoyRight1, HidNpadInterfaceType_Rail, right);
    if (sim.padAttached) add(HidDeviceType_FullKey3, HidNpadInterfaceType_Bluetooth, sim.padLast);
    return 0;
}

// ---------------------------------------------------------------------------
// Scenario control
// ---------------------------------------------------------------------------
Result threadStart(Thread *t) { spawn(t->fn, t->arg); return 0; }

static void mainTask(void *) {
    __appInit();
    moduleMain(0, nullptr);
}

void simStart(const char *active) {
    t_self = new Task;
    t_self->wake = g_now;
    g_tasks.push_back(t_self);
    g_running = t_self;
    if (system("mkdir -p " STATE_DIR) != 0) _exit(3);
    if (active) setFlag(ACTIVE_FLAG, *active);
    spawn(mainTask, nullptr);
    svcSleepThread(1000000);
}

// Lets time pass and checks what the overlay relies on: a status that keeps moving.
void run(u32 ms) {
    static u64 lastBeat = 0;
    u64 end = g_now + ms * 1000000ull;
    while (g_now < end) {
        u64 next = g_now + 50000000;
        sleepUntil(next < end ? next : end);
        u64 hb = status().heartbeat;
        if (hb != lastBeat || !g_beatAt || g_servicesDown) { lastBeat = hb; g_beatAt = simNowMs(); }
        if (simNowMs() - g_beatAt > 7500) fail("no heartbeat for 7.5 s: the overlay would say the service is dead");
    }
}

void setFlag(const char *path, char value) {
    FILE *f = __real_fopen(path, "wb");
    fputc(value, f);
    fclose(f);
}

ArGlassesStatus status(void) {
    ArGlassesStatus s = {};
    FILE *f = __real_fopen(STATUS_FILE, "rb");
    if (!f) return s;
    if (fread(&s, sizeof(s), 1, f) != 1) s = {};
    fclose(f);
    return s;
}

std::string logText(void) {
    std::string out;
    FILE *f = __real_fopen(STATE_DIR "/log.txt", "rb");
    if (!f) return out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    fclose(f);
    return out;
}
