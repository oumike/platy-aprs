# Mesh Deck LoRa Pager / Pager 1W Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Finish Pager / Pager 1W support in the `mesh-deck` build: 1W High power switch, module setting, microSD, buzzer and vibration motor.

**Architecture:** A boot-time probe (`meshDeckPagerProbe()`) runs before `sdBegin()` and records whether a Pager is fitted. SD, audio, vibration and the LoRa power path ask `meshDeckPagerPresent()` at runtime; everything else stays compile-time. TX power math is a pure helper in `src/util/` so it can be unit-tested on the host.

**Tech Stack:** PlatformIO, Arduino-ESP32 2.x, RadioLib 7.7, LVGL 9, ArduinoJson 7, Unity (native env).

**Spec:** `docs/superpowers/specs/2026-12-22-mesh-deck-pager-design.md`

## Global Constraints

- One `mesh-deck` env; no new env.
- 1W chip power: High power off = 14 dBm (about 22 dBm out), on = 22 dBm (about 30 dBm). Gain constant 8 dB.
- Defaults: `pager1w = false`, `pagerHighPower = false`, `vibrate = true`.
- On a Junior (no Pager): IO15, IO39 and IO40 are never driven; no SD, sound or vibrate UI appears.
- Other boards: behaviour and UI unchanged.
- Never flash a device; build only.

## Review Focus

- Junior boot: no Pager rows/caps, SD says "no slot", no tone, IO39/40 untouched. (Task 2/3/4 guard every new path on `meshDeckPagerPresent()`.)
- Pager 1W with stored `loraPowerDbm = 22` and High power off transmits at chip 14, never 22. (Task 1 test `test_1w_ignores_configured_power`.)
- Changing module or High power from the web page reconfigures the radio without a reboot. (Task 6: add both fields to the `web_server.cpp` reconfigure comparison.)
- A config file from before this change loads with the defaults above. (Task 2: `takeBool` with the struct defaults.)
- A microSD card in the slot at boot does not break the probe (SD deselected and clocked before the probe, as now).

---

### Task 1: TX power helper

**Files:**
- Create: `src/util/lora_power.h`, `src/util/lora_power.cpp`
- Test: `test/test_lora_power/test_main.cpp`

**Interfaces:**
- Produces: `constexpr int8_t kPager1wGainDb = 8; constexpr int8_t kPager1wChipLow = 14; constexpr int8_t kPager1wChipHigh = 22;`
  `int8_t loraChipDbm(int8_t configuredDbm, bool pager1w, bool highPower);` (non-1W returns `configuredDbm`)
  `int8_t loraOutputDbm(int8_t chipDbm, bool pager1w);` (adds the gain on a 1W)

- [ ] **Step 1: Write the failing tests** — `test_standard_uses_configured` (`loraChipDbm(20,false,true)==20`, `loraOutputDbm(20,false)==20`), `test_1w_low` (`loraChipDbm(20,true,false)==14`, `loraOutputDbm(14,true)==22`), `test_1w_high` (`loraChipDbm(5,true,true)==22`, `loraOutputDbm(22,true)==30`), `test_1w_ignores_configured_power` (`loraChipDbm(22,true,false)==14`).
- [ ] **Step 2: Run** `pio test -e native -f test_lora_power` — expect FAIL (missing header).
- [ ] **Step 3: Implement** the two functions.
- [ ] **Step 4: Run** `pio test -e native -f test_lora_power` — expect PASS; then `pio test -e native` — all PASS.
- [ ] **Step 5: Commit.**

### Task 2: Probe at boot, config fields, radio power

**Files:**
- Create: `src/hal/mesh_deck_pager.h`, `src/hal/mesh_deck_pager.cpp` (whole file under `#if defined(DEVICE_MESH_DECK)`)
- Modify: `src/transport/lora_aprs.cpp` (remove `meshDeckPager()`; use the new module and `loraChipDbm`), `src/main.cpp` (probe before `sdBegin()`), `src/config/config.h`, `src/config/config.cpp`

**Interfaces:**
- Consumes: Task 1.
- Produces: `bool meshDeckPagerProbe();` (idempotent; deselects/clocks IO39, probes with a local `SX1262` on a static `Module`, 1.8 V TCXO, keeps-Vref check, resets radio, logs result) and `bool meshDeckPagerPresent();`. On non-Mesh-Deck builds `meshDeckPagerPresent()` is an inline `false` in the header.
- Config: `bool pager1w = false; bool pagerHighPower = false;` (JSON `lora.pager1w`, `lora.highPower`), `bool vibrate = true;` (JSON `device.vibrate`).

- [ ] **Step 1:** Move the probe from `lora_aprs.cpp` into `mesh_deck_pager.cpp`. It does its own `SPI.begin(PIN_LORA_SCK, PIN_LORA_MISO, PIN_LORA_MOSI)` and uses `c.loraFreqMhz` etc. from `g_config` at 2 dBm.
- [ ] **Step 2:** `main.cpp`: call `meshDeckPagerProbe()` right before `sdBegin()` under `#if defined(DEVICE_MESH_DECK)`.
- [ ] **Step 3:** `lora_aprs.cpp startRadio()`: if `meshDeckPagerPresent()` → TCXO `MD_PAGER_TCXO_V` and `setRfSwitchPins(MD_PAGER_RXEN, RADIOLIB_NC)` before `begin()`. Chip power everywhere (`begin`, `setOutputPower`) = `loraChipDbm(c.loraPowerDbm, meshDeckPagerPresent() && c.pager1w, c.pagerHighPower)`; the ready log prints chip and `loraOutputDbm` output.
- [ ] **Step 4:** Config fields + JSON read/write following the existing `kbBlink` pattern.
- [ ] **Step 5:** `pio run -e mesh-deck` and `pio run -e m9` — both SUCCESS. Commit.

