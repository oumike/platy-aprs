# Makes RadioLib's LR11x0::config() tolerate old LR1110 transceiver firmware.
#
# RadioLib 7.x sends DriveDiosInSleepMode (opcode 0x012A) unconditionally during
# begin(). That opcode only exists in LR11x0 transceiver firmware 0x0308 and
# later; older chips answer CMD_PERR, which RadioLib surfaces as
# RADIOLIB_ERR_SPI_CMD_INVALID (-706) and which aborts init on a radio that is
# otherwise perfectly healthy. Preproduction Elecrow ThinkNode M9 units ship
# with such firmware. (Meshtastic runs on them only because it pins an older
# RadioLib that never sends the command.)
#
# The command is an optional nicety — it suppresses DIO glitches while the chip
# sleeps — so skipping it on old firmware costs nothing that matters here.
#
# Scope: PlatformIO gives each environment its own libdeps copy, so this only
# touches the env that lists the script in extra_scripts. Nothing outside the
# m9 build sees a modified RadioLib.
#
# Idempotent. PlatformIO installs lib_deps before it runs pre: scripts for a
# build, so RadioLib is always there to patch; clean targets run this script
# too (before cleaning, possibly with libdeps already gone) and are skipped.
# Anything else that would leave LR11x0.cpp unpatched (a missing file, or a
# RadioLib release whose code no longer matches) fails the build: an unpatched
# M9 radio fails begin() with -706.
Import("env")
import os
import sys

MARKER = "platy-lr1110-oldfw-patch"

OLD = """  state = this->driveDiosInSleepMode(true);
  RADIOLIB_ASSERT(state);"""

NEW = """  state = this->driveDiosInSleepMode(true);
  // platy-lr1110-oldfw-patch: LR11x0 transceiver firmware older than 0x0308
  // does not implement DriveDiosInSleepMode (0x012A) and answers CMD_PERR,
  // which would abort begin() with -706 on a healthy radio. The command only
  // suppresses DIO glitches in sleep mode, so skipping it is safe.
  if(state == RADIOLIB_ERR_SPI_CMD_INVALID) {
    RADIOLIB_DEBUG_BASIC_PRINTLN("DriveDiosInSleepMode unsupported (old LR11x0 FW), skipping");
    state = RADIOLIB_ERR_NONE;
  }
  RADIOLIB_ASSERT(state);"""

path = os.path.join(env.subst("$PROJECT_LIBDEPS_DIR"), env.subst("$PIOENV"),
                    "RadioLib", "src", "modules", "LR11x0", "LR11x0.cpp")


def fail(*lines):
    for line in lines:
        sys.stderr.write("[patch_radiolib_lr11x0] Error: %s\n" % line)
    env.Exit(1)


if env.IsCleanTarget():
    pass
elif not os.path.isfile(path):
    fail("RadioLib source not found: %s" % path, "the M9 radio would be built unpatched")
else:
    with open(path) as f:
        src = f.read()
    if MARKER in src:
        print("[patch_radiolib_lr11x0] already patched")
    elif OLD in src:
        with open(path, "w") as f:
            f.write(src.replace(OLD, NEW, 1))
        print("[patch_radiolib_lr11x0] patched LR11x0::config() for old-firmware tolerance")
    else:
        # Better a failed build than an unpatched radio that fails with -706.
        fail("LR11x0::config() no longer matches the patch (RadioLib version drift?)",
             "update OLD/NEW in tools/patch_radiolib_lr11x0.py for this RadioLib")
