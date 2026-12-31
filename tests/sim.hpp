// A simulated Switch: USB-C controller, operation mode, sleep service, Joy-Cons, SD card, virtual clock.
#pragma once
#include <switch.h>
#include "ar_status.hpp"
#include <string>

// Something plugged into the USB-C port.
struct Device {
    bool video = true;              // answers as a DisplayPort device
    u8 caps[3] = {0x05, 0x04, 0};   // first bytes of its capabilities (default: the tested glasses)
    u8 accepts = 0x04;              // pin assignments that give a picture
    u32 capsDelayMs = 30;
    u32 hpdDelayMs = 150;           // from configure to "ready for a picture"
    bool ready = true;              // false: switched off, HPD never comes
    bool powersConsole = false;     // makes the console the USB device until roles are swapped
    bool canSwapRole = false;
    bool consoleSwapsRole = false;  // ... which the console has already done by itself (seen on real chargers)
    bool identity = false;          // leaves an identity reply in the message register
    bool dock = false;              // the console handles it by itself
    bool dockTv = true;             // ... with a TV that is on
    bool nintendoPdos = false;
    u32 dockDelayMs = 800;
};

struct Sim {
    // console
    u32 fw = MAKEHOSVERSION(23, 0, 1);
    SetSysProductModel model = SetSysProductModel_Nx;
    u32 underscan = 0;
    int ommPolicy = 0;          // 2 = docked output forced by the module
    int ommFailNext = 0;        // the next N policy calls fail
    u32 ommBlockMs = 0;         // the next policy call takes this long
    bool mayExit = false;       // the module is expected to stop
    int i2cOpenFailNext = 0;
    bool atomicReadsBroken = false;
    bool glitches = false;      // registers read 0000 for 150 ms at a time, sometimes only one of them
    u32 glitchEveryMs = 3000;
    u32 glitchOffsetMs = 0;
    u32 fsCostMs = 5;           // every fopen by the module (log.txt: about 5 ms per line)
    u32 fsBlockMs = 0;          // the next fopen takes this long
    // Joy-Cons
    bool railLeft = true, railRight = true;
    bool padWorkBuffer = false, padAttached = false;
    bool handheldHids = false;
    u64 padStates = 0;
    HiddbgHdlsState padLast = {};
    // counters
    int chipCommands = 0;
    int dpEnters = 0;
    u8 lastPin = 0;
};
extern Sim sim;

void simStart(const char *activeFlag);  // boots the module; time then advances through run()
void run(u32 ms);
template <class F> bool until(u32 timeoutMs, F cond) {
    for (u32 t = 0; t < timeoutMs; t += 50) {
        if (cond()) return true;
        run(50);
    }
    return cond();
}
u64 simNowMs(void);

void plug(const Device &d);
void unplug(void);
Device *plugged(void);

void setFlag(const char *path, char value);
ArGlassesStatus status(void);
std::string logText(void);

// Sends one power state to the module and waits for its answer. Returns how long that took.
u32 psc(PscPmState state);
void sleepConsole(u32 asleepMs);  // the full sequence: prepare, sleep, wake

// Called on any rule violation; also used by the scenarios.
void fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define CHECK(cond) do { if (!(cond)) fail("%s:%d: %s", __FILE__, __LINE__, #cond); } while (0)
