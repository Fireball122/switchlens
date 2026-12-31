// Runs the real sysmodule code against the simulated console in sim.cpp.
// Each scenario runs in its own process and its own empty SD card folder.
#include "dp_alt.hpp"
#include "sim.hpp"
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static bool arOn(void) { return sim.ommPolicy == 2; }
static bool logHas(const char *text) { return logText().find(text) != std::string::npos; }

static Device glasses(void) { return Device(); }

static void startWithPicture(const Device &d) {
    simStart("1");
    run(16000);
    plug(d);
    CHECK(until(15000, arOn));
    CHECK(until(3000, [] { return status().state == STATE_ACTIVE; }));
}

// --- message decoding ------------------------------------------------------
static void parsing(void) {
    const u8 tested[] = {4, 0x05, 0x04, 0, 0}, socket[] = {4, 0x45, 0, 0x0C, 0}, dock[] = {4, 0x05, 0, 0x08, 0};
    const u8 sourceOnly[] = {4, 0x06, 0x04, 0, 0}, empty[] = {0, 0, 0, 0, 0}, noPins[] = {4, 0x05, 0, 0, 0};
    const u8 chargerIdentity[] = {0x14, 0x41, 0xa0, 0x00, 0xff};
    CHECK(dpParseCaps(tested).video && dpParseCaps(tested).pins == DP_PIN_C);
    CHECK(dpParseCaps(socket).pins == (DP_PIN_C | DP_PIN_D));
    CHECK(dpParseCaps(dock).pins == DP_PIN_D);
    CHECK(!dpParseCaps(sourceOnly).video && !dpParseCaps(empty).video && !dpParseCaps(chargerIdentity).video);
    CHECK(dpParseCaps(noPins).video && dpParseCaps(noPins).pins == 0);
    CHECK(dpPickPin(DP_PIN_C | DP_PIN_D, 1) == DP_PIN_C && dpPickPin(DP_PIN_C | DP_PIN_D, 2) == DP_PIN_D);
    CHECK(dpPickPin(DP_PIN_E, 1) == DP_PIN_E && dpPickPin(DP_PIN_E, 3) == DP_PIN_E);
    CHECK(dpPickPin(0, 3) == DP_PIN_D && dpPickPin(0, 2) == DP_PIN_C);
}

