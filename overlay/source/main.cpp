// Switchlens: Tesla/Ultrahand overlay for the Switchlens sysmodule.
// Talks to the sysmodule only through small files in sdmc:/switch/switchlens/.
#define TESLA_INIT_IMPL
#include <tesla.hpp>
#include <switch.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "ar_status.hpp"

static bool g_fsMounted = false;
static u32  g_frame     = 0;

// Telemetry
static bool g_hbSeen    = false;   // heartbeat has changed at least once
static u64  g_lastHb    = 0;
static u32  g_hbFrame   = 0;       // frame of the last heartbeat change
static u32  g_state     = 0;
static u16  g_status1   = 0;
static u16  g_reason    = REASON_NONE;
static u16  g_flags     = 0;

// User intent (mirrors the flag files)
static bool g_arOn      = false;
static bool g_ctlOn     = true;
static bool g_v1Selected = false;  // an old 1.x install starts at boot instead of this one
static bool g_saveFailed = false;

static const tsl::Color kGreen (0x3, 0xD, 0x6, 0xF);
static const tsl::Color kYellow(0xF, 0xB, 0x2, 0xF);
static const tsl::Color kRed   (0xF, 0x4, 0x4, 0xF);
static const tsl::Color kBlue  (0x4, 0x9, 0xF, 0xF);
static const tsl::Color kGrey  (0x7, 0x7, 0x8, 0xF);
static const tsl::Color kCard  (0x2, 0x2, 0x3, 0xF);
static const tsl::Color kLine  (0x4, 0x4, 0x5, 0xF);
static const tsl::Color kWhite (0xF, 0xF, 0xF, 0xF);
static const tsl::Color kDim   (0x9, 0x9, 0xA, 0xF);

static bool readFlag(const char *path, bool def) {
    if (!g_fsMounted) return def;
    FILE *fp = fopen(path, "rb");
    if (!fp) return def;
    int c = fgetc(fp);
    fclose(fp);
    if (c == '1') return true;
    if (c == '0') return false;
    return def;
}

static void writeFlag(const char *path, bool on) {
    g_saveFailed = true;
    if (!g_fsMounted) return;
    mkdir(STATE_DIR, 0777);
    // Opening fails for the moment the sysmodule is reading the same file, so try a few times.
    for (int i = 0; i < 10 && g_saveFailed; i++) {
        if (i) svcSleepThread(10'000'000);
        FILE *fp = fopen(path, "wb");
        if (!fp) continue;
        bool ok = fputc(on ? '1' : '0', fp) != EOF;
        g_saveFailed = fclose(fp) != 0 || !ok;
    }
}

static bool fileExists(const char *path) {
    struct stat st;
    return g_fsMounted && stat(path, &st) == 0;
}

static void readStatus() {
    if (!g_fsMounted) return;
    g_v1Selected = fileExists(V1_BOOT_FLAG);
    FILE *fp = fopen(STATUS_FILE, "rb");
    if (!fp) return;
    ArGlassesStatus st;
    if (fread(&st, sizeof(st), 1, fp) == 1 && st.magic == STATUS_MAGIC && st.version == STATUS_VERSION) {
        if (g_lastHb != 0 && st.heartbeat != g_lastHb) {
            g_hbSeen = true;
            g_hbFrame = g_frame;
        }
        g_lastHb = st.heartbeat;
        g_state = st.state;
        g_status1 = st.status1;
        g_reason = st.reason;
        g_flags = st.flags;
    }
    fclose(fp);
}

struct Headline {
    const char *title;
    const char *sub;
    tsl::Color color;
};

static bool sysmoduleAlive() { return g_hbSeen && (g_frame - g_hbFrame) < 480; }  // ~8 s: after wake the console can hold a call for 5 s
static bool cablePresent()   { return (g_status1 & (1 << 7)) != 0; }
static bool arPossible()     { return g_reason != REASON_MODEL && g_reason != REASON_FIRMWARE && g_reason != REASON_CHIP; }

static Headline headline() {
    if (g_v1Selected) return {"Old version selected", "Reboot to use it. This one is off", kBlue};
    if (!sysmoduleAlive()) {
        if (!g_hbSeen && g_frame < 300) return {"Checking...", "Contacting the background service", kGrey};
        return {"Service not running", "Reboot to start it (boot2 flag set?)", kRed};
    }
    if (g_saveFailed) return {"Setting not saved", "The SD card is not writable", kRed};
    if (g_reason == REASON_MODEL) return {"Not supported", "The Switch Lite has no video output", kRed};
    if (g_reason == REASON_FIRMWARE) return {"Not supported", "Needs firmware 3.0.0 or newer", kRed};
    if (g_reason == REASON_CHIP) return {"USB-C not available", "Reboot, then check log.txt", kRed};
    if (g_state == STATE_ACTIVE) return {"AR is ON", "Input now on glasses", kGreen};
    if (g_state == STATE_NEGOTIATING) return {"Connecting...", "Talking to the display", kYellow};
    if (!cablePresent()) {
        if (g_arOn) return {"Waiting for a display", "AR starts when you plug it in", kYellow};
        return {"No display connected", "Plug it into the USB-C port", kGrey};
    }
    if (!g_arOn) return {"USB-C device connected", "AR is off. Switch it on below", kBlue};
    switch (g_reason) {
        case REASON_DOCK:      return {"Docked", "The console is using the port itself", kBlue};
        case REASON_NO_VIDEO:  return {"Not a display", "It did not accept a video link", kGrey};
        case REASON_NO_SIGNAL: return {"Display not ready", "Turn it on, then replug the cable", kRed};
        case REASON_OS:        return {"Could not switch", "Toggle AR off and on to retry", kRed};
        default:               return {"Starting...", "Device detected", kYellow};
    }
}

