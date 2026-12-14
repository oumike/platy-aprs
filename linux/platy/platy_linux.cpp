// SPDX-License-Identifier: GPL-3.0-or-later
// Exit hook shared by both CardputerZero apps: write out what the firmware
// keeps buffered, since a Linux app is quit rather than powered off.
#include "services/sd_log.h"

void linuxAppFlushBeforeExit() { sdLogFlush(); }