// --- displays --------------------------------------------------------------
static void normalGlasses(void) {
    startWithPicture(glasses());
    CHECK(sim.dpEnters == 1 && sim.lastPin == DP_PIN_C);
    unplug();
    CHECK(until(3000, [] { return !arOn(); }));
    run(1000);
    CHECK(status().state == STATE_IDLE && !sim.padAttached);
    plug(glasses());
    CHECK(until(10000, arOn));
}
static void pluggedAtBoot(void) {
    plug(glasses());
    simStart("1");
    run(10000);
    CHECK(!arOn());
    CHECK(until(20000, arOn));
}
static void socketDisplay(void) {
    Device d;
    d.caps[0] = 0x45; d.caps[1] = 0; d.caps[2] = 0x08;
    d.accepts = DP_PIN_D;
    startWithPicture(d);
    CHECK(sim.dpEnters == 1);
}
static void pinEOnly(void) {
    Device d;
    d.caps[1] = d.accepts = DP_PIN_E;
    startWithPicture(d);
}
static void secondPinWorks(void) {
    Device d;
    d.caps[1] = DP_PIN_C | DP_PIN_D;
    d.accepts = DP_PIN_D;
    startWithPicture(d);
    CHECK(sim.lastPin == DP_PIN_D);
}
static void slowDisplay(void) {
    Device d;
    d.capsDelayMs = 400;
    d.hpdDelayMs = 4500;
    startWithPicture(d);
    if (sim.glitches) return;  // may take a second attempt
    CHECK(sim.dpEnters == 1);
    unplug();  // the chip keeps the old answer, so the next one is easily mistaken for early
    run(3000);
    plug(d);
    CHECK(until(12000, arOn));
}
static void unreadableCaps(void) {
    Device d;
    memset(d.caps, 0, sizeof(d.caps));
    d.accepts = getenv("PIN_C") ? DP_PIN_C : DP_PIN_D;
    startWithPicture(d);
}
static void poweredDisplay(void) {
    Device d;
    d.powersConsole = d.canSwapRole = true;
    startWithPicture(d);
    CHECK(logHas("data role swap done"));
}
static void otherDisplayNext(void) {
    startWithPicture(glasses());
    unplug();
    run(3000);
    Device d;  // the chip still holds the glasses' capabilities (pin C)
    d.caps[1] = d.accepts = DP_PIN_D;
    d.capsDelayMs = 120;
    plug(d);
    CHECK(until(10000, arOn));
    CHECK(sim.dpEnters == 2);
}
static void displayNeverReady(void) {
    simStart("1");
    run(16000);
    Device d;
    d.ready = false;
    plug(d);
    run(90000);
    CHECK(!arOn() && status().state == STATE_IDLE && status().reason == REASON_NO_SIGNAL);
    int before = sim.chipCommands;
    run(30000);
    CHECK(sim.chipCommands == before);  // gave up
    plugged()->ready = true;
    setFlag(ACTIVE_FLAG, '0');
    run(1000);
    setFlag(ACTIVE_FLAG, '1');
    CHECK(until(10000, arOn));
}
static void displaySwitchedOff(void) {
    startWithPicture(glasses());
    plugged()->ready = false;
    CHECK(until(12000, [] { return !arOn(); }));
    run(20000);
    CHECK(!arOn() && status().reason == REASON_NO_SIGNAL && sim.dpEnters == 1);
    plugged()->ready = true;
    CHECK(until(5000, arOn));
    CHECK(sim.dpEnters == 1);  // the link was kept
}

// --- things that are not displays ------------------------------------------
static void notADisplay(bool powers) {
    simStart("1");
    run(16000);
    Device d;
    d.video = false;
    d.powersConsole = powers;
    plug(d);
    run(20000);
    CHECK(!arOn() && status().reason == REASON_NO_VIDEO && status().state == STATE_IDLE);
    int before = sim.chipCommands;
    run(30000);
    CHECK(sim.chipCommands == before);
}
static void charger(void) { notADisplay(true); }
// The user's charger, as recorded in log.txt: the console is already the USB host.
static Device realCharger(void) {
    Device d;
    d.video = false;
    d.powersConsole = d.consoleSwapsRole = true;
    return d;
}
static void checkIgnored(void) {
    run(15000);
    CHECK(!arOn() && status().reason == REASON_NO_VIDEO);
    int before = sim.chipCommands;
    run(30000);
    CHECK(sim.chipCommands == before);
}
static void realChargerAtBoot(void) {
    Device d = realCharger();
    d.identity = true;
    plug(d);
    simStart("1");
    run(16000);
    checkIgnored();
}
static void realChargerAfterGlasses(void) {
    startWithPicture(glasses());
    unplug();
    run(3000);
    plug(realCharger());
    checkIgnored();
    unplug();
    run(3000);
    plug(glasses());
    CHECK(until(10000, arOn));
}
static void usbStick(void) { notADisplay(false); }

static void dock(Device d) {
    d.dock = d.powersConsole = true;
    simStart("1");
    run(16000);
    plug(d);
    run(30000);
    CHECK(status().reason == REASON_DOCK && sim.ommPolicy == 0 && sim.chipCommands == 0 && !sim.padAttached);
    unplug();
    run(3000);
    CHECK(status().reason == REASON_NONE);
    plug(glasses());
    CHECK(until(10000, arOn));
}
static void dockWithTv(void) { dock(Device()); }
static void dockTvOff(void) { Device d; d.dockTv = false; dock(d); }
static void slowNintendoDock(void) { Device d; d.nintendoPdos = true; d.dockDelayMs = 4000; dock(d); }

