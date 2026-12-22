// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the API's commands for the broadcast and the program, and the state it reports. All on the window thread: remoteTick() takes what the server's
// threads received, does it, and answers each request with what really happened. Every setting is in api_settings.cpp.
#include "api_run.h"
#include "api_settings.h"
#include "kavl_tx.h"
#include "rig_api.h"
#include "app_log.h"
#include "christmas.h"
#include "dect2/audio/audioin.h"
#include "dect2/common/u8file.h"
#include "dect2/kaalm/framing.h"
#include "file_dialog.h"
#include "kaalm_tx_panel.h"
#include "picture_settings.h"
#include "remote_ui.h"
#include "send_file.h"
#include "ui.h"
#include "update_check.h"
#include "updater.h"
#include "net/tcp_client.h"
#include "imgui.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <numeric>
#include <optional>

namespace kaalapp {

std::string jsonRaw(const char* name, const std::string& v) { return std::string(",\"") + name + "\":" + v; }
std::string jsonText(const char* name, const std::string& v) { return jsonRaw(name, jsonQuote(v)); }
std::string jsonFlag(const char* name, bool v) { return jsonRaw(name, v ? "true" : "false"); }
std::string jsonNumber(const char* name, double v) {
    char b[32];
    snprintf(b, sizeof b, "%.10g", std::isfinite(v) ? v : 0.0);
    return jsonRaw(name, b);
}
std::string jsonTexts(const char* name, const std::vector<std::string>& v) {
    std::string o = "[";
    for (size_t i = 0; i < v.size(); i++) o += (i ? "," : "") + jsonQuote(v[i]);
    return jsonRaw(name, o + "]");
}

namespace {

using Clock = std::chrono::steady_clock;

std::string object(const std::string& fields) { return "{" + (fields.empty() ? "" : fields.substr(1)) + "}"; }
std::string number(double v, const char* format = "%.10g") { char b[32]; snprintf(b, sizeof b, format, v); return b; }
double tenths(double v) { return std::round(v * 10) / 10; }
std::string serviceText(int i) { return "Service " + std::to_string(i + 1); }

std::string fileName(const std::string& path) {
    const size_t cut = path.find_last_of("/\\");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

std::string ending(const std::string& name) {
    const size_t dot = name.rfind('.');
    std::string e = dot == std::string::npos ? "" : name.substr(dot + 1);
    for (char& c : e) c = (char)std::tolower((unsigned char)c);
    return e;
}

std::vector<std::string> filesIn(const std::string& dir, bool (*want)(const std::string&)) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dect2::u8file(dir), ec), end; !ec && it != end; it.increment(ec)) {
        const std::u8string n = it->path().filename().u8string();
        const std::string name(n.begin(), n.end());
        if (want(name)) out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}
bool isImage(const std::string& name) { const std::string e = ending(name); return e == "jpg" || e == "jpeg" || e == "png" || e == "bmp" || e == "gif"; }
bool isDocument(const std::string& name) { return documentFile(name) && !isImage(name); }

bool exists(const std::string& path) { std::error_code ec; return std::filesystem::exists(dect2::u8file(path), ec); }

// ---- what is on air ------------------------------------------------------------------------------------------------------------------------------------

// "off", "starting", "on", "reconnecting", "stopping" or "restarting"
std::string broadcastState(Panel& P) {
    if (P.restart) return "restarting";
    if (!P.ctl.running()) return "off";
    const std::string t = P.ctl.status();
    if (t.rfind("sending", 0) == 0 || t.rfind("writing", 0) == 0) return "on";
    if (t.rfind("connection lost", 0) == 0) return "reconnecting";
    return t == "stopping" ? "stopping" : "starting";
}

// How many services this kind of signal carries; KAAL-HF has none
int sentServices(const KaalmTxSettings& k) {
    const TxKind kind = (TxKind)k.kind;
    return kind == TxKind::KaalM ? k.stations : kind == TxKind::KaalFm ? 3 : kind == TxKind::KaalHf || kind == TxKind::Kams || kind == TxKind::Kasa || kind == TxKind::KaalLite || kind == TxKind::Kacw || kind == TxKind::Kaps || kind == TxKind::Kasi || kind == TxKind::Kavl || kind == TxKind::Kahy ? 0 : 1;
}

std::string sourceOf(const Panel& P, const SlotConfig& sc, int i) { return sc.data ? "data" : sc.web ? "web" : P.set.liveInput[i] ? "live" : "songs"; }

// Everything a running broadcast took over when it started: when this changes it has to start again, and only then.
std::string startKey(AppState& s, Panel& P) {
    const KaalmTxSettings& k = P.set;
    const LinkConfig& l = s.settings.link;
    std::string o;
    auto add = [&](const std::string& v) { o += v + '\n'; };
    auto num = [&](double v) { add(number(v)); };
    num(k.kind); num(k.level); num(k.toWav); num(k.toRig); num(k.sendGuide); num(k.titlesAsNowPlaying); num(k.songInfo); add(k.imprint); num(P.mic != nullptr);
    if (k.toWav) { add(k.wavPath); num(k.wavSeconds); }
    else { add(l.host); num(l.port); num(l.matchSignal); num(l.matchSignal ? 0 : l.sampleRateHz); num(k.reconnect); }
    if ((TxKind)k.kind == TxKind::KaalM) { num(k.stations); num(k.profile); num(k.oldSignal); num(k.protection); num(k.backupSound); }
    if ((TxKind)k.kind == TxKind::KaanAm) num(k.kaanAmWidth);
    if ((TxKind)k.kind == TxKind::KaalHf) num(k.hfSpeed);
    if ((TxKind)k.kind == TxKind::Kams) { num(k.kamsProfile); num(k.kamsOffsetHz); add(k.kamsCall); }
    if ((TxKind)k.kind == TxKind::Kasa) num(k.kasaSpeed);
    if ((TxKind)k.kind == TxKind::KaalLite) num(k.liteSpeed);
    if ((TxKind)k.kind == TxKind::Kasi) { add(k.kasiPicture); num(k.kasiSize); num(k.kasiRepeat); num(k.kasiQuality); num(k.kasiReach); }
    if ((TxKind)k.kind == TxKind::Kahy) { add(k.kahyFile); num(k.kahyLoop); num(k.kahyPrepareFirst); }
    if ((TxKind)k.kind == TxKind::Kavl) { num(k.kavlProfile); add(k.kavlFile); num(k.kavlLoop); num(k.kavlSource); num(k.kavlCamera); num(k.kavlMic); }
    if ((TxKind)k.kind == TxKind::Kacw) { num(k.kacwMode); num(k.kacwWpm); num(k.kacwPitch); num(k.kacwRepeat); }
    if ((TxKind)k.kind == TxKind::Kaps) { add(k.kapsCall); num(k.kapsLat); num(k.kapsLon); num(k.kapsIcon); num(k.kapsProfile); num(k.kapsChannel); num(k.kapsInterval); num(k.kapsMotion); num(k.kapsTelemetry);
        num(k.kapsAlt); num(k.kapsSpeed); num(k.kapsHeading); num(k.kapsBattery); num(k.kapsTemp); num(k.kapsUser[0]); num(k.kapsUser[1]); num(k.kapsUser[2]); add(k.kapsStatus); }
    for (int i = 0; i < sentServices(k); i++) {
        const SlotConfig& sc = s.settings.kaalmSlots[i];
        const std::string from = sourceOf(P, sc, i);
        add(from); num(sc.kbps); add(k.npFile(i));
        if (from == "songs") num(sc.earlyKbps);
        if (from == "web") add(sc.url);
        if (from == "data") num(sc.dataPort);
    }
    return o;
}

std::string skipValue(const SlotConfig& sc) { return !sc.earlyKbps ? "off" : sc.earlyKbps == kEarlySameKbps ? "same" : std::to_string(sc.earlyKbps); }

// ---- the settings ------------------------------------------------------------------------------------------------------------------------------------

// The value of a setting, in the form it is set with. i: the service, for those that have one.
std::string settingValue(AppState& s, Panel& P, const ApiSetting& t, int i) {
    const KaalmTxSettings& k = P.set;
    const SlotConfig& sc = s.settings.kaalmSlots[i];
    const LinkConfig& l = s.settings.link;
    const auto id = (dect2::kaalm::ProfileId)k.profile;
    const std::string n = t.name;
    auto flag = [](bool b) { return std::string(b ? "1" : "0"); };
    switch (t.scope) {
        case ApiScope::Station:
            if (n == "stationname") return k.stationName;
            if (n == "bio") return k.bio;
            if (n == "country") return k.country;
            if (n == "language") return k.language;
            if (n == "website") return k.website;
            if (n == "email") return k.email;
            if (n == "social") return k.social;
            if (n == "weather") return k.weather;
            if (n == "position") return k.position;
            if (n == "schedule") return k.schedule;
            if (n == "nowplaying") return k.npText(i);
            if (n == "nowplayingfile") return fileName(k.npFile(i));
            if (n == "servicebio") return k.serviceBio[i];
            if (n == "sendfile") return fileName(k.sendFile);
            if (n == "titles") return flag(k.titlesAsNowPlaying);
            if (n == "guide") return flag(k.sendGuide);
            if (n == "songinfo") return apiChoiceName(kApiSongInfos, k.songInfo);
            if (n == "spotifyclientid") return k.spotifyClientId;
            if (n == "kind") return apiChoiceName(kApiKinds, k.kind);
            if (n == "tvfile") return fileName(k.tvFile);
            if (n == "tvcolour") return flag(k.tvColour);
            if (n == "tvprofile") return std::to_string(k.tvProfile);
            if (n == "tvshape") return apiChoiceName("video|landscape|portrait", k.tvShape);
            if (n == "stations") return std::to_string(k.stations);
            if (n == "bitrate") return std::to_string(signalNow(k).netKbps);
            if (n == "profile") return std::to_string(k.profile);
            if (n == "strong") return flag(kaalmStrongSide(k.protection));
            if (n == "protection") return std::to_string(kaalmLevelSent(id, k.oldSignal, k.protection));
            if (n == "oldsignal") return flag(k.oldSignal);
            if (n == "backupsound") return flag(k.backupSound && kaalmBackupOffered(id, k.oldSignal, k.protection));
            if (n == "sharepool") return flag(k.sharePool);
            if (n == "level") return number(k.level, "%.2f");
            if (n == "imprint") return k.imprint;
            if (n == "broadcastsound") return flag(k.broadcastSound);
            if (n == "loudness") return number(std::round(k.amLoudness * 1000) / 10);
            if (n == "usbclean") return flag(k.usbClean);
            if (n == "amsidebands") return flag(k.amSides);
            if (n == "alert") return std::string(alertKindKey(P.ctl.alert().kind));
            if (n == "alerttext") return P.ctl.alert().text;
            if (n == "microphone") return flag(P.mic != nullptr);
            if (n == "message") return k.hfText;
            if (n == "litespeed") return apiChoiceName(kApiLiteSpeeds, k.liteSpeed);
            if (n == "hfspeed") return apiChoiceName(kApiHfSpeeds, k.hfSpeed);
            if (n == "kamsprofile") return apiChoiceName("ultra|balanced|fast", k.kamsProfile);
            if (n == "kamsoffset") return number(k.kamsOffsetHz);
            if (n == "kamscall") return k.kamsCall;
            if (n == "kasacall") return k.kasaCall;
            if (n == "kasaspeed") return apiChoiceName(kApiKasaSpeeds, k.kasaSpeed);
            if (n == "kasasize") return apiChoiceName(kApiKasaSizes, k.kasaSize);
            if (n == "kasapicture") return k.kasaPicture;
            if (n == "kasavalues") return k.kasaValues;
            if (n == "output") return apiChoiceName(kApiOutputs, k.toRig ? 2 : k.toWav ? 1 : 0);
            if (n == "kasipicture") return k.kasiPicture;
            if (n == "kasisize") return apiChoiceName(kApiKasiSizes, k.kasiSize);
            if (n == "kasiquality") return apiChoiceName(kApiKasiQualities, k.kasiQuality);
            if (n == "kasireach") return apiChoiceName(kApiKasiReaches, k.kasiReach);
            if (n == "kasirepeat") return flag(k.kasiRepeat);
            if (n == "kacwmode") return apiChoiceName(kApiKacwModes, k.kacwMode);
            if (n == "kacwwpm") return std::to_string(k.kacwWpm);
            if (n == "kacwpitch") return std::to_string(k.kacwPitch);
            if (n == "voicemic") return flag(k.voiceMic);
            if (n == "kaanamwidth") return std::to_string(k.kaanAmWidth);
            if (n == "kacwrepeat") return flag(k.kacwRepeat);
            if (n == "kapscall") return k.kapsCall;
            if (n == "kapslat") return number(k.kapsLat);
            if (n == "kapslon") return number(k.kapsLon);
            if (n == "kapsicon") return std::to_string(k.kapsIcon);
            if (n == "kapsprofile") return apiChoiceName("ultra|balanced", k.kapsProfile);
            if (n == "kapschannel") return std::to_string(k.kapsChannel);
            if (n == "kapsinterval") return std::to_string(k.kapsInterval);
            if (n == "kapsmotion") return flag(k.kapsMotion);
            if (n == "kapstelemetry") return flag(k.kapsTelemetry);
            if (n == "kapsalt") return std::to_string(k.kapsAlt);
            if (n == "kapsspeed") return std::to_string(k.kapsSpeed);
            if (n == "kapsheading") return std::to_string(k.kapsHeading);
            if (n == "kapsbattery") return std::to_string(k.kapsBattery);
            if (n == "kapstemp") return number(k.kapsTemp);
            if (n == "kapsuser1") return std::to_string(k.kapsUser[0]);
            if (n == "kapsuser2") return std::to_string(k.kapsUser[1]);
            if (n == "kapsuser3") return std::to_string(k.kapsUser[2]);
            if (n == "kapsstatus") return k.kapsStatus;
            if (n == "kahyfile") return fileName(k.kahyFile);
            if (n == "kahyloop") return flag(k.kahyLoop);
            if (n == "kahyprep") return flag(k.kahyPrepareFirst);
            if (n == "kavlprofile") return std::to_string(k.kavlProfile);
            if (n == "kavlfile") return fileName(k.kavlFile);
            if (n == "kavlcamera") return std::to_string(k.kavlCamera);
            if (n == "kavlmic") return std::to_string(k.kavlMic);
            if (n == "kavlloop") return flag(k.kavlLoop);
            if (n == "kavlsource") return apiChoiceName("file|camera", k.kavlSource);
            if (n == "wavfile") return fileName(k.wavPath);
            if (n == "wavseconds") return std::to_string(k.wavSeconds);
            if (n == "host") return l.host;
            if (n == "port") return std::to_string(l.port);
            if (n == "linkrate") return std::to_string((long)linkRateNow(s, P));
            if (n == "match") return flag(l.matchSignal);
            if (n == "reconnect") return flag(k.reconnect);
            if (n == "picturesize") return number(P.pics.targetBytes / 1000.0);
            if (n == "picturefit") return apiChoiceName(kApiFits, P.pics.fit == FitMode::Letterbox ? 1 : 0);
            if (n == "slideseconds") return std::to_string(P.pics.slideSeconds);
            break;
        case ApiScope::Service:
            if (n == "name") return sc.serviceName;
            if (n == "callsign") return sc.callsign;
            if (n == "follow") return flag(sc.useFileName);
            if (n == "mono") return flag(sc.mono);
            if (n == "shuffle") return flag(sc.shuffle);
            if (n == "repeat") return apiChoiceName(kApiRepeats, (int)sc.repeat);
            if (n == "bitrate") return std::to_string(sc.kbps);
            if (n == "skip") return skipValue(sc);
            if (n == "theme") return apiChoiceName(kApiThemes, k.serviceTheme[i]);
            if (n == "bio") return k.serviceBio[i];
            if (n == "nowplaying") return k.npText(i);
            if (n == "nowplayingfile") return fileName(k.npFile(i));
            if (n == "source") return sourceOf(P, sc, i);
            if (n == "url") return sc.url;
            if (n == "dataport") return std::to_string(sc.dataPort ? sc.dataPort : kDataInPort + i);
            break;
        case ApiScope::Live: {
            const LiveSettings& v = liveInputSettings(i);
            if (n == "device") return v.device;
            if (n == "gain") return number(v.gainDb);
            if (n == "stereo") return flag(v.stereo);
            if (n == "monitor") return flag(v.monitor);
            if (n == "gate") return flag(v.gate);
            if (n == "gatelevel") return number(v.gateDb);
            break;
        }
        case ApiScope::Listen: return rxSetting(s, n);
        case ApiScope::App:
            if (n == "textsize") return std::to_string(s.settings.uiScalePercent);
            if (n == "themes") return apiChoiceName(kApiThemeLooks, (int)christmas::motionOf(s.settings.serviceThemes));
            if (n == "updatecheck") return flag(s.settings.checkUpdates);
            if (n == "kalink") return flag(s.settings.kaLink);
            if (n == "apiport") return std::to_string(s.settings.remotePort);
            if (n.rfind("rig", 0) == 0) return rigSettingValue(s.settings.rig, n);
            break;   // password: not told
    }
    return "";
}

// The same as the API shows it: a protection level by its name, the level without zeros at its end (/api/state keeps what it always had)
std::string shownValue(AppState& s, Panel& P, const ApiSetting& t, int i) {
    const std::string v = settingValue(s, P, t, i);
    if (std::string(t.name) == "level") return number(atof(v.c_str()));
    if (std::string(t.name) != "protection") return v;
    const int n = atoi(v.c_str());
    return apiChoiceName(t.choices, n == 9 ? 5 : n - 1);
}

bool setStation(AppState& s, Panel& P, const RemoteCommand& c, int i, ApiOutcome& r) {
    KaalmTxSettings& k = P.set;
    LinkConfig& l = s.settings.link;
    const std::string &n = c.key, &v = c.value, &dir = s.settings.remoteFolder;
    const bool on = v == "1";
    const int num = atoi(v.c_str());
    if (n == "stationname") k.stationName = v;
    else if (n == "bio") k.bio = v;
    else if (n == "country") k.country = v;
    else if (n == "language") k.language = v;
    else if (n == "website") k.website = v;
    else if (n == "email") k.email = v;
    else if (n == "social") k.social = v;
    else if (n == "weather") k.weather = v;
    else if (n == "position") {
        double lat = 0, lon = 0;
        if (!v.empty() && !parsePosition(v, lat, lon)) return r.refuse(400, "bad_request", "position must be latitude, longitude, for example 25.2048, 55.2708");
        k.position = v;
    }
    else if (n == "schedule") {
        k.schedule = v;
        int bad = 0;
        for (size_t at = 0; at < v.size();) {
            const size_t end = std::min(v.find('\n', at), v.size());
            Show show;
            if (v.find_first_not_of(" \t\r", at) < end && !parseShow(v.substr(at, end - at), show)) bad++;
            at = end + 1;
        }
        if (bad) r.say(std::to_string(bad) + (bad == 1 ? " line of the schedule is" : " lines of the schedule are") + " not written as HH:MM name and not sent");
    }
    else if (n == "nowplaying") k.npText(i) = v;
    else if (n == "servicebio") k.serviceBio[i] = v;
    else if (n == "nowplayingfile") {
        if (!v.empty() && dir.empty()) return r.refuse(409, "no_folder", "Choose a music folder in the program's Settings first.");
        k.npFile(i) = v.empty() ? "" : dir + "/" + v;
        if (!v.empty() && !exists(k.npFile(i))) r.say(v + " is not in the music folder yet");
    }
    else if (n == "sendfile") {
        if (v.empty()) { k.sendFile.clear(); return true; }
        if (dir.empty()) return r.refuse(409, "no_folder", "Choose a music folder in the program's Settings first.");
        if (!exists(dir + "/" + v)) return r.refuse(404, "not_found", "There is no file '" + v + "' in the music folder.");
        KaalmFile f;
        std::string err;
        if (!readSendFile(dir + "/" + v, f, err)) return r.refuse(409, "not_possible", err);
        k.sendFile = dir + "/" + v;
        P.fileChecked.clear();   // read again, also when it has the same name
    }
    else if (n == "titles") k.titlesAsNowPlaying = on;
    else if (n == "guide") k.sendGuide = on;
    else if (n == "songinfo") {
        const int src = apiChoice(kApiSongInfos, v);
        if (src == 2 && k.spotifyToken.empty()) return r.refuse(409, "not_possible", "No Spotify account is connected: use /api/spotify first.");
        k.songInfo = src;
    }
    else if (n == "spotifyclientid") k.spotifyClientId = v;
    else if (n == "kind") k.kind = apiChoice(kApiKinds, v);
    else if (n == "tvfile") {
        if (v.empty()) { k.tvFile.clear(); return true; }
        if (dir.empty()) return r.refuse(409, "no_folder", "Choose a music folder in the program's Settings first.");
        if (v.find('/') != std::string::npos || v.find('\\') != std::string::npos || v == "." || v == "..") return r.refuse(400, "bad_value", "A file name from the music folder, without a folder.");
        if (!exists(dir + "/" + v)) return r.refuse(404, "not_found", "There is no file '" + v + "' in the music folder.");
        k.tvFile = dir + "/" + v;
    }
    else if (n == "tvcolour") k.tvColour = on;
    else if (n == "tvprofile") k.tvProfile = std::max(0, std::min(5, (int)std::lround(std::atof(v.c_str()))));
    else if (n == "tvshape") k.tvShape = apiChoice("video|landscape|portrait", v);
    else if (n == "stations") { k.stations = num; k.profile = (int)kaalmWithStations(k.profile, num); }
    else if (n == "bitrate") {
        std::string rates;
        bool found = false;
        for (const KaalmRow& row : kaalmRows(k.stations, kaalmStrongSide(k.protection))) {
            if (row.kbps == num) { k.profile = (int)row.id; found = true; }
            rates += (rates.empty() ? "" : ", ") + std::to_string(row.kbps);
        }
        if (!found) return r.refuse(409, "not_possible", "There is no " + v + " kbit/s with " + std::to_string(k.stations) + (k.stations == 1 ? " service" : " services") + ". There is " + rates + ".");
    }
    else if (n == "profile") {
        bool found = false;
        for (const bool strong : {true, false}) for (const KaalmRow& row : kaalmRows(k.stations, strong)) found = found || (int)row.id == num;
        if (!found) return r.refuse(409, "not_possible", "profile must be one of the numbers of rates in /api/state");
        k.profile = num;
    }
    else if (n == "strong") kaalmPickLevel(k.profile, k.protection, k.stations, on ? 2 : 4);
    else if (n == "protection") {
        kaalmPickLevel(k.profile, k.protection, k.stations, num);
        const int sent = kaalmLevelSent((dect2::kaalm::ProfileId)k.profile, k.oldSignal, k.protection);
        if (sent != num) r.say("This bit rate does not have that protection level: " + std::string(kaalmStrongSide(sent) ? "strong" : "weak") + " is sent");
    }
    else if (n == "oldsignal") k.oldSignal = on;
    else if (n == "backupsound") {
        if (on && !kaalmBackupOffered((dect2::kaalm::ProfileId)k.profile, k.oldSignal, k.protection))
            return r.refuse(409, "not_possible", "The backup sound needs one service at 16 kbit/s (protection strong, medium or weak) or 32 kbit/s (strong), without oldsignal.");
        k.backupSound = on;
    }
    else if (n == "sharepool") k.sharePool = on;
    else if (n == "level") k.level = (float)atof(v.c_str());
    else if (n == "imprint") k.imprint = v;
    else if (n == "broadcastsound") { k.broadcastSound = on; P.ctl.setBroadcastSound(on); }
    else if (n == "loudness") k.amLoudness = (float)(atof(v.c_str()) / 100);
    else if (n == "usbclean") { k.usbClean = on; P.ctl.setUsbClean(on); }
    else if (n == "amsidebands") { k.amSides = on; P.ctl.setAmSidebands(on); }
    else if (n == "alert") { Alert a = P.ctl.alert(); a.kind = alertKindFromKey(v); P.ctl.setAlert(a); }
    else if (n == "alerttext") { Alert a = P.ctl.alert(); a.text = v; P.ctl.setAlert(a); }
    else if (n == "microphone") {
        if (!on) { P.mic.reset(); P.wantMic = false; return true; }
        if (P.mic) return true;
        if (s.mute) return r.refuse(409, "not_possible", "Sound is switched off (--mute).");
        auto mic = std::make_shared<LiveAudioSource>();
        std::string err;
        if (!mic->startCapture("", err)) return r.refuse(409, "not_possible", "Microphone: " + err);
        P.mic = mic;
        P.wantMic = true;
    }
    else if (n == "message") { k.hfText = v; P.ctl.setHfText(v); P.ctl.setLiteText(v); }
    else if (n == "litespeed") k.liteSpeed = apiChoice(kApiLiteSpeeds, v);
    else if (n == "hfspeed") k.hfSpeed = apiChoice(kApiHfSpeeds, v);
    else if (n == "kamsprofile") k.kamsProfile = apiChoice("ultra|balanced|fast", v);
    else if (n == "kamsoffset") k.kamsOffsetHz = atof(v.c_str());
    else if (n == "kamscall") k.kamsCall = v;
    else if (n == "kasacall") { k.kasaCall = v; kasaPush(P.ctl, k); }
    else if (n == "kasaspeed") k.kasaSpeed = apiChoice(kApiKasaSpeeds, v);
    else if (n == "kasasize") { k.kasaSize = apiChoice(kApiKasaSizes, v); kasaPush(P.ctl, k); }
    else if (n == "kasapicture") { k.kasaPicture = v; kasaPush(P.ctl, k); }
    else if (n == "kasavalues") { k.kasaValues = v; kasaPush(P.ctl, k); }
    else if (n == "output") { k.toWav = v == "wav"; k.toRig = v == "rig"; }
    else if (n == "kasipicture") k.kasiPicture = v;
    else if (n == "kasisize") k.kasiSize = apiChoice(kApiKasiSizes, v);
    else if (n == "kasiquality") k.kasiQuality = apiChoice(kApiKasiQualities, v);
    else if (n == "kasireach") k.kasiReach = apiChoice(kApiKasiReaches, v);
    else if (n == "kasirepeat") k.kasiRepeat = on;
    else if (n == "kacwmode") k.kacwMode = apiChoice(kApiKacwModes, v);
    else if (n == "kacwwpm") k.kacwWpm = (int)std::lround(std::atof(v.c_str()));
    else if (n == "kacwpitch") k.kacwPitch = (int)std::lround(std::atof(v.c_str()));
    else if (n == "voicemic") k.voiceMic = on;
    else if (n == "kaanamwidth") k.kaanAmWidth = std::atoi(v.c_str());
    else if (n == "kacwrepeat") k.kacwRepeat = on;
    else if (n == "kapscall") k.kapsCall = v;
    else if (n == "kapslat") k.kapsLat = atof(v.c_str());
    else if (n == "kapslon") k.kapsLon = atof(v.c_str());
    else if (n == "kapsicon") k.kapsIcon = num;
    else if (n == "kapsprofile") k.kapsProfile = apiChoice("ultra|balanced", v);
    else if (n == "kapschannel") k.kapsChannel = num;
    else if (n == "kapsinterval") k.kapsInterval = num;
    else if (n == "kapsmotion") k.kapsMotion = on;
    else if (n == "kapstelemetry") k.kapsTelemetry = on;
    else if (n == "kapsalt") k.kapsAlt = num;
    else if (n == "kapsspeed") k.kapsSpeed = num;
    else if (n == "kapsheading") k.kapsHeading = num;
    else if (n == "kapsbattery") k.kapsBattery = num;
    else if (n == "kapstemp") k.kapsTemp = atof(v.c_str());
    else if (n == "kapsuser1") k.kapsUser[0] = num;
    else if (n == "kapsuser2") k.kapsUser[1] = num;
    else if (n == "kapsuser3") k.kapsUser[2] = num;
    else if (n == "kapsstatus") k.kapsStatus = v;
    else if (n == "kavlprofile") k.kavlProfile = std::max(0, std::min(17, (int)std::lround(std::atof(v.c_str()))));
    else if (n == "kavlcamera") k.kavlCamera = std::max(-1, std::min(99, (int)std::lround(std::atof(v.c_str()))));
    else if (n == "kavlmic") k.kavlMic = std::max(-1, std::min(99, (int)std::lround(std::atof(v.c_str()))));
    else if (n == "kavlloop") k.kavlLoop = on;
    else if (n == "kavlsource") {
        const int src = apiChoice("file|camera", v);
        if (src == 1 && !KavlTx::cameraSupported()) return r.refuse(409, "not_possible", KavlTx::cameraWhyNot());
        k.kavlSource = src;
    }
    else if (n == "kahyloop") k.kahyLoop = on;
    else if (n == "kahyprep") k.kahyPrepareFirst = on;
    else if (n == "kahyfile") {
        if (v.empty()) { k.kahyFile.clear(); return true; }
        if (dir.empty()) return r.refuse(409, "no_folder", "Choose a music folder in the program's Settings first.");
        if (v.find('/') != std::string::npos || v.find('\\') != std::string::npos || v == "." || v == "..") return r.refuse(400, "bad_value", "A file name from the music folder, without a folder.");
        if (!exists(dir + "/" + v)) return r.refuse(404, "not_found", "There is no file '" + v + "' in the music folder.");
        k.kahyFile = dir + "/" + v;
    }
    else if (n == "kavlfile") {
        if (v.empty()) { k.kavlFile.clear(); return true; }
        if (dir.empty()) return r.refuse(409, "no_folder", "Choose a music folder in the program's Settings first.");
        if (v.find('/') != std::string::npos || v.find('\\') != std::string::npos || v == "." || v == "..") return r.refuse(400, "bad_value", "A file name from the music folder, without a folder.");
        if (!exists(dir + "/" + v)) return r.refuse(404, "not_found", "There is no file '" + v + "' in the music folder.");
        k.kavlFile = dir + "/" + v;
    }
    else if (n == "wavfile") {
        if (dir.empty()) return r.refuse(409, "no_folder", "Choose a music folder in the program's Settings first.");
        if (safeUploadName(v) != v || ending(v) != "wav") return r.refuse(400, "bad_request", "wavfile is a name that ends in .wav, without a path");
        if (dir + "/" + v != k.wavPath && exists(dir + "/" + v)) return r.refuse(409, "not_possible", "There is already a file '" + v + "' in the music folder.");
        k.wavPath = dir + "/" + v;
    }
    else if (n == "wavseconds") k.wavSeconds = num;
    else if (n == "host") {
        if (v.empty() || v.find(' ') != std::string::npos) return r.refuse(400, "bad_request", "host is the address of SimTX, for example 127.0.0.1");
        l.host = v;
    }
    else if (n == "port") l.port = num;
    else if (n == "linkrate") { l.sampleRateHz = atof(v.c_str()); l.matchSignal = false; }
    else if (n == "match") l.matchSignal = on;
    else if (n == "reconnect") k.reconnect = on;
    else if (n == "picturesize" || n == "picturefit") {
        if (n == "picturesize") P.pics.targetBytes = (int)std::lround(atof(v.c_str()) * 1000); else P.pics.fit = v == "whole" ? FitMode::Letterbox : FitMode::Crop;
        P.pics.reprepare();
        P.ctl.setPictures(P.pics);
    }
    else if (n == "slideseconds") { P.pics.slideSeconds = num; P.pics.sanitize(); P.ctl.setPictures(P.pics); }
    else return r.refuse(400, "bad_request", "unknown setting '" + n + "'");
    return true;
}

// Only what is on the web: the reader behind it opens files of this computer too
bool webUrlOk(const std::string& typed, ApiOutcome& r) {
    const std::string u = webAddress(typed);
    if (u.rfind("http://", 0) == 0 || u.rfind("https://", 0) == 0) return true;
    return r.refuse(400, "bad_request", "url must be a web address that starts with http:// or https://");
}

bool setService(AppState& s, Panel& P, const RemoteCommand& c, int i, ApiOutcome& r) {
    KaalmTxSettings& k = P.set;
    SlotConfig& sc = s.settings.kaalmSlots[i];
    const std::string &n = c.key, &v = c.value;
    const bool on = v == "1";
    if (n == "name") sc.serviceName = v;
    else if (n == "callsign") sc.callsign = v;
    else if (n == "follow") sc.useFileName = on;
    else if (n == "mono") sc.mono = on;
    else if (n == "shuffle") sc.shuffle = on;
    else if (n == "repeat") sc.repeat = (RepeatMode)std::max(0, apiChoice(kApiRepeats, v));
    else if (n == "bitrate") {
        const int kbps = atoi(v.c_str());
        static const int kRates[] = {0, 256, 192, 128, 72, 32, 24, 16, 8, 4, 2, 1};
        if (std::find(std::begin(kRates), std::end(kRates), kbps) == std::end(kRates)) return r.refuse(400, "bad_request", "bitrate must be 256, 192, 128, 72, 32, 24, 16, 8, 4, 2 or 1 kbit/s, or 0 for the station's");
        if (kbps && !dect2::kaalm::canShareRates(signalNow(k))) return r.refuse(409, "not_possible", k.stations == 1 ? "There is only one service: its bit rate is the station's, /api/set?bitrate=..." : "With this signal every service has the station's bit rate: /api/set?bitrate=...");
        sc.kbps = kbps;
    }
    else if (n == "skip") {
        static const int kRates[] = {4, 8, 16, 32, 72, 128};
        const int kbps = atoi(v.c_str());
        if (v == "off" || v == "0") sc.earlyKbps = 0;
        else if (v == "same" || v == "on" || v == "1") sc.earlyKbps = kEarlySameKbps;
        else if (std::find(std::begin(kRates), std::end(kRates), kbps) != std::end(kRates) && std::to_string(kbps) == v) sc.earlyKbps = kbps;
        else return r.refuse(400, "bad_request", "skip must be off, same, 4, 8, 16, 32, 72 or 128");
    }
    else if (n == "theme") k.serviceTheme[i] = apiChoice(kApiThemes, v);
    else if (n == "bio") k.serviceBio[i] = v;
    else if (n == "nowplaying" || n == "nowplayingfile") return setStation(s, P, c, i, r);
    else if (n == "source") {
        sc.web = v == "web";
        sc.data = v == "data";
        if (P.set.liveInput[i] && v != "live" && !P.ctl.running()) stopLiveInput(i);
        P.set.liveInput[i] = v == "live";
    }
    else if (n == "url") { if (!v.empty() && !webUrlOk(v, r)) return false; sc.url = v; }
    else if (n == "dataport") sc.dataPort = atoi(v.c_str());
    else return r.refuse(400, "bad_request", "a service has no '" + n + "'");
    return true;
}

bool setLive(AppState& s, const RemoteCommand& c, int i, ApiOutcome& r) {
    LiveSettings v = liveInputSettings(i);
    if (c.key == "device") {
        std::string id;
        if (!c.value.empty() && (s.mute || !dect2::resolveAudioInputId(c.value, dect2::listAudioInputs(), id))) return r.refuse(404, "not_found", "There is no input '" + c.value + "': see /api/devices.");
        v.device = id;
    }
    else if (c.key == "gain") v.gainDb = (float)atof(c.value.c_str());
    else if (c.key == "stereo") v.stereo = c.value == "1";
    else if (c.key == "monitor") v.monitor = c.value == "1";
    else if (c.key == "gate") v.gate = c.value == "1";
    else if (c.key == "gatelevel") v.gateDb = (float)atof(c.value.c_str());
    std::string err;
    if (!setLiveInputSettings(s, i, v, err)) return r.refuse(409, "not_possible", "Live input: " + err);
    return true;
}

bool setApp(AppState& s, const RemoteCommand& c, ApiOutcome& r) {
    Settings& g = s.settings;
    if (c.key.rfind("rig", 0) == 0) return rigSetSetting(s, c.key, c.value, r);
    if (c.key == "textsize") g.uiScalePercent = atoi(c.value.c_str());
    else if (c.key == "themes") g.serviceThemes = apiChoice(kApiThemeLooks, c.value) + 1;
    else if (c.key == "updatecheck") g.checkUpdates = c.value == "1";
    else if (c.key == "kalink") g.kaLink = c.value == "1";
    else if (c.key == "apiport") {
        const int port = atoi(c.value.c_str());
        if (port == g.remotePort) return true;
        // A port that is taken would leave nobody able to undo it from outside. A server on 127.0.0.1 only does not stop ours from opening, but takes its callers.
        RemoteServer probe;
        std::string err, none;
        if (const dect2::sock_t c = dect2::tcpConnect("127.0.0.1", port, 300, none); c != dect2::kBadSock) {
            dect2::sockClose(c);
            return r.refuse(409, "not_possible", "Port " + std::to_string(port) + " is in use by another program.");
        }
        if (!probe.start(port, "probe", err)) return r.refuse(409, "not_possible", err);
        g.remotePort = port;
        r.say("From now on the API is at port " + c.value);
    }
    else if (c.key == "password") {
        if (c.value.size() < 8 || !std::all_of(c.value.begin(), c.value.end(), [](unsigned char ch) { return ch < 128 && std::isalnum(ch); }))
            return r.refuse(400, "bad_request", "password must be 8 to 64 letters and digits");
        g.remoteKey = c.value;
        r.say("From now on the new password counts");
    }
    return true;
}

// ---- the commands ------------------------------------------------------------------------------------------------------------------------------------

std::string songTitle(const TrackInfo& t) { return nowPlayingFor(t.path, t.title, t.artist); }

std::string songJson(const TrackInfo& t) { return object(jsonNumber("number", t.index + 1) + jsonText("title", songTitle(t)) + (t.seconds > 0 ? jsonNumber("duration", tenths(t.seconds)) : "")); }   // the length is known once it was opened

bool songsOnAir(Panel& P, AppState& s, int i, ApiOutcome& r) {
    const std::string from = sourceOf(P, s.settings.kaalmSlots[i], i);
    if (!P.ctl.running()) return r.refuse(409, "not_on_air", "Not on air: no song is playing.");
    if (sentServices(P.set) == 0) return r.refuse(409, "not_possible", "KAAL-HF sends messages and files, no songs.");
    if (i >= sentServices(P.set)) return r.refuse(409, "not_possible", serviceText(i) + " is not on air: this signal has " + std::to_string(sentServices(P.set)) + (sentServices(P.set) == 1 ? " service." : " services."));
    if (!P.pl[i]) return r.refuse(409, "not_possible", serviceText(i) + " plays no songs: its sound is " + (from == "web" ? "a web stream." : from == "data" ? "data." : "a live input."));
    return true;
}

bool findSong(const SlotConfig& sc, int i, int song, ApiOutcome& r) {
    if (song >= 0 && song < (int)sc.tracks.size()) return true;
    return r.refuse(404, "not_found", sc.tracks.empty() ? serviceText(i) + " has no songs." : "There is no song " + std::to_string(song + 1) + ": " + serviceText(i) + " has " + std::to_string(sc.tracks.size()) + ".");
}

bool findPicture(const Panel& P, int n, ApiOutcome& r) {
    if (n >= 0 && n < (int)P.pics.items.size()) return true;
    return r.refuse(404, "not_found", "There is no picture " + std::to_string(n + 1) + ": the station has " + std::to_string(P.pics.items.size()) + ".");
}

void changed(std::string& fields, const SlotConfig& sc) { fields += jsonNumber("songs", (double)sc.tracks.size()); }

bool runPicture(AppState& s, Panel& P, const RemoteCommand& c, ApiOutcome& r) {
    PictureSet& set = P.pics;
    if (c.action == "picadd") {
        const std::string& dir = s.settings.remoteFolder;
        if (dir.empty()) return r.refuse(409, "no_folder", "Choose a music folder in the program's Settings first.");
        const std::vector<std::string> have = filesIn(dir, isImage);
        if (std::find(have.begin(), have.end(), c.value) == have.end()) return r.refuse(404, "not_found", "There is no picture '" + c.value + "' in the music folder.");
        std::string err;
        if (!set.add(dir + "/" + c.value, err)) return r.refuse(409, "not_possible", err);
        const int n = (int)set.items.size() - 1;
        if (c.to >= 0) set.items[(size_t)n].owner = c.to;
        if (c.song == 1) set.setLogo(n);
        r.say("Added " + c.value + " as picture " + std::to_string(n + 1));
        r.fields += jsonNumber("picture", n + 1);
    } else {
        if (!findPicture(P, c.song, r)) return false;
        const std::string name = fileName(set.items[(size_t)c.song].source);
        if (c.action == "picremove") { set.remove(c.song); r.say("Removed " + name); }
        else if (c.action == "picowner") { set.items[(size_t)c.song].owner = c.to; r.say(name + " is shown for " + (c.to ? "service " + std::to_string(c.to) : "the whole station")); }
        else if (c.action == "piclogo") {
            if (c.value == "1") set.setLogo(c.song); else if (set.logoIndex == c.song) set.setLogo(-1);
            r.say(name + (c.value == "1" ? " is the logo" : " is not the logo"));
        } else {
            const int last = (int)set.items.size() - 1;
            const int to = c.value == "up" ? c.song - 1 : c.value == "down" ? c.song + 1 : c.to;
            if (to < 0 || to > last) return r.refuse(409, "not_possible", name + (c.value == "up" ? " is the first picture already." : c.value == "down" ? " is the last picture already." : " cannot go there: there are " + std::to_string(last + 1) + " pictures."));
            for (int at = c.song; at != to; at += to > at ? 1 : -1) set.move(at, to > at ? 1 : -1);
            r.say(name + " is picture " + std::to_string(to + 1));
        }
    }
    P.ctl.setPictures(set);
    std::vector<std::string> names;
    for (const auto& p : set.items) names.push_back(fileName(p.source));
    r.fields += jsonTexts("pictures", names);
    return true;
}

bool runSongs(AppState& s, Panel& P, const RemoteCommand& c, int i, ApiOutcome& r) {
    SlotConfig& sc = s.settings.kaalmSlots[i];
    const std::string& dir = s.settings.remoteFolder;
    if (c.action == "add" || c.action == "addall") {
        if (dir.empty()) return r.refuse(409, "no_folder", "Choose a music folder in the program's Settings first.");
        std::vector<std::string> add;
        for (const std::string& f : listAudioFolder(dir)) if (c.action == "addall" || fileName(f) == c.value) add.push_back(f);
        if (add.empty()) return r.refuse(404, "not_found", c.action == "addall" ? "There are no songs in the music folder." : "There is no song '" + c.value + "' in the music folder.");
        if (sc.tracks.size() + add.size() > kMaxTracks) return r.refuse(409, "not_possible", "A list holds " + std::to_string(kMaxTracks) + " songs at most.");
        const size_t at = c.to < 0 ? sc.tracks.size() : std::min((size_t)c.to, sc.tracks.size());
        sc.tracks.insert(sc.tracks.begin() + (long)at, add.begin(), add.end());
        r.say(add.size() == 1 ? "Added " + fileStem(add[0]) + " as song " + std::to_string(at + 1) + " of service " + std::to_string(i + 1) : "Added " + std::to_string(add.size()) + " songs to service " + std::to_string(i + 1));
        return true;
    }
    if (c.action == "clear") {
        r.say("Removed " + std::to_string(sc.tracks.size()) + (sc.tracks.size() == 1 ? " song" : " songs") + " from service " + std::to_string(i + 1));
        sc.tracks.clear();
        return true;
    }
    if (!findSong(sc, i, c.song, r)) return false;
    const auto from = sc.tracks.begin() + c.song;
    const std::string path = *from, name = fileStem(path);
    if (c.action == "remove") { sc.tracks.erase(from); return r.say("Removed " + name); }
    const int last = (int)sc.tracks.size() - 1, to = c.action == "up" ? c.song - 1 : c.action == "down" ? c.song + 1 : c.to;
    if (to < 0 || to > last) return r.refuse(409, "not_possible", name + (c.action == "up" ? " is the first song already." : c.action == "down" ? " is the last song already." : " cannot go there: there are " + std::to_string(last + 1) + " songs."));
    sc.tracks.erase(from);
    sc.tracks.insert(sc.tracks.begin() + to, path);
    return r.say(name + " is song " + std::to_string(to + 1));
}

std::string settingsJson(AppState& s, Panel& P, int i) {
    std::string o = jsonFlag("ok", true) + jsonNumber("service", i + 1);
    for (const ApiScope scope : {ApiScope::Station, ApiScope::Service, ApiScope::Live, ApiScope::Listen, ApiScope::App}) {
        std::string list;
        for (const ApiSetting& t : apiSettings()) {
            if (t.scope != scope) continue;
            static const char* const kTypes[] = {"text", "on/off", "whole number", "number", "choice", "file"};
            std::string one = jsonText("name", t.name) + jsonText("type", kTypes[(int)t.type]);
            if (std::string(t.name) == "password") one += jsonFlag("secret", true); else one += jsonText("value", shownValue(s, P, t, i));
            if (t.type == ApiType::Whole || t.type == ApiType::Number) one += jsonNumber("min", t.lo) + jsonNumber("max", t.hi);
            if (t.type == ApiType::Text) one += jsonNumber("limit", t.hi);
            const std::vector<std::string> choices = apiChoiceList(t.choices);
            if (!choices.empty()) one += jsonTexts("choices", choices);
            if (t.restarts) one += jsonFlag("restarts", true);
            list += (list.empty() ? "" : ",") + object(one + jsonText("about", t.what));
        }
        o += jsonRaw(apiScopeName(scope), "[" + list + "]");
    }
    return object(o);
}

std::string songsJson(AppState& s, Panel& P, int i) {
    const SlotConfig& sc = s.settings.kaalmSlots[i];
    const bool live = P.ctl.running() && i < sentServices(P.set) && P.pl[i];
    const PlaylistStatus st = live ? P.pl[i]->onAir() : PlaylistStatus();
    std::string list;
    for (size_t n = 0; n < sc.tracks.size(); n++) {
        std::string one = jsonNumber("number", (double)n + 1) + jsonText("title", fileStem(sc.tracks[n])) + jsonText("file", fileName(sc.tracks[n])) + jsonFlag("found", trackExists(sc.tracks[n]));
        if (live && st.cur.index == (int)n) one += jsonFlag("playing", true);
        if (live && st.next.index == (int)n) one += jsonFlag("next", true);
        list += (n ? "," : "") + object(one);
    }
    return object(jsonFlag("ok", true) + jsonNumber("service", i + 1) + jsonFlag("shuffle", sc.shuffle) + jsonText("repeat", apiChoiceName(kApiRepeats, (int)sc.repeat)) + jsonRaw("songs", "[" + list + "]"));
}

std::string appJson(AppState& s) {
    static const char* const kStates[] = {"none", "downloading", "checking", "ready", "failed"};
    const update::Status u = update::status();
    const std::string newer = newerRelease();
    std::string up = jsonText("version", newer) + jsonText("state", newer.empty() ? "none" : u.state == update::State::Idle ? "available" : kStates[(int)u.state]) +
                     jsonNumber("progress", tenths(u.progress * 100)) + jsonFlag("canInstall", update::canUpdate()) + jsonText("message", u.message);
    return object(jsonFlag("ok", true) + jsonText("version", KAAL_APP_VERSION) + jsonRaw("update", object(up)) + jsonText("settingsFile", configDir() + "/settings.txt") +
                  jsonText("logFile", logPath()) + jsonText("musicFolder", s.settings.remoteFolder));
}

std::string devicesJson(AppState& s) {
    std::string list;
    if (!s.mute) for (const auto& d : dect2::listAudioInputs()) list += (list.empty() ? "" : ",") + object(jsonText("id", d.id) + jsonText("name", d.id.empty() ? "Default input" : d.name));
    return object(jsonFlag("ok", true) + jsonRaw("devices", "[" + list + "]"));
}

bool runOne(AppState& s, Panel& P, const RemoteCommand& c, ApiOutcome& r) {
    KaalmTxSettings& k = P.set;
    const bool run = P.ctl.running() || P.restart;
    const int i = c.station >= 0 && c.station < kKaalmStationSlots ? c.station : 0;
    SlotConfig& sc = s.settings.kaalmSlots[i];
    const std::string& a = c.action;
    if (a == "read") {
        return r.json(c.key == "settings" ? settingsJson(s, P, i) : c.key == "songs" ? songsJson(s, P, i) : c.key == "devices" ? devicesJson(s) : c.key == "listen" ? rxJson(s, true) : c.key == "rig" ? rigJson(s) : appJson(s));
    }
    if (a.rfind("listen", 0) == 0) return rxRun(s, c, r);
    if (a == "set") return setStation(s, P, c, i, r);
    if (a == "service") return setService(s, P, c, i, r);
    if (a == "live") return setLive(s, c, i, r);
    if (a == "appset" || a == "rigset") return setApp(s, c, r);
    if (a == "rigfreq" || a == "rigmode" || a == "rigtune") return rigRun(s, c, r);
    if (a == "liveon" || a == "web" || a == "datamode" || a == "dataport") {   // the older names of source, url and dataport
        RemoteCommand t = c;
        if (a == "dataport") { t.key = "dataport"; return setService(s, P, t, i, r); }
        const char* mine = a == "web" ? "web" : a == "liveon" ? "live" : "data";
        const bool on = a == "web" ? !c.value.empty() : c.value == "1";
        if (a == "web" && on) { t.key = "url"; if (!setService(s, P, t, i, r)) return false; }
        if (!on && sourceOf(P, sc, i) != mine) return r.say(serviceText(i) + " plays " + sourceOf(P, sc, i) + " as before");
        t.key = "source";
        t.value = on ? mine : "songs";
        if (!setService(s, P, t, i, r)) return false;
        return r.say(serviceText(i) + (on ? a == "web" ? " plays the web stream" : a == "liveon" ? " plays the live input" : " carries data" : " plays its songs"));
    }
    if (a == "start") {
        r.until = ApiOutcome::Until::OnAir;
        if (broadcastState(P) == "stopping") P.restart = true;   // it starts as soon as the last run has ended
        else if (!run) startMusic(s, P);
        return run || P.ctl.running() || r.refuse(409, "start_failed", P.msg.empty() ? "The broadcast did not start." : P.msg);
    }
    if (a == "stop") { r.until = ApiOutcome::Until::Off; P.restart = false; P.ctl.stopAsync(); return true; }
    if (a == "restart") {
        r.until = ApiOutcome::Until::OnAir;
        if (run) { P.restart = true; P.ctl.stopAsync(); return true; }
        startMusic(s, P);
        return P.ctl.running() || r.refuse(409, "start_failed", P.msg.empty() ? "The broadcast did not start." : P.msg);
    }
    if (a == "next" || a == "previous" || a == "play") {
        if (!songsOnAir(P, s, i, r) || (a == "play" && !findSong(sc, i, c.song, r))) return false;
        applyLive(s, P);   // a song added a moment ago is in the list
        if (a == "next") P.pl[i]->skip();
        else if (a == "previous") P.pl[i]->previous();
        else if (!P.pl[i]->playSong(c.song)) return r.refuse(409, "not_possible", "Song " + std::to_string(c.song + 1) + " cannot be played: the file is missing or cannot be read.");
        const PlaylistStatus st = P.pl[i]->onAir();
        const TrackInfo& t = st.next.path.empty() ? st.cur : st.next;
        const bool end = st.next.path.empty() && a == "next";
        r.say(end ? "The list ends after this song" : "Next on service " + std::to_string(i + 1) + ": " + songTitle(t));
        r.fields += jsonNumber("service", i + 1);
        if (!end) { r.fields += jsonRaw("song", songJson(t)); if (st.nextIn >= 0) r.fields += jsonNumber("inSeconds", tenths(st.nextIn)); }
        return true;
    }
    if (a == "nowplaying") {
        const std::string from = sourceOf(P, sc, i);
        if (!c.value.empty() && (from == "web" || from == "data")) return r.refuse(409, "not_possible", serviceText(i) + (from == "web" ? " plays a web stream, which brings its own titles." : " carries data."));
        if (!P.api[i]) P.api[i] = std::make_shared<ApiSong>();
        P.api[i]->set(cutText(c.value, 120), c.duration, c.elapsed, c.next);
        r.fields += jsonNumber("service", i + 1) + jsonText("title", P.api[i]->title());
        return r.say(c.value.empty() ? serviceText(i) + " goes back to its own song information" : serviceText(i) + " shows " + P.api[i]->title());
    }
    if (a == "senddata") {
        if (!P.ctl.running()) return r.refuse(409, "not_on_air", "Not on air: nothing can be sent.");
        if (i >= sentServices(k) || !P.dataIn[i]) return r.refuse(409, "not_possible", serviceText(i) + " is not a data service on air: use /api/data first.");
        const auto pk = P.dataIn[i]->packer();
        if (!pk->push((const uint8_t*)c.value.data(), c.value.size())) return r.refuse(503, "busy", "Too much is waiting to be sent already: try again in a moment.");
        r.fields += jsonNumber("bytes", (double)c.value.size()) + jsonNumber("waiting", (double)pk->queuedBytes());
        return r.say("On its way: " + std::to_string(c.value.size()) + " bytes");
    }
    if (a == "kamssend") {
        if (!P.ctl.running() || (TxKind)k.kind != TxKind::Kams) return r.refuse(409, "not_on_air", "KAMS is not on air: set kind=kams and use /api/start first.");
        if (!c.key.empty() && apiChoice("ultra|balanced|fast", c.key) != k.kamsProfile) return r.refuse(409, "not_possible", "The speed is set when KAMS starts: use /api/set?kamsprofile=" + c.key + " (it restarts the broadcast), then send.");
        if (!P.ctl.sendKams(c.value)) return r.refuse(400, "bad_request", "text= must be 1 to 400 bytes.");
        r.fields += jsonNumber("waiting", P.ctl.kamsQueued());
        return r.say("Queued: it goes out when the ones before it are done");
    }
    if (a == "talk") {
        const bool on = c.value == "1";
        if (on && !P.mic) return r.refuse(409, "not_possible", "The microphone is not open: use /api/set?microphone=on first.");
        if (on && !P.ctl.running()) return r.refuse(409, "not_on_air", "Not on air: nobody would hear you.");
        P.talkRemote = on;
        P.talkUntil = c.duration ? Clock::now() + std::chrono::seconds(c.duration) : Clock::time_point();
        return r.say(!on ? "The microphone is closed" : c.duration ? "The microphone is heard for " + std::to_string(c.duration) + " seconds" : "The microphone is heard until on=0");
    }
    if (a == "widen") {
        std::vector<int> rates;
        const auto* p = widerSignal(s, k, rates);
        if (!p) return r.refuse(409, "not_possible", "No signal for this many services holds these bit rates: lower one.");
        if (p->id == signalNow(k).id) return r.say("The signal holds all bit rates already");
        useWiderSignal(s, k, *p, rates);
        r.fields += jsonNumber("widthHz", p->widthHz());
        return r.say("The signal is now " + number(p->widthHz() / 1000, "%.1f") + " kHz wide");
    }
    if (a == "testlink") {
        if (run && !k.toWav) return r.refuse(409, "not_possible", "The broadcast uses the link: see broadcast in /api/state.");
        startLinkTest(s.settings.link);
        r.until = ApiOutcome::Until::LinkTested;
        return true;
    }
    if (a == "spotify") {
        if (c.value != "1") {
            P.login.cancel();
            k.spotifyToken.clear();
            if (k.songInfo == 2) k.songInfo = 0;
            return r.say("Spotify is disconnected");
        }
        if (!k.spotifyToken.empty()) return r.say("Spotify is connected already");
        if (P.login.running()) return r.say("Waiting for you to agree in the browser of that computer");
        std::string why;
        if (!P.login.start(k.spotifyClientId, why)) return r.refuse(409, "not_possible", why);
        P.loginTaken = false;
        P.loginMsg.clear();
        return r.say("Spotify's page is open in the browser of that computer: agree there, then look at spotify in /api/state");
    }
    if (a.rfind("pic", 0) == 0) return runPicture(s, P, c, r);
    if (a == "app/update") {
        const std::string v = newerRelease();
        if (c.value == "check") { startUpdateCheck(KAAL_APP_VERSION); return r.say(v.empty() ? "Looking: /api/app says in a few seconds whether there is a new version" : "KAAL " + v + " is out"); }
        if (v.empty()) return r.refuse(409, "not_possible", "No new version is known: use do=check first.");
        if (!update::canUpdate()) return r.refuse(409, "not_possible", "This copy cannot replace itself. Get the new one from " + std::string(kReleasesPage));
        if (c.value == "download") { update::startDownload(v); return r.say("Downloading KAAL " + v + ": /api/app shows how far it is"); }
        if (update::status().state != update::State::Ready) return r.refuse(409, "not_possible", "The new version is not downloaded yet: use do=download first.");
        if (!update::startInstall()) return r.refuse(409, "not_possible", update::status().message);
        s.quit = true;
        return r.say("The program closes, installs KAAL " + v + " and starts again");
    }
    if (a == "app/quit") { s.quit = true; return r.say("The program closes"); }
    const bool ok = runSongs(s, P, c, i, r);
    return ok;
}

// What has to fit together once every command of a request is done
bool checkWhole(AppState& s, Panel& P, const RemoteRequest& q, ApiOutcome& r) {
    const KaalmTxSettings& k = P.set;
    if (k.toWav && k.wavPath.empty()) return r.refuse(409, "not_possible", "output=wav needs a name for the file: wavfile=name.wav");
    for (const RemoteCommand& c : q.commands) {
        const int i = std::max(0, std::min(kKaalmStationSlots - 1, c.station));
        const SlotConfig& sc = s.settings.kaalmSlots[i];
        if (c.action == "service" && c.key == "source" && sc.web && sc.url.empty()) return r.refuse(409, "not_possible", "source=web needs the address: url=http://...");
        if (c.action == "service" && c.key == "skip" && sc.earlyKbps) {
            if (i >= sentServices(k) || (TxKind)k.kind != TxKind::KaalM) return r.refuse(409, "not_possible", "Skip: " + serviceText(i) + " is not part of a KAAL-M signal.");
            const KaalmEarlyFit::Station& f = planNow(s, P, true).fit.station[i];
            if (f.rates.empty()) return r.refuse(409, "not_possible", "Skip: " + skipReason(f.refusal));
            if (f.sent && sc.earlyKbps != kEarlySameKbps && f.sent != sc.earlyKbps) r.say("The early copy goes out at " + std::to_string(f.sent) + " kbit/s: more does not fit");
        }
        if ((c.action == "service" || c.action == "set") && c.key == "bitrate" && dect2::kaalm::canShareRates(signalNow(k))) {
            std::vector<int> rates;
            const auto& p = signalNow(k);
            for (int j = 0; j < p.slots; j++) rates.push_back(s.settings.kaalmSlots[j].kbps ? s.settings.kaalmSlots[j].kbps : p.netKbps);
            if (!dect2::kaalm::ratesFit(p, rates)) r.say(std::to_string(std::accumulate(rates.begin(), rates.end(), 0)) + " kbit/s do not fit in this signal, so every service goes out at " + std::to_string(p.netKbps) + ": use /api/widen or lower one");
        }
        if ((c.action == "service" || c.action == "liveon" || c.action == "web" || c.action == "datamode") && i >= sentServices(k))
            { if (r.done.empty() || r.done.back().find("is kept") == std::string::npos) r.say(serviceText(i) + " is not sent now, the change is kept for when it is"); }
    }
    return true;
}

// ---- requests ------------------------------------------------------------------------------------------------------------------------------------------

struct Pending { uint64_t id; ApiOutcome r; Clock::time_point until; };
std::vector<Pending>& pending() { static std::vector<Pending> p; return p; }

// The window names the services A to H, the API counts them from 1: "Add some songs to service A first." -> "... service 1 ..."
std::string withNumbers(std::string t) {
    for (size_t at = 0; (at = t.find("ervice ", at)) != std::string::npos; at += 7) {
        const size_t c = at + 7;
        if (c < t.size() && t[c] >= 'A' && t[c] <= 'H' && (c + 1 == t.size() || !std::isalnum((unsigned char)t[c + 1]))) t[c] = (char)('1' + (t[c] - 'A'));
    }
    return t;
}

RemoteAnswer answerOf(const ApiOutcome& r) {
    if (!r.error.empty()) return remoteError(r.status, r.code, withNumbers(r.error));
    RemoteAnswer a;
    a.status = r.status;
    if (r.raw) { a.body = r.body; a.type = r.type; return a; }
    std::string done;
    for (const std::string& d : r.done) done += (done.empty() ? "" : ". ") + d;
    a.body = object(jsonFlag("ok", true) + jsonText("done", withNumbers(done)) + r.fields);
    return a;
}

ApiOutcome runRequest(AppState& s, Panel& P, const RemoteRequest& q) {
    ApiOutcome r;
    const bool reads = q.commands.size() == 1 && q.commands[0].action == "read";
    if (!reads && q.command != "state") logLine("remote: " + (q.command == "do" ? q.commands[0].action : q.command));
    const Settings hadSettings = s.settings;
    const KaalmTxSettings had = P.set;
    const SendPlan hadPlan = P.plan;
    std::optional<PictureSet> hadPics;
    if (q.command == "set" || q.command == "picture") hadPics = P.pics;
    const std::string before = reads ? "" : startKey(s, P);
    bool ok = true;
    for (const RemoteCommand& c : q.commands) {
        ok = runOne(s, P, c, r);
        if (!ok) break;
        s.settings.sanitize();
        P.set.sanitize();
    }
    if (ok && !reads) ok = checkWhole(s, P, q, r);
    const bool again = rxFinish(s, ok);
    if (!ok) {   // all of it or nothing
        s.settings = hadSettings;
        P.set = had;
        P.plan = hadPlan;
        if (hadPics && pictureSetText(*hadPics) != pictureSetText(P.pics)) {
            P.pics = *hadPics;
            P.ctl.setPictures(P.pics);
        }
        r.done.clear();
        return r;
    }
    if (reads || r.raw) return r;
    // the settings as they are now
    std::string values, names;
    for (const RemoteCommand& c : q.commands) {
        const ApiScope scope = c.action == "set" ? ApiScope::Station : c.action == "service" ? ApiScope::Service : c.action == "live" ? ApiScope::Live : c.action == "listenset" ? ApiScope::Listen : ApiScope::App;
        if (c.key.empty() || (scope == ApiScope::App && c.action != "appset" && c.action != "rigset")) continue;
        const ApiSetting* t = apiSetting(scope, c.key);
        if (!t) continue;
        names += (names.empty() ? "Set " : ", ") + c.key;
        if (c.cut) r.say(c.key + " was too long and is cut to " + number(t->hi) + " characters");
        if (c.key != "password") values += jsonText(c.key.c_str(), shownValue(s, P, *t, std::max(0, std::min(kKaalmStationSlots - 1, c.station))));
    }
    if (!reads && again && q.command == "listen/set") {
        r.say("The receiver connects again with it");
        if (q.waitSec > 0) r.until = ApiOutcome::Until::Listening;
    }
    if (!names.empty()) { r.done.insert(r.done.begin(), names); r.fields += jsonRaw("values", object(values)); }
    for (const RemoteCommand& c : q.commands)
        if (c.action == "add" || c.action == "addall" || c.action == "remove" || c.action == "clear") { r.fields += jsonNumber("songs", (double)s.settings.kaalmSlots[std::max(0, c.station) % kKaalmStationSlots].tracks.size()); break; }
    if (P.ctl.running() && !P.restart && r.until != ApiOutcome::Until::Off && startKey(s, P) != before) {
        P.restart = true;
        P.ctl.stopAsync();
        r.fields += jsonFlag("restart", true);
        r.say("The broadcast starts again with it");
        if (q.waitSec > 0 && r.until == ApiOutcome::Until::Now) r.until = ApiOutcome::Until::OnAir;
    }
    return r;
}

// Is what the caller waits for there? An outcome that failed has its error set.
bool through(AppState& s, Panel& P, ApiOutcome& r, bool late) {
    using U = ApiOutcome::Until;
    if (r.until == U::Now) return true;
    std::string why;
    if (r.until == U::LinkTested) {
        if (linkTestRunning() && !late) return false;
        const LinkConfig& l = s.settings.link;
        if (linkTestState() == 1) return r.say("SimTX answers at " + l.host + " port " + std::to_string(l.port));
        r.refuse(409, "not_reached", "SimTX does not answer at " + l.host + " port " + std::to_string(l.port) + ".");
        return true;
    }
    if (r.until == U::Listening || r.until == U::NotListening) {
        const int l = rxLink(why);
        if (r.until == U::NotListening ? l < 0 : l > 0) return r.say(l > 0 ? "The receiver is connected" : "The receiver is disconnected");
        if (r.until == U::Listening && l < 0) { r.refuse(409, "not_reached", why.empty() ? "The receiver was disconnected." : why); return true; }
        if (late) { r.status = 202; return r.say(l > 0 ? "Still disconnecting" : "Still connecting"); }
        return false;
    }
    const std::string st = broadcastState(P);
    const bool there = r.until == U::OnAir ? st == "on" : st == "off";
    if (there) r.say(r.until == U::OnAir ? P.set.toWav ? "Writing the WAV file" : "On air" : "Stopped");
    else if (r.until == U::OnAir && st == "off") {
        const std::string failed = P.msg.empty() ? P.ctl.lastError() : P.msg;
        if (P.set.toWav && failed.empty()) r.say("The WAV file is written");   // a short one is done before anybody looked
        else { r.refuse(409, "start_failed", failed.empty() ? "The broadcast was stopped before it was on air." : failed); return true; }
    } else if (late) { r.status = 202; r.say(st == "stopping" ? "Still stopping" : "Not on air yet: " + P.ctl.status()); }
    else return false;
    r.fields += jsonText("state", broadcastState(P));
    return true;
}

RemoteState remoteState(AppState& s, Panel& P, uint64_t uploads) {
    const KaalmTxSettings& k = P.set;
    const bool run = P.ctl.running();
    RemoteState r;
    r.onAir = run || P.restart;
    r.message = r.onAir ? "" : P.msg;
    const int sent = sentServices(k), shown = (TxKind)k.kind == TxKind::KaalFm ? 3 : k.stations;
    for (int i = 0; i < shown && i < kKaalmStationSlots; i++) {
        const SlotConfig& sc = s.settings.kaalmSlots[i];
        const bool live = run && i < sent;
        RemoteStation t;
        t.name = sc.serviceName; t.callsign = sc.callsign; t.mono = sc.mono; t.follow = sc.useFileName; t.shuffle = sc.shuffle; t.repeat = (int)sc.repeat;
        for (const std::string& f : sc.tracks) t.songs.push_back(fileStem(f));
        t.source = sourceOf(P, sc, i);
        t.url = sc.url;
        t.dataPort = sc.data ? (sc.dataPort ? sc.dataPort : kDataInPort + i) : 0;
        t.more = jsonNumber("number", i + 1) + jsonFlag("sent", i < sent) + jsonNumber("bitrate", i < sent && (TxKind)k.kind == TxKind::KaalM ? serviceKbps(k, sc) : 0) + jsonText("skip", skipValue(sc)) +
                 jsonText("theme", apiChoiceName(kApiThemes, k.serviceTheme[i]));
        std::string now;
        if (live && P.pl[i]) {
            const PlaylistStatus st = P.pl[i]->onAir();
            t.playing = st.cur.index;
            t.next = nextSongText(st);
            now = st.finished || st.cur.path.empty() ? "" : jsonText("title", songTitle(st.cur)) + jsonNumber("song", st.cur.index + 1) + jsonNumber("elapsed", tenths(st.elapsed)) + jsonNumber("duration", tenths(st.cur.seconds));
            t.more += jsonFlag("finished", st.finished);
            if (!st.next.path.empty()) t.more += jsonRaw("nextSong", songJson(st.next));
            if (st.nextIn >= 0) t.more += jsonNumber("nextIn", tenths(st.nextIn));
        }
        if (live && sc.web && !sc.data && P.web[i]) { t.status = P.web[i]->status(); now = jsonText("title", P.web[i]->title()); }
        if (live && sc.data && P.dataIn[i]) {
            const auto pk = P.dataIn[i]->packer();
            t.status = std::to_string(pk->sentBytes()) + " bytes sent";
            t.more += jsonRaw("data", object(jsonNumber("sentBytes", (double)pk->sentBytes()) + jsonNumber("waitingBytes", (double)pk->queuedBytes()) + jsonNumber("droppedMessages", (double)pk->droppedMessages())));
        }
        if (t.source == "live") {
            LiveAudioSource& in = liveInput(i);
            const LiveLevel lv = in.level();
            t.more += jsonRaw("live", object(jsonFlag("open", in.capturing()) + jsonText("device", liveInputDevice(i)) + jsonNumber("peakDb", tenths(lv.peakDb)) + jsonNumber("rmsDb", tenths(lv.rmsDb)) + jsonFlag("clipped", lv.clip) +
                                             jsonNumber("gaps", (double)in.underruns()) + jsonNumber("droppedFrames", (double)in.overruns())));
        }
        if (P.api[i] && P.api[i]->active() && !sc.web && !sc.data) now = jsonText("title", P.api[i]->title()) + jsonFlag("fromApi", true);
        if (!now.empty()) t.more += jsonRaw("now", object(now));
        r.stations.push_back(std::move(t));
    }
    std::vector<std::string> documents;
    if (!s.settings.remoteFolder.empty()) {   // the folder is read again after 10 s, not on every remote state (twice a second, on the window thread)
        static std::string dir;
        static std::vector<std::string> folder, images, docs;
        static Clock::time_point at;
        static uint64_t seenUploads = 0;
        const auto now = Clock::now();
        if (dir != s.settings.remoteFolder || now - at >= std::chrono::seconds(10) || uploads != seenUploads) {
            dir = s.settings.remoteFolder; at = now; seenUploads = uploads;
            folder.clear();
            for (const std::string& f : listAudioFolder(dir)) folder.push_back(fileName(f));
            images = filesIn(dir, isImage);
            docs = filesIn(dir, isDocument);
        }
        r.folder = folder;
        r.images = images;
        documents = docs;
    }
    for (const auto& p : P.pics.items) r.pictures.push_back(fileName(p.source));
    const SendPlan& plan = planNow(s, P);
    for (const KaalmRow& row : plan.anyLinkRows) r.rates.push_back({(int)row.id, row.text});
    for (const KaalmLevelChoice& l : plan.levels) r.protections.push_back({l.protection, l.text});
    for (const ApiSetting& t : apiSettings()) if (t.scope == ApiScope::Station) r.values.push_back({t.name, std::string(t.name) == "nowplayingfile" ? k.npFile(0) : settingValue(s, P, t, 0)});
    for (int i = 1; i < 8; i++) {   // services 2 to 8: nowplaying2.., nowplayingfile2.. (set them with /api/set?service=N&nowplaying=...)
        r.values.push_back({"nowplaying" + std::to_string(i + 1), k.npText(i)});
        r.values.push_back({"nowplayingfile" + std::to_string(i + 1), k.npFile(i)});
        r.values.push_back({"servicebio" + std::to_string(i + 1), k.serviceBio[i]});
    }
    // ---- the broadcast, and what the page would warn of
    const std::string st = broadcastState(P);
    const double rate = linkRateNow(s, P);
    std::vector<std::string> warnings;
    const bool music = (TxKind)k.kind == TxKind::KaalM;
    if (music && kaalmIsVariant(k.profile)) if (const std::string w = kaalmOutputMessage(signalSent(s, P), k.toWav, rate); !w.empty()) warnings.push_back(w);
    const LinkThroughputWatch::State lt = run && !k.toWav ? P.ctl.linkThroughput() : LinkThroughputWatch::State();
    if (lt.slow) warnings.push_back(kaalmSlowLinkMessage(lt.measuredHz, lt.rateHz));
    const bool clips = run && P.ctl.peak() >= 0.999f;
    if (clips) warnings.push_back("The signal is clipping: lower level.");
    if (!P.fileError.empty()) warnings.push_back("File for listeners: " + P.fileError);
    std::string b = jsonText("state", st) + jsonText("status", run ? P.ctl.status() : "stopped") + jsonText("kind", apiChoiceName(kApiKinds, k.kind)) + jsonNumber("seconds", run ? tenths(P.ctl.seconds()) : 0) +
                    jsonNumber("widthHz", run ? P.ctl.occupiedHz() : music ? signalSent(s, P).widthHz() : 0) + jsonNumber("linkRateHz", rate) + jsonNumber("neededRateHz", linkRateNeeded(s, P)) + jsonNumber("peak", run ? std::round((double)P.ctl.peak() * 100) / 100 : 0) + jsonFlag("clipping", clips) +
                    jsonNumber("gaps", run ? (double)P.ctl.underruns() : 0) + jsonNumber("load", run ? std::round((double)P.ctl.cpuLoad() * 1000) / 1000 : 0) + jsonFlag("slowLink", lt.slow) + jsonFlag("talking", P.talkRemote || P.talkHeld) +
                    jsonTexts("warnings", warnings);
    if ((TxKind)k.kind == TxKind::KaalHf) b += jsonNumber("timesSent", run ? tenths(P.ctl.hfRounds()) : 0);
    std::string sp = jsonFlag("connected", !k.spotifyToken.empty()) + jsonFlag("waiting", P.login.running()) + jsonText("message", P.loginMsg);
    std::string info;
    if (k.songInfo != 0 && P.feed) { const NowPlayingFeed::Status f = P.feed->status(); info = jsonText("title", f.now.found ? f.now.text() : "") + jsonFlag("playing", f.now.found && f.now.playing) + jsonText("message", f.why); }
    std::string pics;
    for (size_t i = 0; i < P.pics.items.size(); i++) {
        const PreparedPicture& p = P.pics.items[i];
        pics += (i ? "," : "") + object(jsonNumber("number", (double)i + 1) + jsonText("file", fileName(p.source)) + jsonNumber("for", p.owner) + jsonFlag("logo", (int)i == P.pics.logoIndex) + jsonNumber("bytes", (double)p.jpeg.size()) + jsonNumber("quality", p.quality));
    }
    r.more = jsonText("version", KAAL_APP_VERSION) + jsonRaw("broadcast", object(b)) + jsonTexts("documents", documents) + jsonRaw("pictureList", "[" + pics + "]") + jsonRaw("spotify", object(sp)) +
             (info.empty() ? "" : jsonRaw("songInfo", object(info))) + jsonRaw("listen", rxJson(s, false));
    return r;
}

RemoteServer& remoteServer() {
    static RemoteServer r;
    return r;
}
std::string gRemoteError;
void (*gWake)() = nullptr;

}  // namespace

