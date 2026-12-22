// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the KAAL-M music transmit settings (pure logic, no GUI): profile, per-slot source file / station name / callsign, the station
// information, the output (SimTX or a WAV file) and the level. Kept in their own small "key=value" file (kaalm_tx.txt in configDir()),
// apart from settings.txt.
#pragma once
#include "station_info.h"
#include <algorithm>
#include <cstddef>
#include <string>

namespace kaalapp {

constexpr size_t kKaalmBioCarried = 500;   // what the generator carries (dect2::kaalm::kBioMaxBytes): the first 255 bytes in one item, the rest in one more. The narrow single-service signals carry 255

struct KaalmSlotSettings {
    std::string file;       // WAV / MP3 / any file the audio reader opens
    std::string name;       // station name, 16
    std::string callsign;   // 12
};

struct KaalmTxSettings {
    int kind = 0;           // what is sent (TxKind): 0 KAAL-M, 1 KAAL-AM, 2 USB, 3 KAAL-FM, 4 KAAN, 5 KAAL-HF, 6 KAAN stereo, 7 KAAN-TV, 8 KAMS, 9 KAPS, 10 KASA
    std::string tvFile;     // KAAN-TV: the video (MP4, MOV, ...)
    bool tvColour = true;   // KAAN-TV: colour (off: black and white)
    int tvShape = 0;        // KAAN-TV: 0 follows the video, 1 landscape, 2 portrait
    int tvProfile = 0;      // KAAN-TV: 0 470 kHz, 1 235 kHz, 2 117.5 kHz, 3 58 kHz, 4 30 kHz, 5 440 kHz (kaan::tvChannelHz)
    int kamsProfile = 1;    // KAMS: speed, 0 Ultra, 1 Balanced, 2 Fast
    double kamsOffsetHz = 0;   // KAMS: where in the 48 kHz band the signal sits, Hz from the middle (-20000 .. 20000)
    std::string kamsCall;   // KAMS: the callsign in front of every message (up to 12 characters, none: empty)
    std::string kasaCall;   // KASA: the callsign sent
    int kasaSpeed = 0;      // KASA: 0 Balanced, 1 Fast
    int kasaSize = 0;       // KASA: picture size 0 96 x 72, 1 128 x 96, 2 160 x 120
    std::string kasaPicture;   // KASA: the picture file
    std::string kasaValues; // KASA: named values, one "NAME=value" per line (up to 6)
    int liteSpeed = 0;      // KAAL-Lite: 0 Far (default), 1 Clear (both low delay), 2 Fading HF (long interleaving, about 2.7 s delay)
    std::string kapsCall;   // KAPS: the callsign (A-Z 0-9 - /, up to 8)
    double kapsLat = 0, kapsLon = 0;   // KAPS: where, degrees
    int kapsIcon = 0, kapsProfile = 1, kapsChannel = 0;   // 0 .. 63; 0 Ultra, 1 Balanced; -5 .. +5
    int kapsInterval = 60;  // KAPS: seconds between beacons, 5 .. 3600
    bool kapsMotion = false, kapsTelemetry = false;   // send altitude, speed and heading / battery, temperature and three user values
    int kapsAlt = 0, kapsSpeed = 0, kapsHeading = 0, kapsBattery = 100, kapsUser[3] = {0, 0, 0};
    double kapsTemp = 20;
    std::string kapsStatus; // up to 60 characters
    int hfSpeed = 1;        // KAAL-HF: 0 very weak .. 3 fast
    bool voiceMic = false;  // KAAN-Voice (kind 16): the microphone, hold to talk (off: the songs of service A)
    int kaanAmWidth = 9;    // KAAN-AM stereo (kind 17): channel width in kHz: 9, 10, 12, 16 or 20
    int kacwMode = 0;       // KACW (kind 12): 0 Morse, 1 Ear, 2 Machine; the text is hfText
    int kacwWpm = 20;       // KACW: 5 .. 40
    int kacwPitch = 700;    // KACW: the (lower) tone in Hz, 300 .. 2400
    bool kacwRepeat = true; // KACW: again and again; off: once
    std::string kasiPicture;   // KASI (kind 13): the picture file
    int kasiSize = 0;       // KASI: 0 2k, 1 4k, 2 8k, 3 16k, 4 32k, 5 48k
    bool kasiRepeat = true; // KASI: again and again; off: once
    int kasiQuality = 0;    // KASI: 0 Normal, 1 High, 2 Best (picture detail, more time)
    int kasiReach = 0;      // KASI: 0 Normal, 1 Far, 2 Very far (weaker signals, more time)
    int kavlProfile = 7;    // KAVL (kind 14): kavl::videoProfile index, 0 .. 17
    std::string kavlFile;   // KAVL: the video
    bool kavlLoop = true;   // KAVL: again and again; off: once
    int kavlSource = 0;     // KAVL: 0 the video file, 1 the camera (macOS)
    int kavlCamera = 0;     // KAVL: the camera's number (listCaptureDevices)
    int kavlMic = -1;       // KAVL: the microphone's number, -1 none
    std::string kahyFile;   // KAHY-TV (kind 15): the video (empty: a test picture with a tone)
    bool kahyLoop = true;   // KAHY-TV: again and again; off: once
    bool kahyPrepareFirst = false;   // KAHY-TV: prepare the whole video first (best picture); off: on air at once
    std::string hfText;     // KAAL-HF: the message, up to 1000 bytes (the file is sendFile)
    int profile = 0;        // dect2::kaalm::ProfileId as a number: a width variant (rate, stations, strong / weak) or an old id 5..10
    bool oldSignal = false; // send the first signal, which KAAL 1.9 and older receive too. A settings file written before this choice existed means it
    int protection = 2;     // how strong the signal must arrive (dect2::kaalm::ProtectionLevel, 1 extra strong .. 5 extra weak, 9 strong with rings). sanitize() keeps it on the same
                            // side as the profile id (1, 2, 9 strong; 3 .. 5 weak); a bit rate without the five levels uses only the side
    bool backupSound = false;   // the backup sound (KaalmTxConfig::backupSound); kept, but without effect, where it is not offered
    bool sharePool = true;      // the services share one pool of bytes (KaalmTxConfig::sharePool), where it fits
    int stations = 2;       // 1 .. 8; follows the variant id (sanitize); for an old narrow id it is the stepper value
    KaalmSlotSettings slot[2];
    bool slotB = false;     // legacy: read only to migrate an old profile number
    bool broadcastSound = false;   // loudness processing
    bool amSides = true;           // KAAL-AM: the two digital sidebands (off: plain AM)
    bool usbClean = false;         // USB: the listeners' receivers have their automatic volume turned down
    float amLoudness = 0.5f;       // KAAL-AM and USB: the Loudness slider, 0 natural .. 1 loud
    bool reconnect = true;         // the connection drops: try again and carry on where it stopped
    bool sendGuide = true;  // send the song guide (now playing clock, upcoming titles)
    std::string imprint = "KAAL";   // letters the signal shows on a waterfall, up to 10; "" off
    bool titlesAsNowPlaying = true;   // the now-playing text follows the song of station A
    std::string sendFile;                      // a document sent along with the broadcast (path), empty: none
    std::string website, email, social, weather, position, schedule;   // the information card, as typed (schedule: one "HH:MM name" per line)
    StationInfo card() const;
    std::string stationName; // the whole station's name, 32 (each service has its own name too)
    std::string nowPlaying; // 64
    std::string nowPlayingFile;   // a text file another program writes the current song into; "" off
    std::string nowPlayingMore[7], nowPlayingFileMore[7];   // the same for services 2 to 8 (the two above are service 1)
    std::string& npText(int i) { return i <= 0 ? nowPlaying : nowPlayingMore[std::min(i, 7) - 1]; }
    const std::string& npText(int i) const { return i <= 0 ? nowPlaying : nowPlayingMore[std::min(i, 7) - 1]; }
    std::string& npFile(int i) { return i <= 0 ? nowPlayingFile : nowPlayingFileMore[std::min(i, 7) - 1]; }
    const std::string& npFile(int i) const { return i <= 0 ? nowPlayingFile : nowPlayingFileMore[std::min(i, 7) - 1]; }
    int songInfo = 0;             // the song information of station A (SongInfoSource): 0 the song list or the text, 1 this computer's player, 2 a Spotify account
    std::string spotifyClientId;  // the owner's own Spotify app (developer.spotify.com)
    std::string spotifyToken;     // the lasting key of the connected account ("" not connected)
    std::string bio;        // up to 1000 typed, kKaalmBioCarried (500) sent (the station's)
    std::string serviceBio[8];   // each service's own bio, the same limits; empty = none sent for that service (settings keys serviceBio1..8)
    int serviceTheme[8] = {};    // the look each service asks listeners for, a dect2::kaalm::ServiceTheme: 0 none, 1 Christmas (keys serviceTheme1..8)
    bool liveInput[8] = {};      // the service sends its live input instead of songs (keys liveInput1..8, only where it is on)
    std::string country, language;   // 2 letters each
    bool toWav = false;     // false: SimTX (the link of the SimTX link tab), true: a WAV file
    bool toRig = false;     // true: the sound card into a transceiver (Settings::rig); wins over toWav
    std::string wavPath;
    int wavSeconds = 30;    // length of the WAV file, 1 .. 3600
    float level = 0.8f;     // 0.05 .. 1, times the signal (headroom against clipping)
    void sanitize();
    std::string text() const;
    static KaalmTxSettings parse(const std::string& text);   // unknown keys ignored, bad values keep the default
    std::string serviceBioSent(int i) const;                 // service i's bio as it will be sent (0-based, cut the same way)
    std::string bioSent() const;                             // the bio as it will be sent (cut to kKaalmBioCarried bytes)
};

}  // namespace kaalapp