// --- toggling and faults ---------------------------------------------------
static void toggle(void) {
    startWithPicture(glasses());
    for (int i = 0; i < 5; i++) {
        setFlag(ACTIVE_FLAG, '0');
        CHECK(until(2000, [] { return !arOn(); }));
        run(2000);
        setFlag(ACTIVE_FLAG, '1');
        CHECK(until(5000, arOn));
    }
    CHECK(sim.dpEnters == 1);
}
static void toggleOffWhileConnecting(void) {
    simStart("1");
    run(16000);
    Device d;
    d.hpdDelayMs = 4000;
    plug(d);
    CHECK(until(5000, [] { return sim.dpEnters == 1; }));
    run(500);
    setFlag(ACTIVE_FLAG, '0');
    run(10000);
    CHECK(!arOn() && status().state == STATE_IDLE);
    setFlag(ACTIVE_FLAG, '1');
    CHECK(until(10000, arOn));
}
static void unplugWhileConnecting(void) {
    simStart("1");
    run(16000);
    Device d;
    d.hpdDelayMs = 4000;
    plug(d);
    CHECK(until(5000, [] { return sim.dpEnters == 1; }));
    run(500);
    unplug();
    run(5000);
    CHECK(!arOn() && status().state == STATE_IDLE && sim.dpEnters == 1);
    plug(glasses());
    CHECK(until(10000, arOn));
}
static void quickReplug(void) {
    startWithPicture(glasses());
    for (u32 gap : {200u, 600u, 1100u, 1300u}) {
        unplug();
        run(gap);
        plug(glasses());
        run(500);
        CHECK(until(20000, [] { return arOn() && status().state == STATE_ACTIVE && (status().dp_status & 0x8080) == 0x8080; }));
        run(3000);
        CHECK(arOn());
    }
}
static void registerGlitches(void) {
    sim.glitches = true;
    startWithPicture(glasses());
    for (int i = 0; i < 600; i++) {
        run(100);
        CHECK(arOn());
    }
    CHECK(sim.dpEnters == 1);
}
// Runs fn(value) for values first, first + step, ... each in its own process and folder, a few at a time.
static void sweep(const char *what, u32 first, u32 end, u32 step, void (*fn)(u32)) {
    if (const char *only = getenv("VALUE")) return fn((u32)atoi(only));  // replay one failure, with its log
    std::map<pid_t, u32> running;
    int bad = 0;
    auto reap = [&] {
        int st = 0;
        pid_t pid = wait(&st);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) { bad++; if (bad <= 5) fprintf(stderr, "    failed with %s %u\n", what, running[pid]); }
        running.erase(pid);
    };
    for (u32 v = first; v < end; v += step) {
        pid_t pid = fork();
        if (pid == 0) {
            char dir[] = "/tmp/switchlens-test-XXXXXX";
            if (!mkdtemp(dir) || chdir(dir) != 0 || !freopen("/dev/null", "w", stderr)) _exit(3);
            fn(v);
            _exit(0);
        }
        running[pid] = v;
        if (running.size() >= 6) reap();
    }
    while (!running.empty()) reap();
    if (bad) { fprintf(stderr, "    %d runs failed\n", bad); _exit(1); }
}

static void unpluggedAtTheLastMoment(void) {
    sweep("unplug delay", 0, 600, 5, [](u32 delay) {
        simStart("1");
        run(20000);
        plug(glasses());
        until(15000, [] { return sim.lastPin != 0; });
        for (u32 t = 0; t < delay; t += 5) { sim.fsBlockMs = 40; run(5); }
        unplug();
        run(6000);
        CHECK(sim.ommPolicy == 0 && status().state == STATE_IDLE);
    });
}
static void sleepWhileSwitchingBack(void) {
    sweep("sleep delay", 0, 1500, 25, [](u32 delay) {
        sim.underscan = 5;
        startWithPicture(glasses());
        setFlag(ACTIVE_FLAG, '0');
        run(delay);
        sleepConsole(5000);
        run(5000);
        CHECK(sim.ommPolicy == 0 && sim.underscan == 5);
    });
}

