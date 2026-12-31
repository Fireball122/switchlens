// The part of libnx the sysmodule uses, for building it on a PC. Implemented by ../sim.cpp.
// Names, values and signatures follow libnx; structs only carry the fields the module touches.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
typedef u32 Result;
typedef u32 Handle;
#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r)    ((r) != 0)

// kernel / runtime
typedef u32 Mutex;
struct Thread { void (*fn)(void *); void *arg; };
struct Event { int unused; };
void mutexLock(Mutex *m);
void mutexUnlock(Mutex *m);
u64 armGetSystemTick(void);
u64 armTicksToNs(u64 ticks);
void svcSleepThread(s64 ns);
Result eventWait(Event *e, u64 timeout);
Result threadCreate(Thread *t, void (*fn)(void *), void *arg, void *stack, size_t stackSize, int prio, int cpu);
Result threadStart(Thread *t);
Result threadClose(Thread *t);
enum { AppletType_None = -2 };

#define MAKEHOSVERSION(a, b, c) (((u32)(a) << 16) | ((u32)(b) << 8) | (u32)(c))
#define HOSVER_MAJOR(v) (((v) >> 16) & 0xFF)
#define HOSVER_MINOR(v) (((v) >> 8) & 0xFF)
#define HOSVER_MICRO(v) ((v) & 0xFF)
u32 hosversionGet(void);
void hosversionSet(u32 v);
static inline bool hosversionAtLeast(u8 a, u8 b, u8 c) { return hosversionGet() >= MAKEHOSVERSION(a, b, c); }

// sm / fs / omm
struct Service { int id; };
Result smInitialize(void);
void smExit(void);
Result smGetService(Service *s, const char *name);
void serviceClose(Service *s);
Result fsInitialize(void);
void fsExit(void);
Result fsdevMountSdmc(void);
void fsdevUnmountAll(void);
void diagAbortWithResult(Result rc);
Result fakeDispatch(Service *s, u32 cmd, const u32 *in, u8 *out);
#define serviceDispatchIn(s, cmd, in)   fakeDispatch(s, cmd, &(in), NULL)
#define serviceDispatchOut(s, cmd, out) fakeDispatch(s, cmd, NULL, &(out))

// set:sys
struct SetSysFirmwareVersion { u8 major, minor, micro; };
enum SetSysProductModel { SetSysProductModel_Invalid = 0, SetSysProductModel_Nx = 1, SetSysProductModel_Iowa = 3, SetSysProductModel_Hoag = 4, SetSysProductModel_Aula = 6 };
struct SetSysTvSettings { u32 flags; u32 underscan; };
Result setsysInitialize(void);
void setsysExit(void);
Result setsysGetFirmwareVersion(SetSysFirmwareVersion *v);
Result setsysGetProductModel(SetSysProductModel *m);
Result setsysGetTvSettings(SetSysTvSettings *s);
Result setsysSetTvSettings(const SetSysTvSettings *s);

// i2c
struct I2cSession { int unused; };
enum I2cDevice { I2cDevice_Bm92t30mwv = 13 };
enum I2cTransactionOption { I2cTransactionOption_Start = 1, I2cTransactionOption_Stop = 2, I2cTransactionOption_All = 3 };
Result i2cInitialize(void);
void i2cExit(void);
Result i2cOpenSession(I2cSession *s, I2cDevice d);
Result i2csessionSendAuto(I2cSession *s, const void *buf, size_t size, I2cTransactionOption o);
Result i2csessionReceiveAuto(I2cSession *s, void *buf, size_t size, I2cTransactionOption o);
Result i2csessionExecuteCommandList(I2cSession *s, void *dst, size_t dstSize, const void *list, size_t listSize);

