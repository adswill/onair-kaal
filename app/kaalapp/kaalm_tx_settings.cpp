// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "dect2/kaalm/imprint.h"
#include "kaalm_tx_settings.h"
#include "kaanam_lane.h"
#include "kaalm_tx.h"
#include "dect2/kaalm/framing.h"
#include "dect2/kaalm/profile.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace kaalapp {

namespace {
std::string oneLine(std::string s) {
    for (char& c : s) if (c == '\n' || c == '\r') c = ' ';
    return s;
}
std::string cut(const std::string& s, size_t n) { return s.size() > n ? s.substr(0, n) : s; }
}  // namespace

StationInfo KaalmTxSettings::card() const {
    StationInfo s;
    s.website = website; s.email = email; s.social = social; s.weather = weather;
    s.hasPosition = parsePosition(position, s.lat, s.lon);
    std::istringstream in(schedule);
    std::string line;
    while (std::getline(in, line)) { Show sh; if (s.schedule.size() < kMaxShows && parseShow(line, sh)) s.schedule.push_back(sh); }
    return StationInfo::parse(s.text());   // the same cleaning and order the receiver sees
}

std::string KaalmTxSettings::bioSent() const { return cut(bio, kKaalmBioCarried); }
std::string KaalmTxSettings::serviceBioSent(int i) const { return cut(serviceBio[std::max(0, std::min(i, 7))], kKaalmBioCarried); }

void KaalmTxSettings::sanitize() {
    if (!kaalmIsVariant(profile)) {   // an old saved id becomes the nearest variant of the table (the narrow speech ids 5..10 stay as they are)
        profile = std::max(0, std::min(10, profile));
        const int m = kaalmMigrateProfile(profile);
        if (kaalmIsVariant(m)) { profile = m; stations = kaalmStationsOf(m); }
    }
    stations = std::max(1, std::min(kKaalmMaxUiStations, stations));
    if (kaalmIsVariant(profile)) stations = kaalmStationsOf(profile);   // the variant id is the truth; the stepper moves it with kaalmWithStations
    const bool strong = !kaalmIsVariant(profile) || dect2::kaalm::profileById((dect2::kaalm::ProfileId)profile).variant == dect2::kaalm::SignalVariant::Strong;
    if (!kaalmIsProtection(protection) || kaalmStrongSide(protection) != strong) protection = strong ? 2 : 4;   // the id says strong or weak, as ever
    for (auto& s : slot) { s.name = cut(oneLine(s.name), 16); s.callsign = cut(oneLine(s.callsign), 12); s.file = oneLine(s.file); }
    stationName = cut(oneLine(stationName), 32);
    website = cut(oneLine(website), 100); email = cut(oneLine(email), 100); social = cut(oneLine(social), 100);
    weather = cut(oneLine(weather), 200); position = cut(oneLine(position), 40); schedule = cut(schedule, 1500);
    nowPlaying = cut(oneLine(nowPlaying), 64);
    nowPlayingFile = oneLine(nowPlayingFile);
    for (int i = 0; i < 7; i++) { nowPlayingMore[i] = cut(oneLine(nowPlayingMore[i]), 64); nowPlayingFileMore[i] = oneLine(nowPlayingFileMore[i]); }
    songInfo = std::max(0, std::min(2, songInfo));
    spotifyClientId = cut(oneLine(spotifyClientId), 64);
    spotifyToken = oneLine(spotifyToken);
    imprint = oneLine(imprint);
    if (imprint.size() > (size_t)dect2::kaalm::kImprintMaxChars) imprint.resize((size_t)dect2::kaalm::kImprintMaxChars);
    bio = cut(oneLine(bio), 1000);
    for (auto& b : serviceBio) b = cut(oneLine(b), 1000);
    for (int& t : serviceTheme) t = (int)dect2::kaalm::serviceThemeOf(t);
    country = cut(oneLine(country), 2);
    language = cut(oneLine(language), 2);
    wavPath = oneLine(wavPath);
    wavSeconds = std::max(1, std::min(3600, wavSeconds));
    level = std::max(0.05f, std::min(1.f, level));
}

