// Virtual Pro Controller fed by the Joy-Cons on the rails.
#pragma once
#include <switch.h>

// The virtual controller interface (hid:dbg HDLS) exists since firmware 7.0.0.
bool padSupported(void);

// mode: '0' off, '1' buttons and sticks, '2' + gyro (angular velocity), '3' + gyro (angle).
// Only runs while `on`; the controller appears once a Joy-Con is found on the rails.
void padSet(bool on, char mode);

// The virtual controller is attached right now.
bool padAttached(void);