// psc
enum PscPmState { PscPmState_Awake, PscPmState_ReadyAwaken, PscPmState_ReadySleep, PscPmState_ReadySleepCritical, PscPmState_ReadyAwakenCritical, PscPmState_ReadyShutdown };
typedef u32 PscPmModuleId;
struct PscPmModule { Event event; };
Result pscmInitialize(void);
Result pscmGetPmModule(PscPmModule *m, PscPmModuleId id, const u32 *deps, size_t n, bool autoclear);
Result pscPmModuleGetRequest(PscPmModule *m, PscPmState *state, u32 *flags);
Result pscPmModuleAcknowledge(PscPmModule *m, PscPmState state);
Result pscPmModuleFinalize(PscPmModule *m);
void pscPmModuleClose(PscPmModule *m);

// hid
enum : u64 { HidNpadButton_A = 1, HidNpadButton_LeftSL = 1 << 24, HidNpadButton_LeftSR = 1 << 25, HidNpadButton_RightSL = 1 << 26, HidNpadButton_RightSR = 1 << 27 };
enum { HidNpadStyleSet_NpadStandard = 0x1F, HidNpadStyleTag_NpadJoyDual = 4, HidNpadIdType_Handheld = 0x20 };
enum { HidDeviceType_JoyRight1 = 1, HidDeviceType_JoyLeft2 = 2, HidDeviceType_FullKey3 = 3, HidDeviceType_JoyLeft4 = 4, HidDeviceType_LarkHvcLeft = 7, HidDeviceType_LarkNesLeft = 9 };
enum { HidNpadInterfaceType_Bluetooth = 1, HidNpadInterfaceType_Rail = 2 };
struct HidAnalogStickState { s32 x, y; };
struct HidVector { float x, y, z; };
struct HidSixAxisSensorHandle { u32 v; };
struct HidSixAxisSensorState { HidVector acceleration, angular_velocity, angle; };
Result hidInitialize(void);
void hidInitializeNpad(void);
void padConfigureInput(u32 players, u32 styles);
Result hidGetSixAxisSensorHandles(HidSixAxisSensorHandle *h, s32 n, u32 id, u32 style);
Result hidStartSixAxisSensor(HidSixAxisSensorHandle h);
size_t hidGetSixAxisSensorStates(HidSixAxisSensorHandle h, HidSixAxisSensorState *s, size_t n);
Result hidsysInitialize(void);
Result hidsysIsHandheldHidsEnabled(bool *on);
Result hidsysEnableHandheldHids(void);
Result hidsysDisableHandheldHids(void);

enum { HiddbgHdlsAttribute_HasVirtualSixAxisSensorAcceleration = 1, HiddbgHdlsAttribute_HasVirtualSixAxisSensorAngle = 2 };
struct HiddbgHdlsSessionId { u64 id; };
struct HiddbgHdlsHandle { u64 handle; };
struct HiddbgHdlsDeviceInfo { u8 deviceType, npadInterfaceType; u32 singleColorBody, singleColorButtons, colorLeftGrip, colorRightGrip; };
struct HiddbgHdlsState { u32 battery_level; u64 buttons; HidAnalogStickState analog_stick_l, analog_stick_r; HidVector six_axis_sensor_acceleration, six_axis_sensor_angle; u32 attribute; };
struct HiddbgHdlsStateListEntry { HiddbgHdlsHandle handle; HiddbgHdlsDeviceInfo device; HiddbgHdlsState state; };
struct HiddbgHdlsStateList { s32 total_entries; HiddbgHdlsStateListEntry entries[16]; };
Result hiddbgInitialize(void);
Result hiddbgAttachHdlsWorkBuffer(HiddbgHdlsSessionId *id, void *buf, size_t size);
Result hiddbgReleaseHdlsWorkBuffer(HiddbgHdlsSessionId id);
Result hiddbgAttachHdlsVirtualDevice(HiddbgHdlsHandle *h, const HiddbgHdlsDeviceInfo *info);
Result hiddbgDetachHdlsVirtualDevice(HiddbgHdlsHandle h);
Result hiddbgSetHdlsState(HiddbgHdlsHandle h, const HiddbgHdlsState *s);
Result hiddbgDumpHdlsStates(HiddbgHdlsSessionId id, HiddbgHdlsStateList *list);