static void sleepCalledOffWhileSwitchingBack(void) {
    sweep("sleep delay", 0, 1500, 25, [](u32 delay) {
        sim.underscan = 5;
        startWithPicture(glasses());
        unplug();
        run(1000 + delay);
        psc(PscPmState_ReadyAwaken);
        run(800);
        psc(PscPmState_Awake);
        run(5000);
        CHECK(sim.ommPolicy == 0 && sim.underscan == 5);
    });
}
static void unpluggedAfterSleepCalledOff(void) {
    sweep("unplug delay", 0, 600, 20, [](u32 delay) {
        startWithPicture(glasses());
        psc(PscPmState_ReadyAwaken);
        run(500);
        psc(PscPmState_Awake);
        run(delay);
        unplug();
        run(5000);
        CHECK(sim.ommPolicy == 0 && status().state == STATE_IDLE);
    });
}

// The glitches start at every possible moment.
#define GLITCH_SWEEP(name, slowSd, scenario) \
    static void name(void) { \
        sweep("glitch offset", 0, 9000, 40, [](u32 offset) { \
            sim.glitches = true; \
            sim.glitchOffsetMs = offset; \
            sim.fsCostMs = slowSd; \
            scenario(); \
        }); \
    }
GLITCH_SWEEP(glitchesSlowDisplay, 5, slowDisplay)
GLITCH_SWEEP(glitchesPoweredDisplay, 40, poweredDisplay)
GLITCH_SWEEP(glitchesDock, 5, dockWithTv)
GLITCH_SWEEP(glitchesSlowDock, 5, slowNintendoDock)
GLITCH_SWEEP(glitchesToggle, 5, toggle)

