#include "pd_chip.hpp"
#include "dp_alt.hpp"
#include "util.hpp"
#include <string.h>

#define REG_STATUS1      0x03
#define REG_COMMAND      0x05
#define REG_SOURCE_PDOS  0x08
#define REG_DP_STATUS    0x18
#define REG_INCOMING_VDM 0x50
#define REG_OUTGOING_VDM 0x60

#define CMD_DR_SWAP              0x1818
#define CMD_DP_ENTER_MODE        0x3131
#define CMD_START_HPD            0x3434
#define CMD_DP_CFG_AND_START_HPD 0x3636
#define CMD_STOP_HPD_EXIT_DP     0x3B3B

#define STATUS1_CMD_BUSY       0x2000
#define STATUS1_POWERS_DEVICE  0x1000  // clear while a charger, dock or powered hub feeds the console
#define STATUS1_DATA_ROLE(s)   (((s) >> 8) & 3)
#define STATUS1_LAST_RESULT(s) (((s) >> 4) & 7)  // 0 = completed
#define DATA_ROLE_UFP          1  // we are the USB device; DP Alt Mode needs us to be the host
#define DATA_ROLE_DFP          2

#define CONNECT_ATTEMPTS  3
#define CAPS_TIMEOUT_MS   500
#define CAPS_STALE_MS     200
#define HPD_FIRST_WAIT_MS 5000  // some displays need seconds to start; leaving DP mode too early loses them
#define HPD_RETRY_WAIT_MS 2000
#define HPD_NO_DP_WAIT_MS 1000  // the chip did not even enter DP mode
#define POLL_MS           100
#define UNPLUG_POLLS      5

static I2cSession g_i2c;
static bool g_atomicReads = false;

// The register select and the read go out as one command list, which holds the bus for both. As two
// calls, the console's own USB service can select another register in between and we read that one.
static Result bmReadAtomic(u8 reg, void *buf, size_t size) {
    const u8 list[] = {
        (u8)(0 | (I2cTransactionOption_Start << 6)), 1, reg,  // send
        (u8)(1 | (I2cTransactionOption_All << 6)), (u8)size,  // receive
    };
    return i2csessionExecuteCommandList(&g_i2c, buf, size, list, sizeof(list));
}

static Result bmReadSplit(u8 reg, void *buf, size_t size) {
    Result rc = i2csessionSendAuto(&g_i2c, &reg, 1, I2cTransactionOption_Start);
    if (R_FAILED(rc)) return rc;
    return i2csessionReceiveAuto(&g_i2c, buf, size, I2cTransactionOption_All);
}

static Result bmRead(u8 reg, void *buf, size_t size) {
    return g_atomicReads ? bmReadAtomic(reg, buf, size) : bmReadSplit(reg, buf, size);
}

Result chipOpen(void) {
    Result rc = i2cInitialize();
    if (R_FAILED(rc)) return rc;
    rc = i2cOpenSession(&g_i2c, I2cDevice_Bm92t30mwv);
    if (R_FAILED(rc)) {
        i2cExit();
        return rc;
    }
    // Use atomic reads only if this firmware demonstrably returns the same value for both ways.
    u16 a = 0, s = 0;
    Result ra = 0;
    for (int i = 0; i < 5 && !g_atomicReads; i++) {
        if (i) sleepMs(20);
        ra = bmReadAtomic(REG_STATUS1, &a, sizeof(a));
        Result rs = bmReadSplit(REG_STATUS1, &s, sizeof(s));
        g_atomicReads = R_SUCCEEDED(ra) && R_SUCCEEDED(rs) && a == s && a != 0;
    }
    logLine("chip: atomic reads %s (rc=0x%x %04x/%04x)", g_atomicReads ? "on" : "off", ra, a, s);
    return 0;
}

static Result bmRead16(u8 reg, u16 *out) {
    u8 b[2] = {0, 0};
    Result rc = bmRead(reg, b, sizeof(b));
    *out = R_SUCCEEDED(rc) ? (u16)(b[0] | (b[1] << 8)) : 0;
    return rc;
}

static Result bmCmd(u16 cmd) {
    const u8 b[3] = {REG_COMMAND, (u8)(cmd & 0xFF), (u8)(cmd >> 8)};
    return i2csessionSendAuto(&g_i2c, b, sizeof(b), I2cTransactionOption_All);
}