std::string KaalmTxSettings::text() const {
    std::ostringstream o;
    o << "profile=" << profile << "\n"
      << "oldSignal=" << (oldSignal ? 1 : 0) << "\n"
      << "protection=" << protection << "\n"
      << "backupSound=" << (backupSound ? 1 : 0) << "\n"
      << "sharePool=" << (sharePool ? 1 : 0) << "\n"
      << "stations=" << stations << "\n"
      << "slotB=" << (slotB ? 1 : 0) << "\n"
      << "titlesNow=" << (titlesAsNowPlaying ? 1 : 0) << "\n"
      << "guide=" << (sendGuide ? 1 : 0) << "\n";
    for (int i = 0; i < 2; i++) {
        const char p = (char)('a' + i);
        o << "file_" << p << "=" << slot[i].file << "\nname_" << p << "=" << slot[i].name << "\ncall_" << p << "=" << slot[i].callsign << "\n";
    }
    o << "stationName=" << stationName << "\n";
    o << "kind=" << kind << "\n";
    o << "tvFile=" << tvFile << "\ntvColour=" << (tvColour ? 1 : 0) << "\ntvShape=" << tvShape << "\ntvProfile=" << tvProfile << "\n";
    std::string msg = hfText;
    for (char& ch : msg) if (ch == '\n' || ch == '\r') ch = '\t';   // one line in the file
    o << "kamsProfile=" << kamsProfile << "\nkamsOffsetHz=" << kamsOffsetHz << "\nkamsCall=" << kamsCall << "\n";
    {
        std::string kv = kasaValues;
        for (char& ch : kv) if (ch == '\n' || ch == '\r') ch = '\t';
        o << "kasaCall=" << kasaCall << "\nkasaSpeed=" << kasaSpeed << "\nkasaSize=" << kasaSize << "\nkasaPicture=" << kasaPicture << "\nkasaValues=" << kv << "\n";
    }
    o << "liteSpeed=" << liteSpeed << "\n";
    o << "hfSpeed=" << hfSpeed << "\nhfText=" << msg << "\n";
    o << "kasiPicture=" << kasiPicture << "\nkasiSize=" << kasiSize << "\nkasiRepeat=" << (kasiRepeat ? 1 : 0) << "\nkasiQuality=" << kasiQuality << "\nkasiReach=" << kasiReach << "\n";
    o << "kaanAmWidth=" << kaanAmWidth << "\n";
    o << "voiceMic=" << (voiceMic ? 1 : 0) << "\n";
    o << "kacwMode=" << kacwMode << "\nkacwWpm=" << kacwWpm << "\nkacwPitch=" << kacwPitch << "\nkacwRepeat=" << (kacwRepeat ? 1 : 0) << "\n";
    o << "kapsCall=" << kapsCall << "\nkapsLat=" << kapsLat << "\nkapsLon=" << kapsLon << "\nkapsIcon=" << kapsIcon << "\nkapsProfile=" << kapsProfile
      << "\nkapsChannel=" << kapsChannel << "\nkapsInterval=" << kapsInterval << "\nkapsMotion=" << (kapsMotion ? 1 : 0) << "\nkapsTelemetry=" << (kapsTelemetry ? 1 : 0)
      << "\nkapsAlt=" << kapsAlt << "\nkapsSpeed=" << kapsSpeed << "\nkapsHeading=" << kapsHeading << "\nkapsBattery=" << kapsBattery << "\nkapsTemp=" << kapsTemp
      << "\nkapsUser1=" << kapsUser[0] << "\nkapsUser2=" << kapsUser[1] << "\nkapsUser3=" << kapsUser[2] << "\nkapsStatus=" << kapsStatus << "\n";
    o << "kavlProfile=" << kavlProfile << "\nkavlFile=" << kavlFile << "\nkavlLoop=" << (kavlLoop ? 1 : 0) << "\nkavlSource=" << kavlSource << "\nkavlCamera=" << kavlCamera << "\nkavlMic=" << kavlMic << "\nkahyFile=" << kahyFile << "\nkahyLoop=" << (kahyLoop ? 1 : 0) << "\nkahyPrepareFirst=" << (kahyPrepareFirst ? 1 : 0) << "\n";
    o << "broadcastSound=" << (broadcastSound ? 1 : 0) << "\n";
    o << "usbClean=" << (usbClean ? 1 : 0) << "\n";
    o << "amSides=" << (amSides ? 1 : 0) << "\n";
    o << "amLoudness=" << amLoudness << "\n";
    o << "reconnect=" << (reconnect ? 1 : 0) << "\n";
    std::string sched = schedule;
    for (char& ch : sched) if (ch == '\n') ch = '\t';   // one line in the file
    o << "website=" << website << "\nemail=" << email << "\nsocial=" << social << "\nweather=" << weather << "\nposition=" << position << "\nschedule=" << sched << "\nsendfile=" << sendFile << "\n";
    o << "nowPlayingFile=" << nowPlayingFile << "\n";
    for (int i = 0; i < 7; i++) {   // services 2 to 8; the keys above stay service 1, so old files load unchanged
        if (!nowPlayingMore[i].empty()) o << "nowPlaying" << i + 2 << "=" << nowPlayingMore[i] << "\n";
        if (!nowPlayingFileMore[i].empty()) o << "nowPlayingFile" << i + 2 << "=" << nowPlayingFileMore[i] << "\n";
    }
    o << "songInfo=" << songInfo << "\nspotifyClientId=" << spotifyClientId << "\nspotifyToken=" << spotifyToken << "\n";
    o << "imprint=" << imprint << "\n";
    for (int i = 0; i < 8; i++) if (!serviceBio[i].empty()) o << "serviceBio" << i + 1 << "=" << serviceBio[i] << "\n";
    for (int i = 0; i < 8; i++) if (serviceTheme[i]) o << "serviceTheme" << i + 1 << "=" << serviceTheme[i] << "\n";
    for (int i = 0; i < 8; i++) if (liveInput[i]) o << "liveInput" << i + 1 << "=1\n";
    o << "nowPlaying=" << nowPlaying << "\nbio=" << bio << "\ncountry=" << country << "\nlanguage=" << language << "\n"
      << "toWav=" << (toWav ? 1 : 0) << "\ntoRig=" << (toRig ? 1 : 0) << "\nwavPath=" << wavPath << "\nwavSeconds=" << wavSeconds << "\nlevel=" << level << "\n";
    return o.str();
}

