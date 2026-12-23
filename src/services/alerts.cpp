#include "alerts.h"
#include "hal/audio.h"
#include "hal/board_pins.h"
#include "notify_led.h"
#if defined(DEVICE_MESH_DECK)
#include "hal/mesh_deck_io.h"
#include "hal/mesh_deck_pager.h"
#endif

namespace {
#define SEQ(name, ...) const Tone name[] = {__VA_ARGS__}

// Patterns per output: a piezo is loudest around 2-4 kHz, while the speakers
// sound shrill up there. The Chirpy and Bass shapes come from camillia-mt.
#if HAS_BUZZER
SEQ(kMsgDefault, {1760, 90}, {0, 60}, {2349, 90}, {0, 60}, {2960, 140});
SEQ(kMsgChirpy, {2637, 28}, {0, 22}, {3136, 28}, {0, 22}, {3951, 46});
SEQ(kMsgBass, {1109, 90}, {0, 60}, {880, 150});
SEQ(kAck, {2637, 50});
SEQ(kFailed, {880, 180}, {0, 60}, {660, 260});
SEQ(kBeacon, {1976, 25});
SEQ(kBoot, {2000, 60});
#elif defined(DEVICE_TDECK)
SEQ(kMsgDefault, {1760, 34}, {0, 10}, {1480, 34}, {0, 10}, {1320, 56});
SEQ(kMsgChirpy, {2093, 20}, {0, 6}, {2637, 20}, {0, 6}, {3136, 22}, {0, 6}, {2637, 34});
SEQ(kMsgBass, {784, 54}, {0, 12}, {659, 50}, {0, 12}, {523, 74});
SEQ(kAck, {1760, 40});
SEQ(kFailed, {660, 160}, {0, 50}, {494, 220});
SEQ(kBeacon, {1320, 25});
SEQ(kBoot, {1320, 50}, {0, 10}, {1760, 60});
#else
SEQ(kMsgDefault, {880, 68}, {0, 8}, {740, 68}, {0, 8}, {660, 112});
SEQ(kMsgChirpy, {1047, 36}, {0, 6}, {1319, 36}, {0, 6}, {1568, 40}, {0, 6}, {1319, 70});
SEQ(kMsgBass, {392, 92}, {0, 10}, {330, 86}, {0, 10}, {262, 130});
SEQ(kAck, {1319, 50});
SEQ(kFailed, {440, 180}, {0, 60}, {330, 260});
SEQ(kBeacon, {988, 30});
SEQ(kBoot, {660, 60}, {0, 10}, {880, 80});
#endif
#undef SEQ

template <size_t N>
void play(const Tone (&seq)[N]) {
    audioPlay(seq, N, g_config.volumePct);
}

void playMessage(AlertSound style) {
    switch (style) {
        case AlertSound::Chirpy: play(kMsgChirpy); break;
        case AlertSound::Bass: play(kMsgBass); break;
        case AlertSound::Off: break;
        default: play(kMsgDefault); break;
    }
}
// Vibration: on/off steps from alertsLoop(), so nothing blocks.
constexpr uint16_t kBuzzMs[] = {120, 80, 120};   // on, off, on
constexpr uint8_t kBuzzSteps = sizeof(kBuzzMs) / sizeof(kBuzzMs[0]);
uint8_t s_buzzStep = kBuzzSteps;
uint32_t s_buzzStepEndMs = 0;

void setMotor(bool on) {
#if defined(DEVICE_MESH_DECK)
    meshDeckSetMotor(on);
#else
    (void)on;
#endif
}

void vibrateStart() {
    if (!alertVibratePresent()) return;
    s_buzzStep = 0;
    s_buzzStepEndMs = millis() + kBuzzMs[0];
    setMotor(true);
}

void vibrateLoop() {
    if (s_buzzStep >= kBuzzSteps || (int32_t)(millis() - s_buzzStepEndMs) < 0) return;
    if (++s_buzzStep >= kBuzzSteps) {
        setMotor(false);
        return;
    }
    setMotor((s_buzzStep & 1) == 0);
    s_buzzStepEndMs = millis() + kBuzzMs[s_buzzStep];
}
}  // namespace

bool alertVibratePresent() {
#if defined(DEVICE_MESH_DECK)
    return meshDeckPagerPresent();
#else
    return false;
#endif
}

void alertVibratePreview() { vibrateStart(); }

void alertPlay(Alert a) {
    // Vibration has its own setting, so it runs even with the sound Off.
    if (a == Alert::Message && g_config.vibrate) vibrateStart();
    if (!audioPresent() || g_config.alertSound == AlertSound::Off) return;
    switch (a) {
        case Alert::Message: playMessage(g_config.alertSound); break;
        case Alert::Ack: play(kAck); break;
        case Alert::Failed: play(kFailed); break;
        case Alert::Beacon: play(kBeacon); break;
        case Alert::Boot: play(kBoot); break;
    }
}

void alertPreview(AlertSound style) {
    if (audioPresent()) playMessage(style);
}

const char *alertSoundLabel(AlertSound s) {
    switch (s) {
        case AlertSound::Chirpy: return "Chirpy";
        case AlertSound::Bass: return "Bass";
        case AlertSound::Off: return "Off";
        default: return "Default";
    }
}

void alertsLoop() {
    audioLoop();
    vibrateLoop();
    notifyLedLoop();
}
