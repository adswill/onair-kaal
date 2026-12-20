// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the radio settings (pure logic): how the transceiver is controlled, the PTT lead, tail and watchdog, the tune tone and the band presets.
// Saved with the other settings (settings.txt, keys "rig.*") by Settings::text() / parse().
#pragma once
#include "rig_tx.h"
#include <string>
#include <vector>

namespace kaalapp {

struct RigPreset { std::string name; double hz = 0; };

struct RigSettings {
    int kind = 0;                 // RigKind as a number (0 vox, 1 rigctld, 2 flrig, 3 rts, 4 dtr)
    std::string host = "127.0.0.1";
    int port = 0;                 // 0: the usual port of the kind
    std::string serialPort;
    std::string inputDevice;      // the sound card that comes from the radio's audio output (receiving KAAL-HF), "" the system's
    std::string audioDevice;      // the sound card that goes to the radio's audio input; "" the system's
    double leadSec = 0.15, tailSec = 0.15, watchdogSec = 600;   // PTT before the sound, after it, and the longest time keyed
    float level = 0.5f;           // the sound card's level, 0.05 .. 1
    double tuneHz = 1500;         // the tune tone: pitch, level and length
    float tuneLevel = 0.25f;
    double tuneSeconds = 10;
    bool centre = false;          // the Radio tab shows the signal's centre instead of the dial
    std::vector<RigPreset> presets = defaultPresets();
    static std::vector<RigPreset> defaultPresets();
    void sanitize();
    RigConfig config() const;     // for the RigService
    RigTxConfig tx() const;       // for RigTxSink and TuneRunner
    std::string presetsText() const;   // "name,hz;name,hz"
    static std::vector<RigPreset> parsePresets(const std::string& t);
    std::string text() const;     // "rig.key=value" lines
};

// What a signal needs to go through a sound card: an audio-band signal (USB, KAAL-HF) goes as made; one centred on 0 Hz is moved up by half its width
// plus a margin so its lower half does not fold, and the sound card runs at the usual rate that holds it.
struct RigSendPlan { double shiftHz = 0; double rateHz = 48000; };
RigSendPlan rigSendPlan(bool audioBand, double widthHz);

// The warning for a signal that does not fit a radio's voice filter (about 3 kHz); "" when it fits. Transmitting is never refused.
std::string rigWidthMessage(double widthHz);

// Where the signal sits above the dial: an audio-band signal (USB, KAAL-HF) about in the middle of the voice channel, a centred one at its shift.
constexpr double kRigAudioCentreHz = 1600;
double rigAudioCentreHz(bool audioBand, const RigSendPlan& p);
// The frequency the Radio tab shows: the dial, or the signal's centre (dial + offset); and the dial for a typed frequency.
double rigShownHz(double dialHz, double offsetHz, bool centre);
double rigDialFor(double shownHz, double offsetHz, bool centre);

}  // namespace kaalapp