### Task 3: microSD on the Pager

**Files:** Modify `src/hal/pins_mesh_deck.h`, `src/hal/sd_card.cpp`

**Interfaces:** Consumes `meshDeckPagerPresent()`.

- [ ] **Step 1:** pins: `HAS_SD_CARD 1`, `PIN_SD_CS MD_PAGER_SD_CS`, `PIN_SPI_SCK/MISO/MOSI` = the LoRa pins (whatever names `sd_card.cpp` uses).
- [ ] **Step 2:** `sd_card.cpp`: on `DEVICE_MESH_DECK`, `sdHasSlot()` returns `meshDeckPagerPresent()`, and `sdBegin()`/`sdLoop()`/`sdRemount()` do nothing without a slot (status text keeps "no slot").
- [ ] **Step 3:** Check every `PIN_SD_CS` use in `board.cpp` / `display.cpp` is in another board's branch so the Junior never drives IO39.
- [ ] **Step 4:** `pio run -e mesh-deck` SUCCESS. Commit.

### Task 4: Buzzer on the Pager

**Files:** Modify `src/hal/pins_mesh_deck.h`, `src/hal/audio.cpp`

- [ ] **Step 1:** pins: `HAS_BUZZER 1`, `PIN_BUZZER 40` (piezo alert patterns follow automatically).
- [ ] **Step 2:** `audio.cpp`: on `DEVICE_MESH_DECK`, `audioPresent()` returns `meshDeckPagerPresent()`, and `audioPlay()` returns without touching IO40 when it is false. Confirm no generic `pinMode(PIN_BUZZER)` runs on the Mesh Deck at boot.
- [ ] **Step 3:** `pio run -e mesh-deck` SUCCESS. Commit.

### Task 5: Vibration motor

**Files:** Modify `src/hal/pins_mesh_deck.h`, `src/hal/mesh_deck_io.h/.cpp`, `src/services/alerts.h/.cpp`

**Interfaces:**
- Produces: `void meshDeckSetMotor(bool on);` (read-modify-write of expander 0x59 port 1 output + config, bit `MD_PAGER_MOTOR_BIT (1u << 4)`, high = on; no-op unless Pager present), `bool alertVibratePresent();` (Mesh Deck: `meshDeckPagerPresent()`, else false), `void alertVibratePreview();`

- [ ] **Step 1:** Motor write in `mesh_deck_io.cpp`, same RMW style as `meshDeckSetLed`.
- [ ] **Step 2:** `alerts.cpp`: non-blocking pattern (on 120 ms, off 80 ms, on 120 ms) stepped from `alertsLoop()`; started on `Alert::Message` when `g_config.vibrate && alertVibratePresent()`, *before* the sound-off early return.
- [ ] **Step 3:** `pio run -e mesh-deck` and `pio run -e tdeck-plus` SUCCESS. Commit.

### Task 6: Device and web settings

**Files:** Modify `src/ui/ui.cpp`, `src/net/web_server.cpp`, `src/net/web_ui.h`

**Interfaces:** Consumes Tasks 1, 2, 5.

- [ ] **Step 1 (device, LoRa screen `openLora()`):** when `meshDeckPagerPresent()`: item "LoRa module: Pager" / "LoRa module: Pager 1W" (toggles `pager1w`, saves, reconfigures, rebuilds the screen). When Pager 1W: the TX power slider row is replaced by "High power: Off (22 dBm)" / "High power: On (30 dBm)" (toggles `pagerHighPower`, saves, `g_lora.reconfigure()`). Otherwise the slider stays. The LoRa status line's "TX power" shows `loraOutputDbm(...)`.
- [ ] **Step 2 (device, Device screen):** after the sound row, when `alertVibratePresent()`: "Vibrate: On/Off" toggling `vibrate`, previewing on turn-on.
- [ ] **Step 3 (web):** caps `pager` = `meshDeckPagerPresent()`, `vibrate` = `alertVibratePresent()`. In `#lorac`: wrap the TX power label/input in `<div class="pwr">`; add `<div class="pgr">` select `lora.pager1w` (LoRa Pager / LoRa Pager 1W) and `<div class="hpw">` select `lora.highPower` (Off, about 22 dBm / On, about 30 dBm, 1 W). JS: `.pgr` shown when `caps.pager`; `.hpw` shown and `.pwr` hidden when `caps.pager` and module is 1W, updated on change. Device card: `<div class="vib">` select `device.vibrate`, shown when `caps.vibrate`.
- [ ] **Step 4:** `web_server.cpp`: add `pager1w` and `pagerHighPower` to the LoRa reconfigure comparison (~line 236).
- [ ] **Step 5:** `pio run -e mesh-deck` and `pio run -e m9` SUCCESS. Commit.

### Task 7: Docs

**Files:** Modify `README.md`, `docs/USAGE.md`

- [ ] **Step 1:** README: Mesh Deck SD/sound now "with the LoRa Pager"; USAGE: Mesh Deck section (module setting, High power switch, SD, buzzer, vibrate), LoRa/Device settings lists, sound/SD notes; drop "not used yet" line.
- [ ] **Step 2:** Final: `pio test -e native`, `scripts/build-upload-monitor.sh -B` sweep (all firmware targets) — all pass. Commit.
