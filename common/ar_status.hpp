// File protocol between the sysmodule and the overlay. Both sides include this header.
#pragma once
#include <stdint.h>

#ifndef SD_ROOT
#define SD_ROOT "sdmc:"
#endif
#define SD_SWITCH_DIR SD_ROOT "/switch"
#define STATE_DIR   SD_SWITCH_DIR "/switchlens"
#define ACTIVE_FLAG STATE_DIR "/active.flag"      // '1' = user wants AR on, '0' = off
#define JOY_FLAG    STATE_DIR "/controller.flag"  // '0' off, '1' (default) Joy-Cons as Pro Controller, '2'/'3' + gyro
#define STATUS_FILE STATE_DIR "/state.bin"

// Releases 1.x used another program id and can stay installed. Both drive the same USB-C controller, so
// only one may run: while 1.x starts at boot (this file exists), this module stays out of the way.
#define V1_DIR       SD_ROOT "/atmosphere/contents/420000000007E51C"
#define V1_BOOT_FLAG V1_DIR "/flags/boot2.flag"

#define STATUS_MAGIC        0x53475241u  // 'ARGS'
#define STATUS_VERSION      1u
#define STATUS_HEARTBEAT_MS 2000         // state.bin is rewritten on change, and at least this often

enum : uint32_t { STATE_IDLE = 0, STATE_NEGOTIATING = 1, STATE_ACTIVE = 2 };

// Why AR is not showing.
enum : uint16_t {
    REASON_NONE = 0,
    REASON_MODEL = 1,      // Switch Lite: no video output on the USB-C port
    REASON_FIRMWARE = 2,   // firmware older than 3.0.0
    REASON_DOCK = 3,       // the console itself is using the port for a dock
    REASON_NO_VIDEO = 4,   // the USB-C device does not do DisplayPort (charger, USB hub, ...)
    REASON_NO_SIGNAL = 5,  // the display offers DisplayPort but is not ready to receive a picture
    REASON_CHIP = 6,       // USB-C controller not reachable
    REASON_OS = 7,         // the console refused to switch to docked output
};

enum : uint16_t {
    FLAG_PAD_ATTACHED = 1 << 0,     // virtual Pro Controller attached
    FLAG_PAD_UNSUPPORTED = 1 << 1,  // Joy-Con Support needs firmware 7.0.0
};

#pragma pack(push, 1)
struct ArGlassesStatus {
    uint32_t magic;
    uint32_t version;
    uint32_t state;
    uint16_t status1;    // BM92T36 STATUS1, bit 7 = cable inserted
    uint16_t dp_status;  // BM92T36 DP_STATUS
    uint16_t reason;
    uint16_t flags;
    uint64_t heartbeat;
};
#pragma pack(pop)
static_assert(sizeof(ArGlassesStatus) == 28, "state.bin layout");
