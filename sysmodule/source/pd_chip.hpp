// BM92T36 USB-PD controller: DisplayPort Alt Mode on the USB-C port.
#pragma once
#include <switch.h>

#define STATUS1_INSERT  0x0080
#define DP_STATUS_DP_EN 0x8000
#define DP_STATUS_HPD   0x0080
#define DP_LINK_UP      (DP_STATUS_DP_EN | DP_STATUS_HPD)

static inline bool dpLinkUp(u16 dp) {
    return (dp & DP_LINK_UP) == DP_LINK_UP;
}

struct ChipRegs {
    Result rc;
    u16 status1;
    u16 dp;
};

enum class ConnectResult {
    LinkUp,
    NoVideo,   // the device never offered DisplayPort
    NoSignal,  // it did, but never signalled that it is ready (HPD low)
    Aborted,   // the wait function said stop, or the cable was pulled; the chip was left as it is
};

// Sleeps, and returns false if the sequence must stop at once without any further chip access.
typedef bool (*WaitFn)(u32 ms);

Result chipOpen(void);
ChipRegs chipReadRegs(void);

// Runs the DP Alt Mode sequence. On NoVideo and NoSignal the chip is taken out of DP mode again.
ConnectResult chipConnect(WaitFn wait);
void chipExitDp(void);

// True if the connected power source looks like Nintendo's dock, which the console handles itself.
bool chipSeesNintendoDock(void);
