// DisplayPort Alt Mode message decoding. Pure logic, no console calls.
// Bit layout: VESA DP Alt Mode, same as Linux include/linux/usb/typec_dp.h.
#pragma once
#include <stdint.h>

#define DP_PIN_C 0x04  // 4 lanes
#define DP_PIN_D 0x08  // 2 lanes + USB 3
#define DP_PIN_E 0x10  // 4 lanes, wired for USB-C to DisplayPort cables
#define DP_PINS_USABLE (DP_PIN_C | DP_PIN_D | DP_PIN_E)

#define DP_CAP_SINK       0x01  // the device can receive video
#define DP_CAP_RECEPTACLE 0x40  // the device has a socket (detachable cable), not a fixed plug

struct DpCaps {
    bool video;    // the device answered and is a DisplayPort sink
    uint8_t pins;  // usable pin assignments (DP_PIN_*), 0 if it listed none
};

// `msg` is the chip's incoming message: a byte count, then the capabilities VDO (little-endian).
static inline DpCaps dpParseCaps(const uint8_t msg[5]) {
    // Exactly 4 bytes: chargers leave a 20-byte identity reply here (14 41 a0 00 ff) that would pass otherwise.
    if (msg[0] != 4 || !(msg[1] & DP_CAP_SINK)) return {false, 0};
    // Bits 8-15 and 16-23 describe the DFP_D and UFP_D pins of a receptacle. On a plug the
    // meaning is swapped, so a sink's pins are in byte 2 for a plug and byte 3 for a receptacle.
    uint8_t own = (msg[1] & DP_CAP_RECEPTACLE) ? msg[3] : msg[2];
    uint8_t other = (msg[1] & DP_CAP_RECEPTACLE) ? msg[2] : msg[3];
    // Some devices fill in the wrong one (Nintendo's dock reports a plug but lists receptacle pins).
    uint8_t pins = (own & DP_PINS_USABLE) ? own : other;
    return {true, (uint8_t)(pins & DP_PINS_USABLE)};
}

// Pin assignment for the given attempt (1, 2, ...): cycles through what the device supports.
static inline uint8_t dpPickPin(uint8_t pins, int attempt) {
    static const uint8_t order[] = {DP_PIN_C, DP_PIN_D, DP_PIN_E};
    if (!(pins & DP_PINS_USABLE)) return (attempt % 2) ? DP_PIN_D : DP_PIN_C;
    uint8_t usable[3];
    int n = 0;
    for (uint8_t p : order)
        if (pins & p) usable[n++] = p;
    return usable[(attempt - 1) % n];
}

// USB-PD source capabilities as read from the chip: a byte count, then 32-bit PDOs.
static inline uint32_t pdoAt(const uint8_t *msg, int i) {
    const uint8_t *p = msg + 1 + i * 4;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// First PDO is always the 5 V one; bit 25 says the power source can swap the USB data role.
static inline bool pdoDualRoleData(const uint8_t *msg) {
    return msg[0] >= 4 && (pdoAt(msg, 0) >> 30) == 0 && (pdoAt(msg, 0) & (1u << 25));
}

// Nintendo's dock offers exactly 5 V / 0.5 A and 15 V (Linux bm92txx.c uses the same signature).
static inline bool pdoIsNintendoDock(const uint8_t *msg) {
    if (msg[0] != 8) return false;
    uint32_t a = pdoAt(msg, 0), b = pdoAt(msg, 1);
    return ((a >> 10) & 0x3FF) == 100 && (a & 0x3FF) == 50 && (b >> 30) == 0 && ((b >> 10) & 0x3FF) == 300;
}
