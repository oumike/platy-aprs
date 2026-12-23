#include "mesh_deck_pager.h"

#if defined(DEVICE_MESH_DECK)
#include <Arduino.h>
#include <RadioLib.h>
#include <SPI.h>

#include "board_pins.h"
#include "config/config.h"

namespace {
int8_t s_pager = -1;   // -1 not probed, 0 Junior, 1 Pager
}

// begin() with the Pager's TCXO voltage, as camillia-mt's meshDeckProbePager().
// RadioLib falls back to the crystal and zeroes tcxoVoltage when no TCXO
// starts, so only a module that keeps the voltage is a Pager.
bool meshDeckPagerProbe() {
    if (s_pager >= 0) return s_pager == 1;
    // The Pager's microSD shares the radio's SPI bus: deselect it and clock it
    // so a card a warm reset left mid-reply lets go of MISO. IO39 is
    // unconnected on the Junior.
    pinMode(MD_PAGER_SD_CS, OUTPUT);
    digitalWrite(MD_PAGER_SD_CS, HIGH);
    pinMode(PIN_LORA_CS, OUTPUT);
    digitalWrite(PIN_LORA_CS, HIGH);
    SPI.begin(PIN_LORA_SCK, PIN_LORA_MISO, PIN_LORA_MOSI);
    SPI.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
    for (int i = 0; i < 10; i++) SPI.transfer(0xFF);
    SPI.endTransaction();

    static Module mod(PIN_LORA_CS, PIN_LORA_DIO1, PIN_LORA_RST, PIN_LORA_BUSY);
    SX1262 radio(&mod);
    radio.reset();
    const AppConfig &c = g_config;
    const int st = radio.begin(c.loraFreqMhz, c.loraBwKhz, c.loraSf, c.loraCr, 0x12, 2, 8, MD_PAGER_TCXO_V);
    s_pager = (st == RADIOLIB_ERR_NONE && radio.tcxoVoltage > 0.0f) ? 1 : 0;
    radio.reset();   // DIO3 back off whatever the answer
    if (!s_pager) pinMode(MD_PAGER_SD_CS, INPUT);   // Junior: leave IO39 alone
    Serial.printf("[meshdeck] module: %s (probe %d)\n",
                  s_pager ? "LoRa Pager / Pager 1W (TCXO E22)" : "LoRa Junior (crystal)", st);
    return s_pager == 1;
}

bool meshDeckPagerPresent() { return s_pager == 1; }
#endif
