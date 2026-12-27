# Mesh Deck LoRa Pager / Pager 1W support

## Intent
The user has an Attaky Mesh Deck with the LoRa Pager 1W module. The `mesh-deck`
build already detects a Pager (TCXO probe, RXEN, SD deselect; commit d7640fc).
This finishes the job: power handling for the 1W and the Pager's extra hardware
(microSD, buzzer, vibration motor), matching camillia-mt where it applies.

## Goals
- One `mesh-deck` build for the LoRa Junior, Pager and Pager 1W, detected at boot.
- **LoRa module** setting (Pager / Pager 1W), shown only when a Pager is detected,
  on the device's LoRa settings and the web config. Hardware cannot tell them apart.
- **Pager 1W:** the TX power slider is replaced by a **High power** on/off switch
  (user's call). Off (default) = chip 14 dBm, about 22 dBm out; on = chip 22 dBm,
  about 30 dBm (1 W). `loraPowerDbm` is untouched and still used on other modules.
- **microSD** on IO39 over the radio SPI bus: tile cache, packet log and SD backups
  work; no Pager means "no slot" as today.
- **Buzzer** on IO40: alert sounds (piezo patterns) and the Sound settings, Pager only.
- **Vibration motor** (expander 0x59 P14): buzzes on new messages, with a
  **Vibrate** on/off setting (default on), Pager only.

## Non-goals
- No hardware measurement: the 1.8 V TCXO, RXEN polarity, 8 dB gain and motor
  polarity stay datasheet values (camillia-mt's).
- Nothing changes on a Junior or on other boards.

## Approaches
1. **Runtime capability checks on the Mesh Deck (chosen).** Probe the module early
   at boot; SD, audio and motor ask `meshDeckPagerPresent()` instead of compile-time
   flags. One build, matches camillia-mt.
2. Separate `mesh-deck-pager` env with compile-time flags. Simpler code, but two
   builds and the user asked for the same target as camillia's `--attaky`.
3. Leave the 1W on the numeric slider with a cap (camillia's UI). Rejected by the
   user in favour of a single switch.

## Decided
- High power default off. Module setting default Pager.
- The Pager probe runs before `sdBegin()` (boot order: SD starts before LoRa).

## Left to the builder
- Exact placement of the new rows in the device settings and web page, following
  the existing LoRa / Sound / Device sections.
- Vibration pattern (short double pulse, as camillia-mt's default).
