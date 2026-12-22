// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: every setting the API reads and writes, in one table (docs/API.md). The request parser, /api/help, /api/settings and the test that looks for
// settings the API forgot all go by it. Pure logic; the window's side (api_run.cpp, rx_panel.cpp) gets and sets the values.
#pragma once
#include <string>
#include <vector>

namespace kaalapp {

// Station: /api/set. Service: /api/service. Live: /api/live, a service's live input. Listen: /api/listen/set. App: /api/app/set
enum class ApiScope { Station, Service, Live, Listen, App };
enum class ApiType { Text, OnOff, Whole, Number, Choice, File };   // File: a file name in the music folder, or empty

struct ApiSetting {
    const char* name;
    ApiScope scope;
    ApiType type;
    double lo, hi;          // Whole and Number: the range; Text: hi bytes at most
    const char* choices;    // Choice: "list|one|once"
    bool restarts;          // a running broadcast starts again for it
    const char* stored;     // the keys of the settings files it covers ("tx:kind app:host service:name live:device"), for the test; "" when it is not kept
    const char* what;       // one plain sentence
};

const std::vector<ApiSetting>& apiSettings();
const ApiSetting* apiSetting(ApiScope scope, const std::string& name);   // nullptr: there is none
const char* apiScopeName(ApiScope s);                                    // "station", "service", "live", "listen", "app"

// Brings a typed value into its one form (on/off -> 1/0, "Extra weak" -> 5, a text cut to its limit) or says what it has to look like.
bool apiValue(const ApiSetting& s, const std::string& typed, std::string& value, std::string& error);

int apiChoice(const char* choices, const std::string& value);   // its place in "a|b|c", -1
std::string apiChoiceName(const char* choices, int i);          // "" outside the list and for a hidden place (a name that starts with "~" keeps the numbers of the later ones stable)
std::vector<std::string> apiChoiceList(const char* choices);   // the names to show, without the hidden places

constexpr const char* kApiKinds = "kaalm|kaalam|usb|kaalfm|kaan|kaalhf|kaanstereo|kaantv|kams|kaps|kasa|kaallite|kacw|kasi|kavl|kahy|kaanvoice|kaanam";   // in the order of TxKind
constexpr const char* kApiKaanAmWidths = "9|10|12|16|20";   // kHz, kKaanAmWidths
constexpr const char* kApiRepeats = "list|one|once";
constexpr const char* kApiSources = "songs|live|web|data";
constexpr const char* kApiThemes = "none|christmas";
constexpr const char* kApiSongInfos = "songs|computer|spotify";
constexpr const char* kApiKasaSpeeds = "balanced|fast";
constexpr const char* kApiKasiSizes = "2k|4k|8k|16k|32k|48k";
constexpr const char* kApiKasiQualities = "normal|high|best";
constexpr const char* kApiKasiReaches = "normal|far|veryfar";
constexpr const char* kApiKasaSizes = "small|medium|large";   // 96 x 72, 128 x 96, 160 x 120
constexpr const char* kApiLiteSpeeds = "far|clear|hf";
constexpr const char* kApiKacwModes = "morse|ear|machine";
constexpr const char* kApiHfSpeeds = "veryweak|weak|normal|fast";
constexpr const char* kApiOutputs = "simtx|wav|rig";
constexpr const char* kRigKindWords = "vox|rigctld|flrig|rts|dtr";   // the order of RigKind (rig_control.h)
constexpr const char* kApiFits = "crop|whole";
constexpr const char* kApiSamplings = "off|i|q";
#ifdef KAAL_HAVE_KAHY
constexpr const char* kApiRxModes = "auto|kaalm|kaalam|kaalfm|kaan|kaanstereo|kaantv|kaalhf|kams|kaps|kasa|kaallite|kacw|kasi|kavl|kahy|kaanvoice|kaanam";
#else
constexpr const char* kApiRxModes = "auto|kaalm|kaalam|kaalfm|kaan|kaanstereo|kaantv|kaalhf|kams|kaps|kasa|kaallite|kacw|kasi|kavl|~kahy|kaanvoice|kaanam";   // "~kahy" is a hidden place: it keeps the number of kaanvoice (16) the same where KAHY-TV is not built
#endif
constexpr const char* kApiThemeLooks = "on|still|off";

}  // namespace kaalapp
