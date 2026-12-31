// Sleep and wake (psc). A dedicated thread answers the console's power requests, so a long display
// negotiation or a blocked SD card can never delay them.
#pragma once
#include <switch.h>
#include <atomic>

// Marks a stretch of work that may call services. enter() fails while the console is going to
// sleep, asleep or waking up; the caller must then make no service call (SD card included).
class WorkGate {
public:
    bool enter(void);
    void leave(void) { m_busy = false; }
    bool busy(void) const { return m_busy; }

private:
    std::atomic<bool> m_busy{false};
};

extern WorkGate g_mainGate;
extern WorkGate g_padGate;

void powerSetup(void);

// True from the first sleep request until the console is awake again.
bool powerQuiet(void);

// Returns true once per wake-up. `slept` tells whether the console really slept in between.
bool powerTakeAwake(bool *slept);
