// SPDX-License-Identifier: GPL-3.0-or-later
// The LCD-only functions the shared services call (the web config), for the
// desktop app, which has no panel of its own.
#include "hal/display.h"
#include "hal/screen.h"

void screenApplyBrightness() {}
bool displayCanRotate() { return false; }
