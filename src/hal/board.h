#pragma once
#include <stdint.h>

// Board bring-up: power rails, shared-SPI chip selects, battery. Sound is in audio.h.
void boardBegin();
uint16_t boardBatteryMilliVolts();   // 0 when no valid sample yet
int boardBatteryPercent();           // -1 when unknown
const char *boardName();
// The Orientation the tilt sensor reports the device is held in (settled, with
// hysteresis), or -1: no sensor (HAS_AUTO_ROTATE 0), lying flat at boot, or
// not yet known. Polls the sensor at most every 100 ms.
int boardTiltOrientation();