ApiOutcome apiRunRequest(AppState& a, const RemoteRequest& q) { return runRequest(a, panel(a), q); }

void setRemoteWake(void (*fn)()) { gWake = fn; }
void remoteWakeNow() { if (gWake) gWake(); }

void remoteTick(AppState& s) {
    Panel& P = panel(s);
    // every frame, whichever tab is open: a web stream of a run that ended stops downloading (it went on until the next start)
    if (!P.ctl.running() && !P.restart) for (auto& w : P.web) if (w) w->requestStop();
    rxTick(s);
    linkTick(s);
    if (P.msg.empty()) P.msg = P.ctl.lastError();
    if (P.talkRemote && (!P.mic || !P.ctl.running() || (P.talkUntil != Clock::time_point() && Clock::now() >= P.talkUntil))) P.talkRemote = false;
    P.ctl.setTalking(P.mic && (P.talkHeld || P.talkRemote));
    P.talkHeld = false;   // the Broadcast tab sets it again while the button is down
    Settings& g = s.settings;
    RemoteServer& srv = remoteServer();
    static int triedPort = 0;
    static std::string usedKey;
    auto serve = [&] {   // at the port and with the password of the settings
        if (triedPort == g.remotePort && usedKey == g.remoteKey) return;
        triedPort = g.remotePort;
        usedKey = g.remoteKey;
        gRemoteError.clear();
        srv.setWake([] { if (gWake) gWake(); });
        srv.setFolder(g.remoteFolder);
        srv.publish(remoteState(s, P, srv.uploads()));   // the first caller may be there before the first frame is over
        srv.start(g.remotePort, g.remoteKey, gRemoteError);
    };
    if (!g.remoteOn) {
        if (srv.running()) srv.stop();
        pending().clear();
        P.talkRemote = false;
        triedPort = 0;
        gRemoteError.clear();
        if (P.restart && !P.ctl.running()) { P.restart = false; startMusic(s, P); }   // asked for just before it was switched off
        return;
    }
    if (g.remoteKey.empty()) g.remoteKey = newRemotePassword();
    serve();
    if (!srv.running()) return;
    const std::vector<RemoteRequest> requests = srv.takeRequests();
    bool changedSome = false;
    for (const RemoteRequest& q : requests) {
        Pending p{q.id, runRequest(s, P, q), Clock::now() + std::chrono::milliseconds((long)((q.waitSec < 0 ? 15 : q.waitSec) * 1000))};
        changedSome = changedSome || !p.r.raw;
        pending().push_back(std::move(p));
    }
    if (P.restart && !P.ctl.running()) { P.restart = false; startMusic(s, P); }
    if (changedSome) { P.set.sanitize(); P.ctl.setStationInfo(P.set.card().text()); updateSendFile(P); applyLive(s, P); saveTxSettings(P); saveSettingsNow(s); }
    if (changedSome || P.ctl.running() || !P.loginTaken) updateFeed(P);   // also when the Broadcast tab is not open
    std::vector<std::pair<uint64_t, RemoteAnswer>> ready;
    for (size_t i = 0; i < pending().size();) {
        Pending& p = pending()[i];
        if (!p.r.error.empty() || through(s, P, p.r, Clock::now() >= p.until)) { ready.emplace_back(p.id, answerOf(p.r)); pending().erase(pending().begin() + (long)i); } else i++;
    }
    if (P.ctl.running() || P.restart || !pending().empty()) s.live = true;
    static Clock::time_point last;
    const auto now = Clock::now();
    if (changedSome || !ready.empty() || now - last >= std::chrono::milliseconds(500)) {   // before the answers: whoever reads the state next sees the change
        last = now;
        srv.setFolder(g.remoteFolder);
        srv.publish(remoteState(s, P, srv.uploads()));
    }
    for (const auto& [id, a] : ready) srv.answer(id, a);
    serve();   // another port or password was set: the answer to that goes out first
}

