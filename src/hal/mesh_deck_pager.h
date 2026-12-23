#pragma once
// Attaky Mesh Deck radio module: the stock LoRa Junior (Ra-01SH, crystal) or
// the LoRa Pager / Pager 1W (EByte E22, TCXO), which also brings a microSD
// slot, a buzzer and a vibration motor. One build serves all of them; the
// module is found once at boot, before the SD card starts.
#if defined(DEVICE_MESH_DECK)
bool meshDeckPagerProbe();     // runs the probe the first time; then the cached answer
bool meshDeckPagerPresent();   // the probe's answer (false until it has run)
#else
inline bool meshDeckPagerProbe() { return false; }
inline bool meshDeckPagerPresent() { return false; }
#endif
