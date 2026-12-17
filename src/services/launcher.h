#pragma once

#include "hal/board_pins.h"

// Whether bmorcelli's Launcher installed this firmware. Its partition table is
// not ours: no second OTA slot to update into and no LittleFS partition of our
// own, so self-update is off and settings live in NVS. Read once.
#if PLATY_LINUX
inline bool launcherIsHost() { return false; }
#else
bool launcherIsHost();
#endif