// Random user behaviour and faults. sim.cpp checks the rules at every step; afterwards everything must be
// back to normal and a display must still work. SEEDS=n runs n of them, VALUE=n only that one.
static u32 g_rng;
static u32 rnd(u32 n) { g_rng = g_rng * 1664525u + 1013904223u; return (g_rng >> 8) % n; }
static void stressRun(u32 seed) {
    g_rng = seed * 2654435761u;
    sim.glitches = rnd(2);
    sim.glitchEveryMs = 500 + rnd(3000);
    sim.glitchOffsetMs = rnd(3000);
    sim.underscan = rnd(2) * 5;
    simStart(rnd(4) ? "1" : "0");
    run(100 + rnd(20000));
    if (system("mkdir -p " V1_DIR "/flags") != 0) fail("mkdir");
    for (int step = 0; step < 60; step++) {
        switch (rnd(12)) {
            case 0: case 1: case 2: {
                Device d;
                d.capsDelayMs = rnd(450);
                d.hpdDelayMs = rnd(4500);
                if (rnd(3) == 0) d.caps[1] = d.accepts = DP_PIN_D;
                if (rnd(4) == 0) d = realCharger();
                else if (rnd(5) == 0) d.powersConsole = d.canSwapRole = true;
                else if (rnd(6) == 0) d.ready = false;
                unplug();
                run(1500 + rnd(1000));
                plug(d);
                break;
            }
            case 3: unplug(); break;
            case 4: sleepConsole(rnd(30000)); break;
            case 5: psc(PscPmState_ReadyAwaken); run(rnd(2500)); psc(PscPmState_Awake); break;
            case 6: setFlag(ACTIVE_FLAG, rnd(3) ? '1' : '0'); break;
            case 7: setFlag(JOY_FLAG, (char)('0' + rnd(4))); break;
            case 8: sim.ommFailNext = (int)rnd(4); break;
            case 9: sim.fsBlockMs = rnd(400); break;
            case 10: sim.railLeft = rnd(2); sim.railRight = rnd(2); break;
            case 11: if (rnd(2)) setFlag(V1_BOOT_FLAG, '1'); else remove(V1_BOOT_FLAG); break;
        }
        run(rnd(3) ? rnd(1500) : rnd(12000));
    }
    remove(V1_BOOT_FLAG);
    unplug();
    run(20000);
    CHECK(sim.ommPolicy == 0 && !sim.padAttached && !sim.handheldHids && status().state == STATE_IDLE);
    setFlag(ACTIVE_FLAG, '0');
    run(2000);
    CHECK(sim.underscan == 0 || sim.underscan == 5);
    CHECK(access(STATE_DIR "/underscan.sav", F_OK) != 0);
    setFlag(ACTIVE_FLAG, '1');
    setFlag(JOY_FLAG, '1');
    sim.railLeft = true;
    plug(glasses());
    CHECK(until(30000, [] { return arOn() && sim.padAttached; }));
}
static void stress(void) {
    const char *many = getenv("SEEDS");
    sweep("seed", 1, (many ? (u32)atoi(many) : 100u) + 1, 1, stressRun);
}
static void atomicReadFallback(void) {
    sim.atomicReadsBroken = true;
    startWithPicture(glasses());
    CHECK(logHas("atomic reads off"));
}
static void chipOpensLate(void) {
    sim.i2cOpenFailNext = 3;
    simStart("1");
    run(3000);
    CHECK(status().reason == REASON_CHIP);
    run(16000);
    plug(glasses());
    CHECK(until(10000, arOn));
}
static void restoreFails(void) {
    startWithPicture(glasses());
    sim.ommFailNext = 8;
    unplug();
    CHECK(until(15000, [] { return !arOn(); }));
}
static void osRefusesDocking(void) {
    simStart("1");
    run(16000);
    sim.ommFailNext = 1;
    plug(glasses());
    CHECK(until(5000, [] { return sim.ommFailNext == 0; }));
    run(300);
    CHECK(status().state != STATE_ACTIVE && !sim.padAttached);
    CHECK(until(10000, arOn));
}
static void underscan(void) {
    sim.underscan = 7;
    startWithPicture(glasses());
    CHECK(sim.underscan == 0);
    unplug();
    CHECK(until(3000, [] { return sim.underscan == 7; }));
}
static void underscanAfterPowerLoss(void) {
    if (system("mkdir -p " STATE_DIR) != 0) fail("mkdir");
    setFlag(STATE_DIR "/underscan.sav", '7');
    simStart("0");
    run(1000);
    CHECK(sim.underscan == 7 && access(STATE_DIR "/underscan.sav", F_OK) != 0);
}