ChipRegs chipReadRegs(void) {
    ChipRegs r = {};
    r.rc = bmRead16(REG_STATUS1, &r.status1);
    if (R_SUCCEEDED(r.rc)) r.rc = bmRead16(REG_DP_STATUS, &r.dp);
    return r;
}

bool chipSeesNintendoDock(void) {
    u8 pdos[9] = {0};
    for (int i = 0; i < 3 && pdos[0] == 0; i++) {
        if (i) sleepMs(80);
        if (R_FAILED(bmRead(REG_SOURCE_PDOS, pdos, sizeof(pdos)))) pdos[0] = 0;
    }
    return pdoIsNintendoDock(pdos);
}

// STATUS1 is never 0 with a cable in, so 0 is a glitch: read again instead of deciding on it.
// Returns false on abort.
static bool readStatus1(WaitFn wait, u16 *st1) {
    for (int i = 0; i < 10; i++) {
        if (R_SUCCEEDED(bmRead16(REG_STATUS1, st1)) && *st1 != 0) break;
        if (!wait(20)) return false;
    }
    return true;
}

// Sends a command, gives it at least `minMs`, then waits until the chip is no longer busy with it.
// Returns false if the sequence was aborted.
static bool runCommand(const char *name, u16 cmd, u32 minMs, WaitFn wait) {
    Result rc = bmCmd(cmd);
    if (!wait(minMs)) return false;
    u16 st1 = 0;
    for (int i = 0; i < 10; i++) {
        if (!readStatus1(wait, &st1)) return false;
        if (!(st1 & STATUS1_CMD_BUSY)) break;
        if (!wait(50)) return false;
    }
    if (R_FAILED(rc) || (st1 & STATUS1_CMD_BUSY) || STATUS1_LAST_RESULT(st1) != 0)
        logLine("chip: %s rc=0x%x status1=%04x", name, rc, st1);
    return true;
}

// A display or hub that also powers the console makes the console the USB device. DP Alt Mode can
// only be started by the host side, so ask for the roles to be swapped. Returns false on abort.
static bool takeHostRole(WaitFn wait, bool *host) {
    u16 st1 = 0;
    if (!readStatus1(wait, &st1)) return false;
    *host = STATUS1_DATA_ROLE(st1) != DATA_ROLE_UFP;
    if (*host) return true;

    u8 pdos[5] = {0};
    bool canSwap = false;
    for (int i = 0; i < 3 && !canSwap; i++) {
        if (i && !wait(80)) return false;
        canSwap = R_SUCCEEDED(bmRead(REG_SOURCE_PDOS, pdos, sizeof(pdos))) && pdoDualRoleData(pdos);
    }
    logLine("chip: port is powered from outside (status1=%04x), data role swap %s", st1, canSwap ? "offered" : "not offered");
    if (!canSwap) return true;

    if (!runCommand("data role swap", CMD_DR_SWAP, 100, wait)) return false;
    for (int i = 0; i < 10; i++) {
        if (!readStatus1(wait, &st1)) return false;
        *host = STATUS1_DATA_ROLE(st1) == DATA_ROLE_DFP;
        if (*host) break;
        if (!wait(POLL_MS)) return false;
    }
    logLine("chip: data role swap %s (status1=%04x)", *host ? "done" : "failed", st1);
    return true;
}

// Reads the device's capabilities. The chip keeps the last message even across a replug, so one that
// equals `before` may be from an earlier device; give a new answer a moment to replace it.
static bool readCaps(const u8 before[5], u32 staleMs, WaitFn wait, u8 vdm[5], DpCaps *caps) {
    for (u32 waited = 0; waited <= CAPS_TIMEOUT_MS; waited += POLL_MS) {
        if (R_SUCCEEDED(bmRead(REG_INCOMING_VDM, vdm, 5))) *caps = dpParseCaps(vdm);
        if (caps->video && (memcmp(before, vdm, 5) != 0 || waited >= staleMs)) return true;
        if (!wait(POLL_MS)) return false;
    }
    return true;
}