KaalmTxSettings KaalmTxSettings::parse(const std::string& text) {
    KaalmTxSettings s;
    std::istringstream in(text);
    std::string line;
    bool hasProfile = false, hasSignal = false;
    auto num = [](const std::string& v, double& out) { char* e = nullptr; const double d = strtod(v.c_str(), &e); if (e == v.c_str() || *e) return false; out = d; return true; };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        double d = 0;
        if (k == "profile") { hasProfile = true; if (num(v, d)) s.profile = (int)std::max(-2e9, std::min(2e9, d)); }
        else if (k == "oldSignal") { hasSignal = true; s.oldSignal = v == "1"; }
        else if (k == "protection") s.protection = std::atoi(v.c_str());
        else if (k == "backupSound") s.backupSound = v == "1";
        else if (k == "sharePool") s.sharePool = v == "1";
        else if (k == "stations") { if (num(v, d)) s.stations = (int)std::max(-2e9, std::min(2e9, d)); }
        else if (k == "slotB") { if (num(v, d)) s.slotB = d != 0; }
        else if (k == "titlesNow") { if (num(v, d)) s.titlesAsNowPlaying = d != 0; }
        else if (k == "guide") { if (num(v, d)) s.sendGuide = d != 0; }
        else if (k == "file_a") s.slot[0].file = v;
        else if (k == "file_b") s.slot[1].file = v;
        else if (k == "name_a") s.slot[0].name = v;
        else if (k == "name_b") s.slot[1].name = v;
        else if (k == "call_a") s.slot[0].callsign = v;
        else if (k == "call_b") s.slot[1].callsign = v;
        else if (k == "nowPlaying") s.nowPlaying = v;
        else if (k == "nowPlayingFile") s.nowPlayingFile = v;
        else if (k.size() == 11 && k.compare(0, 10, "nowPlaying") == 0 && k[10] >= '2' && k[10] <= '8') s.nowPlayingMore[k[10] - '2'] = v;
        else if (k.size() == 15 && k.compare(0, 14, "nowPlayingFile") == 0 && k[14] >= '2' && k[14] <= '8') s.nowPlayingFileMore[k[14] - '2'] = v;
        else if (k == "songInfo") s.songInfo = std::max(0, std::min(2, std::atoi(v.c_str())));
        else if (k == "spotifyClientId") s.spotifyClientId = v;
        else if (k == "spotifyToken") s.spotifyToken = v;
        else if (k == "imprint") s.imprint = v;
        else if (k == "stationName") s.stationName = v;
        else if (k == "kind") s.kind = std::max(0, std::min(17, std::atoi(v.c_str())));
        else if (k == "kamsProfile") s.kamsProfile = std::max(0, std::min(2, std::atoi(v.c_str())));
        else if (k == "kamsOffsetHz") s.kamsOffsetHz = std::isfinite(std::atof(v.c_str())) ? std::max(-20000.0, std::min(20000.0, std::atof(v.c_str()))) : 0.0;
        else if (k == "kamsCall") s.kamsCall = v.substr(0, 12);
        else if (k == "kapsCall") s.kapsCall = v;
        else if (k == "kapsLat") s.kapsLat = std::max(-90.0, std::min(90.0, std::atof(v.c_str())));
        else if (k == "kapsLon") s.kapsLon = std::max(-180.0, std::min(180.0, std::atof(v.c_str())));
        else if (k == "kapsIcon") s.kapsIcon = std::max(0, std::min(63, std::atoi(v.c_str())));
        else if (k == "kapsProfile") s.kapsProfile = std::max(0, std::min(1, std::atoi(v.c_str())));
        else if (k == "kapsChannel") s.kapsChannel = std::max(-5, std::min(5, std::atoi(v.c_str())));
        else if (k == "kapsInterval") s.kapsInterval = std::max(5, std::min(3600, std::atoi(v.c_str())));
        else if (k == "kapsMotion") s.kapsMotion = v == "1";
        else if (k == "kapsTelemetry") s.kapsTelemetry = v == "1";
        else if (k == "kapsAlt") s.kapsAlt = std::max(-400, std::min(65000, std::atoi(v.c_str())));
        else if (k == "kapsSpeed") s.kapsSpeed = std::max(0, std::min(511, std::atoi(v.c_str())));
        else if (k == "kapsHeading") s.kapsHeading = std::max(0, std::min(359, std::atoi(v.c_str())));
        else if (k == "kapsBattery") s.kapsBattery = std::max(0, std::min(100, std::atoi(v.c_str())));
        else if (k == "kapsTemp") s.kapsTemp = std::max(-60.0, std::min(67.5, std::atof(v.c_str())));
        else if (k == "kapsUser1") s.kapsUser[0] = std::max(0, std::min(255, std::atoi(v.c_str())));
        else if (k == "kapsUser2") s.kapsUser[1] = std::max(0, std::min(255, std::atoi(v.c_str())));
        else if (k == "kapsUser3") s.kapsUser[2] = std::max(0, std::min(255, std::atoi(v.c_str())));
        else if (k == "kapsStatus") s.kapsStatus = v;
        else if (k == "tvFile") s.tvFile = v;
        else if (k == "tvColour") s.tvColour = v == "1";
        else if (k == "tvShape") s.tvShape = std::max(0, std::min(2, std::atoi(v.c_str())));
        else if (k == "tvProfile") s.tvProfile = std::max(0, std::min(5, std::atoi(v.c_str())));
        else if (k == "kasaCall") s.kasaCall = v;
        else if (k == "kasaSpeed") s.kasaSpeed = std::max(0, std::min(1, std::atoi(v.c_str())));
        else if (k == "kasaSize") s.kasaSize = std::max(0, std::min(2, std::atoi(v.c_str())));
        else if (k == "kasaPicture") s.kasaPicture = v;
        else if (k == "kasaValues") { s.kasaValues = v; for (char& ch : s.kasaValues) if (ch == '\t') ch = '\n'; }
        else if (k == "liteSpeed") s.liteSpeed = std::max(0, std::min(2, std::atoi(v.c_str())));
        else if (k == "hfSpeed") s.hfSpeed = std::max(0, std::min(3, std::atoi(v.c_str())));
        else if (k == "kasiPicture") s.kasiPicture = v;
        else if (k == "kasiSize") s.kasiSize = std::max(0, std::min(5, std::atoi(v.c_str())));
        else if (k == "kasiQuality") s.kasiQuality = std::max(0, std::min(2, std::atoi(v.c_str())));
        else if (k == "kasiReach") s.kasiReach = std::max(0, std::min(2, std::atoi(v.c_str())));
        else if (k == "kasiRepeat") { if (num(v, d)) s.kasiRepeat = d != 0; }
        else if (k == "kaanAmWidth") s.kaanAmWidth = kaalapp::kaanAmWidth(std::atoi(v.c_str()));
        else if (k == "voiceMic") s.voiceMic = v == "1";
        else if (k == "kacwMode") s.kacwMode = std::max(0, std::min(2, std::atoi(v.c_str())));
        else if (k == "kacwWpm") s.kacwWpm = std::max(5, std::min(40, std::atoi(v.c_str())));
        else if (k == "kacwPitch") s.kacwPitch = std::max(300, std::min(2400, std::atoi(v.c_str())));
        else if (k == "kacwRepeat") { if (num(v, d)) s.kacwRepeat = d != 0; }
        else if (k == "kavlProfile") s.kavlProfile = std::max(0, std::min(17, std::atoi(v.c_str())));
        else if (k == "kavlFile") s.kavlFile = v;
        else if (k == "kavlLoop") { if (num(v, d)) s.kavlLoop = d != 0; }
        else if (k == "kavlSource") s.kavlSource = std::max(0, std::min(1, std::atoi(v.c_str())));
        else if (k == "kavlCamera") s.kavlCamera = std::atoi(v.c_str());
        else if (k == "kavlMic") s.kavlMic = std::atoi(v.c_str());
        else if (k == "kahyFile") s.kahyFile = v;
        else if (k == "kahyLoop") { if (num(v, d)) s.kahyLoop = d != 0; }
        else if (k == "kahyPrepareFirst") { if (num(v, d)) s.kahyPrepareFirst = d != 0; }
        else if (k == "hfText") { s.hfText = v; for (char& ch : s.hfText) if (ch == '\t') ch = '\n'; }
        else if (k == "broadcastSound") s.broadcastSound = v == "1";
        else if (k == "usbClean") s.usbClean = v == "1";
        else if (k == "amSides") s.amSides = v == "1";
        else if (k == "amLoudness") s.amLoudness = std::max(0.f, std::min(1.f, (float)std::atof(v.c_str())));
        else if (k == "reconnect") s.reconnect = v == "1";
        else if (k == "website") s.website = v;
        else if (k == "email") s.email = v;
        else if (k == "social") s.social = v;
        else if (k == "weather") s.weather = v;
        else if (k == "sendfile") s.sendFile = v;
        else if (k == "position") s.position = v;
        else if (k == "schedule") { s.schedule = v; for (char& ch : s.schedule) if (ch == '\t') ch = '\n'; }
        else if (k == "bio") s.bio = v;
        else if (k.size() == 11 && k.compare(0, 10, "serviceBio") == 0 && k[10] >= '1' && k[10] <= '8') s.serviceBio[k[10] - '1'] = v;
        else if (k.size() == 13 && k.compare(0, 12, "serviceTheme") == 0 && k[12] >= '1' && k[12] <= '8') s.serviceTheme[k[12] - '1'] = std::atoi(v.c_str());
        else if (k.size() == 10 && k.compare(0, 9, "liveInput") == 0 && k[9] >= '1' && k[9] <= '8') s.liveInput[k[9] - '1'] = v == "1";
        else if (k == "country") s.country = v;
        else if (k == "language") s.language = v;
        else if (k == "toWav") { if (num(v, d)) s.toWav = d != 0; }
        else if (k == "toRig") s.toRig = v == "1";
        else if (k == "wavPath") s.wavPath = v;
        else if (k == "wavSeconds") { if (num(v, d)) s.wavSeconds = (int)std::max(-2e9, std::min(2e9, d)); }
        else if (k == "level") { if (num(v, d)) s.level = (float)d; }
    }
    if (hasProfile && !hasSignal) s.oldSignal = true;   // saved by a version that only knew the old signal: the station stays what it was
    s.sanitize();
    return s;
}

}  // namespace kaalapp
