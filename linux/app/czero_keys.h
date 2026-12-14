// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The CardputerZero keypad for src/hal/keyboard.cpp: the kernel's tca8418
// evdev device, decoded by linux/ui/keyboard.cpp into hal/keys.h codes.
#include <stdint.h>

bool czeroKeysBegin();
// Next key as a hal/keys.h code (printable ASCII or RK_*), 0 when none.
// Esc acts on release; held 3 s it quits back to the launcher.
uint8_t czeroReadKey();
