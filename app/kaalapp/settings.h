// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the settings model (pure logic, no GUI). Every KAAL transmit option of the main app's KAAL panel (app/kaal/kaal_ui.cpp, tx.kaal.* keys),
// the audio source, and the link to SimTX. text() / parse() keep them in one small "key=value" file; sanitize() clamps them the way the panel does;
// request() turns them into the TxRequest the KAAL generator takes (dect2::makeKaalTxGenerator).
#pragma once
#include "playlist.h"
#include "rig_settings.h"
#include "dect2/tx/tx.h"
#include "dect2/tx/tx_netsink.h"
#include <string>

namespace kaalapp {

// The link to SimTX: its transmission source "GNU Radio IQ" listens on host:port, OnAir connects and sends bare float32 IQ (tx_netsink.h).
struct LinkConfig {
    std::string host = "127.0.0.1";
    int port = 7355;
    double sampleRateHz = 48000;   // must equal SimTX's Bandwidth setting
    bool matchSignal = true;       // KAAL-M music page: use the smallest usual rate that carries the chosen signal (the page shows it); false: sampleRateHz
    // "" when usable, else plain words for the panel
    std::string problem() const;
    dect2::TxNetConfig net() const;   // toListener = true, mode "kaal"
};

struct TxSettings {
    std::string callsign, grid, text;
    double lat = 0, lon = 0, powerDbm = 10;
    bool beacon = true;
    int frame = 4;        // 4 = frame version 4, 3 = the v3 voice stream
    int bitrate = 16;     // v3: 12 / 16 / 24 / 32 kbit/s
    int v4Profile = 2;    // 1 = 8.0, 2 = 6.0, 3 = 4.8, 4 = 3.2 kbit/s per slot
    int v4Voice = 1;      // slots that carry the voice, 0 .. 4
    bool v4Robust = false;
    int sweepMode = 0;    // station ID in the sweep: 0 = classic 4-variant ID (default), 1 = 16 start positions, 2 = 256 start positions (docs/KAAL-NEXT.md)
    int audioSrc = 2;     // 0 microphone, 1 file (WAV / MP3), 2 tone, 3 silence (TxRequest::audioSrc)
    std::string audioDevice, audioFile;
    double toneHz = 1000;
    float micGain = 1.f;
    float level = 0.7f;   // output scale, 0 .. 1
};

struct RxSettings {
    double sampleRateHz = 250000;   // how much spectrum the radio delivers
    int directSampling = 0;     // rtl_tcp direct sampling: 0 off, 1 I branch, 2 Q branch
    double upconverterMhz = 0;  // the radio is tuned to the shown frequency + this
    std::string host = "127.0.0.1";   // the rtl_tcp server last used on the Listen page
    int port = 1234;
    int kaanAmWidth = 9;        // KAAN-AM stereo: the width listened for in kHz: 9, 10, 12, 16 or 20
    double kamsOffsetHz = 0;    // KAMS: where the receiver looks, Hz from the middle of the input band (-20000 .. 20000)
    int mode = 0;               // which kind of signal to listen for: 0 automatic, 1 KAAL-M ... 7 KAAL-HF, 8 KAMS, 9 KAPS, 10 KASA (AutoReceiver::setMode)
    // the shown frequency range, MHz: 0.1 .. 28.8 with direct sampling, 0.01 .. (1766 - offset) with an upconverter, else the tuner's 24 .. 1766
    void range(double& loMhz, double& hiMhz) const;
};

struct Settings {
    TxSettings tx;
    RxSettings rx;
    LinkConfig link;
    RigSettings rig;            // the transceiver (rig_settings.h)
    SlotConfig slots[kSlotCount];   // A (today's KAAL) and B (KAAL-M); the song list of slot A feeds the file source
    SlotConfig kaalmSlots[kKaalmStationSlots];   // the stations of the KAAL-M music panel (up to 8): song list, service name, callsign
    int uiScalePercent = 100;   // 75 .. 200
    int serviceThemes = 0;      // the look a service asks for (christmas.h): 0 not chosen (on, or still when the system asks for less motion), 1 on, 2 still, 3 off
    bool remoteOn = false;      // remote control web page (remote.h)
    int remotePort = 8073;
    std::string remoteKey, remoteFolder;   // its password; the folder songs and pictures are added from and uploaded to
    bool checkUpdates = true;   // ask GitHub at the start whether a newer version is out
    bool kaLink = true;         // KA Link: OnAir can receive and send this app's kinds of signal (kaal_link.h)
    void sanitize();
    std::string text() const;
    static Settings parse(const std::string& text);   // unknown keys are ignored, bad values keep the default
    // The request for the KAAL generator; false and err (plain words) when nothing can be sent with these settings
    bool request(dect2::TxRequest& r, std::string& err) const;
};

// Where the settings file lives: $ONAIR_KAAL_CONFIG_DIR when set (tests, GUI runs that must not touch the real app), else the user's config folder
// of onair-kaal (never the main app's settings).
std::string configDir();

}  // namespace kaalapp