class GuiMain : public tsl::Gui {
public:
    GuiMain() {
        g_arOn  = readFlag(ACTIVE_FLAG, false);
        g_ctlOn = readFlag(JOY_FLAG, true);
        readStatus();
    }

    virtual tsl::elm::Element *createUI() override {
        auto *frame = new tsl::elm::OverlayFrame("Switchlens", "v" SWITCHLENS_VERSION "  -  USB-C displays");
        auto *list = new tsl::elm::List();

        // ---- status card ---------------------------------------------------
        list->addItem(new tsl::elm::CustomDrawer([](tsl::gfx::Renderer *r, s32 x, s32 y, s32 w, s32 h) {
            (void)h;
            Headline hl = headline();
            r->drawRect(x, y + 4, w, 150, kCard);
            r->drawCircle(x + 26, y + 36, 10, true, hl.color);
            r->drawString(hl.title, false, x + 48, y + 44, 26, kWhite);
            r->drawString(hl.sub, false, x + 20, y + 72, 16, kDim);
            r->drawRect(x + 14, y + 88, w - 28, 1, kLine);

            // USB-C row
            r->drawString("USB-C", false, x + 20, y + 118, 19, kDim);
            if (!sysmoduleAlive())   r->drawString("unknown",       false, x + 150, y + 118, 19, kGrey);
            else if (cablePresent()) r->drawString("Connected",     false, x + 150, y + 118, 19, kGreen);
            else                     r->drawString("Not connected", false, x + 150, y + 118, 19, kGrey);

            // Joy-Con row
            r->drawString("Joy-Cons", false, x + 20, y + 146, 19, kDim);
            if (!sysmoduleAlive() || !arPossible())     r->drawString("unknown",               false, x + 150, y + 146, 19, kGrey);
            else if (g_flags & FLAG_PAD_UNSUPPORTED)    r->drawString("Needs firmware 7.0.0",  false, x + 150, y + 146, 19, kGrey);
            else if (!g_ctlOn)                          r->drawString("Passthrough off",       false, x + 150, y + 146, 19, kGrey);
            else if (g_flags & FLAG_PAD_ATTACHED)       r->drawString("Pro Controller active", false, x + 150, y + 146, 19, kGreen);
            else if (g_state == STATE_ACTIVE)           r->drawString("None on the rails",     false, x + 150, y + 146, 19, kDim);
            else                                        r->drawString("Ready, starts with AR", false, x + 150, y + 146, 19, kDim);
        }), 166);

        // ---- controls ------------------------------------------------------
        list->addItem(new tsl::elm::CategoryHeader("Controls"));

        auto *arToggle = new tsl::elm::ToggleListItem("AR Display", g_arOn);
        arToggle->setStateChangedListener([](bool on) {
            g_arOn = on;
            writeFlag(ACTIVE_FLAG, on);
        });
        list->addItem(arToggle);

        auto *ctlToggle = new tsl::elm::ToggleListItem("Joy-Con Support", g_ctlOn);
        ctlToggle->setStateChangedListener([](bool on) {
            g_ctlOn = on;
            writeFlag(JOY_FLAG, on);
        });
        list->addItem(ctlToggle);

        if (fileExists(V1_DIR "/exefs.nsp")) {
            auto *v1Toggle = new tsl::elm::ToggleListItem("Use old version", g_v1Selected);
            v1Toggle->setStateChangedListener([](bool on) {
                if (on) {
                    mkdir(V1_DIR "/flags", 0777);
                    writeFlag(V1_BOOT_FLAG, true);
                } else {
                    g_saveFailed = remove(V1_BOOT_FLAG) != 0;
                }
                readStatus();
            });
            list->addItem(v1Toggle);
        }

        // ---- help ----------------------------------------------------------
        list->addItem(new tsl::elm::CustomDrawer([](tsl::gfx::Renderer *r, s32 x, s32 y, s32 w, s32 h) {
            (void)w;
            (void)h;
            r->drawString("AR Display sends the console picture", false, x + 6, y + 24, 15, kDim);
            r->drawString("to a USB-C display. Unplugging returns it.", false, x + 6, y + 44, 15, kDim);
            r->drawString("Joy-Con Support makes Joy-Cons on the rails", false, x + 6, y + 74, 15, kDim);
            r->drawString("work as a wireless Pro Controller while AR", false, x + 6, y + 94, 15, kDim);
            r->drawString("is on (needed for Mario Kart 8 Deluxe).", false, x + 6, y + 114, 15, kDim);
        }), 130);

        frame->setContent(list);
        return frame;
    }

    virtual void update() override {
        g_frame++;
        if (g_frame % 15 == 0) readStatus();
    }
};

class OverlaySwitchlens : public tsl::Overlay {
public:
    virtual void initServices() override {
        smInitialize();
        if (R_SUCCEEDED(fsdevMountSdmc())) g_fsMounted = true;
    }

    virtual void exitServices() override {
        if (g_fsMounted) {
            fsdevUnmountDevice("sdmc");
            g_fsMounted = false;
        }
        smExit();
    }

    virtual std::unique_ptr<tsl::Gui> loadInitialGui() override {
        return initially<GuiMain>();
    }
};

int main(int argc, char **argv) {
    return tsl::loop<OverlaySwitchlens>(argc, argv);
}