void remoteShutdown() { remoteServer().stop(); }

void drawRemoteSettings(AppState& s) {
    Settings& g = s.settings;
    ImGui::Checkbox("Remote control from a web browser", &g.remoteOn);
    if (!g.remoteOn) return;
    ImGui::Indent();
    if (!gRemoteError.empty()) ImGui::TextColored(ImVec4(1.f, 0.55f, 0.4f, 1.f), "%s", gRemoteError.c_str());
    static const std::string address = localAddress();
    ImGui::Text("Open  http://%s:%d  on another device on your network", address.c_str(), g.remotePort);
    ImGui::Text("Password:  %s", g.remoteKey.c_str());
    ImGui::SameLine(); if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(g.remoteKey.c_str());
    ImGui::SameLine(); if (ImGui::SmallButton("New password")) g.remoteKey = newRemotePassword();   // remoteTick() takes it up
    if (ImGui::Button("Audio folder...")) { const std::string d = pickFolder(); if (!d.empty()) g.remoteFolder = d; }
    ImGui::SameLine();
    if (g.remoteFolder.empty()) ImGui::TextDisabled("none chosen: songs cannot be added or uploaded remotely");
    else ImGui::TextDisabled("%s", g.remoteFolder.c_str());
    ImGui::TextDisabled("Anyone with the password has full control of the broadcast. The connection is not encrypted: use it on your own network.");
    ImGui::Unindent();
}

}  // namespace kaalapp
