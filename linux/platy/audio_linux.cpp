// SPDX-License-Identifier: GPL-3.0-or-later
// Tones on Linux: the sequence is synthesised to PCM here and handed to the
// system's sound server (czeroSystemPlayPcm), which plays it at the system
// volume without blocking.
#include "hal/audio.h"

#include <math.h>

#include <vector>

#include "czero_system.h"

namespace {
constexpr unsigned kRate = 22050;
constexpr float kAmplitude = 6000.0f;   // at volume 50
}  // namespace

bool audioPresent() { return true; }
bool audioHasVolume() { return true; }
void audioBegin() {}
void audioLoop() {}

void audioPlay(const Tone *seq, size_t n, uint8_t volumePct) {
    if (!seq || !n || !volumePct) return;
    if (volumePct > 100) volumePct = 100;
    const float gain = kAmplitude * volumePct / 50.0f;
    std::vector<int16_t> pcm;
    for (size_t t = 0; t < n; t++) {
        const uint32_t total = (uint32_t)((uint64_t)seq[t].ms * kRate / 1000);
        if (seq[t].hz == 0) {
            pcm.insert(pcm.end(), total, 0);
            continue;
        }
        // Short attack/release ramps so notes start and stop without pops.
        uint32_t ramp = kRate / 400;
        if (ramp > total / 5) ramp = total / 5;
        if (ramp < 8) ramp = 8;
        const float step = 2.0f * (float)M_PI * seq[t].hz / kRate;
        for (uint32_t i = 0; i < total; i++) {
            float env = 1.0f;
            if (i < ramp) env = (float)i / ramp;
            if (total - i < ramp) env = fminf(env, (float)(total - i) / ramp);
            pcm.push_back((int16_t)(sinf(step * i) * gain * env));
        }
    }
    if (!pcm.empty()) czeroSystemPlayPcm(pcm.data(), pcm.size(), kRate);
}
