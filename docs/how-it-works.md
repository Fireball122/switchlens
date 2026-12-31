# How Switchlens works

Everything below is what the code does. Measurements come from version 1.0.0 on one console (firmware 23.0.1,
Atmosphere 1.12.1). Display output in 2.0.1 also works on that console; the other 2.x changes were only run against the simulated console in `tests/`; behaviour taken from
documentation or the Linux `bm92txx` driver is marked **[from docs]**, and other unmeasured claims **[inference]**.

## Components

```mermaid
flowchart LR
    O[Overlay<br/>Tesla / Ultrahand] -- "active.flag / controller.flag" --> S
    S[Sysmodule<br/>boot2, 420000000007E51D] -- "state.bin" --> O
    S -- "I2C" --> C[BM92T36<br/>USB-PD controller]
    S -- "omm policy" --> OMM[omm: operation mode]
    S -- "hid:dbg virtual pad" --> HID[hid]
    S -- "psc module 126" --> PSC[psc: sleep/wake]
    C -- "DP Alt Mode" --> G[USB-C display]
```

The overlay never talks to hardware. It writes flag files and reads `state.bin`; the sysmodule owns all
hardware and OS interaction. Both live on the SD card under `switch/switchlens/`.

| Source | Job |
|---|---|
| `common/ar_status.hpp` | file protocol, shared with the overlay |
| `sysmodule/source/main.cpp` | state machine: when to engage and disengage |
| `sysmodule/source/pd_chip.cpp`, `dp_alt.hpp` | USB-PD chip and DisplayPort Alt Mode messages |
| `sysmodule/source/console.cpp` | model and firmware check, operation mode, underscan |
| `sysmodule/source/power.cpp` | sleep and wake |
| `sysmodule/source/vpad.cpp` | Joy-Cons as a virtual Pro Controller |

## 1. Getting DisplayPort out of the USB-C port

The console's USB-C port is managed by a ROHM **BM92T36** USB-PD controller, reached through the system I2C
service as `I2cDevice_Bm92t30mwv`. By default the console only negotiates DP when docked in the official dock.
Switchlens drives the chip itself.

Registers and commands used (16-bit values little-endian; command register written as `05 lo hi`):

| Item | Value | Use |
|---|---|---|
| `REG_STATUS1` `0x03` | bit 7 | cable inserted; bits 4-6 last command result, 8-9 data role (1 device, 2 host), 13 busy **[from docs]** |
| `REG_SOURCE_PDOS` `0x08` | | what an external power source offers **[from docs]** |
| `REG_DP_STATUS` `0x18` | `0x8000` DP enabled, `0x0080` HPD | link-up test is both bits (`0x8080`); healthy reads `0x808A` |
| `REG_INCOMING_VDM` `0x50` | byte count, then 4 bytes | the display's DP capabilities, see below |
| `REG_OUTGOING_VDM` `0x60` | `04 06 <pin> 00 00` | DP configure message |
| command `0x3131` | | DP enter mode |
| command `0x3636` | | DP configure and start HPD |
| command `0x3434` | | start HPD |
| command `0x3B3B` | | stop HPD, exit DP mode |
| command `0x1818` | | swap the USB data role **[from docs]** |

Registers are read as one I2C command list, so the console's own USB service cannot select another register between
"select" and "read". At start the module compares this with the plain two-step read and only uses it if both agree
(log line `chip: atomic reads on`).

Engage sequence (`chipConnect`): `0x3131` -> wait for capabilities -> write outgoing configure VDM -> `0x3636` ->
`0x3434` -> poll `DP_STATUS` until `0x8080`. Up to 3 attempts (attempts 2+ send `0x3B3B` first). The first attempt
waits up to 5 s for HPD, because some displays start slowly and leaving DP mode early loses them. If HPD never rises
the console display is left untouched.

**Pin assignment.** The capabilities list which pin assignments the display accepts. Displays with a fixed cable list
them in the second byte, displays with a socket in the third (VESA DP Alt Mode, same as Linux `typec_dp.h`). Version
1.0.0 only read the second byte. The module tries C, then D, then E, moving to the next supported one on each attempt.