// Polls DP_STATUS until HPD is up or time runs out. Returns false on abort or unplug.
static bool waitForHpd(u32 maxMs, WaitFn wait, u16 *dp) {
    int absent = 0;
    for (u32 waited = 0;; waited += POLL_MS) {
        ChipRegs r = chipReadRegs();
        if (R_SUCCEEDED(r.rc) && r.dp != 0) *dp = r.dp;  // 0 is a glitch; it must not cut the wait short
        if (dpLinkUp(*dp)) return true;
        absent = (R_SUCCEEDED(r.rc) && (r.status1 & STATUS1_INSERT)) ? 0 : absent + 1;
        if (absent >= UNPLUG_POLLS) return false;
        u32 limit = !(*dp & DP_STATUS_DP_EN) ? HPD_NO_DP_WAIT_MS : maxMs;
        if (waited >= limit) return true;
        if (!wait(POLL_MS)) return false;
    }
}

ConnectResult chipConnect(WaitFn wait) {
    bool host = true, sawVideo = false, dpStarted = false;
    if (!takeHostRole(wait, &host)) return ConnectResult::Aborted;

    for (int attempt = 1; attempt <= CONNECT_ATTEMPTS; attempt++) {
        if (attempt > 1) {
            bmCmd(CMD_STOP_HPD_EXIT_DP);
            if (!wait(300)) return ConnectResult::Aborted;
        }
        u8 before[5] = {0}, vdm[5] = {0};
        DpCaps caps = {};
        bmRead(REG_INCOMING_VDM, before, sizeof(before));
        if (!runCommand("DP enter", CMD_DP_ENTER_MODE, 50, wait)) return ConnectResult::Aborted;
        // Configuring before a slow display has answered fails, so if the first attempt did, wait for longer.
        if (!readCaps(before, attempt == 1 ? CAPS_STALE_MS : CAPS_TIMEOUT_MS, wait, vdm, &caps)) return ConnectResult::Aborted;
        if (!caps.video) {
            logLine("chip attempt %d: no DisplayPort capabilities [%02x %02x %02x %02x %02x]", attempt, vdm[0], vdm[1],
                    vdm[2], vdm[3], vdm[4]);
            if (!host) break;             // charger, or a hub that will not swap roles
            if (attempt == 1) continue;   // the later attempts try both common pin assignments blindly
        }

        u8 pin = dpPickPin(caps.pins, attempt);
        const u8 cfg[6] = {REG_OUTGOING_VDM, 0x04, 0x06, pin, 0x00, 0x00};
        Result rc = i2csessionSendAuto(&g_i2c, cfg, sizeof(cfg), I2cTransactionOption_All);
        if (!wait(30)) return ConnectResult::Aborted;
        if (!runCommand("DP configure", CMD_DP_CFG_AND_START_HPD, 50, wait)) return ConnectResult::Aborted;
        if (!runCommand("start HPD", CMD_START_HPD, 50, wait)) return ConnectResult::Aborted;

        u16 dp = 0;
        // The first time DP mode really starts, a slow display gets the long wait.
        if (!waitForHpd(dpStarted ? HPD_RETRY_WAIT_MS : HPD_FIRST_WAIT_MS, wait, &dp)) return ConnectResult::Aborted;
        dpStarted = dpStarted || (dp & DP_STATUS_DP_EN);
        logLine("chip attempt %d: caps [%02x %02x %02x %02x %02x] pin=%02x cfg rc=0x%x dp=%04x", attempt, vdm[0], vdm[1],
                vdm[2], vdm[3], vdm[4], pin, rc, dp);
        if (dpLinkUp(dp)) return ConnectResult::LinkUp;

        // Capabilities alone prove nothing: with a charger they are left over from the display before it.
        // A device that feeds the console has to actually enter DP mode to count as a display.
        u16 st1 = 0;
        if (!readStatus1(wait, &st1)) return ConnectResult::Aborted;
        sawVideo = sawVideo || (dp & DP_STATUS_DP_EN) || (caps.video && (st1 & STATUS1_POWERS_DEVICE));
    }
    chipExitDp();
    return sawVideo ? ConnectResult::NoSignal : ConnectResult::NoVideo;
}

void chipExitDp(void) {
    Result rc = bmCmd(CMD_STOP_HPD_EXIT_DP);
    sleepMs(50);
    logLine("chip: exit DP mode rc=0x%x", rc);
}
