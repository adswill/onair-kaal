// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the Transmit tab (drawKaalmTx): a flat list of every profile, Start / Stop, the stations and the options, all visible. Plain English texts.
#include "dect2/kaalm/imprint.h"
#include "kaal_am.h"
#include "kaal_fm.h"
#include "kaan/kaan.h"
#include "dect2/kaalhf/carousel.h"
#include "hf_lane.h"
#include "web_source.h"
#include "data_link.h"
#include "app_state.h"
#include "file_dialog.h"
#include "guide_ui.h"
#include "kaalm_tx.h"
#include "dect2/kaalm/framing.h"
#include "remote.h"
#include "remote_ui.h"
#include "dect2/common/u8file.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include "perf_timers.h"
#include "picture_ui.h"
#include "playlist_source.h"
#include "slot_ui.h"
#include "kaalm_tx_settings.h"
#include "live_audio_source.h"
#include "dect2/common/incognito.h"
#include "api_song.h"
#include "now_playing.h"
#include "imgui.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

namespace kaalapp {

void drawKaalmTx(AppState& s);
LiveAudioSource& liveInput(int station);      // live_audio_ui.cpp
void drawLiveInput(AppState& s, int station);
void stopLiveInput(int station);
std::string liveInputDevice(int station);
int linkTestState();   // ui.cpp: 1 the SimTX link tab found SimTX, 2 it did not, 0 not tested

namespace {

// What Start would send with "Let listeners skip songs" as it is set, and the choices of the Signal tab with it. While on air: what is being sent.
struct SendPlan {
    std::string key;                        // the settings it was made from
    KaalmEarlyFit fit;
    std::vector<KaalmRow> rows, anyLinkRows;   // the second without the link rate, for the remote control
    std::vector<KaalmLevelChoice> levels;
};

struct Panel {
    SendPlan plan;   // ask planNow() for it
    std::string fileChecked, fileError;   // the file last read from disk, and what was wrong with it
    KaalmTxSettings set;
    KaalmTxController ctl;
    PictureSet pics;
    std::shared_ptr<PlaylistSource> pl[kKaalmStationSlots];   // the song lists of the run in progress (kept for Previous / Skip and the track display)
    std::string msg, saved;
    bool loaded = false;
    bool restart = false;   // a remote change that needs the broadcast started again
    int src[kKaalmStationSlots] = {};    // per station: 0 File, 1 Live input
    std::shared_ptr<TypedText> typedBio[kKaalmStationSlots];   // each service's own bio, live
    std::shared_ptr<std::atomic<int>> theme[kKaalmStationSlots];   // ... and its theme
    std::shared_ptr<TypedNow> typed[kKaalmStationSlots];   // the typed now-playing text and file of each service, live
    std::shared_ptr<ApiSong> api[kKaalmStationSlots];   // what a script says is playing
    std::shared_ptr<WebStreamSource> web[kKaalmStationSlots];   // the web streams of the run in progress
    std::unique_ptr<DataInput> dataIn[kKaalmStationSlots];   // the ports of the data services of the run in progress
    std::shared_ptr<LiveAudioSource> mic;   // the presenter's microphone, when switched on
    bool wantMic = false;
    std::unique_ptr<NowPlayingFeed> feed;   // station A's song information from this computer's player or a Spotify account
    SpotifyLogin login;
    bool loginTaken = true;
    std::string loginMsg;
};


std::string path() { return configDir() + "/kaalm_tx.txt"; }

constexpr ImVec4 kWarn(1.f, 0.55f, 0.4f, 1.f);

bool inputStr(const char* label, std::string& v, size_t maxChars, float width) {
    char b[1100];
    snprintf(b, sizeof b, "%s", v.c_str());
    const char* hash = std::strstr(label, "##");
    const float labelW = ImGui::CalcTextSize(label, hash).x + ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::SetNextItemWidth(std::min(width, std::max(40.f, ImGui::GetContentRegionAvail().x - labelW)));
    if (!ImGui::InputText(label, b, std::min(sizeof b, maxChars + 1))) return false;
    v = b;
    return true;
}

// Keeps the song-information feed in step with the settings; takes a finished Spotify sign-in.
void updateFeed(Panel& P) {
    KaalmTxSettings& k = P.set;
    if (!P.api[0]) P.api[0] = std::make_shared<ApiSong>();
    if (!P.feed) P.feed = std::make_unique<NowPlayingFeed>(P.api[0], configDir() + "/nowplaying");
    if (!P.loginTaken && P.login.state() != 0) {
        P.loginTaken = true;
        if (P.login.state() == 1) { k.spotifyToken = P.login.refreshToken(); k.songInfo = (int)SongInfoSource::Spotify; P.loginMsg.clear(); }
        else P.loginMsg = P.login.why();
    }
    const SongInfoSource src = k.songInfo == 2 && k.spotifyToken.empty() ? SongInfoSource::Off : (SongInfoSource)k.songInfo;
    P.feed->configure(src, k.spotifyClientId, k.spotifyToken);
    const std::string t = P.feed->status().refreshToken;
    if (src == SongInfoSource::Spotify && !t.empty() && t != k.spotifyToken) k.spotifyToken = t;   // Spotify gave a new lasting key: keep it
}

std::string clock(int sec) {
    char b[16];
    std::snprintf(b, sizeof b, "%d:%02d", std::max(0, sec) / 60, std::max(0, sec) % 60);
    return b;
}

void drawSongSource(Panel& P) {
    KaalmTxSettings& k = P.set;
    ImGui::TextUnformatted("Song information of the first service from:");
    ImGui::RadioButton("The song list or the text above##si0", &k.songInfo, 0);
    ImGui::RadioButton("What this computer is playing (Spotify, Music, any player)##si1", &k.songInfo, 1);
    ImGui::RadioButton("My Spotify account (adds what comes next)##si2", &k.songInfo, 2);
    if (k.songInfo == 2) {
        ImGui::Indent();
        if (k.spotifyToken.empty()) {
            inputStr("Client ID##spotify", k.spotifyClientId, 64, 300);
            ImGui::TextDisabled("Once: make a free app at developer.spotify.com (Dashboard, Create app), add this Redirect URI:");
            ImGui::TextDisabled("  %s", spotifyRedirect().c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy##redir")) ImGui::SetClipboardText(spotifyRedirect().c_str());
            ImGui::TextDisabled("tick Web API, save, and paste its Client ID here.");
            if (P.login.running()) {
                ImGui::TextUnformatted("Waiting for you to agree in the browser...");
                ImGui::SameLine();
                if (ImGui::Button("Cancel##spotify")) P.login.cancel();
            } else if (ImGui::Button("Connect Spotify")) {
                std::string why;
                if (P.login.start(k.spotifyClientId, why)) { P.loginTaken = false; P.loginMsg.clear(); } else P.loginMsg = why;
            }
            if (!P.loginMsg.empty()) ImGui::TextColored(kWarn, "%s", P.loginMsg.c_str());
        } else {
            ImGui::TextUnformatted("Spotify is connected.");
            ImGui::SameLine();
            if (ImGui::SmallButton("Disconnect##spotify")) k.spotifyToken.clear();
        }
        ImGui::Unindent();
    }
    if (k.songInfo != 0 && P.feed) {
        const NowPlayingFeed::Status st = P.feed->status();
        if (st.now.found) {
            std::string line = "Now: " + st.now.text();
            if (st.now.durationSec > 0) line += "  (" + clock(st.now.positionSec) + " of " + clock(st.now.durationSec) + ")";
            if (!st.now.playing) line += ", paused";
            ImGui::TextDisabled("%s", line.c_str());
            for (size_t i = 0; i < st.now.next.size() && i < 3; i++) ImGui::TextDisabled("  next: %s", st.now.next[i].c_str());
        } else if (!st.why.empty()) ImGui::TextDisabled("%s", st.why.c_str());
        else ImGui::TextDisabled("Looking...");
    }
}

std::string clock(double sec) {
    if (sec < 0) sec = 0;
    char b[32];
    snprintf(b, sizeof b, "%d:%02d", (int)sec / 60, (int)sec % 60);
    return b;
}

std::string kHzText(double hz) {
    char b[32];
    const double k = hz / 1000;
    if (k >= 10) snprintf(b, sizeof b, "%.0f", k); else snprintf(b, sizeof b, "%.1f", k);
    return b;
}

// The signal that Start sends with these settings
const dect2::kaalm::BroadcastProfile& signalNow(const KaalmTxSettings& k) { return kaalmSignal((dect2::kaalm::ProfileId)k.profile, k.oldSignal, k.protection, k.backupSound); }

// The service's own bit rate, the signal's when it has none
int serviceKbps(const KaalmTxSettings& k, const SlotConfig& sc) { const auto& p = signalNow(k); return sc.kbps && dect2::kaalm::canShareRates(p) ? sc.kbps : p.netKbps; }
bool playsSongs(const Panel& P, const SlotConfig& sc, int i) { return !sc.data && !sc.web && P.src[i] != 1; }
// Mono is no choice under 16 kbit/s (the page hides it): a tick left from a higher rate does not keep an early copy away
bool monoForSkip(const KaalmTxSettings& k, const SlotConfig& sc) { return sc.mono && serviceKbps(k, sc) >= 16; }

// Made again only when a setting it depends on changed, and not while on air
const SendPlan& planNow(const AppState& s, Panel& P) {
    SendPlan& plan = P.plan;
    if (P.ctl.running() && !P.restart && !plan.key.empty()) return plan;
    const KaalmTxSettings& k = P.set;
    const double link = s.settings.link.matchSignal ? 0.0 : s.settings.link.sampleRateHz;
    std::ostringstream o;
    o << k.kind << ' ' << k.stations << ' ' << k.profile << ' ' << k.oldSignal << ' ' << k.protection << ' ' << k.backupSound << ' ' << (P.mic != nullptr) << ' ' << std::lround(link);
    for (int i = 0; i < k.stations && i < kKaalmStationSlots; i++) {
        const SlotConfig& sc = s.settings.kaalmSlots[i];
        o << ' ' << playsSongs(P, sc, i) << ' ' << sc.mono << ' ' << sc.kbps << ' ' << sc.earlyKbps;
    }
    if (o.str() == plan.key) return plan;
    plan.key = o.str();
    static const std::shared_ptr<IAudioSource> songs = std::make_shared<PlaylistSource>(SlotConfig());   // stands for any song list
    KaalmTxConfig c;
    c.kind = (TxKind)k.kind;
    c.profile = (dect2::kaalm::ProfileId)k.profile;
    c.oldSignal = k.oldSignal;
    c.protection = k.protection;
    c.mic = P.mic;
    c.slotB = k.stations > 1;
    bool asked = false;
    for (int i = 0; i < k.stations && i < kKaalmStationSlots; i++) {
        const SlotConfig& sc = s.settings.kaalmSlots[i];
        c.slot[i].kbps = sc.kbps;
        c.slot[i].mono = monoForSkip(k, sc);
        if (!playsSongs(P, sc, i)) continue;
        c.slot[i].source = songs;
        c.slot[i].earlyKbps = sc.earlyKbps;
        asked = asked || sc.earlyKbps;
    }
    c.backupSound = k.backupSound;
    const KaalmTxConfig* early = asked ? &c : nullptr;
    plan.anyLinkRows = kaalmRowsFor(k.stations, k.oldSignal, k.protection, 0, k.backupSound, early);
    plan.rows = link > 0 ? kaalmRowsFor(k.stations, k.oldSignal, k.protection, link, k.backupSound, early) : plan.anyLinkRows;
    plan.levels = kaalmLevelChoices(c.profile, k.oldSignal, k.backupSound, early);
    KaalmTxConfig fitted = c;
    plan.fit = kaalmFitEarlyCopies(fitted);
    return plan;
}

// The signal that goes out, with room for the early copies
const dect2::kaalm::BroadcastProfile& signalSent(const AppState& s, Panel& P) { return kaalmSignal(planNow(s, P).fit.profile, P.set.oldSignal, P.set.protection, P.set.backupSound); }

// "Skip for service A: not in mono." -> "Not in mono."
std::string skipReason(const std::string& refusal) {
    const size_t at = refusal.find(": ");
    std::string t = at == std::string::npos ? refusal : refusal.substr(at + 2);
    if (!t.empty()) t[0] = (char)toupper((unsigned char)t[0]);
    return t.empty() ? "Only a KAAL-M signal can carry it." : t;
}

// "Let listeners skip songs" of service i, below its songs
void drawSkipOption(const AppState& s, Panel& P, SlotConfig& sc, int i, bool run) {
    const KaalmEarlyFit::Station& f = planNow(s, P).fit.station[i];
    const bool refused = f.rates.empty();
    bool on = sc.earlyKbps != 0;
    ImGui::BeginDisabled(run || refused);
    if (ImGui::Checkbox("Let listeners skip songs##early", &on)) sc.earlyKbps = on ? kEarlySameKbps : 0;
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", refused ? skipReason(f.refusal).c_str() : "Sends the next songs early as a second copy. The signal gets wider.");
    if (!on || refused) return;
    const auto text = [&](int kbps) { return kbps == f.own ? std::string("Same quality") : std::to_string(kbps) + " kbit/s"; };
    const float w = 150, gap = 24;   // beside the tick box where there is room
    ImGui::SameLine(0, gap);
    if (ImGui::GetContentRegionAvail().x < w + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize("Early copy").x) ImGui::NewLine();
    ImGui::BeginDisabled(run);
    ImGui::SetNextItemWidth(w);
    if (ImGui::BeginCombo("Early copy##earlykbps", text(f.sent ? f.sent : f.rates.front()).c_str())) {
        for (const int r : f.rates) if (ImGui::Selectable(text(r).c_str(), r == f.sent)) sc.earlyKbps = r == f.own ? kEarlySameKbps : r;
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
}

// Set KAAL_TX_DEBUG=1 to print what Start really configures.
void debugPrint(const KaalmTxConfig& c, const dect2::kaalm::BroadcastProfile& p, int stations) {   // p: with room for the early copies
    if (!getenv("KAAL_TX_DEBUG")) return;
    const auto b = dect2::kaalm::computeBudget(p);
    fprintf(stderr, "[kaal-tx] profile id=%d (%s) slots=%d layers=%d bandwidth=%.0f Hz level=%.2f stations=%d %s signal, protection %d\n", (int)p.id, p.name, p.slots, p.audioLayers, p.channelHz(), c.level, stations, c.oldSignal ? "old" : "new", (int)p.level);
    for (size_t i = 0; i < b.slots.size(); i++)
        fprintf(stderr, "[kaal-tx]   slot %zu: %zu bytes per superframe (%.1f kbit/s), source=%s name='%s' callsign='%s'\n", i, b.slots[i].infoBytes, b.slots[i].netKbps, c.slot[i].source ? "yes" : "silent", c.slot[i].name.c_str(), c.slot[i].callsign.c_str());
}

// The link rate this page sends at: the usual rate that carries the chosen signal when 'Match to signal' is on, else the rate of the SimTX link tab.
double linkRateNow(const AppState& s, Panel& P) {
    const KaalmTxSettings& k = P.set;
    const LinkConfig& l = s.settings.link;
    // KAAL-AM and USB are centred on the carrier, not on the band: the link has to hold twice the farther edge
    const double w = k.kind == (int)TxKind::KaalAm ? 2 * std::max(-kKaalAmDigitalLowEdgeHz, kKaalAmHighEdgeHz)
                   : k.kind == (int)TxKind::Usb ? 2 * kKaalUsbHiHz
                   : k.kind == (int)TxKind::Kaan ? kaan::kChannelHz   // centred on the channel, -6 .. +6 kHz
                   : k.kind == (int)TxKind::KaalHf ? 2 * kKaalHfHiHz
                   : k.kind == (int)TxKind::KaalFm ? 2 * (kKaalFmSideHz + kKaalFmSideWidthHz / 2)   // with both blocks: the link always holds them
                   : signalSent(s, P).widthHz();
    return kaalmLinkRateFor(l.matchSignal, l.sampleRateHz, w);
}

// KAAL-FM: service i (1 C, 2 D) has a block on air when it has something to play: a live input, a web stream or songs
bool fmServiceOn(const AppState& s, const Panel& P, int i) {
    const SlotConfig& sc = s.settings.kaalmSlots[i];
    return !sc.data && (P.src[i] == 1 || sc.web || !sc.tracks.empty());
}

// reads the chosen file when the choice changes and hands it to the transmitter
void updateSendFile(Panel& P) {
    if (P.set.sendFile == P.fileChecked) return;
    P.fileChecked = P.set.sendFile;
    P.fileError.clear();
    KaalmFile f;
    if (!P.set.sendFile.empty()) readSendFile(P.set.sendFile, f, P.fileError);
    P.ctl.setFile(f);
}

// "about 40 s", "about 12 min", "about 1.5 h"
std::string aboutTime(double sec) {
    char t[32];
    if (sec < 90) snprintf(t, sizeof t, "about %d s", (int)(std::ceil(sec / 5) * 5));
    else if (sec < 5400) snprintf(t, sizeof t, "about %d min", (int)std::ceil(sec / 60));
    else snprintf(t, sizeof t, "about %.1f h", sec / 3600);
    return t;
}

// KAAL-HF: what is sent, how fast, and how long a listener needs
void drawHfSettings(Panel& P, KaalmTxSettings& k, bool run) {
    namespace hf = dect2::kaalhf;
    ImGui::TextWrapped("Sends a message and a file again and again in one voice channel (2.7 kHz). Listeners can tune in at any moment. "
                       "Set an ordinary radio to USB on this frequency; this app receives it by itself.");
    ImGui::TextUnformatted("Message");
    char b[1001];
    snprintf(b, sizeof b, "%s", k.hfText.c_str());
    ImGui::PushItemFlag(ImGuiItemFlags_AllowDuplicateId, true);
    if (ImGui::InputTextMultiline("##hftext", b, sizeof b, ImVec2(std::min(520.f, ImGui::GetContentRegionAvail().x), 84))) { k.hfText = b; P.ctl.setHfText(k.hfText); }
    ImGui::PopItemFlag();
    if (ImGui::Button("Choose file...##hf")) { const std::string f = pickDocument(); if (!f.empty()) k.sendFile = f; }
    ImGui::SameLine();
    inputStr("##hfsendfile", k.sendFile, 500, 320);
    if (!k.sendFile.empty()) { ImGui::SameLine(); if (ImGui::Button("Remove##hf")) k.sendFile.clear(); }
    if (!P.fileError.empty()) ImGui::TextColored(kWarn, "%s", P.fileError.c_str());
    else if (k.sendFile.empty()) ImGui::TextDisabled("A document or picture, 48 KB at most.");
    size_t fileBytes = 0;
    if (!k.sendFile.empty() && P.fileError.empty()) {
        static std::string seen; static size_t bytes = 0;   // not asked of the disk on every frame
        if (seen != k.sendFile) { seen = k.sendFile; std::error_code ec; const auto n = std::filesystem::file_size(std::filesystem::u8path(seen), ec); bytes = ec ? 0 : (size_t)n; }
        fileBytes = bytes;
    }
    ImGui::SeparatorText("Speed");
    ImGui::BeginDisabled(run);
    static const char* kNames[4] = {"Very weak (gets through at -11 dB)", "Weak (from -2 dB)", "Normal (a clear signal)", "Fast (a strong signal)"};
    for (int i = 0; i < 4; i++) {
        const hf::Speed sp = (hf::Speed)i;
        auto airTime = [&](size_t bytes, double share) {   // pieces of 20 bytes, 60 more for the names and the check
            const double frames = std::ceil((bytes + 60.0) / hf::kSymbolBytes / hf::symbolsPerFrame(sp));
            return frames * hf::frameSeconds(sp) / share;
        };
        ImGui::RadioButton(kNames[i], &k.hfSpeed, i);
        std::string t;
        if (!k.hfText.empty()) t = "message " + aboutTime(airTime(k.hfText.size(), 1));
        if (fileBytes) t += (t.empty() ? "file " : ", file ") + aboutTime(airTime(fileBytes, k.hfText.empty() ? 1 : 0.75));
        if (!t.empty()) { ImGui::SameLine(330); ImGui::TextDisabled("%s", t.c_str()); }
    }
    ImGui::EndDisabled();
    if (run && P.ctl.hfRounds() > 0) ImGui::Text("Sent in full %.1f times so far.", P.ctl.hfRounds());
}

void startMusic(AppState& s, Panel& P) {
    KaalmTxSettings& k = P.set;
    P.msg.clear();
    const bool hfKind = k.kind == (int)TxKind::KaalHf;   // a message and a file, no songs
    if (!hfKind && P.src[0] == 0 && s.settings.kaalmSlots[0].tracks.empty()) { P.msg = "Add some songs to service A first."; return; }
    KaalmTxConfig c;
    c.kind = (TxKind)k.kind;
    c.profile = (dect2::kaalm::ProfileId)k.profile;
    c.oldSignal = k.oldSignal;
    c.protection = k.protection;
    c.backupSound = k.backupSound;
    const int stations = c.kind == TxKind::KaalM ? k.stations : c.kind == TxKind::KaalFm ? 3 : c.kind == TxKind::KaalHf ? 0 : 1;   // KAAL-AM and USB carry service A only; KAAL-FM A, C, D
    for (int i = 0; i < stations && P.msg.empty(); i++) {
        P.pl[i].reset();
        if (c.kind == TxKind::KaalFm && i > 0 && !fmServiceOn(s, P, i)) continue;   // nothing to play: that block is off
        const SlotConfig sc = s.settings.kaalmSlots[i];
        if (!P.typed[i]) P.typed[i] = std::make_shared<TypedNow>();
        const std::shared_ptr<TypedNow> ty = P.typed[i];
        ty->set(k.npText(i), k.npFile(i));
        if (!P.typedBio[i]) P.typedBio[i] = std::make_shared<TypedText>();
        P.typedBio[i]->set(k.serviceBioSent(i));
        c.slot[i].serviceBioFn = [tb = P.typedBio[i]] { return tb->text(); };
        if (!P.theme[i]) P.theme[i] = std::make_shared<std::atomic<int>>(0);
        *P.theme[i] = k.serviceTheme[i];
        c.slot[i].themeFn = [th = P.theme[i]] { return dect2::kaalm::serviceThemeOf(*th); };
        c.slot[i].name = sc.serviceName;
        c.slot[i].callsign = sc.callsign;
        c.slot[i].mono = sc.mono;
        c.slot[i].kbps = sc.kbps;
        P.dataIn[i].reset();
        P.web[i].reset();
        if (sc.web && !sc.data) {
            if (webAddress(sc.url).empty()) { P.msg = "Web stream: type the address first."; break; }
            auto w = std::make_shared<WebStreamSource>();
            w->start(sc.url);
            P.web[i] = w;
            c.slot[i].source = w;
            c.slot[i].nowPlayingFn = [w, ty] { const std::string t = w->title(); return t.empty() ? ty->text() : cutText(t, 64); };
            if (i == 0) c.nowPlayingFn = c.slot[0].nowPlayingFn;
            continue;
        }
        if (sc.data) {
            auto in = std::make_unique<DataInput>();
            std::string e;
            if (!in->start(sc.dataPort ? sc.dataPort : kDataInPort + i, e)) { P.msg = "Data stream: " + e; break; }
            c.slot[i].data = in->packer();
            P.dataIn[i] = std::move(in);
            if (i == 0) c.nowPlayingFn = nullptr;
            continue;
        }
        if (!P.api[i]) P.api[i] = std::make_shared<ApiSong>();
        const std::shared_ptr<ApiSong> api = P.api[i];
        if (P.src[i] == 1) {
            c.slot[i].guideFn = [api] { return api->schedule(); };
            c.slot[i].nowPlayingFn = [api, ty] { return api->active() ? api->title() : ty->text(); };
            if (i == 0) c.nowPlayingFn = c.slot[0].nowPlayingFn;
            LiveAudioSource& lv = liveInput(i);
            std::string err;
            if (!lv.capturing() && !s.mute && !lv.startCapture(liveInputDevice(i), err)) { P.msg = "Live input: " + err; break; }
            c.slot[i].source = std::shared_ptr<IAudioSource>(&lv, [](IAudioSource*) {});   // the input outlives the run
            continue;
        }
        // every station gets a song list, empty ones too: songs can be added while on air
        if (s.mute && !sc.tracks.empty()) { P.msg = "Sound is switched off (--mute)."; break; }
        auto pl = std::make_shared<PlaylistSource>(sc);
        pl->pull(nullptr, 0);   // opens the first track now: the name and the now-playing text start right
        P.pl[i] = pl;
        c.slot[i].source = pl;
        if (c.kind == TxKind::KaalM && sc.earlyKbps) { c.slot[i].earlyKbps = sc.earlyKbps; c.slot[i].mono = monoForSkip(k, sc); }
        c.slot[i].songFn = [pl, api] { return api->active() ? std::string() : pl->status().cur.path; };
        c.slot[i].songNumberFn = [pl] { return (int)pl->songNumber(); };
        c.slot[i].guideFn = [pl, api] { return api->active() ? api->schedule() : pl->guideSchedule(8); };
        c.slot[i].nameFn = [pl] { const PlaylistStatus st = pl->status(); return serviceNameFor(pl->config(), st.cur.path, st.cur.title); };   // follows the song when 'Use the song title as the station name' is ticked
        const bool titles = k.titlesAsNowPlaying;
        const std::string textFile = k.npFile(i);   // a file change restarts, so it is fixed for the run
        c.slot[i].nowPlayingFn = [pl, api, titles, ty, textFile] {
            if (api->active()) return api->title();
            if (!textFile.empty()) return nowPlayingFromFile(textFile);
            if (!titles) return ty->text();
            const PlaylistStatus st = pl->status();
            return nowPlayingFor(st.cur.path, st.cur.title, st.cur.artist);
        };
        if (i == 0) c.nowPlayingFn = c.slot[0].nowPlayingFn;
    }
    if (k.songInfo != 0 && P.feed) {   // the cover of the player's song goes out as the song's picture
        NowPlayingFeed* f = P.feed.get();
        const auto old = c.slot[0].songFn;
        c.slot[0].songFn = [f, old] { const std::string p = f->coverSong(); return !p.empty() ? p : old ? old() : std::string(); };
    }
    if (hfKind) { c.slot[0].callsign = s.settings.kaalmSlots[0].callsign; c.slot[0].name = k.stationName.empty() ? s.settings.kaalmSlots[0].serviceName : k.stationName; c.hfSpeed = k.hfSpeed; }
    c.slotB = stations > 1;
    c.mic = P.mic;
    kaalmFitEarlyCopies(c);   // as planNow() shows it: an early copy that does not fit is left out; Start makes room for the others
    for (int i = 0; i < stations; i++) if (!c.slot[i].earlyKbps) c.slot[i].mono = s.settings.kaalmSlots[i].mono;
    c.meta.stationName = c.slot[0].name;   // the station name stays the chosen one; only the service table name follows the song
    c.meta.callsign = c.slot[0].callsign;
    c.meta.broadcastName = k.stationName;
    c.meta.nowPlaying = k.nowPlaying;
    c.meta.bio = k.bioSent();
    c.meta.country = k.country;
    c.meta.language = k.language;
    c.level = k.level;
    c.segmentSuperframes = std::max(1, (int)std::lround(kKaalmLiveSegmentSeconds / signalSent(s, P).superframeSeconds()));   // short segments: edits are on air in seconds
    c.sendGuide = k.sendGuide;
    c.imprint = k.imprint;
    c.toWav = k.toWav;
    c.wavPath = k.wavPath;
    c.seconds = k.toWav ? k.wavSeconds : 0;
    c.net = s.settings.link.net();
    c.reconnect = k.reconnect;
    c.sampleRateHz = linkRateNow(s, P);
    debugPrint(c, signalSent(s, P), stations);
    if (P.msg.empty()) P.ctl.setPictures(P.pics.jpegs(), P.pics.owners());   // before the first segment is made
    P.ctl.setStationInfo(k.card().text());
    P.fileChecked.clear();
    updateSendFile(P);
    P.ctl.setBroadcastSound(k.broadcastSound);
    P.ctl.setAmLoudness(P.set.amLoudness);
    P.ctl.setHfText(k.hfText);
    if (!P.msg.empty() || !P.ctl.start(c, P.msg)) for (auto& p : P.pl) p.reset();
    for (int i = 0; i < kKaalmStationSlots; i++) if (P.pl[i]) P.pl[i]->setSent([&P, i] { return P.ctl.songSeconds(i); });   // the screen and the buttons go by what is sent, not by what is prepared
}

// the page's state, loaded on first use
Panel& panel(AppState& s) {
    static Panel P;
    KaalmTxSettings& k = P.set;
    if (!P.loaded) {
        P.loaded = true;
        std::ifstream f(path());
        if (f) { std::ostringstream b; b << f.rdbuf(); k = KaalmTxSettings::parse(b.str()); }
        else k.sanitize();   // the default profile becomes a variant of the table
        P.saved = k.text();
        for (int i = 0; i < 2; i++)   // a single file chosen before the song lists existed becomes a one-song list
            if (!k.slot[i].file.empty() && s.settings.kaalmSlots[i].tracks.empty()) { s.settings.kaalmSlots[i].tracks.push_back(k.slot[i].file); k.slot[i].file.clear(); }
    }
    return P;
}

void saveTxSettings(Panel& P) {
    P.set.sanitize();
    const std::string now = P.set.text();
    if (now != P.saved) {
        dect2::SaveStream(path()) << now;
        P.saved = now;
    }
}

// hands edits to the running broadcast
void applyLive(AppState& s, Panel& P) {
    if (!P.ctl.running()) return;
    const KaalmTxSettings& k = P.set;
    P.ctl.setAmLoudness(k.amLoudness);
    for (int i = 0; i < kKaalmStationSlots; i++) if (P.typed[i]) P.typed[i]->set(k.npText(i), k.npFile(i));
    for (int i = 0; i < kKaalmStationSlots; i++) if (P.typedBio[i]) P.typedBio[i]->set(k.serviceBioSent(i));   // a service's own bio: on air at once
    for (int i = 0; i < kKaalmStationSlots; i++) if (P.theme[i]) *P.theme[i] = k.serviceTheme[i];
    KaalmLiveText t;
    for (int i = 0; i < kKaalmStationSlots; i++) {
        const SlotConfig& sc = s.settings.kaalmSlots[i];
        t.name[i] = sc.serviceName;
        t.callsign[i] = sc.callsign;
        t.mono[i] = sc.mono;
        if (!P.pl[i]) continue;
        const SlotConfig had = P.pl[i]->config();
        SlotConfig want = sc;
        want.sanitize();
        if (want.tracks != had.tracks || want.serviceName != had.serviceName || want.callsign != had.callsign || want.useFileName != had.useFileName ||
            want.shuffle != had.shuffle || want.repeat != had.repeat) P.pl[i]->update(want);
    }
    t.meta.stationName = t.name[0];
    t.meta.callsign = t.callsign[0];
    t.meta.broadcastName = k.stationName;
    t.meta.nowPlaying = k.nowPlaying;
    t.meta.bio = k.bioSent();
    t.meta.country = k.country;
    t.meta.language = k.language;
    P.ctl.setText(t);
}

std::string fileName(const std::string& path) {
    const size_t cut = path.find_last_of("/\\");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

std::vector<std::string> imagesIn(const std::string& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dect2::u8file(dir), ec), end; !ec && it != end; it.increment(ec)) {
        const std::u8string n = it->path().filename().u8string();
        const std::string name(n.begin(), n.end());
        std::string e = name.size() > 4 ? name.substr(name.rfind('.') + 1) : "";
        for (char& c : e) c = (char)std::tolower((unsigned char)c);
        if (e == "jpg" || e == "jpeg" || e == "png" || e == "bmp" || e == "gif") out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

void runRemote(AppState& s, Panel& P, const RemoteCommand& c) {
    KaalmTxSettings& k = P.set;
    const bool run = P.ctl.running();
    const int i = c.station >= 0 && c.station < kKaalmStationSlots ? c.station : 0;
    SlotConfig& sc = s.settings.kaalmSlots[i];
    const int n = (int)sc.tracks.size();
    const bool has = c.song >= 0 && c.song < n;
    const bool on = c.value == "1";
    const std::string& dir = s.settings.remoteFolder;
    if (c.action == "start") { if (!run) { startMusic(s, P); } }
    else if (c.action == "stop") { P.restart = false; P.ctl.stopAsync(); }
    else if (c.action == "next") { if (run && P.pl[i]) P.pl[i]->skip(); }
    else if (c.action == "previous") { if (run && P.pl[i]) P.pl[i]->previous(); }
    else if (c.action == "nowplaying") {
        if (!P.api[i]) P.api[i] = std::make_shared<ApiSong>();
        P.api[i]->set(c.value.substr(0, 120), c.duration, c.elapsed, c.next);
    }
    else if (c.action == "restart") { if (run) { P.restart = true; P.ctl.stopAsync(); } else startMusic(s, P); }
    else if (c.action == "web" || c.action == "datamode" || c.action == "dataport") {
        // a change of where a service gets its content from: it takes a restart
        if (c.action == "web") { sc.web = !c.value.empty(); if (sc.web) { sc.url = c.value; sc.data = false; } }
        else if (c.action == "datamode") { sc.data = on; if (on) sc.web = false; }
        else sc.dataPort = atoi(c.value.c_str());
        if (run) { P.restart = true; P.ctl.stopAsync(); }
    }
    else if (c.action == "senddata") { if (run && P.dataIn[i]) P.dataIn[i]->packer()->push((const uint8_t*)c.value.data(), c.value.size()); }
    else if (c.action == "clear") sc.tracks.clear();
    else if (c.action == "name") sc.serviceName = c.value;
    else if (c.action == "callsign") sc.callsign = c.value;
    else if (c.action == "mono") sc.mono = on;
    else if (c.action == "follow") sc.useFileName = on;
    else if (c.action == "shuffle") sc.shuffle = on;
    else if (c.action == "repeat") sc.repeat = c.value == "1" ? RepeatMode::One : c.value == "2" ? RepeatMode::Once : RepeatMode::List;
    else if (c.action == "remove" && has) sc.tracks.erase(sc.tracks.begin() + c.song);
    else if (c.action == "up" && has && c.song > 0) std::swap(sc.tracks[(size_t)c.song], sc.tracks[(size_t)c.song - 1]);
    else if (c.action == "down" && has && c.song + 1 < n) std::swap(sc.tracks[(size_t)c.song], sc.tracks[(size_t)c.song + 1]);
    else if ((c.action == "add" || c.action == "picadd") && !dir.empty()) {
        // only a file that is really in the chosen folder
        if (c.action == "add") {
            for (const std::string& f : listAudioFolder(dir)) if (fileName(f) == c.value) { sc.tracks.push_back(f); break; }
        } else {
            for (const std::string& f : imagesIn(dir)) if (f == c.value) {
                std::string err;
                if (P.pics.add(dir + "/" + f, err)) P.ctl.setPictures(P.pics.jpegs(), P.pics.owners()); else P.msg = err;
                break;
            }
        }
    } else if (c.action == "picremove" && c.song >= 0 && c.song < (int)P.pics.items.size()) {
        P.pics.remove(c.song);
        P.ctl.setPictures(P.pics.jpegs(), P.pics.owners());
    } else if (c.action == "set") {
        const int num = atoi(c.value.c_str());
        LinkConfig& l = s.settings.link;
        bool needsRestart = true;
        if (c.key == "stations") { k.stations = std::max(1, std::min(kKaalmMaxUiStations, num)); k.profile = (int)kaalmWithStations(k.profile, k.stations); }
        else if (c.key == "bitrate") {
            for (const KaalmRow& r : kaalmRows(k.stations, kaalmStrongSide(k.protection))) if (r.kbps == num) k.profile = (int)r.id;
        } else if (c.key == "profile") { for (const bool strong : {true, false}) for (const KaalmRow& r : kaalmRows(k.stations, strong)) if ((int)r.id == num) k.profile = num; }
        else if (c.key == "strong") kaalmPickLevel(k.profile, k.protection, k.stations, on ? 2 : 4);
        else if (c.key == "protection") kaalmPickLevel(k.profile, k.protection, k.stations, num);
        else if (c.key == "backupsound") k.backupSound = on;
        else if (c.key == "oldsignal") k.oldSignal = on;
        else if (c.key == "level") k.level = (float)atof(c.value.c_str());
        else if (c.key == "guide") k.sendGuide = on;
        else if (c.key == "imprint") k.imprint = c.value;
        else if (c.key == "titles") k.titlesAsNowPlaying = on;
        else if (c.key == "host") l.host = c.value;
        else if (c.key == "port") l.port = num;
        else if (c.key == "linkrate") { l.sampleRateHz = atof(c.value.c_str()); l.matchSignal = false; }
        else if (c.key == "match") l.matchSignal = on;
        else {
            needsRestart = false;
            if (c.key == "stationname") k.stationName = c.value;
            else if (c.key == "website") k.website = c.value;
            else if (c.key == "email") k.email = c.value;
            else if (c.key == "social") k.social = c.value;
            else if (c.key == "weather") k.weather = c.value;
            else if (c.key == "position") k.position = c.value;
            else if (c.key == "schedule") k.schedule = c.value;
            else if (c.key == "nowplaying") k.npText(i) = c.value;   // service= picks the service, 1 when absent
            else if (c.key == "nowplayingfile") {   // only a plain file name inside the music folder, or empty
                if (c.value.empty()) k.npFile(i).clear();
                else if (!dir.empty() && c.value.find_first_of("/\\") == std::string::npos && c.value != "..") k.npFile(i) = dir + "/" + c.value;
                needsRestart = true;
            }
            else if (c.key == "bio") k.bio = c.value;
            else if (c.key == "servicebio") k.serviceBio[i] = c.value;   // service= picks the service, 1 when absent
            else if (c.key == "country") k.country = c.value;
            else if (c.key == "language") k.language = c.value;
        }
        if (needsRestart && run) { P.restart = true; P.ctl.stopAsync(); }
    }
    s.settings.sanitize();
    k.sanitize();
}

RemoteState remoteState(AppState& s, Panel& P, uint64_t uploads) {
    const KaalmTxSettings& k = P.set;
    RemoteState r;
    r.onAir = P.ctl.running() || P.restart;
    r.message = r.onAir ? "" : P.msg;
    for (int i = 0; i < k.stations && i < kKaalmStationSlots; i++) {
        const SlotConfig& sc = s.settings.kaalmSlots[i];
        RemoteStation t;
        t.name = sc.serviceName; t.callsign = sc.callsign; t.mono = sc.mono; t.follow = sc.useFileName; t.shuffle = sc.shuffle; t.repeat = (int)sc.repeat;
        for (const std::string& f : sc.tracks) t.songs.push_back(fileStem(f));
        if (P.ctl.running() && P.pl[i]) { const PlaylistStatus st = P.pl[i]->onAir(); t.playing = st.cur.index; t.next = nextSongText(st); }
        t.source = sc.data ? "data" : sc.web ? "web" : "songs";
        t.url = sc.url;
        t.dataPort = sc.data ? (sc.dataPort ? sc.dataPort : kDataInPort + i) : 0;
        if (P.ctl.running() && sc.web && P.web[i]) t.status = P.web[i]->status();
        if (P.ctl.running() && sc.data && P.dataIn[i]) t.status = std::to_string(P.dataIn[i]->packer()->sentBytes()) + " bytes sent";
        r.stations.push_back(std::move(t));
    }
    if (!s.settings.remoteFolder.empty()) {   // the folder is read again after 10 s, not on every remote state (twice a second, on the window thread)
        static std::string dir;
        static std::vector<std::string> folder, images;
        static double at = -100;
        static uint64_t seenUploads = 0;
        const double now = ImGui::GetTime();
        if (dir != s.settings.remoteFolder || now - at >= 10.0 || uploads != seenUploads) {
            dir = s.settings.remoteFolder; at = now; seenUploads = uploads;
            folder.clear();
            for (const std::string& f : listAudioFolder(dir)) folder.push_back(fileName(f));
            images = imagesIn(dir);
        }
        r.folder = folder;
        r.images = images;
    }
    for (const auto& p : P.pics.items) r.pictures.push_back(fileName(p.source));
    const auto id = (dect2::kaalm::ProfileId)k.profile;
    for (const KaalmRow& row : planNow(s, P).anyLinkRows) r.rates.push_back({(int)row.id, row.text});
    for (const KaalmLevelChoice& l : planNow(s, P).levels) r.protections.push_back({l.protection, l.text});
    char level[16];
    snprintf(level, sizeof level, "%.2f", k.level);
    const LinkConfig& l = s.settings.link;
    auto flag = [](bool b) { return std::string(b ? "1" : "0"); };
    r.values = {{"stations", std::to_string(k.stations)}, {"profile", std::to_string(k.profile)}, {"strong", flag(kaalmStrongSide(k.protection))}, {"protection", std::to_string(kaalmLevelSent(id, k.oldSignal, k.protection))}, {"oldsignal", flag(k.oldSignal)}, {"backupsound", flag(k.backupSound && kaalmBackupOffered(id, k.oldSignal, k.protection))}, {"level", level},
                {"guide", flag(k.sendGuide)}, {"imprint", k.imprint}, {"titles", flag(k.titlesAsNowPlaying)}, {"stationname", k.stationName}, {"website", k.website}, {"email", k.email}, {"social", k.social}, {"weather", k.weather}, {"position", k.position}, {"schedule", k.schedule}, {"nowplaying", k.nowPlaying}, {"bio", k.bio}, {"servicebio", k.serviceBio[0]}, {"country", k.country},
                {"language", k.language}, {"nowplayingfile", k.nowPlayingFile}, {"host", l.host}, {"port", std::to_string(l.port)}, {"match", flag(l.matchSignal)},
                {"linkrate", std::to_string((long)linkRateNow(s, P))}};
    for (int i = 1; i < 8; i++) {   // services 2 to 8: nowplaying2.., nowplayingfile2.. (set them with /api/set?service=N&nowplaying=...)
        r.values.push_back({"nowplaying" + std::to_string(i + 1), k.npText(i)});
        r.values.push_back({"nowplayingfile" + std::to_string(i + 1), k.npFile(i)});
        r.values.push_back({"servicebio" + std::to_string(i + 1), k.serviceBio[i]});
    }
    return r;
}

RemoteServer& remoteServer() {
    static RemoteServer r;
    return r;
}
std::string gRemoteError;

}  // namespace

void remoteTick(AppState& s) {
    {   // every frame, whichever tab is open: a web stream of a run that ended stops downloading (it went on until the next start)
        Panel& P = panel(s);
        if (!P.ctl.running() && !P.restart) for (auto& w : P.web) if (w) w->requestStop();
    }
    Settings& g = s.settings;
    RemoteServer& srv = remoteServer();
    static int triedPort = 0;
    if (!g.remoteOn) {
        if (srv.running()) srv.stop();
        triedPort = 0;
        gRemoteError.clear();
        return;
    }
    if (g.remoteKey.empty()) g.remoteKey = newRemotePassword();
    if (triedPort != g.remotePort) {
        triedPort = g.remotePort;
        gRemoteError.clear();
        if (!srv.start(g.remotePort, g.remoteKey, gRemoteError)) return;
    }
    if (!srv.running()) return;
    Panel& P = panel(s);
    const auto commands = srv.takeCommands();
    for (const RemoteCommand& c : commands) runRemote(s, P, c);
    if (P.restart && !P.ctl.running()) { P.restart = false; startMusic(s, P); }
    if (!commands.empty()) { P.set.sanitize(); P.ctl.setStationInfo(P.set.card().text()); applyLive(s, P); saveTxSettings(P); }
    if (P.ctl.running() || P.restart) s.live = true;
    static auto last = std::chrono::steady_clock::time_point();
    const auto now = std::chrono::steady_clock::now();
    if (commands.empty() && now - last < std::chrono::milliseconds(500)) return;
    last = now;
    srv.setFolder(g.remoteFolder);
    srv.publish(remoteState(s, P, srv.uploads()));
}

void drawRemoteSettings(AppState& s) {
    Settings& g = s.settings;
    ImGui::Checkbox("Remote control from a web browser", &g.remoteOn);
    if (!g.remoteOn) return;
    ImGui::Indent();
    if (!gRemoteError.empty()) ImGui::TextColored(kWarn, "%s", gRemoteError.c_str());
    static const std::string address = localAddress();
    ImGui::Text("Open  http://%s:%d  on another device on your network", address.c_str(), g.remotePort);
    ImGui::Text("Password:  %s", g.remoteKey.c_str());
    ImGui::SameLine(); if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(g.remoteKey.c_str());
    ImGui::SameLine(); if (ImGui::SmallButton("New password")) { g.remoteKey = newRemotePassword(); remoteServer().stop(); g.remoteOn = true; std::string e; if (!remoteServer().start(g.remotePort, g.remoteKey, e)) gRemoteError = e; }
    if (ImGui::Button("Audio folder...")) { const std::string d = pickFolder(); if (!d.empty()) g.remoteFolder = d; }
    ImGui::SameLine();
    if (g.remoteFolder.empty()) ImGui::TextDisabled("none chosen: songs cannot be added or uploaded remotely");
    else ImGui::TextDisabled("%s", g.remoteFolder.c_str());
    ImGui::TextDisabled("Anyone with the password has full control of the broadcast. The connection is not encrypted: use it on your own network.");
    ImGui::Unindent();
}

void drawLinkSettings(AppState& s);   // ui.cpp

void drawKaalmTx(AppState& s) {
    KAAL_PERF("tx panel (all)");
    Panel& P = panel(s);
    KaalmTxSettings& k = P.set;
    updateFeed(P);
    static bool perfStarted = false;
    if (!perfStarted && perf::on() && getenv("KAAL_PERF_TX")) { perfStarted = true; P.src[0] = 1; startMusic(s, P); }   // developer: KAAL_PERF=1 KAAL_PERF_TX=1 starts the broadcast (live input, silent with --mute) at once
    const bool run = P.ctl.running();
    if (run) s.live = true;   // the level meter, the song clock and the status move by themselves
    auto live = [&](int i) { return run && P.pl[i]; };
    auto liveStatus = [&](int i) { PlaylistStatus st; if (live(i)) st = P.pl[i]->onAir(); return st; };
    for (int i = 0; i < kKaalmStationSlots; i++) {
        SlotConfig& sc = s.settings.kaalmSlots[i];
        if (live(i)) { const PlaylistStatus st = liveStatus(i); sc.nowPlaying = nowPlayingFor(st.cur.path, st.cur.title, st.cur.artist); } else sc.nowPlaying.clear();
    }

    // Four tabs, one job each, in the order a station is set up: what to play, who you are, the extras, how it is sent. One tab at a time keeps the
    // page calm (all three columns at once was too much); Start / Stop and the status stay in reach below the tabs.
    const float barH = 108.f;
    static bool askedRadio = false;
    const bool linkOk = k.toWav || linkTestState() == 1;
    auto tab = [&](const char* label, int id, const char* intro) {
        ImGuiTabItemFlags f = 0;
        if (askedRadio && id == 3) f |= ImGuiTabItemFlags_SetSelected;
        if (!ImGui::BeginTabItem(label, nullptr, f)) return false;
        ImGui::BeginChild("##tabbody", ImVec2(0, std::max(160.f, ImGui::GetContentRegionAvail().y - barH)), false);
        ImGui::PushTextWrapPos(std::min(ImGui::GetContentRegionAvail().x, 760.f));
        ImGui::TextDisabled("%s", intro);
        ImGui::Spacing();
        return true;
    };
    auto endTab = [&] { ImGui::PopTextWrapPos(); ImGui::EndChild(); ImGui::EndTabItem(); };
    char musicLabel[48], signalLabel[48];
    {
        const int n = k.kind == (int)TxKind::KaalFm ? 3 : k.kind == (int)TxKind::KaalM ? k.stations : 1;
        snprintf(musicLabel, sizeof musicLabel, n > 1 ? "Music (%d services)###tmusic" : "Music###tmusic", n);
        const char* kind = k.kind == (int)TxKind::KaalAm ? "KAAL-AM" : k.kind == (int)TxKind::Usb ? "USB" : k.kind == (int)TxKind::Kaan ? "KAAN" : k.kind == (int)TxKind::KaalHf ? "KAAL-HF" : k.kind == (int)TxKind::KaalFm ? "KAAL-FM" : "KAAL-M";
        snprintf(signalLabel, sizeof signalLabel, "Signal: %s%s###tsignal", kind, linkOk ? "" : " (!)");
    }
    ImGui::BeginTabBar("##txtabs");
    const bool hfOnly = k.kind == (int)TxKind::KaalHf;   // messages and files: no songs, services or pictures
    if (hfOnly && tab("Message and file###thf", 0, "What is sent, and how fast.")) { drawHfSettings(P, k, run); endTab(); }
    if (!hfOnly && tab(musicLabel, 0, "What each service plays: songs, a live input, a web stream or data.")) {
            ImGui::BeginDisabled(run);
        ImGui::SetNextItemWidth(120);
        const bool fmKind = k.kind == (int)TxKind::KaalFm;
        if (fmKind) ImGui::TextDisabled("KAAL-FM: service 1 is the FM station, 2 and 3 the stations beside it");
        else if (ImGui::InputInt("Services", &k.stations, 1, 1)) { k.stations = std::max(1, std::min(kKaalmMaxUiStations, k.stations)); k.profile = (int)kaalmWithStations(k.profile, k.stations); k.sanitize(); }
        if (!fmKind) { ImGui::SameLine(); ImGui::TextDisabled("1 to %d, each with its own name, songs and callsign", kKaalmMaxUiStations); }
            ImGui::EndDisabled();
        const int shown = fmKind ? 3 : k.stations;
        const bool many = shown > 1;   // one small tab per service: the others' songs are out of the way
        if (many) { ImGui::Spacing(); ImGui::BeginTabBar("##services"); }
        struct EndItem { bool on; ~EndItem() { if (on) ImGui::EndTabItem(); } };
        for (int i = 0; i < shown; i++) {
            char head[80];
            const std::string& nm = s.settings.kaalmSlots[i].serviceName;
            if (many && nm.empty()) snprintf(head, sizeof head, "Service %d###svc%d", i + 1, i);
            else if (many) snprintf(head, sizeof head, "%d: %s###svc%d", i + 1, nm.c_str(), i);
            else snprintf(head, sizeof head, "Service %d", i + 1);
            if (many && !ImGui::BeginTabItem(head)) continue;
            EndItem endItem{many};
            ImGui::PushID(100 + i);
            ImGui::Spacing();
            if (!many) ImGui::SeparatorText(head);
            drawStationFields(s.settings.kaalmSlots[i], 2 + i);   // names and songs can be edited while on air
            {   // this service's own now-playing text and text file (service 1 is the first)
                inputStr("Now-playing text", k.npText(i), 64, 420);
                ImGui::BeginDisabled(run);
                if (ImGui::Button("Now-playing file...##npfile")) { const std::string f = pickDocument(); if (!f.empty()) k.npFile(i) = f; }
                ImGui::SameLine();
                inputStr("##npfilepath", k.npFile(i), 500, 320);
                if (!k.npFile(i).empty()) {
                    ImGui::SameLine();
                    if (ImGui::Button("Remove##npfile")) k.npFile(i).clear();
                    static std::string npPath[8], line[8];   // read once a second, not opened on every frame (a network folder stalled the window)
                    static double npAt[8] = {-10, -10, -10, -10, -10, -10, -10, -10};
                    if (npPath[i] != k.npFile(i) || ImGui::GetTime() - npAt[i] >= 1.0) { npPath[i] = k.npFile(i); npAt[i] = ImGui::GetTime(); line[i] = nowPlayingFromFile(npPath[i]); }
                    ImGui::TextDisabled("%s%s", line[i].empty() ? "The file is empty or cannot be read." : "Now: ", line[i].c_str());
                }
                ImGui::EndDisabled();
            }
            {   // this service's own bio (the station's is on the Station tab); changes while on air
                char b[1100];
                snprintf(b, sizeof b, "%s", k.serviceBio[i].c_str());
                ImGui::TextUnformatted("About this service");
                ImGui::PushItemFlag(ImGuiItemFlags_AllowDuplicateId, true);
                if (ImGui::InputTextMultiline("##svcbio", b, 1001, ImVec2(std::min(420.f, ImGui::GetContentRegionAvail().x), 56))) k.serviceBio[i] = b;
                ImGui::PopItemFlag();
                if (k.serviceBio[i].size() > kKaalmBioCarried)
                    ImGui::TextColored(kWarn, "Only the first %zu of %zu characters are sent.", kKaalmBioCarried, k.serviceBio[i].size());
                static const char* kThemes[] = {"None", "Christmas"};
                ImGui::SetNextItemWidth(190);
                ImGui::Combo("Theme", &k.serviceTheme[i], kThemes, 2);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Christmas: whoever listens to this service sees falling snow and a string of lights. It can be changed while on air.");
            }
            {
                const auto& pr = signalNow(k);
                int& own = s.settings.kaalmSlots[i].kbps;
                if (dect2::kaalm::canShareRates(pr)) {
                    ImGui::PushID(i);
                    ImGui::BeginDisabled(run);
                    char now[40];
                    if (own) snprintf(now, sizeof now, "%d kbit/s", own);
                    else snprintf(now, sizeof now, "%d kbit/s (normal)", pr.netKbps);
                    ImGui::SetNextItemWidth(190);
                    if (ImGui::BeginCombo("Bit rate", now)) {
                        if (ImGui::Selectable("Normal", own == 0)) own = 0;
                        for (const int r : {256, 192, 128, 72, 32, 24, 16, 8, 4, 2, 1}) {
                            char t[24];
                            snprintf(t, sizeof t, "%d kbit/s", r);
                            if (ImGui::Selectable(t, own == r)) own = r;
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::EndDisabled();
                    ImGui::PopID();
                    std::vector<int> rates;
                    int used = 0;
                    for (int j = 0; j < pr.slots; j++) {
                        const int r = s.settings.kaalmSlots[j].kbps ? s.settings.kaalmSlots[j].kbps : pr.netKbps;
                        rates.push_back(r);
                        used += r;
                    }
                    int room = pr.netKbps * pr.slots;
                    ImGui::SameLine();
                    if (dect2::kaalm::ratesFit(pr, rates)) {
                        const SendPlan& plan = planNow(s, P);
                        const auto& out = signalSent(s, P);
                        if (out.slots > pr.slots) { used = std::accumulate(plan.fit.all.begin(), plan.fit.all.end(), 0); room = out.netKbps * out.slots; }   // with the early copies
                        ImGui::TextDisabled("All services: %d of %d kbit/s used", used, room);
                    }
                    else {
                        ImGui::TextColored(kWarn, "%d kbit/s do not fit in %d. Lower a service, or all go out at %d.", used, room, pr.netKbps);
                        // the narrowest signal for this many services that holds the chosen rates
                        const dect2::kaalm::BroadcastProfile* bigger = nullptr;
                        for (const auto id : dect2::kaalm::profileList(pr.slots)) {
                            const auto& o = kaalmSignal(id, k.oldSignal, k.protection);
                            if (o.variant == pr.variant && dect2::kaalm::ratesFit(o, rates) && (!bigger || o.widthHz() < bigger->widthHz())) bigger = &o;
                        }
                        if (bigger && !run) {
                            char t[64];
                            snprintf(t, sizeof t, "Use a wider signal (%.0f kHz)", bigger->widthHz() / 1000);
                            if (ImGui::Button(t)) {
                                for (int j = 0; j < pr.slots; j++) s.settings.kaalmSlots[j].kbps = rates[(size_t)j];   // every service keeps its rate
                                k.profile = (int)bigger->id;
                                k.sanitize();
                            }
                        }
                    }
                }
                const int kbpsNow = serviceKbps(k, s.settings.kaalmSlots[i]);
                if (kbpsNow >= 16) {
                    ImGui::BeginDisabled(planNow(s, P).fit.station[i].sent > 0);
                    ImGui::Checkbox("Mono (clearer sound at low bitrates)", &s.settings.kaalmSlots[i].mono);
                    ImGui::EndDisabled();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && planNow(s, P).fit.station[i].sent > 0) ImGui::SetTooltip("Not while listeners can skip songs.");
                } else ImGui::TextDisabled("Mono (this bitrate is always mono)");
            }
            ImGui::PushID(i);
            SlotConfig& slotCfg = s.settings.kaalmSlots[i];
            ImGui::BeginDisabled(run);
            ImGui::Checkbox("Data stream instead of sound", &slotCfg.data);
            ImGui::EndDisabled();
            if (slotCfg.data) {
                int port = slotCfg.dataPort ? slotCfg.dataPort : kDataInPort + i;
                ImGui::BeginDisabled(run);
                ImGui::SetNextItemWidth(120);
                if (ImGui::InputInt("Port", &port, 0, 0)) slotCfg.dataPort = port > 0 && port < 65536 ? port : 0;
                ImGui::EndDisabled();
                ImGui::TextWrapped("Send UDP packets or open a TCP connection to 127.0.0.1 port %d. Listeners get it on port %d.", port, kDataOutPort + i);
                if (P.dataIn[i] && run) {
                    const auto pk = P.dataIn[i]->packer();
                    ImGui::TextDisabled("Sent %llu bytes, %zu waiting%s", (unsigned long long)pk->sentBytes(), pk->queuedBytes(), pk->droppedMessages() ? " (some dropped: too fast for this bitrate)" : "");
                }
                ImGui::PopID();
                ImGui::PopID();
                continue;
            }
            ImGui::BeginDisabled(run);
            ImGui::Checkbox("Web stream instead of songs", &slotCfg.web);
            ImGui::EndDisabled();
            if (slotCfg.web) {
                ImGui::BeginDisabled(run);
                inputStr("Address##web", slotCfg.url, 1000, 320);
                ImGui::EndDisabled();
                if (P.web[i] && run) {
                    ImGui::TextDisabled("%s", P.web[i]->status().c_str());
                    const std::string t = P.web[i]->title();
                    if (!t.empty()) ImGui::TextDisabled("Now: %s", t.c_str());
                } else ImGui::TextDisabled("Icecast, SHOUTcast or a sound file on the web (MP3, Ogg, FLAC).");
                ImGui::PopID();
                ImGui::PopID();
                continue;
            }
            {
                ImGui::BeginDisabled(run);
                bool liveOn = P.src[i] == 1;
                if (ImGui::Checkbox("Live input instead of songs", &liveOn) && !liveOn) stopLiveInput(i);   // back to songs: the input is closed
                P.src[i] = liveOn ? 1 : 0;
                ImGui::EndDisabled();
            }
            if (P.src[i] == 1) {
                drawLiveInput(s, i);
            } else {
                const PlaylistStatus st = liveStatus(i);
                drawSongs(s.settings.kaalmSlots[i], 2 + i, live(i) ? &st : nullptr, false, k.stations > 1 ? 5.f : 10.f);
                drawSkipOption(s, P, s.settings.kaalmSlots[i], i, run);
            }
            ImGui::PopID();
            ImGui::PopID();
        }
        if (many) ImGui::EndTabBar();
        endTab();
    }
    if (tab("Station###tstation", 1, "Who you are and what is playing: listeners see this on their screen.")) {
            inputStr("Station name", k.stationName, 32, 420);
    {
        char b[1100];
        snprintf(b, sizeof b, "%s", k.bio.c_str());
        ImGui::TextUnformatted("About the station");
        ImGui::SameLine(); ImGui::TextDisabled("Web addresses become links");
        ImGui::PushItemFlag(ImGuiItemFlags_AllowDuplicateId, true);   // the multiline box registers its id twice (frame and child)
        if (ImGui::InputTextMultiline("##txbio", b, 1001, ImVec2(std::min(420.f, ImGui::GetContentRegionAvail().x), 56))) k.bio = b;
        ImGui::PopItemFlag();
        if (k.bio.size() > kKaalmBioCarried)
            ImGui::TextColored(kWarn, "Only the first %zu of %zu characters are sent.", kKaalmBioCarried, k.bio.size());
    }
            inputStr("Country (2 letters)", k.country, 2, 40);
            ImGui::SameLine(0, 24);
            inputStr("Language (2 letters)", k.language, 2, 40);
            ImGui::SeparatorText("Song information");
            ImGui::Checkbox("Service name follows the song title", &s.settings.kaalmSlots[0].useFileName);
            ImGui::BeginDisabled(run);
            drawGuideOptions(k.sendGuide);
            ImGui::BeginDisabled(P.ctl.running());
            inputStr("Waterfall text##imprint", k.imprint, dect2::kaalm::kImprintMaxChars, 160);
            ImGui::EndDisabled();
            ImGui::TextDisabled("Shows on anyone's waterfall. Leave empty for none. Signals under 9 kHz wide are too narrow for it.");
            ImGui::Checkbox("Use song titles as the now-playing text", &k.titlesAsNowPlaying);
            ImGui::EndDisabled();
            ImGui::TextDisabled("The now-playing text and file of each service are on its tab, under Services.");
            drawSongSource(P);
        endTab();
    }
    if (!hfOnly && tab("Pictures and more###textras", 2, "Optional: pictures, links, weather, the show schedule and a file for listeners.")) {
            ImGui::SeparatorText("Pictures");
            ImGui::TextDisabled("Album covers and .lrc lyrics next to your songs are sent by themselves.");
            if (drawPictureEditor(P.pics, s.backend, 2000, k.stations)) P.ctl.setPictures(P.pics.jpegs(), P.pics.owners());   // takes effect at the next segment, also while sending
            ImGui::SeparatorText("Schedule, links, weather and location");
        inputStr("Website", k.website, 100, 420);
        inputStr("Email", k.email, 100, 420);
        inputStr("Social media", k.social, 100, 420);
        inputStr("Weather", k.weather, 200, 420);
        inputStr("Transmitter position", k.position, 40, 220);
        ImGui::TextDisabled("Position is latitude, longitude");
        if (!k.position.empty() && !k.card().hasPosition) ImGui::TextColored(kWarn, "Write it like 25.2048, 55.2708");
        ImGui::TextUnformatted("Show schedule, one per line: 07:00 Morning Show");
        char b[1600];
        snprintf(b, sizeof b, "%s", k.schedule.c_str());
        ImGui::PushItemFlag(ImGuiItemFlags_AllowDuplicateId, true);   // the multiline box registers its id twice (frame and child)
        if (ImGui::InputTextMultiline("##txschedule", b, sizeof b, ImVec2(std::min(420.f, ImGui::GetContentRegionAvail().x), 90))) k.schedule = b;
        ImGui::PopItemFlag();
                ImGui::SeparatorText("Send a file");
            if (ImGui::Button("Choose file...")) { const std::string f = pickDocument(); if (!f.empty()) k.sendFile = f; }
            ImGui::SameLine();
            inputStr("##sendfile", k.sendFile, 500, 320);   // typing the path works everywhere
            if (!k.sendFile.empty()) {
                ImGui::SameLine();
                if (ImGui::Button("Remove")) k.sendFile.clear();
                if (!P.fileError.empty()) ImGui::TextColored(kWarn, "%s", P.fileError.c_str());
                else ImGui::TextDisabled("Listeners can save it from Station info. It takes a minute or two to arrive.");
            } else ImGui::TextDisabled("A small document, such as the programme as a PDF (48 KB at most).");
        endTab();
    }
    if (tab(signalLabel, 3, "How it is sent: the kind of signal, its quality and the connection to SimTX.")) {
    // A. The rate list (the width-variant table for this number of stations; every row stays visible, a row over the width cap is greyed with its reason)
    // What is sent: KAAL-M (digital), or KAAL-AM / USB, which any radio plays
    ImGui::SeparatorText("Signal");
    {
        ImGui::BeginDisabled(run);
        ImGui::RadioButton("KAAL-M (digital, best quality, this app receives it)", &k.kind, (int)TxKind::KaalM);
        ImGui::RadioButton("KAAL-AM (any AM radio plays it, stereo, text and pictures in this app)", &k.kind, (int)TxKind::KaalAm);
        ImGui::RadioButton("USB (any USB radio plays it, to 11.75 kHz)", &k.kind, (int)TxKind::Usb);
        ImGui::RadioButton("KAAL-FM (any FM radio plays service 1, this app all three)", &k.kind, (int)TxKind::KaalFm);
        ImGui::RadioButton("KAAN (analog, sounds like noise on other radios, this app plays it)", &k.kind, (int)TxKind::Kaan);
        ImGui::RadioButton("KAAL-HF (messages and files over short wave, no sound)", &k.kind, (int)TxKind::KaalHf);
        ImGui::EndDisabled();
    }
    const bool analogKind = k.kind != (int)TxKind::KaalM;
    if (hfOnly) ImGui::TextDisabled("What is sent and how fast: on the Message and file page.");
    else if (analogKind) {
        if (k.kind == (int)TxKind::KaalFm) {
            const bool sides = fmServiceOn(s, P, 1) || fmServiceOn(s, P, 2);
            ImGui::TextWrapped("Service 1 as FM stereo: any FM radio plays it and shows its name and song. Services 2 and 3 go out as two small digital "
                               "stations, one on each side, that this app plays. A service without songs is left off.");
            ImGui::Text("Occupies -%.0f to +%.0f kHz around the carrier.", (sides ? kKaalFmSideHz + kKaalFmSideWidthHz / 2 : kKaalFmEdgeHz) / 1000,
                        (sides ? kKaalFmSideHz + kKaalFmSideWidthHz / 2 : kKaalFmEdgeHz) / 1000);
        } else if (k.kind == (int)TxKind::Kaan)
            ImGui::TextWrapped("Service 1 in mono with sound to 5 kHz, %.0f kHz wide around the frequency. Quiet passages come out much cleaner than "
                               "on USB. No names or pictures are sent.", kaan::kChannelHz / 1000);
        else if (k.kind == (int)TxKind::KaalAm)
            ImGui::TextWrapped("Service 1 as AM: any AM radio plays it in mono with sound to 7.3 kHz, and USB mode adds the top to 11.75 kHz. A small digital "
                               "block below the carrier carries it in stereo, with the name, song and pictures, for this app. Occupies %.1f to +%.1f kHz around the carrier.",
                               kKaalAmDigitalLowEdgeHz / 1000, kKaalAmHighEdgeHz / 1000);
        else
            ImGui::TextWrapped("Service A as upper sideband, 300 Hz to 11.75 kHz, no carrier: set the receiver to USB with a 12 kHz filter.");
        if (k.stations > 1 && k.kind != (int)TxKind::KaalFm) ImGui::TextDisabled("Only service A is sent.");
        if (k.kind == (int)TxKind::KaalAm || k.kind == (int)TxKind::Usb) {   // works while sending too
            int pct = (int)std::lround(k.amLoudness * 100);
            ImGui::SetNextItemWidth(220);
            if (ImGui::SliderInt("Loudness", &pct, 0, 100, pct == 50 ? "%d %% (usual)" : "%d %%")) { k.amLoudness = (float)pct / 100.f; P.ctl.setAmLoudness(k.amLoudness); }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Low: natural, with the music's own dynamics.\nHigh: louder and denser on every radio, like a busy AM station.\nPeaks never go over the limits.");
        }
    }
    if (!analogKind) {
    ImGui::SeparatorText("Quality");
    {
        ImGui::BeginDisabled(run);
        const std::vector<KaalmLevelChoice> levels = planNow(s, P).levels;
        const int sent = kaalmLevelSent((dect2::kaalm::ProfileId)k.profile, k.oldSignal, k.protection);
        if (levels.size() > 2) {
            std::string now;
            for (const KaalmLevelChoice& l : levels) if (l.protection == sent) now = l.text;
            ImGui::TextUnformatted("Protection level");
            ImGui::SetNextItemWidth(std::min(460.f, ImGui::GetContentRegionAvail().x));
            if (ImGui::BeginCombo("##protection", now.c_str())) {
                for (const KaalmLevelChoice& l : levels) if (ImGui::Selectable(l.text.c_str(), l.protection == sent)) kaalmPickLevel(k.profile, k.protection, k.stations, l.protection);
                ImGui::EndCombo();
            }
        } else
            for (const KaalmLevelChoice& l : levels) if (ImGui::RadioButton(l.text.c_str(), l.protection == sent)) kaalmPickLevel(k.profile, k.protection, k.stations, l.protection);
        if (kaalmBackupOffered((dect2::kaalm::ProfileId)k.profile, k.oldSignal, k.protection)) {
            const bool skips = planNow(s, P).fit.profile != (dect2::kaalm::ProfileId)k.profile;   // the early copy makes it a signal of two services
            ImGui::BeginDisabled(skips);
            ImGui::Checkbox("Backup sound", &k.backupSound);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", skips ? "Not together with \"Let listeners skip songs\"." : kaalmBackupText((dect2::kaalm::ProfileId)k.profile, k.protection).c_str());
        }
        const std::vector<KaalmRow> rows = planNow(s, P).rows;
        const float rowH = ImGui::GetTextLineHeightWithSpacing();
        if (ImGui::BeginChild("##rates", ImVec2(0, rowH * 7.f + 12.f), true)) {
            for (const KaalmRow& r : rows) {
                ImGui::PushID((int)r.id);
                if (ImGui::Selectable(r.text.c_str(), k.profile == (int)r.id)) k.profile = (int)r.id;   // every row is selectable; a link that is too slow is only mentioned in the line below
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::Checkbox("Works with KAAL 1.8 and older", &k.oldSignal);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("On: every version of this app can play the station.\nOff: listeners need a newer version than 1.8. The signal gets through better and has more choices.");
        ImGui::EndDisabled();
    }

    }   // KAAL-M only
    // B. Occupied width, Start / Stop and the status
    if (!analogKind && kaalmIsVariant(k.profile)) {
        const auto& cur = signalSent(s, P);
        const double rateNow = linkRateNow(s, P);
        if (s.settings.link.matchSignal) ImGui::Text("Occupies %s kHz - link rate follows the signal: %.0f Hz (set SimTX's Bandwidth to this)", kHzText(cur.widthHz()).c_str(), rateNow);
        else ImGui::Text("Occupies %s kHz - link carries up to %s kHz", kHzText(cur.widthHz()).c_str(), kHzText(kaalmLinkCarriesHz(rateNow)).c_str());
        const std::string msg = kaalmOutputMessage(cur, k.toWav, rateNow);   // the one warning of the page; Start is never refused
        if (!msg.empty()) { ImGui::PushStyleColor(ImGuiCol_Text, kWarn); ImGui::TextWrapped("%s", msg.c_str()); ImGui::PopStyleColor(); }
    }
    if (run && !k.toWav) {   // the link takes the signal slower than it is sent: one amber line, gone 3 s after it recovers; Start and Stop work as always
        const LinkThroughputWatch::State lt = P.ctl.linkThroughput();
        if (lt.slow) { ImGui::PushStyleColor(ImGuiCol_Text, kWarn); ImGui::TextWrapped("%s", kaalmSlowLinkMessage(lt.measuredHz, lt.rateHz).c_str()); ImGui::PopStyleColor(); }
    }
            ImGui::SeparatorText("Sound");
    if (ImGui::Checkbox("Broadcast sound (evens out the volume)", &k.broadcastSound)) P.ctl.setBroadcastSound(k.broadcastSound);
    if (ImGui::Checkbox("Microphone", &P.wantMic)) {
        if (P.wantMic) {
            auto mic = std::make_shared<LiveAudioSource>();
            std::string err;
            if (mic->startCapture("", err)) P.mic = mic; else { P.wantMic = false; P.msg = "Microphone: " + err; }
        } else P.mic.reset();   // a run in progress keeps its own reference
        if (P.ctl.running()) P.msg = "Stop and start the broadcast to use the microphone change.";
    }
            if (!k.toWav) {
                ImGui::SeparatorText("Connection to SimTX");
                ImGui::BeginDisabled(run);
                ImGui::Checkbox("Reconnect by itself if the connection drops", &k.reconnect);
                ImGui::EndDisabled();
                drawLinkSettings(s);
            }
            ImGui::Spacing();
            if (s.expandAll) ImGui::SetNextItemOpen(true);
            if (ImGui::CollapsingHeader("Advanced")) {
                ImGui::BeginDisabled(run);
                ImGui::SetNextItemWidth(200);
                ImGui::SliderFloat("Level", &k.level, 0.05f, 1.f, "%.2f");
                ImGui::Checkbox("Save to a WAV file instead of sending", &k.toWav);
                if (k.toWav) {
                    inputStr("WAV file", k.wavPath, 500, 420);
                    ImGui::SetNextItemWidth(120);
                    ImGui::InputInt("Seconds", &k.wavSeconds);
                }
                ImGui::EndDisabled();
            }
        endTab();
    }
    ImGui::EndTabBar();
    askedRadio = false;

    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Button, run ? ImVec4(0.72f, 0.26f, 0.22f, 1.f) : ImVec4(0.15f, 0.48f, 0.43f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, run ? ImVec4(0.82f, 0.32f, 0.27f, 1.f) : ImVec4(0.19f, 0.58f, 0.52f, 1.f));
    KAAL_PERF("tx C status");
    if (!run) {
        ImGui::BeginDisabled(s.tx.running());
        if (ImGui::Button("Start broadcasting", ImVec2(220, 46))) startMusic(s, P);
        ImGui::EndDisabled();
    } else if (ImGui::Button(!k.toWav && P.ctl.status().rfind("sending", 0) != 0 && P.ctl.status().rfind("connection lost", 0) != 0 ? "Cancel###txstop" : "Stop###txstop", ImVec2(220, 46))) P.ctl.stopAsync();   // never waits: the window stays alive however the link to the transmitter program behaves
    ImGui::PopStyleColor(2);
    ImGui::SameLine();
    if (P.mic) {
        ImGui::Button("Hold to talk", ImVec2(150, 46));
        const bool held = ImGui::IsItemActive();
        P.ctl.setTalking(held);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Your voice goes out a few seconds after you speak. Use headphones.");
        ImGui::SameLine();
    } else P.ctl.setTalking(false);
    ImGui::BeginGroup();
    if (P.msg.empty()) P.msg = P.ctl.lastError();
    if (run) {
        const PlaylistStatus st = liveStatus(0);
        if (live(0) && st.finished) ImGui::TextUnformatted("On air: the song list is finished");
        else if (live(0)) ImGui::Text("On air: %s - %s", st.cur.label.c_str(), clock(st.elapsed).c_str());
        else ImGui::TextUnformatted("On air");
        if (live(0)) {
            ImGui::TextDisabled("%s", nextSongText(st).c_str());
            if (ImGui::SmallButton("Previous song")) P.pl[0]->previous();
            ImGui::SameLine(); if (ImGui::SmallButton("Next song")) P.pl[0]->skip();
            ImGui::SameLine();
        }
        if (k.toWav) ImGui::TextDisabled("Saving to a WAV file");
        else if (P.ctl.status().rfind("sending", 0) == 0) ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "Sending to SimTX: connected");
        else if (P.ctl.status().rfind("connection lost", 0) == 0) ImGui::TextColored(kWarn, "Connection lost. Reconnecting...");
        else if (P.ctl.status() == "stopping") ImGui::TextColored(kWarn, "Stopping...");
        else ImGui::TextColored(kWarn, "Connecting to SimTX...");
        if (P.ctl.peak() >= 0.999f) ImGui::TextColored(kWarn, "The signal is clipping: lower Level under Radio, Advanced.");
    } else if (!P.msg.empty()) { ImGui::PushStyleColor(ImGuiCol_Text, kWarn); ImGui::TextWrapped("%s", P.msg.c_str()); ImGui::PopStyleColor(); }   // wraps at the window edge: the stalled-link text is long
    else ImGui::TextUnformatted("Stopped");
    ImGui::EndGroup();
    if (k.toWav) ImGui::TextDisabled("Output: a WAV file, nothing is sent to SimTX.");
    else if (!run && linkTestState() != 1) {
        ImGui::TextColored(kWarn, "SimTX is not connected yet. You can still press Start.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Set it up")) askedRadio = true;
    }
    k.sanitize();
    updateSendFile(P);
    // Copying every song list, building the station card and the settings text every frame cost CPU while on air: hand edits to the
    // broadcast four times a second and save twice a second, never in the middle of a drag (and once more when the app closes).
    static double appliedAt = -1, savedAt = -1;
    const double now = ImGui::GetTime();
    if (appliedAt < 0 || now - appliedAt >= 0.25) {
        appliedAt = now;
        P.ctl.setStationInfo(k.card().text());
        applyLive(s, P);
    }
    if (savedAt < 0 || (now - savedAt >= 0.5 && !ImGui::IsMouseDown(ImGuiMouseButton_Left))) { savedAt = now; saveTxSettings(P); }
}

void closeKaalmTx(AppState& s) {
    Panel& P = panel(s);
    saveTxSettings(P);
    // stop the broadcast before the static panel is torn down: its song feed is destroyed before the controller, and the generator thread
    // still called it (a crash on quit while on air)
    P.ctl.stop();
}

}  // namespace kaalapp