**Old messages.** The chip keeps the last device's message after a replug. In a 1.x log, a charger plugged in after
the glasses still "answered" with the glasses' capabilities, and the module tried 12 times to start a picture on it. So
an unchanged message gets 0.2 s to be replaced, and a device that powers the console (`STATUS1` bit 12 clear) only
counts as a display once DP mode really starts. A charger's 20-byte identity reply (`14 41 a0 00 ff`) is not
mistaken for capabilities either.

**Displays and hubs with their own power** make the console the USB *device*, but only the USB *host* can start DP Alt
Mode. If the power source says it supports it, the module asks for a data role swap first. If not, and the device
offers no video, it is treated as a charger and left alone until it is replugged.

**Docks.** If the chip is in DP mode and this module did not put it there, the console is driving a dock. The module
then sends nothing. A source that looks like Nintendo's dock gets 6 s for the console to claim it.

Quirk: exiting DP mode and re-entering leaves HPD low (`DP_STATUS 0x800A`, black glasses) until the cable is
renegotiated. So a user toggle-off only gives the screen back to the console (soft disengage) and leaves the chip
in DP mode; the chip is exited (`0x3B3B`) only on unplug, link loss, sleep and shutdown.

## 2. Making the console render to it

With HPD up, the sysmodule calls `omm` command 10 (`SetOperationModePolicy`) with policy `2` (force docked).
The console then switches to docked output and the display shows it. Disengage restores policy `0` (auto) and
retries every second until the console accepts it.
The TV `underscan` setting is set to 0 while AR is on so the picture is not shrunk. The old value is kept in
`underscan.sav` and put back when AR ends, or at the next boot if the console lost power in between.

## 3. State machine

Main loop ticks every 100 ms. Debounce and timing constants (see `main.cpp`):

| Constant | Value | Meaning |
|---|---|---|
| `BOOT_DELAY_MS` | 15 s | let Home come up before the first engage |
| `CABLE_ON_TICKS` / `CABLE_OFF_TICKS` | 300 ms / 1.2 s | plug and unplug debounce (single-read glitches observed) |
| `CHIP_STABLE_TICKS` | 1 s | STATUS1 must be steady before engaging |
| `HPD_LOST_TICKS` | 10 s | display went quiet while engaged -> give the screen back, resume when it returns |
| `LINK_LOST_TICKS` | 1.5 s | no DP_EN while engaged -> full teardown, re-engage |
| `MAX_RETRIES` | 3 | then wait for a replug or a switch toggle (forgotten after 60 s of picture) |

`state.bin` states: 0 idle, 1 negotiating, 2 active.

## 4. Sleep and wake

The module registers as a psc power-management module (id 126, no dependencies). Earlier versions that did
**any** work during the sleep transition (omm, vi, i2c or hid calls from the psc handler) soft-locked the console
on wake. The final design:

- A dedicated thread answers psc. It records the state in memory and acknowledges; it makes no service call. In 1.0.0
  the main loop did this, so a display negotiation in progress could hold up the console's sleep.
- The main loop and the controller thread do their work inside a `WorkGate`. From the first sleep-window state until
  Awake the gate stays shut, and the power thread waits up to 0.5 s for work already running to finish.
- After Awake, the main loop tears everything down (omm back to auto, exit DP), waits 2 s, and re-engages.
- `no_psc.flag` skips psc registration entirely, for isolating problems.

Related boot-time rule: the heap is a fixed 256 KB (`__libnx_initheap` override). libnx's default claims most of
the free system pool and starves `am` at boot (fatal 2001-0132 was observed with the default).

## 5. Joy-Cons while AR is on

When the console is forced docked, games stop seeing the rail-attached Joy-Cons. What was tried:

| Approach | Result |
|---|---|
| Remap the Handheld npad to Player 1 (`hidSwapNpadAssignment` + Dual modes) | worked in menus and most games; **failed in Mario Kart 8 Deluxe**; also had a toggle-parity bug when re-applied |
| Hook/intercept at API level | reported to fail on MK8D by other projects **[inference from ReverseNX-RT issue #23]** |
| **Virtual Pro Controller via `hid:dbg` HDLS** | works everywhere tested, including MK8D |

Why the last one works: probing showed the rail Joy-Con **buttons and sticks remain readable** through
`hiddbgDumpHdlsStates` (entries with `npadInterfaceType == Rail`) even docked with AR on, and a virtual
`FullKey3` Bluetooth device attaches on Player 1. A worker thread (`vpad.cpp`, core 3, priority 44) loops at
about 125 Hz: dump rail entries, OR the buttons (SL/SR stripped), take the left stick from the left Joy-Con and the right stick from the
right one, and `hiddbgSetHdlsState` the result. Games just see a wireless Pro Controller.
The virtual controller is attached only while rail Joy-Cons are present, so it does not add an extra player for people
who use a real Pro Controller. HDLS needs firmware 7.0.0 **[from docs]**.

Not forwarded: HD rumble, NFC, IR camera, gyro (see below).

## Gyro (experimental)

Probe results (`probes/gyro_probe.cpp`, AR on, docked, Joy-Cons attached):

- HDLS dump entries for the rail Joy-Cons carry **no** motion data (always zero).
- The Handheld npad has style 0 (inactive) while docked, so hid six-axis reads give nothing...
- ...until `hidsysEnableHandheldHids()` is called: the Handheld npad then reports as JoyDual and
  `hidGetSixAxisSensorStates` returns real motion (acceleration range ~20 g while shaken vs ~0.1 g still).

`controller.flag` = `2` or `3` makes the sysmodule enable handheld hids, read the right Joy-Con's six-axis state and
put it into the virtual pad's `six_axis_sensor_acceleration` and `six_axis_sensor_angle` fields
(`2`: angular velocity into the angle field, `3`: integrated angle). The semantics of that HDLS field are not
documented anywhere I could find (libnx and the Switchbrew wiki list the field but not its meaning). Whether games
honour it, and which of `2`/`3` is right, is **not yet confirmed** at the time of writing. The sysmodule restores the
previous handheld-hids state when passthrough stops. Treat as experimental.

## 6. Overlay <-> sysmodule protocol

`state.bin` is rewritten when something changes and at least every 2 s (little-endian, packed; `common/ar_status.hpp`):

```
u32 magic = 0x53475241 ("ARGS")
u32 version = 1
u32 state            0 idle, 1 negotiating, 2 active
u16 status1          BM92T36 STATUS1 (bit 7 = cable)
u16 dp_status        BM92T36 DP_STATUS
u16 reason           why there is no picture: 0 none, 1 model, 2 firmware, 3 dock, 4 no video,
                     5 no signal, 6 chip unavailable, 7 docked mode refused
u16 flags            bit 0: virtual Pro Controller attached, bit 1: firmware too old for it
u64 heartbeat        increments while the sysmodule is alive
```

The overlay treats the service as dead if the heartbeat has not changed for about 5 s. Flags are single ASCII
characters, polled every 0.5 s, so changes apply live.

## 7. Permissions (NPDM)

`sm:`, `set:sys` (firmware version, TV settings), `i2c` (PD chip), `fsp-srv` (SD card), `omm` (operation mode),
`psc:m` (sleep/wake), `hid:dbg` (virtual pad), `hid` and `hid:sys` (gyro experiment only). `filesystem_access` is
currently all-permissions; it only needs the SD card and could be narrowed (unverified).

## 8. Probes

`probes/hid_probe.cpp` (controller paths) and `probes/gyro_probe.cpp` (motion) are standalone homebrew NROs, built
the same way as the overlay without the NACP. They write results to `switch/ar_glasses/` (the old 1.x folder) and were used to produce
the findings above.

## Known unverified areas

Everything new in 2.x on real hardware: atomic reads, data role swap, pin assignments D and E, dock detection, the
sleep thread. Also other firmware versions, other Switch models, other displays, a 30-minute soak, shutdown while
engaged, and recovery from `omm policy auto rc=0x258b1`. Release 1.0.0 hit that error once at wake: the call hung for 4.8 s and
failed, and was not repeated. omm returns it while its operation mode manager is not running **[from decompiled omm]**,
so the module now repeats the call every second until it works.
