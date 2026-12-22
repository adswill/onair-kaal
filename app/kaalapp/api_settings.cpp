// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "api_settings.h"
#include "alert.h"
#include "playlist.h"
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace kaalapp {

const std::vector<ApiSetting>& apiSettings() {
    using S = ApiScope;
    using T = ApiType;
    static const std::vector<ApiSetting> all = {
        // ---- /api/set: who you are. On air at once.
        {"stationname", S::Station, T::Text, 0, 32, "", false, "tx:stationName", "The station's name"},
        {"bio", S::Station, T::Text, 0, 1000, "", false, "tx:bio", "About the station (the first 500 characters go on air)"},
        {"country", S::Station, T::Text, 0, 2, "", false, "tx:country", "Two letters, for example LT"},
        {"language", S::Station, T::Text, 0, 2, "", false, "tx:language", "Two letters, for example en"},
        {"website", S::Station, T::Text, 0, 100, "", false, "tx:website", "Web address"},
        {"email", S::Station, T::Text, 0, 100, "", false, "tx:email", "Email address"},
        {"social", S::Station, T::Text, 0, 100, "", false, "tx:social", "Social media name or address"},
        {"weather", S::Station, T::Text, 0, 200, "", false, "tx:weather", "The weather, as free text"},
        {"position", S::Station, T::Text, 0, 40, "", false, "tx:position", "Where the transmitter is: latitude, longitude"},
        {"schedule", S::Station, T::Text, 0, 1500, "", false, "tx:schedule", "The show schedule, one HH:MM name per line"},
        {"nowplaying", S::Station, T::Text, 0, 64, "", false, "tx:nowPlaying", "Fixed now-playing text of a service (service=)"},
        {"nowplayingfile", S::Station, T::File, 0, 0, "", true, "tx:nowPlayingFile", "Text file in the music folder the now-playing text of a service is read from (service=)"},
        {"servicebio", S::Station, T::Text, 0, 1000, "", false, "tx:serviceBio", "About one service (service=)"},
        {"sendfile", S::Station, T::File, 0, 0, "", false, "tx:sendfile", "Document or picture in the music folder that listeners can save, 48 KB at most"},
        {"titles", S::Station, T::OnOff, 0, 0, "", true, "tx:titlesNow", "Song titles are the now-playing text"},
        {"guide", S::Station, T::OnOff, 0, 0, "", true, "tx:guide", "Send the song guide: what plays and what comes next"},
        {"songinfo", S::Station, T::Choice, 0, 0, kApiSongInfos, true, "tx:songInfo", "Where service 1 gets its song information from: its songs, this computer's player, or a Spotify account"},
        {"spotifyclientid", S::Station, T::Text, 0, 64, "", false, "tx:spotifyClientId", "Client ID of your own Spotify app, for /api/spotify"},
        // ---- /api/set: how it is sent
        {"kind", S::Station, T::Choice, 0, 0, kApiKinds, true, "tx:kind", "The kind of signal"},
        {"tvfile", S::Station, T::File, 0, 0, "", true, "tx:tvFile", "KAAN-TV: the video in the music folder (its sound goes with it)"},
        {"tvcolour", S::Station, T::OnOff, 0, 0, "", true, "tx:tvColour", "KAAN-TV: colour (off: black and white)"},
        {"kavlprofile", S::Station, T::Whole, 0, 17, "", true, "tx:kavlProfile", "KAVL: the video profile, 0 to 17 (the list is in the program)"},
        {"kavlfile", S::Station, T::File, 0, 0, "", true, "tx:kavlFile", "KAVL: the video in the music folder"},
        {"kavlsource", S::Station, T::Choice, 0, 0, "file|camera", true, "tx:kavlSource", "KAVL: send the video file or the camera (camera: macOS only)"},
        {"kavlcamera", S::Station, T::Whole, -1, 99, "", true, "tx:kavlCamera", "KAVL: the camera's number in the program's list (0 is the first; -1 a test picture)"},
        {"kavlmic", S::Station, T::Whole, -1, 99, "", true, "tx:kavlMic", "KAVL: the microphone's number in the program's list (0 is the first; -1 none)"},
        {"kavlloop", S::Station, T::OnOff, 0, 0, "", true, "tx:kavlLoop", "KAVL: send the video again and again (off: once)"},
        {"kahyfile", S::Station, T::File, 0, 0, "", true, "tx:kahyFile", "KAHY-TV: the video in the music folder (empty: a test picture with a tone)"},
        {"kahyloop", S::Station, T::OnOff, 0, 0, "", true, "tx:kahyLoop", "KAHY-TV: send the video again and again (off: once)"},
        {"kahyprep", S::Station, T::OnOff, 0, 0, "", true, "tx:kahyPrepareFirst", "KAHY-TV: prepare the whole video first for the best picture (off: on air at once, encoded as it is sent)"},
        {"tvprofile", S::Station, T::Whole, 0, 5, "", true, "tx:tvProfile", "KAAN-TV: the profile, 0 to 5: 470, 235, 117.5, 58, 30 or 440 kHz wide"},
        {"tvshape", S::Station, T::Choice, 0, 0, "video|landscape|portrait", true, "tx:tvShape", "KAAN-TV: the picture's shape; video follows the video"},
        {"stations", S::Station, T::Whole, 1, 8, "", true, "tx:stations", "Number of services (KAAL-M)"},
        {"bitrate", S::Station, T::Whole, 1, 1000, "", true, "tx:profile", "Bit rate of each service in kbit/s; one of rates in /api/state"},
        {"profile", S::Station, T::Whole, 0, 1000000, "", true, "tx:profile", "Number of a row of rates in /api/state"},
        {"strong", S::Station, T::OnOff, 0, 0, "", true, "tx:protection", "on: protection strong, off: protection weak"},
        {"protection", S::Station, T::Choice, 0, 0, "extra strong|strong|medium|weak|extra weak|strong rings", true, "tx:protection", "How weak the signal may arrive (or 1 to 5, and 9 for strong rings)"},
        {"oldsignal", S::Station, T::OnOff, 0, 0, "", true, "tx:oldSignal", "Works with KAAL 1.9 and older"},
        {"backupsound", S::Station, T::OnOff, 0, 0, "", true, "tx:backupSound", "Send the backup sound, where the signal offers it"},
        {"sharepool", S::Station, T::OnOff, 0, 0, "", true, "tx:sharePool", "2 to 5 music services of 72 kbit/s share their bytes: about 14 % narrower"},
        {"level", S::Station, T::Number, 0.05, 1, "", true, "tx:level", "Output level"},
        {"imprint", S::Station, T::Text, 0, 10, "", true, "tx:imprint", "Text that shows on a waterfall"},
        {"broadcastsound", S::Station, T::OnOff, 0, 0, "", false, "tx:broadcastSound", "Even out the volume"},
        {"loudness", S::Station, T::Number, 0, 100, "", false, "tx:amLoudness", "KAAL-AM and USB: 0 natural to 100 loud"},
        {"amsidebands", S::Station, T::OnOff, 0, 0, "", false, "tx:amSides", "KAAL-AM: the two digital sidebands (off: plain AM only)"},
        {"alert", S::Station, T::Choice, 0, 0, kApiAlertKinds, false, "", "The station's alert, on every listener's screen within seconds (none ends it); set alerttext first"},
        {"alerttext", S::Station, T::Text, 0, 200, "", false, "", "The alert's text"},
        {"usbclean", S::Station, T::OnOff, 0, 0, "", false, "tx:usbClean", "USB: cleanest sound, for SDR++ with AGC Attack and AGC Decay at 1"},
        {"microphone", S::Station, T::OnOff, 0, 0, "", true, "", "Open the presenter's microphone, for /api/talk"},
        {"message", S::Station, T::Text, 0, 1000, "", false, "tx:hfText", "KAAL-HF: the message"},
        {"litespeed", S::Station, T::Choice, 0, 0, kApiLiteSpeeds, true, "tx:liteSpeed", "KAAL-Lite: far (weak signals), clear (good signals) or hf (long-distance HF with fading, about 3 s delay)"},
        {"hfspeed", S::Station, T::Choice, 0, 0, kApiHfSpeeds, true, "tx:hfSpeed", "KAAL-HF: how fast, from very weak signals to strong ones"},
        {"kamsprofile", S::Station, T::Choice, 0, 0, "ultra|balanced|fast", true, "tx:kamsProfile", "KAMS: speed, ultra gets through the weakest signals, fast needs a strong one"},
        {"kamsoffset", S::Station, T::Number, -20000, 20000, "", true, "tx:kamsOffsetHz", "KAMS: where in the 48 kHz band the message goes, Hz from the middle"},
        {"kamscall", S::Station, T::Text, 0, 12, "", true, "tx:kamsCall", "KAMS: your callsign, put in front of every message"},
        {"kasacall", S::Station, T::Text, 0, 8, "", false, "tx:kasaCall", "KASA: the callsign sent"},
        {"kasaspeed", S::Station, T::Choice, 0, 0, kApiKasaSpeeds, true, "tx:kasaSpeed", "KASA: balanced (down to about -10 dB) or fast"},
        {"kasasize", S::Station, T::Choice, 0, 0, kApiKasaSizes, false, "tx:kasaSize", "KASA: picture size, 96 x 72, 128 x 96 or 160 x 120"},
        {"kasapicture", S::Station, T::Text, 0, 300, "", false, "tx:kasaPicture", "KASA: the picture file to send"},
        {"kasavalues", S::Station, T::Text, 0, 200, "", false, "tx:kasaValues", "KASA: named values, one NAME=value per line (up to 6)"},
        {"output", S::Station, T::Choice, 0, 0, kApiOutputs, true, "tx:toWav tx:toRig", "Send to SimTX, write a WAV file, or send the sound to a radio (rig)"},
        {"kasipicture", S::Station, T::Text, 0, 300, "", false, "tx:kasiPicture", "KASI: the picture file to send"},
        {"kasisize", S::Station, T::Choice, 0, 0, kApiKasiSizes, false, "tx:kasiSize", "KASI: 2k (one voice channel, 8 s), 4k or 8k (wider sound band, bigger picture, quicker), 16k, 32k or 48k (16, 32 or 48 kHz wide, for an SDR or SimTX only)"},
        {"kasiquality", S::Station, T::Choice, 0, 0, kApiKasiQualities, false, "tx:kasiQuality", "KASI: picture quality, normal, high (2x the time) or best (4x the time): the same picture with more detail"},
        {"kasireach", S::Station, T::Choice, 0, 0, kApiKasiReaches, false, "tx:kasiReach", "KASI: reach, normal, far (2x the time, about 3 dB weaker signals) or veryfar (4x the time, about 6 dB)"},
        {"kasirepeat", S::Station, T::OnOff, 0, 0, "", true, "tx:kasiRepeat", "KASI: send again and again (off: once)"},
        {"kacwmode", S::Station, T::Choice, 0, 0, kApiKacwModes, true, "tx:kacwMode", "KACW: Morse, Ear (two pitches) or Machine (four tones, for computers); the text is message"},
        {"kacwwpm", S::Station, T::Whole, 5, 40, "", true, "tx:kacwWpm", "KACW: speed in words per minute"},
        {"kacwpitch", S::Station, T::Whole, 300, 2400, "", true, "tx:kacwPitch", "KACW: the (lower) tone in Hz above the dial"},
        {"voicemic", S::Station, T::OnOff, 0, 0, "", true, "tx:voiceMic", "KAAN-Voice: send the microphone (hold to talk) instead of the songs"},
        {"kaanamwidth", S::Station, T::Choice, 0, 0, kApiKaanAmWidths, true, "tx:kaanAmWidth", "KAAN-AM stereo: how wide the signal is, in kHz"},
        {"kacwrepeat", S::Station, T::OnOff, 0, 0, "", true, "tx:kacwRepeat", "KACW: send again and again (off: once)"},
        {"kapscall", S::Station, T::Text, 0, 8, "", true, "tx:kapsCall", "KAPS: the callsign, letters, digits, - and /"},
        {"kapslat", S::Station, T::Number, -90, 90, "", true, "tx:kapsLat", "KAPS: latitude in degrees, north positive"},
        {"kapslon", S::Station, T::Number, -180, 180, "", true, "tx:kapsLon", "KAPS: longitude in degrees, east positive"},
        {"kapsicon", S::Station, T::Whole, 0, 63, "", true, "tx:kapsIcon", "KAPS: the symbol on the map, 0 to 63"},
        {"kapsprofile", S::Station, T::Choice, 0, 0, "ultra|balanced", true, "tx:kapsProfile", "KAPS: ultra gets through the weakest signals, balanced is faster"},
        {"kapschannel", S::Station, T::Whole, -5, 5, "", true, "tx:kapsChannel", "KAPS: channel, 4 kHz apart around the frequency"},
        {"kapsinterval", S::Station, T::Whole, 5, 3600, "", true, "tx:kapsInterval", "KAPS: seconds between beacons"},
        {"kapsmotion", S::Station, T::OnOff, 0, 0, "", true, "tx:kapsMotion", "KAPS: send altitude, speed and heading"},
        {"kapstelemetry", S::Station, T::OnOff, 0, 0, "", true, "tx:kapsTelemetry", "KAPS: send battery, temperature and three values"},
        {"kapsalt", S::Station, T::Whole, -400, 65000, "", true, "tx:kapsAlt", "KAPS: altitude in metres"},
        {"kapsspeed", S::Station, T::Whole, 0, 511, "", true, "tx:kapsSpeed", "KAPS: speed in km/h"},
        {"kapsheading", S::Station, T::Whole, 0, 359, "", true, "tx:kapsHeading", "KAPS: heading in degrees, 0 north"},
        {"kapsbattery", S::Station, T::Whole, 0, 100, "", true, "tx:kapsBattery", "KAPS: battery in percent"},
        {"kapstemp", S::Station, T::Number, -60, 67.5, "", true, "tx:kapsTemp", "KAPS: temperature in degrees Celsius"},
        {"kapsuser1", S::Station, T::Whole, 0, 255, "", true, "tx:kapsUser", "KAPS: your own value 1"},
        {"kapsuser2", S::Station, T::Whole, 0, 255, "", true, "tx:kapsUser", "KAPS: your own value 2"},
        {"kapsuser3", S::Station, T::Whole, 0, 255, "", true, "tx:kapsUser", "KAPS: your own value 3"},
        {"kapsstatus", S::Station, T::Text, 0, 60, "", true, "tx:kapsStatus", "KAPS: a short text, 60 characters"},
        {"wavfile", S::Station, T::Text, 0, 180, "", true, "tx:wavPath", "Name of the WAV file to write in the music folder"},
        {"wavseconds", S::Station, T::Whole, 1, 3600, "", true, "tx:wavSeconds", "Length of the WAV file"},
        {"host", S::Station, T::Text, 0, 120, "", true, "app:host", "Address of SimTX"},
        {"port", S::Station, T::Whole, 1, 65535, "", true, "app:port", "Port of SimTX"},
        {"linkrate", S::Station, T::Number, 48000, 20e6, "", true, "app:rate", "Sample rate of the SimTX link (switches match off)"},
        {"match", S::Station, T::OnOff, 0, 0, "", true, "app:matchrate", "The link rate follows the signal"},
        {"reconnect", S::Station, T::OnOff, 0, 0, "", true, "tx:reconnect", "Connect again by itself when the link drops"},
        {"picturesize", S::Station, T::Number, 3, 15, "", false, "", "Target size of the station's pictures in kB"},
        {"picturefit", S::Station, T::Choice, 0, 0, kApiFits, false, "", "Crop pictures to fill, or show them whole with bars"},
        {"slideseconds", S::Station, T::Whole, 4, 60, "", false, "", "How long listeners see each slide, in seconds (steps of 4)"},
        // ---- /api/service
        {"name", S::Service, T::Text, 0, (double)kServiceNameMax, "", false, "service:name", "The service's name"},
        {"callsign", S::Service, T::Text, 0, (double)kSlotCallsignMax, "", false, "service:callsign", "Its callsign"},
        {"follow", S::Service, T::OnOff, 0, 0, "", false, "service:usefile", "The name follows the song"},
        {"mono", S::Service, T::OnOff, 0, 0, "", false, "service:mono", "Send it in mono"},
        {"shuffle", S::Service, T::OnOff, 0, 0, "", false, "service:shuffle", "Play in random order"},
        {"repeat", S::Service, T::Choice, 0, 0, kApiRepeats, false, "service:repeat", "Repeat the list, repeat one song, or play once"},
        {"bitrate", S::Service, T::Whole, 0, 1000, "", true, "service:kbps", "Its own bit rate in kbit/s: 256 192 128 72 32 24 16 8 4 2 1, or 0 for the station's"},
        {"skip", S::Service, T::Text, 0, 8, "", true, "service:early", "Let listeners skip songs: off, same (same quality), or the kbit/s of the early copy"},
        {"theme", S::Service, T::Choice, 0, 0, kApiThemes, false, "tx:serviceTheme", "The look listeners see"},
        {"bio", S::Service, T::Text, 0, 1000, "", false, "tx:serviceBio", "About this service"},
        {"nowplaying", S::Service, T::Text, 0, 64, "", false, "tx:nowPlaying", "Fixed now-playing text"},
        {"nowplayingfile", S::Service, T::File, 0, 0, "", true, "tx:nowPlayingFile", "Text file in the music folder the now-playing text is read from"},
        {"source", S::Service, T::Choice, 0, 0, kApiSources, true, "service:web service:data tx:liveInput", "Where its sound comes from"},
        {"url", S::Service, T::Text, 0, 1000, "", true, "service:url", "Address of the web stream"},
        {"dataport", S::Service, T::Whole, 0, 65535, "", true, "service:dataport", "Port a data service reads from, 0 for the usual one"},
        // ---- /api/live
        {"device", S::Live, T::Text, 0, 300, "", false, "live:device", "Input device: an id or a name from /api/devices, empty for the default one"},
        {"gain", S::Live, T::Number, -20, 20, "", false, "live:gainDb", "Gain in dB"},
        {"stereo", S::Live, T::OnOff, 0, 0, "", false, "live:stereo", "Stereo"},
        {"monitor", S::Live, T::OnOff, 0, 0, "", false, "live:monitor", "Hear the input on this computer"},
        {"gate", S::Live, T::OnOff, 0, 0, "", false, "live:gate", "Noise gate"},
        {"gatelevel", S::Live, T::Number, -80, -10, "", false, "live:gateDb", "Threshold of the noise gate in dBFS"},
        // ---- /api/listen/set
        {"host", S::Listen, T::Text, 0, 127, "", false, "app:rxhost", "Address of the rtl_tcp server (connects again)"},
        {"port", S::Listen, T::Whole, 1, 65535, "", false, "app:rxport", "Its port (connects again)"},
        {"frequency", S::Listen, T::Number, 0.001, 2000, "", false, "", "Frequency in MHz"},
        {"step", S::Listen, T::Number, 0.001, 1000, "", false, "", "Tuning step in kHz"},
        {"gain", S::Listen, T::Number, 0, 50, "", false, "", "Gain of the radio in dB"},
        {"ppm", S::Listen, T::Number, -1000, 1000, "", false, "", "Frequency error of the radio in parts per million"},
        {"samplerate", S::Listen, T::Number, 48000, 20e6, "", false, "app:rxrate", "Sample rate of the radio (connects again)"},
        {"directsampling", S::Listen, T::Choice, 0, 0, kApiSamplings, false, "app:rxds", "Direct sampling for short wave"},
        {"mode", S::Listen, T::Choice, 0, 0, kApiRxModes, false, "app:rxmode", "The kind of signal to listen for: auto finds it by itself"},
        {"kaanamlisten", S::Listen, T::Choice, 0, 0, kApiKaanAmWidths, false, "app:rxkaanam", "KAAN-AM stereo: the width to listen for, in kHz, the same as the sender's"},
        {"kamslisten", S::Listen, T::Number, -20000, 20000, "", false, "app:rxkamsoff", "KAMS: where the receiver looks, Hz from the middle of the band"},
        {"converter", S::Listen, T::Number, 0, 1700, "", false, "app:rxupconv", "Offset of an upconverter in MHz"},
        {"volume", S::Listen, T::Number, 0, 100, "", false, "", "Volume"},
        {"mute", S::Listen, T::OnOff, 0, 0, "", false, "", "Mute"},
        {"record", S::Listen, T::OnOff, 0, 0, "", false, "", "Record what is heard to a WAV file"},
        {"service", S::Listen, T::Whole, 1, 8, "", false, "", "The service to listen to"},
        {"myposition", S::Listen, T::Text, 0, 40, "", false, "", "Where you are: latitude, longitude"},
        // ---- /api/app/set
        {"textsize", S::App, T::Whole, 75, 200, "", false, "app:uiscale", "Text size in percent"},
        {"themes", S::App, T::Choice, 0, 0, kApiThemeLooks, false, "app:servicethemes", "Show the look a service asks for"},
        {"updatecheck", S::App, T::OnOff, 0, 0, "", false, "app:updates", "Tell when a new version is out"},
        {"kalink", S::App, T::OnOff, 0, 0, "", false, "app:kalink", "Let OnAir use this app's modes"},
        {"apiport", S::App, T::Whole, 1024, 65535, "", false, "app:remoteport", "Port of this API"},
        // ---- the radio (/api/rig/set takes these too)
        {"rigkind", S::App, T::Choice, 0, 0, kRigKindWords, false, "app:rigkind", "How the radio is controlled: vox, rigctld, flrig, rts or dtr"},
        {"righost", S::App, T::Text, 0, 120, "", false, "app:righost", "Address of rigctld or flrig"},
        {"rigport", S::App, T::Whole, 0, 65535, "", false, "app:rigport", "Its port, 0 for the usual one"},
        {"rigserial", S::App, T::Text, 0, 120, "", false, "app:rigserial", "The serial port for PTT on rts or dtr"},
        {"rigaudio", S::App, T::Text, 0, 300, "", false, "app:rigaudio", "The sound card that goes to the radio, empty for the system's"},
        {"rigin", S::App, T::Text, 0, 300, "", false, "app:rigin", "The sound card that comes from the radio (receiving KAAL-HF), empty for the system's"},
        {"riglead", S::App, T::Number, 0, 5, "", false, "app:riglead", "Seconds the radio is keyed before the sound"},
        {"rigtail", S::App, T::Number, 0, 5, "", false, "app:rigtail", "Seconds it stays keyed after the sound"},
        {"rigwatchdog", S::App, T::Number, 0, 7200, "", false, "app:rigwatchdog", "The radio is released after this many seconds keyed, 0 for never"},
        {"riglevel", S::App, T::Number, 0.05, 1, "", false, "app:riglevel", "Level of the sound card"},
        {"rigtonehz", S::App, T::Number, 50, 3500, "", false, "app:rigtonehz", "Pitch of the tune tone in Hz"},
        {"rigtonelevel", S::App, T::Number, 0.01, 1, "", false, "app:rigtonelevel", "Level of the tune tone"},
        {"rigtoneseconds", S::App, T::Number, 0.1, 120, "", false, "app:rigtoneseconds", "Length of the tune tone in seconds"},
        {"rigpresets", S::App, T::Text, 0, 600, "", false, "app:rigpresets", "Band buttons: name,hertz;name,hertz"},
        {"rigcentre", S::App, T::OnOff, 0, 0, "", false, "app:rigcentre", "Show the signal's centre instead of the dial"},
        {"password", S::App, T::Text, 0, 64, "", false, "app:remotekey", "Password of this API, 8 to 64 letters and digits"},
    };
    return all;
}

const ApiSetting* apiSetting(ApiScope scope, const std::string& name) {
    for (const ApiSetting& s : apiSettings()) if (s.scope == scope && name == s.name) return &s;
    return nullptr;
}

const char* apiScopeName(ApiScope s) {
    switch (s) {
        case ApiScope::Station: return "station";
        case ApiScope::Service: return "service";
        case ApiScope::Live: return "live";
        case ApiScope::Listen: return "listen";
        default: return "app";
    }
}

int apiChoice(const char* choices, const std::string& value) {
    const std::string all = std::string(choices) + "|";
    int n = 0;
    for (size_t at = 0; at < all.size(); n++) {
        const size_t end = all.find('|', at);
        if (all[at] != '~' && all.compare(at, end - at, value) == 0) return n;
        at = end + 1;
    }
    return -1;
}

std::string apiChoiceName(const char* choices, int i) {
    const std::string all = std::string(choices) + "|";
    for (size_t at = 0; at < all.size() && i >= 0; i--) {
        const size_t end = all.find('|', at);
        if (i == 0) return all[at] == '~' ? "" : all.substr(at, end - at);
        at = end + 1;
    }
    return "";
}

std::vector<std::string> apiChoiceList(const char* choices) {
    std::vector<std::string> out;
    const std::string all = std::string(choices) + "|";
    for (size_t at = 0; at < all.size();) {
        const size_t end = all.find('|', at);
        if (end > at && all[at] != '~') out.push_back(all.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

namespace {

std::string lower(std::string v) {
    for (char& c : v) c = (char)std::tolower((unsigned char)c);
    return v;
}

std::string shortNumber(double v) {
    char b[32];
    snprintf(b, sizeof b, "%.10g", v);
    return b;
}

// "medium", "extra weak", "Extra-Strong" or 1 .. 5 -> "1" .. "5", "strong rings" or 9 -> "9"; "" when it is none of those
std::string protectionNumber(const std::string& v) {
    static const char* const kNames[5] = {"extrastrong", "strong", "medium", "weak", "extraweak"};
    std::string n;
    for (char c : lower(v)) if (c != ' ' && c != '-' && c != '_' && c != ',') n += c;
    for (int i = 0; i < 5; i++) if (n == kNames[i] || n == std::to_string(i + 1)) return std::to_string(i + 1);
    if (n == "strongrings" || n == "9") return "9";
    return "";
}

}  // namespace

bool apiValue(const ApiSetting& s, const std::string& typed, std::string& value, std::string& error) {
    const std::string name = s.name;
    value.clear();
    error.clear();
    if (name == "protection") {
        value = protectionNumber(typed);
        if (value.empty()) error = "protection must be extra strong, strong, strong rings, medium, weak or extra weak (or 1 to 5, or 9 for strong rings)";
        return error.empty();
    }
    switch (s.type) {
        case ApiType::OnOff: {
            const std::string v = lower(typed);
            if (v == "1" || v == "on" || v == "true" || v == "yes") value = "1";
            else if (v == "0" || v == "off" || v == "false" || v == "no") value = "0";
            else error = name + " must be on or off";
            break;
        }
        case ApiType::Choice: {
            value = lower(typed);
            if (apiChoice(s.choices, value) >= 0) break;
            value.clear();
            error = name + " must be ";
            const std::vector<std::string> names = apiChoiceList(s.choices);
            for (size_t i = 0; i < names.size(); i++) error += (i == 0 ? "" : i + 1 == names.size() ? " or " : ", ") + names[i];
            break;
        }
        case ApiType::Whole:
        case ApiType::Number: {
            char* end = nullptr;
            const double d = typed.empty() || std::isspace((unsigned char)typed[0]) ? NAN : std::strtod(typed.c_str(), &end);
            const bool whole = s.type == ApiType::Whole;
            if (!std::isfinite(d) || *end || d < s.lo || d > s.hi || (whole && d != std::floor(d)))
                error = name + " must be a " + (whole ? "whole " : "") + "number from " + shortNumber(s.lo) + " to " + shortNumber(s.hi);
            else value = shortNumber(d);
            break;
        }
        case ApiType::File:
            if (typed.find_first_of("/\\") != std::string::npos || typed == "." || typed == "..") error = name + " is the name of a file in the music folder, without a path";
            else value = typed;
            break;
        case ApiType::Text:
            value = name == "schedule" || name == "message" ? typed : cutText(typed, (size_t)s.hi);
            if (value.size() > (size_t)s.hi) value = [&] {   // the line breaks stay
                size_t n = (size_t)s.hi;
                while (n > 0 && ((unsigned char)typed[n] & 0xC0) == 0x80) n--;
                return typed.substr(0, n);
            }();
            break;
    }
    return error.empty();
}

}  // namespace kaalapp