// --- sleep -----------------------------------------------------------------
static void sleepWithPicture(void) {
    startWithPicture(glasses());
    for (int i = 0; i < 3; i++) {
        sleepConsole(20000);
        CHECK(until(2000, [] { return !arOn(); }));
        CHECK(until(15000, arOn));
        run(3000);
    }
}
// The night recorded in log_prev.txt: glasses at bedtime, background wake-ups, a charger in the morning,
// and an omm call that hangs for 4.8 s and then fails.
static void realNight(void) {
    startWithPicture(glasses());
    sim.ommBlockMs = 4800;
    sim.ommFailNext = 1;
    for (PscPmState s : {PscPmState_ReadyAwaken, PscPmState_ReadySleep, PscPmState_ReadySleepCritical}) psc(s);
    plug(realCharger());
    for (int i = 0; i < 40; i++)
        for (PscPmState s : {PscPmState_ReadyAwakenCritical, PscPmState_ReadyAwaken, PscPmState_ReadySleep, PscPmState_ReadySleepCritical}) {
            psc(s);
            svcSleepThread(10'000'000'000);
        }
    for (PscPmState s : {PscPmState_ReadyAwakenCritical, PscPmState_ReadyAwaken, PscPmState_Awake}) psc(s);
    CHECK(until(8000, [] { return !arOn(); }));  // the console gets its own screen back
    checkIgnored();
}
static void sleepAtAnyMoment(void) {
    // Hits every phase of the negotiation; sim.cpp fails the run on any service call while asleep.
    simStart("1");
    run(16000);
    Device d;
    d.hpdDelayMs = 700;
    for (u32 at = 0; at < 3500; at += 70) {
        plug(d);
        run(at);
        sleepConsole(5000);
        CHECK(until(20000, arOn));
        unplug();
        CHECK(until(5000, [] { return !arOn(); }));
        run(1000);
    }
}
static void sleepWithSlowSdCard(void) {
    startWithPicture(glasses());
    sim.fsBlockMs = 450;
    while (sim.fsBlockMs) run(10);  // now a file access is under way
    sleepConsole(5000);
    CHECK(until(20000, arOn));
}
static void sleepCancelled(void) {
    startWithPicture(glasses());
    psc(PscPmState_ReadyAwaken);
    run(1000);
    psc(PscPmState_Awake);
    run(10000);
    CHECK(arOn() && status().state == STATE_ACTIVE && sim.dpEnters == 1);
}
static void swappedForDockWhileAsleep(void) {
    startWithPicture(glasses());
    psc(PscPmState_ReadyAwaken);
    psc(PscPmState_ReadySleep);
    Device d;
    d.dock = d.powersConsole = true;
    d.dockDelayMs = 0;
    plug(d);
    run(5000);
    // The wake cleanup takes the chip out of DP mode once; that is the only command allowed here.
    plugged()->dock = false;
    psc(PscPmState_Awake);
    run(1000);
    plugged()->dock = true;
    run(20000);
    CHECK(sim.ommPolicy == 0 && status().reason == REASON_DOCK);
}

// --- version 1 next to this one ------------------------------------------
static void selectV1(bool on) {
    if (system("mkdir -p " V1_DIR "/flags") != 0) fail("mkdir");
    if (on) setFlag(V1_BOOT_FLAG, '1');
    else remove(V1_BOOT_FLAG);
}
static void v1SelectedAtBoot(void) {
    selectV1(true);
    sim.mayExit = true;
    plug(glasses());
    simStart("1");
    svcSleepThread(40'000'000'000);
    CHECK(logHas("an old 1.x install is set to start at boot") && sim.chipCommands == 0 && !arOn());
}
static void v1SelectedWhileRunning(void) {
    startWithPicture(glasses());
    selectV1(true);
    CHECK(until(3000, [] { return !arOn(); }));
    run(5000);
    int before = sim.chipCommands;
    run(10000);
    CHECK(!arOn() && sim.chipCommands == before);
    selectV1(false);
    CHECK(until(5000, arOn));
}

// --- consoles --------------------------------------------------------------
static void switchLite(void) {
    sim.model = SetSysProductModel_Hoag;
    simStart("1");
    plug(glasses());
    run(40000);
    CHECK(status().reason == REASON_MODEL && sim.chipCommands == 0 && !arOn());
    sleepConsole(3000);
    run(5000);
}
static void otherModels(void) {
    sim.model = getenv("OLED") ? SetSysProductModel_Aula : SetSysProductModel_Iowa;
    startWithPicture(glasses());
}
static void firmware2(void) {
    sim.fw = MAKEHOSVERSION(2, 3, 0);
    simStart("1");
    plug(glasses());
    run(40000);
    CHECK(status().reason == REASON_FIRMWARE && sim.chipCommands == 0);
}
static void firmware5(void) {
    sim.fw = MAKEHOSVERSION(5, 1, 0);  // sim.cpp fails the run if hdls is touched below 7.0.0
    startWithPicture(glasses());
    run(5000);
    CHECK(!sim.padAttached && (status().flags & FLAG_PAD_UNSUPPORTED));
}

// --- Joy-Cons --------------------------------------------------------------
static void joyCons(void) {
    startWithPicture(glasses());
    run(2000);
    CHECK(sim.padAttached && (status().flags & FLAG_PAD_ATTACHED));
    CHECK(sim.padLast.buttons == (0x100 | HidNpadButton_A));
    CHECK(sim.padLast.analog_stick_l.x == 111 && sim.padLast.analog_stick_r.y == 222);
    u64 before = sim.padStates;
    run(1000);
    CHECK(sim.padStates - before > 110);
    setFlag(JOY_FLAG, '0');
    CHECK(until(2000, [] { return !sim.padAttached && !sim.padWorkBuffer; }));
    CHECK(arOn());
    setFlag(JOY_FLAG, '2');
    CHECK(until(2000, [] { return sim.padAttached; }));
    run(500);
    CHECK(sim.padLast.six_axis_sensor_angle.x == 1);
}
static void gyroOnOldFirmware(void) {
    sim.fw = MAKEHOSVERSION(8, 1, 0);  // cannot ask whether handheld sensors are on, must still turn them off again
    simStart("1");
    setFlag(JOY_FLAG, '2');
    run(16000);
    plug(glasses());
    CHECK(until(10000, [] { return sim.padAttached && sim.handheldHids; }));
    unplug();
    CHECK(until(5000, [] { return !sim.padAttached && !sim.handheldHids; }));
}
static void joyConsRemoved(void) {
    sim.railLeft = sim.railRight = false;
    startWithPicture(glasses());
    run(10000);
    CHECK(!sim.padAttached);
    sim.railLeft = sim.railRight = true;
    CHECK(until(2000, [] { return sim.padAttached; }));
    sim.railLeft = false;
    run(5000);
    CHECK(sim.padAttached);
    sim.railRight = false;
    CHECK(until(5000, [] { return !sim.padAttached; }));
    CHECK(arOn());
}

static const struct { const char *name; void (*fn)(void); } kScenarios[] = {
#define S(fn) {#fn, fn}
    S(parsing), S(normalGlasses), S(pluggedAtBoot), S(socketDisplay), S(pinEOnly), S(secondPinWorks), S(slowDisplay),
    S(unreadableCaps), S(otherDisplayNext), S(poweredDisplay), S(displayNeverReady), S(displaySwitchedOff), S(charger), S(realChargerAtBoot), S(realChargerAfterGlasses), S(usbStick),
    S(dockWithTv), S(dockTvOff), S(slowNintendoDock), S(toggle), S(toggleOffWhileConnecting), S(unplugWhileConnecting),
    S(quickReplug), S(registerGlitches), S(unpluggedAtTheLastMoment), S(glitchesSlowDisplay), S(glitchesPoweredDisplay),
    S(glitchesDock), S(glitchesSlowDock), S(sleepWhileSwitchingBack),
    S(sleepCalledOffWhileSwitchingBack), S(unpluggedAfterSleepCalledOff), S(glitchesToggle), S(stress), S(atomicReadFallback), S(chipOpensLate), S(restoreFails), S(osRefusesDocking),
    S(underscan), S(underscanAfterPowerLoss), S(sleepWithPicture), S(realNight), S(sleepAtAnyMoment), S(sleepWithSlowSdCard),
    S(sleepCancelled), S(swappedForDockWhileAsleep), S(v1SelectedAtBoot), S(v1SelectedWhileRunning), S(switchLite), S(otherModels), S(firmware2), S(firmware5),
    S(joyCons), S(gyroOnOldFirmware), S(joyConsRemoved),
#undef S
};

int main(int argc, char **argv) {
    int failed = 0, ran = 0;
    for (const auto &s : kScenarios) {
        if (argc > 1 && strcmp(argv[1], s.name) != 0) continue;
        ran++;
        fflush(NULL);
        pid_t pid = fork();
        if (pid == 0) {
            char dir[] = "/tmp/switchlens-test-XXXXXX";
            if (!mkdtemp(dir) || chdir(dir) != 0) _exit(3);
            s.fn();
            if (argc > 2) fputs(logText().c_str(), stdout);  // any second argument: show the module's log
            fflush(NULL);
            _exit(0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        bool ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
        printf("%s %s\n", ok ? "ok  " : "FAIL", s.name);
        failed += !ok;
    }
    printf("%d passed, %d failed\n", ran - failed, failed);
    return failed || !ran;
}
