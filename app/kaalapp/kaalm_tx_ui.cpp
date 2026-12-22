// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the Transmit tab (drawKaalmTx): a flat list of every profile, Start / Stop, the stations and the options, all visible. Plain English texts.
#include "kaanam_ui.h"
#include "dect2/kaalm/imprint.h"
#include "mode_groups.h"
#include "dect2/narrow/kaps.h"
#include "kaan/kasi.h"
#include "kaal_am.h"
#include "kaal_fm.h"
#include "kaan/kaan.h"
#include "kaan/stereo.h"
#include "kaan/tv.h"
#include "video_file.h"
#include "kavl/kavl_phy.h"
#include "kavl_tx.h"
#include "kaal_link.h"
#include "dect2/kaalhf/carousel.h"
#include "hf_lane.h"
#include "lite_tx.h"
#include "web_source.h"
#include "data_link.h"
#include "app_state.h"
#include "file_dialog.h"
#include "guide_ui.h"
#include "kaalm_tx.h"
#include "dect2/kaalm/framing.h"
#include "kaalm_tx_panel.h"
#include "dect2/common/u8file.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include "perf_timers.h"
#include "picture_settings.h"
#include "picture_ui.h"
#include "playlist_source.h"
#include "slot_ui.h"
#include "kaalm_tx_settings.h"
#include "live_audio_source.h"
#include "dect2/audio/audioin.h"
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

// the highest audio frequency a KASI size uses (2k: 2.5 kHz, 4k: 4.4 kHz, 8k: 8.4 kHz, 16k: 16, 32k: 32, 48k: 48 kHz)
static double kasiTopHz(int size, int quality = 0, int reach = 0) { const kasi::Mode m = kasi::variantMode(kasi::kModes[std::max(0, std::min(kasi::kSizes - 1, size))], quality, reach); return (m.kLo + m.nc) * kasi::DF; }
static const char* const kKasiQualityNames[3] = {"Normal", "High", "Best"};
static const char* const kKasiReachNames[3] = {"Normal", "Far", "Very far"};

namespace kaalapp {

void drawKaalmTx(AppState& s);
void drawLiveInput(AppState& s, int station);   // live_audio_ui.cpp

namespace {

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

}  // namespace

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

namespace {

std::string clock(int sec) {
    char b[16];
    std::snprintf(b, sizeof b, "%d:%02d", std::max(0, sec) / 60, std::max(0, sec) % 60);
    return b;
}

// The station's alert: kind and text, sent at once, on every listener's screen until it is ended. Not kept: an alert is for now.
static void drawAlert(Panel& P) {
    static int kind = 1;
    static std::string text;
    static bool loaded = false;
    const Alert on = P.ctl.alert();
    if (!loaded) { loaded = true; if (on.active()) { kind = (int)on.kind; text = on.text; } }
    ImGui::SeparatorText("Alert");
    static const char* kinds[] = {"Emergency", "Traffic", "Weather warning", "Announcement"};
    int k = kind - 1;
    ImGui::SetNextItemWidth(170);
    if (ImGui::Combo("##alertkind", &k, kinds, 4)) kind = k + 1;
    ImGui::SameLine();
    inputStr("##alerttext", text, kAlertTextMax, 380);
    const Alert want{(AlertKind)kind, alertText(text)};
    if (on.active()) {
        ImGui::BeginDisabled(want == on);
        if (ImGui::Button("Change alert")) P.ctl.setAlert(want);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("End alert")) P.ctl.setAlert(Alert());
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.f, 0.45f, 0.35f, 1.f), "On air: %s", alertKindName(on.kind));
    } else {
        ImGui::BeginDisabled(text.empty());
        if (ImGui::Button("Send alert")) P.ctl.setAlert(want);
        ImGui::EndDisabled();
    }
    ImGui::TextDisabled("Shows on every listener's screen within seconds, until you end it. KAAL, KAAL-AM and KAAL-FM (their digital part) and KAAN stereo carry it.");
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

}  // namespace

// The signal that Start sends with these settings
const dect2::kaalm::BroadcastProfile& signalNow(const KaalmTxSettings& k) { return kaalmSignal((dect2::kaalm::ProfileId)k.profile, k.oldSignal, k.protection, k.backupSound); }

// The service's own bit rate, the signal's when it has none
int serviceKbps(const KaalmTxSettings& k, const SlotConfig& sc) { const auto& p = signalNow(k); return sc.kbps && dect2::kaalm::canShareRates(p) ? sc.kbps : p.netKbps; }
static bool playsSongs(const Panel& P, const SlotConfig& sc, int i) { return !sc.data && !sc.web && !P.set.liveInput[i]; }
// Mono is no choice under 16 kbit/s (the page hides it): a tick left from a higher rate does not keep an early copy away
static bool monoForSkip(const KaalmTxSettings& k, const SlotConfig& sc) { return sc.mono && serviceKbps(k, sc) >= 16; }

// Made again only when a setting it depends on changed, and not while on air
const SendPlan& planNow(const AppState& s, Panel& P, bool fresh) {
    SendPlan& plan = P.plan;
    if (!fresh && P.ctl.running() && !P.restart && !plan.key.empty()) return plan;
    const KaalmTxSettings& k = P.set;
    const double link = s.settings.link.matchSignal ? 0.0 : s.settings.link.sampleRateHz;
    std::ostringstream o;
    o << k.kind << ' ' << k.stations << ' ' << k.profile << ' ' << k.oldSignal << ' ' << k.protection << ' ' << k.backupSound << ' ' << k.sharePool << ' ' << (P.mic != nullptr) << ' ' << std::lround(link);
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
    c.sharePool = k.sharePool;
    plan.pool = k.sharePool && kaalmPoolFits(c);
    const KaalmTxConfig* early = asked ? &c : nullptr;
    plan.anyLinkRows = kaalmRowsFor(k.stations, k.oldSignal, k.protection, 0, k.backupSound, early);
    plan.rows = link > 0 ? kaalmRowsFor(k.stations, k.oldSignal, k.protection, link, k.backupSound, early) : plan.anyLinkRows;
    plan.levels = kaalmLevelChoices(c.profile, k.oldSignal, k.backupSound, early);
    KaalmTxConfig fitted = c;
    plan.fit = kaalmFitEarlyCopies(fitted);
    return plan;
}

// The signal that goes out, with room for the early copies
const dect2::kaalm::BroadcastProfile& signalSent(const AppState& s, Panel& P) { const SendPlan& pl = planNow(s, P); return kaalmSignal(pl.fit.profile, P.set.oldSignal, P.set.protection, P.set.backupSound, pl.pool); }

const dect2::kaalm::BroadcastProfile* widerSignal(const AppState& s, const KaalmTxSettings& k, std::vector<int>& rates) {
    const auto& pr = signalNow(k);
    rates.clear();
    for (int j = 0; j < pr.slots; j++) rates.push_back(s.settings.kaalmSlots[j].kbps ? s.settings.kaalmSlots[j].kbps : pr.netKbps);
    const dect2::kaalm::BroadcastProfile* best = nullptr;
    for (const auto id : dect2::kaalm::profileList(pr.slots)) {
        const auto& o = kaalmSignal(id, k.oldSignal, k.protection);
        if (o.variant == pr.variant && dect2::kaalm::ratesFit(o, rates) && (!best || o.widthHz() < best->widthHz())) best = &o;
    }
    return best;
}

void useWiderSignal(AppState& s, KaalmTxSettings& k, const dect2::kaalm::BroadcastProfile& p, const std::vector<int>& rates) {
    for (size_t j = 0; j < rates.size() && j < (size_t)kKaalmStationSlots; j++) s.settings.kaalmSlots[j].kbps = rates[j];   // every service keeps its rate
    k.profile = (int)p.id;
    k.sanitize();
}

// "Skip for service A: not in mono." -> "Not in mono."
std::string skipReason(const std::string& refusal) {
    const size_t at = refusal.find(": ");
    std::string t = at == std::string::npos ? refusal : refusal.substr(at + 2);
    if (!t.empty()) t[0] = (char)toupper((unsigned char)t[0]);
    return t.empty() ? "Only a KAAL-M signal can carry it." : t;
}

namespace {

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

}  // namespace

// How wide the link has to be for the chosen signal (KAAL-AM, USB and the analog kinds are centred on the carrier: twice the farther edge)
double linkWidthFor(const AppState& s, Panel& P) {
    const KaalmTxSettings& k = P.set;
    // KAAL-AM and USB are centred on the carrier, not on the band: the link has to hold twice the farther edge
    const double w = k.kind == (int)TxKind::KaalAm ? 2 * kKaalAmDigitalHighEdgeHz
                   : k.kind == (int)TxKind::Usb ? 2 * kKaalUsbHiHz
                   : k.kind == (int)TxKind::Kaan ? kaan::kChannelHz   // centred on the channel, -6 .. +6 kHz
                   : k.kind == (int)TxKind::KaanStereo ? kaan::kStereoChannelHz   // centred, -18.9 .. +18.9 kHz
                   : k.kind == (int)TxKind::KaanTv ? kaan::tvChannelHz(k.tvProfile)   // centred, -235 .. +235 kHz at profile 0
                   : k.kind == (int)TxKind::Kavl ? 1.02 * kavl::videoProfile(k.kavlProfile).symRate   // centred on the carrier
                   : k.kind == (int)TxKind::Kahy ? 350000.0   // KAHY-TV: 350 kHz, fits 512 kS/s
                   : k.kind == (int)TxKind::KaalHf || k.kind == (int)TxKind::KaalLite || k.kind == (int)TxKind::Kacw ? 2 * kKaalHfHiHz
                   : k.kind == (int)TxKind::Kaps ? 2 * dect2::kaps::kChannelHz * dect2::kaps::kChannelMax + dect2::kaps::kChannelHz   // centred: the farthest channel
                   : k.kind == (int)TxKind::Kasi ? 2 * std::max((double)kKaalHfHiHz, kasiTopHz(k.kasiSize, k.kasiQuality, k.kasiReach))   // 4k and 8k reach about 4.4 and 8.4 kHz
                   : k.kind == (int)TxKind::Kams ? 48000.0   // the 48 kHz band the message can sit anywhere in
                   : k.kind == (int)TxKind::Kasa ? kKasaWidthHz
                   : k.kind == (int)TxKind::KaanAm ? 1000.0 * k.kaanAmWidth   // centred on the carrier
                   : k.kind == (int)TxKind::KaalFm ? 2 * kKaalFmEdgeHz   // with both blocks: the link always holds them
                   : signalSent(s, P).widthHz();
    return w;
}

// What the Radio tab needs to know about the signal: where it sits above the dial and how wide it is (an audio-band signal's link width is twice its top edge).
RigSignal rigSignalNow(const AppState& s, Panel& P) {
    RigSignal g;
    g.audioBand = txKindIsAudioBand(P.set.kind);
    const double lw = linkWidthFor(s, P);
    g.widthHz = g.audioBand ? lw / 2 : lw;
    g.centreHz = rigAudioCentreHz(g.audioBand, rigSendPlan(g.audioBand, g.widthHz));
    g.peak = P.ctl.peak();
    g.onAir = P.ctl.running();
    return g;
}

// The link rate this page sends at: the usual rate that carries the chosen signal when 'Match to signal' is on, else the rate of the SimTX link tab.
double linkRateNow(const AppState& s, Panel& P) {
    const LinkConfig& l = s.settings.link;
    return kaalmLinkRateFor(l.matchSignal, l.sampleRateHz, linkWidthFor(s, P));
}

// The rate SimTX has to be set to for the chosen signal, whatever the link tab says
double linkRateNeeded(const AppState& s, Panel& P) { return kaalmMatchRateHz(linkWidthFor(s, P)); }

// KAAL-FM: service i (1 C, 2 D) has a block on air when it has something to play: a live input, a web stream or songs
bool fmServiceOn(const AppState& s, const Panel& P, int i) {
    const SlotConfig& sc = s.settings.kaalmSlots[i];
    return !sc.data && (P.set.liveInput[i] || sc.web || !sc.tracks.empty());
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

namespace {

// "about 40 s", "about 12 min", "about 1.5 h"
std::string aboutTime(double sec) {
    char t[32];
    if (sec < 90) snprintf(t, sizeof t, "about %d s", (int)(std::ceil(sec / 5) * 5));
    else if (sec < 5400) snprintf(t, sizeof t, "about %d min", (int)std::ceil(sec / 60));
    else snprintf(t, sizeof t, "about %.1f h", sec / 3600);
    return t;
}

// KASA: the callsign, named values and a picture that grows clearer with every round
void drawKasaSettings(Panel& P, KaalmTxSettings& k, bool run) {
    ImGui::TextWrapped("Sends your values and a picture again and again. A listener's radio can drift by up to 10 kHz (a passing satellite): "
                       "this app follows it by itself.");
    bool changed = false;
    char cs[16];
    snprintf(cs, sizeof cs, "%s", k.kasaCall.c_str());
    ImGui::SetNextItemWidth(160);
    if (ImGui::InputText("Callsign", cs, sizeof cs)) { k.kasaCall = cs; changed = true; }
    ImGui::TextUnformatted("Values (one per line, NAME=value, 6 at most, -327 to 327)");
    char b[201];
    snprintf(b, sizeof b, "%s", k.kasaValues.c_str());
    ImGui::PushItemFlag(ImGuiItemFlags_AllowDuplicateId, true);
    if (ImGui::InputTextMultiline("##kasavalues", b, sizeof b, ImVec2(std::min(360.f, ImGui::GetContentRegionAvail().x), 96))) { k.kasaValues = b; changed = true; }
    ImGui::PopItemFlag();
    if (ImGui::Button("Choose picture...##kasa")) { const std::string f = pickDocument(); if (!f.empty()) { k.kasaPicture = f; changed = true; } }
    ImGui::SameLine();
    if (inputStr("##kasapic", k.kasaPicture, 500, 320)) changed = true;
    if (!k.kasaPicture.empty()) { ImGui::SameLine(); if (ImGui::Button("Remove##kasa")) { k.kasaPicture.clear(); changed = true; } }
    ImGui::SeparatorText("Picture size");
    for (int i = 0; i < 3; i++) { if (i) ImGui::SameLine(); if (ImGui::RadioButton(kasaSize(i).label, &k.kasaSize, i)) changed = true; }
    ImGui::SeparatorText("Speed");
    ImGui::BeginDisabled(run);
    ImGui::RadioButton("Balanced (gets through at -10 dB)", &k.kasaSpeed, 0);
    ImGui::RadioButton("Fast (a stronger signal)", &k.kasaSpeed, 1);
    ImGui::EndDisabled();
    if (changed) { const std::string e = kasaPush(P.ctl, k); if (!e.empty()) ImGui::TextColored(kWarn, "%s", e.c_str()); }
}

// KAPS: who, where, how often
void drawKapsSettings(Panel& P, KaalmTxSettings& k, bool run) {
    (void)P;
    ImGui::TextWrapped("Sends a small beacon with your callsign and position every few seconds or minutes. Listeners with OnAir KAAL see it on a map. Nothing is repeated by other stations.");
    ImGui::BeginDisabled(run);
    inputStr("Callsign", k.kapsCall, 8, 120);
    if (!k.kapsCall.empty() && !dect2::kaps::validCall(k.kapsCall)) ImGui::TextColored(kWarn, "Capital letters, digits, - and /, up to 8");
    double ll[2] = {k.kapsLat, k.kapsLon};
    ImGui::SetNextItemWidth(260);
    if (ImGui::InputScalarN("Latitude, longitude", ImGuiDataType_Double, ll, 2, nullptr, nullptr, "%.5f")) { k.kapsLat = std::max(-90.0, std::min(90.0, ll[0])); k.kapsLon = std::max(-180.0, std::min(180.0, ll[1])); }
    if (!k.position.empty() && k.card().hasPosition && ImGui::Button("Use the transmitter position")) { k.kapsLat = k.card().lat; k.kapsLon = k.card().lon; }
    ImGui::SetNextItemWidth(120); ImGui::SliderInt("Symbol", &k.kapsIcon, 0, 63);
    ImGui::SetNextItemWidth(120); ImGui::SliderInt("Seconds between beacons", &k.kapsInterval, 5, 600);
    ImGui::SetNextItemWidth(120); ImGui::SliderInt("Channel", &k.kapsChannel, -5, 5);
    ImGui::RadioButton("Ultra (the weakest signals)", &k.kapsProfile, 0); ImGui::SameLine(); ImGui::RadioButton("Balanced (shorter)", &k.kapsProfile, 1);
    ImGui::Checkbox("Altitude, speed and heading", &k.kapsMotion);
    if (k.kapsMotion) {
        ImGui::SetNextItemWidth(100); ImGui::InputInt("Altitude (m)", &k.kapsAlt);
        ImGui::SetNextItemWidth(100); ImGui::InputInt("Speed (km/h)", &k.kapsSpeed);
        ImGui::SetNextItemWidth(100); ImGui::InputInt("Heading (degrees)", &k.kapsHeading);
        k.kapsAlt = std::max(-400, std::min(65000, k.kapsAlt)); k.kapsSpeed = std::max(0, std::min(511, k.kapsSpeed)); k.kapsHeading = std::max(0, std::min(359, k.kapsHeading));
    }
    ImGui::Checkbox("Battery, temperature and three values", &k.kapsTelemetry);
    if (k.kapsTelemetry) {
        ImGui::SetNextItemWidth(100); ImGui::SliderInt("Battery (%)", &k.kapsBattery, 0, 100);
        float t = (float)k.kapsTemp; ImGui::SetNextItemWidth(100); if (ImGui::InputFloat("Temperature (C)", &t, 0.5f, 1.f, "%.1f")) k.kapsTemp = std::max(-60.0, std::min(67.5, (double)t));
        for (int i = 0; i < 3; i++) { char l[24]; snprintf(l, sizeof l, "Value %d##kv", i + 1); ImGui::SetNextItemWidth(100); ImGui::SliderInt(l, &k.kapsUser[i], 0, 255); }
    }
    inputStr("Short text", k.kapsStatus, 60, 420);
    ImGui::EndDisabled();
    dect2::kaps::Beacon b; b.call = k.kapsCall; b.hasMotion = k.kapsMotion; b.hasTelemetry = k.kapsTelemetry; b.status = dect2::kaps::cleanStatus(k.kapsStatus);
    ImGui::TextDisabled("Each beacon is %d bits.", dect2::kaps::packedBits(b));
}

// KASI: one picture; 2k fits one voice channel, 4k and 8k are wider and sharper
void drawKasiSettings(Panel& P, KaalmTxSettings& k, bool run) {
    ImGui::TextWrapped("Sends a picture: sharp when the signal is good, still readable at 0 dB. 2k fits one voice channel (an ordinary SSB radio); 4k and 8k are about 4 and 8 kHz wide. "
                       "Set an ordinary radio to USB on this frequency. 16k, 32k and 48k are 16, 32 and 48 kHz wide, for an SDR or SimTX link (not a radio). Listeners choose the KASI mode. Your callsign goes with the picture.");
    (void)P;
    ImGui::BeginDisabled(run);
    if (ImGui::Button("Choose picture...##kasi")) { const std::string f = pickDocument(); if (!f.empty()) k.kasiPicture = f; }
    ImGui::SameLine();
    inputStr("##kasipic", k.kasiPicture, 500, 320);
    ImGui::SeparatorText("Size");
    for (int i = 0; i < kasi::kSizes; i++) {
        char l[96];
        snprintf(l, sizeof l, "%s, %.*f kHz wide, %d s%s##kasisize", kasi::kModes[i].name, i >= 3 ? 0 : 1, kasiTopHz(i, k.kasiQuality, k.kasiReach) / 1000.0, (int)std::lround(kasi::variantSeconds(kasi::kModes[i], k.kasiQuality, k.kasiReach)), i >= 3 ? " - SDR or SimTX only" : "");
        if (i % 3) ImGui::SameLine();
        ImGui::RadioButton(l, &k.kasiSize, i);
    }
    const kasi::Mode& base = kasi::kModes[std::max(0, std::min(kasi::kSizes - 1, k.kasiSize))];
    ImGui::SeparatorText("Picture quality");
    for (int i = 0; i < 3; i++) {
        char l[80];
        snprintf(l, sizeof l, "%s, %d s, %.1f kHz wide##kasiq", kKasiQualityNames[i], (int)std::lround(kasi::variantSeconds(base, i, k.kasiReach)), kasiTopHz(k.kasiSize, i, k.kasiReach) / 1000.0);
        if (i) ImGui::SameLine();
        ImGui::RadioButton(l, &k.kasiQuality, i);
    }
    ImGui::TextDisabled("The same picture with more detail; High and Best take 2 and 4 times as long.");
    ImGui::SeparatorText("Reach");
    for (int i = 0; i < 3; i++) {
        char l[80];
        snprintf(l, sizeof l, "%s, %d s, %.1f kHz wide##kasir", kKasiReachNames[i], (int)std::lround(kasi::variantSeconds(base, k.kasiQuality, i)), kasiTopHz(k.kasiSize, k.kasiQuality, i) / 1000.0);
        if (i) ImGui::SameLine();
        ImGui::RadioButton(l, &k.kasiReach, i);
    }
    ImGui::TextDisabled("For weak signals: Far works with about 3 dB less signal, Very far with about 6 dB less, in 2 and 4 times the time.");
    ImGui::Checkbox("Send again and again", &k.kasiRepeat);
    if (k.kasiSize > 0 && k.toRig) ImGui::TextColored(ImVec4(1.f, .7f, .3f, 1.f), "A radio's SSB filter passes about 2.7 kHz: use 2k with a radio, or the wider sizes with SimTX or an SDR.");
    ImGui::EndDisabled();
}

// KAAL-HF: what is sent, how fast, and how long a listener needs
void drawKacwSettings(Panel& P, KaalmTxSettings& k, bool run) {
    ImGui::TextWrapped("Sends a message as Morse, Ear (two pitches, two bits a blip) or Machine (four tones, for computers) in one voice channel. "
                       "Set an ordinary radio to USB on this frequency. Listeners choose the KACW mode.");
    ImGui::TextUnformatted("Message");
    char b[1001];
    snprintf(b, sizeof b, "%s", k.hfText.c_str());
    ImGui::PushItemFlag(ImGuiItemFlags_AllowDuplicateId, true);
    if (ImGui::InputTextMultiline("##kacwtext", b, sizeof b, ImVec2(std::min(520.f, ImGui::GetContentRegionAvail().x), 84))) { k.hfText = b; P.ctl.setHfText(k.hfText); }
    ImGui::PopItemFlag();
    ImGui::BeginDisabled(run);
    ImGui::RadioButton("Morse", &k.kacwMode, 0); ImGui::SameLine();
    ImGui::RadioButton("Ear", &k.kacwMode, 1); ImGui::SameLine();
    ImGui::RadioButton("Machine", &k.kacwMode, 2);
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("Words a minute", &k.kacwWpm, 1, 5);
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("Pitch (Hz)", &k.kacwPitch, 50, 100);
    ImGui::Checkbox("Send again and again", &k.kacwRepeat);
    ImGui::EndDisabled();
    k.kacwWpm = std::max(5, std::min(40, k.kacwWpm));
    k.kacwPitch = std::max(300, std::min(2400, k.kacwPitch));
    ImGui::TextDisabled("The callsign of service A is sent with Machine.");
}

void drawHfSettings(Panel& P, KaalmTxSettings& k, bool run) {
    namespace hf = dect2::kaalhf;
    if (k.kind == (int)TxKind::Kacw) { drawKacwSettings(P, k, run); return; }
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

// the microphone the broadcast uses: empty = the system's default input
static std::string gMicId;
static void drawMicPicker(Panel& P, bool run) {
    static std::vector<dect2::AudioInputDevice> devs;
    std::string shown = "Default input";
    for (const auto& d : devs) if (d.id == gMicId) shown = d.name;
    ImGui::SetNextItemWidth(260);
    if (ImGui::BeginCombo("Microphone##micpick", shown.c_str())) {
        if (ImGui::IsWindowAppearing() || devs.empty()) devs = dect2::listAudioInputs();   // plugged-in devices show up the next time it opens
        for (const auto& d : devs) {
            if (ImGui::Selectable(d.name.c_str(), d.id == gMicId) && d.id != gMicId) {
                gMicId = d.id;
                P.mic.reset();   // the next start opens the chosen one
                P.msg = run ? "Stop and start the broadcast to use this microphone." : "Microphone: " + d.name;
            }
        }
        ImGui::EndCombo();
    }
}

// KAAL-Lite: push to talk, the text that goes with the voice, and the speed
void drawLiteSettings(AppState& s, Panel& P, KaalmTxSettings& k, bool run) {
    ImGui::TextWrapped("Hold the button and speak: your voice goes out in one voice channel (2.4 kHz), about 2.5 seconds later. "
                       "Set an ordinary radio to USB on this frequency; this app receives it by itself. Use headphones.");
    ImGui::SeparatorText("Talk");
    const int st = run ? P.ctl.liteState() : 0;
    // off air the button still works: the first press opens the microphone, so macOS asks for access before going on air
    const bool pressed = ImGui::Button("Hold to talk", ImVec2(260, 80));
    bool held = run && ImGui::IsItemActive();
    if (!run && (pressed || ImGui::IsItemActivated()) && !P.mic) {
        auto mic = std::make_shared<LiveAudioSource>();
        std::string err;
        if (mic->startCapture(gMicId, err)) { P.mic = mic; P.wantMic = true; P.msg = "Microphone ready. Press Start broadcasting, then hold to talk."; }
        else P.msg = "Microphone: " + err;
    }
    if (run && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput && ImGui::IsKeyDown(ImGuiKey_Space)) held = true;   // the space bar does the same
    P.talkHeld = held;
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted(!run ? (P.mic ? "Microphone ready. Off air: press Start broadcasting" : "Off air: press Start broadcasting") : st == 1 ? "Talking" : st == 2 ? "Finishing" : "Idle");
    ImGui::TextDisabled("Or hold the space bar.");
    ImGui::ProgressBar(run ? std::min(1.f, P.ctl.liteMicLevel()) : 0.f, ImVec2(220, 14), "");
    ImGui::TextDisabled("Microphone level");
    drawMicPicker(P, run);
    ImGui::EndGroup();
    ImGui::SeparatorText("Text");
    ImGui::TextUnformatted("Callsign");
    ImGui::SameLine(110);
    inputStr("##litecall", s.settings.kaalmSlots[0].callsign, 12, 140);
    ImGui::TextUnformatted("Text");
    ImGui::SameLine(110);
    if (inputStr("##litetext", k.hfText, kLiteMaxText, 420)) P.ctl.setLiteText(k.hfText);   // goes along with the voice
    ImGui::SameLine();
    ImGui::BeginDisabled(!run || st != 0 || k.hfText.empty());
    if (ImGui::Button("Send text")) P.ctl.sendLiteText(k.hfText);
    ImGui::EndDisabled();
    ImGui::SeparatorText("Speed");
    ImGui::BeginDisabled(run);
    ImGui::RadioButton("Instant, far (weak signals)##lite", &k.liteSpeed, 0);
    ImGui::RadioButton("Instant, clear (good signals, better sound)##lite", &k.liteSpeed, 1);
    ImGui::RadioButton("Fading HF (long-distance HF, about 3 s delay)##lite", &k.liteSpeed, 2);
    ImGui::EndDisabled();
}

// KAAN-Voice: speech in a 2.7 kHz channel; the sound is service A's songs (on the Music page, looped) or the microphone
void drawVoiceSettings(AppState& s, Panel& P, KaalmTxSettings& k, bool run) {
    (void)s;
    ImGui::TextWrapped("KAAN-Voice: speech in a 2.7 kHz channel, clearer than SSB on bad shortwave. Set an ordinary radio to USB on this frequency; "
                       "choose KAAN-Voice as the Listen mode in this app to hear it. Use headphones.");
    ImGui::SeparatorText("Sound");
    int src = k.voiceMic ? 1 : 0;
    ImGui::BeginDisabled(run);
    ImGui::RadioButton("Songs from the Music page (played again and again)##voice", &src, 0);
    ImGui::RadioButton("The microphone, hold to talk##voice", &src, 1);
    ImGui::EndDisabled();
    k.voiceMic = src == 1;
    if (!k.voiceMic) return;
    const bool pressed = ImGui::Button("Hold to talk", ImVec2(260, 80));
    bool held = run && ImGui::IsItemActive();
    if (!run && (pressed || ImGui::IsItemActivated()) && !P.mic) {   // the first press opens the microphone, so macOS asks for access before going on air
        auto mic = std::make_shared<LiveAudioSource>();
        std::string err;
        if (mic->startCapture(gMicId, err)) { P.mic = mic; P.wantMic = true; P.msg = "Microphone ready. Press Start broadcasting, then hold to talk."; }
        else P.msg = "Microphone: " + err;
    }
    if (run && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput && ImGui::IsKeyDown(ImGuiKey_Space)) held = true;
    P.talkHeld = held;
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted(!run ? (P.mic ? "Microphone ready. Off air: press Start broadcasting" : "Off air: press Start broadcasting") : P.ctl.liteState() == 1 ? "Talking" : "Idle");
    ImGui::TextDisabled("Or hold the space bar.");
    ImGui::ProgressBar(run ? std::min(1.f, P.ctl.liteMicLevel()) : 0.f, ImVec2(220, 14), "");
    ImGui::TextDisabled("Microphone level");
    drawMicPicker(P, run);
    ImGui::EndGroup();
}

// KAAN-TV: the video, the picture's shape and colour, and the station's name and callsign (its picture is on the Pictures and more page)
void drawTvSettings(AppState& s, KaalmTxSettings& k, bool run) {
    ImGui::TextWrapped("Sends a video with its sound as analog television: 20 pictures a second in 470 kHz or narrower (see Profile). This app shows it; other radios "
                       "see a flat block of noise. The video starts again when it ends.");
    ImGui::BeginDisabled(run);
    ImGui::SeparatorText("Video");
    if (ImGui::Button("Choose video...")) { const std::string f = pickVideoFile(); if (!f.empty()) k.tvFile = f; }
    ImGui::SameLine();
    inputStr("##tvfile", k.tvFile, 500, 360);
    {
        static std::string seen, about;   // the video is opened once when the choice changes, not on every frame
        static bool bad = false;
        if (seen != k.tvFile) {
            seen = k.tvFile; about.clear(); bad = false;
            if (!seen.empty()) {
                VideoFile v;
                std::string e;
                if (v.open(seen, e)) {
                    char t[120];
                    const int secs = (int)std::lround(v.seconds());
                    snprintf(t, sizeof t, "%d x %d, %s%s", v.width(), v.height(), v.height() > v.width() ? "portrait" : "landscape",
                             secs > 0 ? (", " + std::to_string(secs / 60) + ":" + (secs % 60 < 10 ? "0" : "") + std::to_string(secs % 60)).c_str() : "");
                    about = t;
                } else { about = e; bad = true; }
            }
        }
        if (bad) ImGui::TextColored(kWarn, "%s", about.c_str());
        else if (!about.empty()) ImGui::TextDisabled("%s", about.c_str());
        else ImGui::TextDisabled("An MP4 or MOV video. Its sound goes with it.");
    }
    ImGui::SeparatorText("Profile");
    {
        static const char* const kTvProfiles[6] = {"470 kHz, 768 x 432", "235 kHz, 576 x 324", "118 kHz, 384 x 216", "58 kHz, 288 x 162", "30 kHz, 192 x 108", "440 kHz, 576 x 324"};
        static const int kTvByWidth[6] = {0, 5, 1, 2, 3, 4};   // profile numbers, widest first
        k.tvProfile = std::max(0, std::min(5, k.tvProfile));
        ImGui::SetNextItemWidth(220);
        if (ImGui::BeginCombo("##tvprofile", kTvProfiles[k.tvProfile])) {
            for (int j = 0; j < 6; j++) { const int i = kTvByWidth[j]; if (ImGui::Selectable(kTvProfiles[i], i == k.tvProfile)) k.tvProfile = i; }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", k.tvProfile == 5 ? "Stereo sound to 15 kHz. As sharp as the 470 kHz picture of 2.7, a little narrower." : k.tvProfile == 4 ? "Mono sound to 2.5 kHz. The narrowest, 20 pictures a second." : k.tvProfile >= 2 && k.tvProfile < 5 ? "Mono sound. Narrower, a smaller picture." : k.tvProfile == 1 ? "Stereo sound to 7.7 kHz." : "Stereo sound to 15 kHz. The sharpest.");
    }
    ImGui::SeparatorText("Picture");
    ImGui::RadioButton("Follow the video##tvshape", &k.tvShape, 0);
    ImGui::SameLine();
    {
        char t[64];
        const int tw = kaan::tvWidth(kaan::TvShape::Landscape, k.tvProfile), th = kaan::tvHeight(kaan::TvShape::Landscape, k.tvProfile);
        snprintf(t, sizeof t, "Landscape (%d x %d)##tvshape", tw, th);
        ImGui::RadioButton(t, &k.tvShape, 1);
        ImGui::SameLine();
        snprintf(t, sizeof t, "Portrait (%d x %d)##tvshape", th, tw);
        ImGui::RadioButton(t, &k.tvShape, 2);
    }
    ImGui::Checkbox("Colour##tvcolour", &k.tvColour);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", k.tvColour ? "Off: black and white, a little sharper." : "Black and white, a little sharper.");
    ImGui::SeparatorText("Station");
    ImGui::TextUnformatted("Name");
    ImGui::SameLine(110);
    inputStr("##tvname", k.stationName, 32, 260);
    ImGui::TextUnformatted("Callsign");
    ImGui::SameLine(110);
    inputStr("##tvcall", s.settings.kaalmSlots[0].callsign, 12, 140);
    ImGui::TextDisabled("The station's picture: on the Pictures and more page.");
    ImGui::EndDisabled();
}

// KAVL: the video, how it is sent (picture size and strength), whether it repeats, and the station's name and callsign
// KAHY-TV: the video (no video: a test picture with a tone)
void drawKahySettings(AppState& s, Panel& P, KaalmTxSettings& k, bool run) {
    (void)s; (void)P;
    ImGui::TextWrapped("Sends a video with its sound as digital television, 350 kHz wide. It keeps a picture on a weak signal, where analog TV turns to snow: four picture levels are sent at once and each listener sees the best one the signal allows. "
                       "This app shows it: listeners pick the mode KAHY-TV and need a radio that runs at 512 kS/s or more. The video goes on air within a second. It needs the programs ffmpeg and SvtAv1EncApp.");
    ImGui::BeginDisabled(run);
    if (ImGui::Button("Choose video...##kahy")) { const std::string f = pickVideoFile(); if (!f.empty()) k.kahyFile = f; }
    ImGui::SameLine();
    inputStr("##kahyfile", k.kahyFile, 500, 360);
    if (k.kahyFile.empty()) ImGui::TextDisabled("An MP4, MOV or MKV video. Its sound goes with it. Without a video a test picture with a tone is sent.");
    ImGui::Checkbox("Start again when it ends##kahyloop", &k.kahyLoop);
    ImGui::Checkbox("Prepare first (best picture, takes a moment)##kahyprep", &k.kahyPrepareFirst);
    ImGui::TextDisabled("Off: the video starts at once and is made while it is sent. On: the whole video is made first using all cores of the computer, which looks a little better.");
    ImGui::EndDisabled();
    ImGui::TextDisabled("The first two minutes of the video are sent, 768 x 432 at 30 pictures a second.");
}
void drawKavlSettings(AppState& s, Panel& P, KaalmTxSettings& k, bool run) {
    ImGui::TextWrapped("Sends a video with its sound as digital television in a narrow channel, up to 1080p30. This app shows it. "
                       "Pick a smaller picture for a narrower channel or a weaker signal.");
    ImGui::BeginDisabled(run);
    ImGui::SeparatorText("Video");
    const bool camOk = KavlTx::cameraSupported();
    if (!camOk) k.kavlSource = 0;
    if (ImGui::RadioButton("Video file##kavlsrc0", k.kavlSource == 0)) k.kavlSource = 0;
    ImGui::SameLine();
    ImGui::BeginDisabled(!camOk);
    if (ImGui::RadioButton("Camera##kavlsrc1", k.kavlSource == 1)) k.kavlSource = 1;
    ImGui::EndDisabled();
    if (!camOk) ImGui::TextDisabled("%s", KavlTx::cameraWhyNot().c_str());
    if (k.kavlSource == 1) {
        static std::vector<CaptureDevice> cams, mics;
        static bool listed = false;
        if (!listed || ImGui::Button("Find cameras##kavlfind")) { listCaptureDevices(cams, mics); listed = true; }
        auto pick = [](const char* id, const char* none, std::vector<CaptureDevice>& list, int& sel) {
            std::string now = none;
            for (const auto& d : list) if (d.index == sel) now = d.name;
            ImGui::SetNextItemWidth(360);
            if (ImGui::BeginCombo(id, now.c_str())) {
                if (ImGui::Selectable(none, sel < 0)) sel = -1;
                for (const auto& d : list) if (ImGui::Selectable(d.name.c_str(), d.index == sel)) sel = d.index;
                ImGui::EndCombo();
            }
        };
        ImGui::TextUnformatted("Camera");
        ImGui::SameLine(110);
        pick("##kavlcam", "A test picture (no camera)", cams, k.kavlCamera);
        ImGui::TextUnformatted("Microphone");
        ImGui::SameLine(110);
        pick("##kavlmic", "No sound", mics, k.kavlMic);
        ImGui::TextDisabled("Sent live, with almost no delay. macOS asks once to let this program use the camera.");
    } else {
        if (ImGui::Button("Choose video...")) { const std::string f = pickVideoFile(); if (!f.empty()) k.kavlFile = f; }
        ImGui::SameLine();
        inputStr("##kavlfile", k.kavlFile, 500, 360);
        if (k.kavlFile.empty()) ImGui::TextDisabled("An MP4, MOV or MKV video. Its sound goes with it. It is sent as it is encoded: no waiting.");
        ImGui::Checkbox("Start again when it ends##kavlloop", &k.kavlLoop);
    }
    ImGui::SeparatorText("Picture and strength");
    k.kavlProfile = std::max(0, std::min(kavl::kNumVideoProfiles - 1, k.kavlProfile));
    ImGui::SetNextItemWidth(420);
    if (ImGui::BeginCombo("##kavlprofile", kavl::videoProfile(k.kavlProfile).name)) {
        for (int i = 0; i < kavl::kNumVideoProfiles; i++) if (ImGui::Selectable(kavl::videoProfile(i).name, i == k.kavlProfile)) k.kavlProfile = i;
        ImGui::EndCombo();
    }
    ImGui::TextDisabled("The channel is %.0f kHz wide. Sound: %s.", 1.02 * kavl::videoProfile(k.kavlProfile).symRate / 1000, kavl::soundName(kavl::videoProfile(k.kavlProfile)).c_str());
    if (k.kavlSource == 1) {   // a camera: the least delay is on the profile with Opus sound and the shortest air frame (KAVA sound is ready 3 frames late)
        static int best = -1;
        if (best < 0) {
            double bf = 1e9;
            for (int i = 0; i < kavl::kNumVideoProfiles; i++) {
                const auto& vp = kavl::videoProfile(i);
                const double f = kavl::frameSeconds(vp);
                if (vp.kavaKbit == 0 && f < bf) bf = f, best = i;
            }
        }
        if (best >= 0 && best != k.kavlProfile)   // (delay about 0.37 s + 2.4 air frames: measured on profiles 0 to 2, test_kaalapp_kavl_live)
            ImGui::TextWrapped("For the least delay pick a profile with Opus sound, such as %s (about %.1f s).", kavl::videoProfile(best).name, 0.37 + 2.4 * kavl::frameSeconds(kavl::videoProfile(best)));
    }
    ImGui::SeparatorText("Station");
    ImGui::TextUnformatted("Name");
    ImGui::SameLine(110);
    inputStr("##kavlname", k.stationName, 32, 260);
    ImGui::TextUnformatted("Callsign");
    ImGui::SameLine(110);
    inputStr("##kavlcall", s.settings.kaalmSlots[0].callsign, 12, 140);
    ImGui::EndDisabled();
    if (run) {   // what the sender says
        const std::string m = P.ctl.status();
        if (!m.empty()) ImGui::TextDisabled("%s", m.c_str());
    }
}

}  // namespace

void startMusic(AppState& s, Panel& P) {
    KaalmTxSettings& k = P.set;
    P.msg.clear();
    const bool liteKind = k.kind == (int)TxKind::KaalLite || (k.kind == (int)TxKind::KaanVoice && k.voiceMic);   // push to talk: no songs
    const bool hfKind = k.kind == (int)TxKind::KaalHf || k.kind == (int)TxKind::Kasa || k.kind == (int)TxKind::Kacw || k.kind == (int)TxKind::Kaps || k.kind == (int)TxKind::Kasi;   // a message and a file, no songs (KASA: values and a picture)
    const bool tvKind = k.kind == (int)TxKind::KaanTv;   // a video with its own sound
    const bool kavlKind = k.kind == (int)TxKind::Kavl;   // the same, digital
    const bool kahyKind = k.kind == (int)TxKind::Kahy;   // the same, digital, in 470 kHz
    if ((tvKind && k.tvFile.empty()) || (kavlKind && k.kavlSource == 0 && k.kavlFile.empty())) { P.msg = "Choose a video first (on the Video page)."; return; }
    if (!hfKind && !tvKind && !kavlKind && !kahyKind && !liteKind && playsSongs(P, s.settings.kaalmSlots[0], 0) && s.settings.kaalmSlots[0].tracks.empty()) { P.msg = "Add some songs to service A first."; return; }
    KaalmTxConfig c;
    c.kind = (TxKind)k.kind;
    c.profile = (dect2::kaalm::ProfileId)k.profile;
    c.oldSignal = k.oldSignal;
    c.protection = k.protection;
    c.backupSound = k.backupSound;
    c.sharePool = k.sharePool;
    const int stations = c.kind == TxKind::KaalM ? k.stations : c.kind == TxKind::KaalFm ? 3 : c.kind == TxKind::KaalHf || c.kind == TxKind::KaanTv || c.kind == TxKind::Kacw || c.kind == TxKind::Kams || c.kind == TxKind::Kasa || c.kind == TxKind::Kaps || c.kind == TxKind::Kasi || c.kind == TxKind::Kavl || c.kind == TxKind::Kahy || c.kind == TxKind::KaalLite || (c.kind == TxKind::KaanVoice && k.voiceMic) ? 0 : 1;   // KAAL-Lite: the microphone only, no songs. KAAL-AM and USB carry service A only; KAAL-FM A, C, D
    for (int i = stations; i < kKaalmStationSlots; i++) { P.pl[i].reset(); P.web[i].reset(); P.dataIn[i].reset(); }   // of a run with more services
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
        if (P.set.liveInput[i]) {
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
    if (c.kind == TxKind::Kams) { c.kamsProfile = k.kamsProfile; c.kamsOffsetHz = k.kamsOffsetHz; c.kamsCall = k.kamsCall; }
    if (k.kind == (int)TxKind::Kasa) { c.kasaSpeed = k.kasaSpeed; c.slot[0].callsign = s.settings.kaalmSlots[0].callsign; const std::string e = kasaPush(P.ctl, k); if (!e.empty()) { P.msg = e; return; } }
    if (k.kind == (int)TxKind::Kaps) {
        dect2::kaps::Beacon& b = c.kapsBeacon;
        b.call = k.kapsCall; b.lat = k.kapsLat; b.lon = k.kapsLon; b.icon = k.kapsIcon;
        b.hasMotion = k.kapsMotion; b.altM = k.kapsAlt; b.speedKmh = k.kapsSpeed; b.headingDeg = k.kapsHeading;
        b.hasTelemetry = k.kapsTelemetry; b.batteryPct = k.kapsBattery; b.tempC = k.kapsTemp;
        for (int i = 0; i < 3; i++) b.user[i] = k.kapsUser[i];
        b.status = dect2::kaps::cleanStatus(k.kapsStatus);
        c.kapsProfile = k.kapsProfile; c.kapsChannel = k.kapsChannel; c.kapsIntervalSec = k.kapsInterval;
    }
    if (tvKind) { c.tvFile = k.tvFile; c.tvColour = k.tvColour; c.tvShape = k.tvShape; c.tvProfile = k.tvProfile; }
    if (kavlKind) { c.kavlFile = k.kavlFile; c.kavlProfile = k.kavlProfile; c.kavlLoop = k.kavlLoop; c.kavlSource = KavlTx::cameraSupported() ? k.kavlSource : 0; c.kavlCamera = k.kavlCamera; c.kavlMic = k.kavlMic; }
    if (kahyKind) { c.kahyFile = k.kahyFile; c.kahyLoop = k.kahyLoop; c.kahyPrepareFirst = k.kahyPrepareFirst; }
    if (hfKind || tvKind || kavlKind || kahyKind || liteKind) { c.slot[0].callsign = s.settings.kaalmSlots[0].callsign; c.slot[0].name = k.stationName.empty() ? s.settings.kaalmSlots[0].serviceName : k.stationName; c.hfSpeed = k.hfSpeed; c.liteFar = k.liteSpeed == 0; c.liteHf = k.liteSpeed == 2; c.kacwMode = k.kacwMode; c.kacwWpm = k.kacwWpm; c.kacwPitch = k.kacwPitch; c.kacwRepeat = k.kacwRepeat; c.kasiFile = k.kasiPicture; c.kasiSize = k.kasiSize; c.kasiRepeat = k.kasiRepeat; c.kasiQuality = k.kasiQuality; c.kasiReach = k.kasiReach; }
    c.slotB = stations > 1;
    if (liteKind && !P.mic) {   // push to talk needs the microphone: open it by itself
        auto mic = std::make_shared<LiveAudioSource>();
        std::string err;
        if (mic->startCapture(gMicId, err)) { P.mic = mic; P.wantMic = true; } else { P.msg = "Microphone: " + err; return; }
    }
    c.mic = P.mic;
    c.kaanAmWidth = k.kaanAmWidth;
    c.voiceMic = k.kind == (int)TxKind::KaanVoice && k.voiceMic;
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
    if (P.sinkOverride) { c.sinkFactory = P.sinkOverride; c.sampleRateHz = P.sinkRate; c.toWav = false; c.seconds = 0; }   // KA Link
    if (k.toRig) {   // the sound card into the radio: mono, the real part; a signal centred on 0 Hz is moved up into the audio band first
        const RigSettings rs = s.settings.rig;
        const bool audioBand = txKindIsAudioBand(k.kind);
        const double w = linkWidthFor(s, P);
        const RigSendPlan plan = rigSendPlan(audioBand, w);
        c.toWav = false; c.reconnect = false;
        c.sampleRateHz = plan.rateHz;
        s.rig->startIfChanged(rs.config());
        RigTxConfig tc = rs.tx();
        tc.shiftHz = plan.shiftHz;
        tc.meter = s.rigMeter;
        std::shared_ptr<RigService> rig = s.rig;
        c.sinkFactory = [rig, rs, tc] {
            dect2::TxAudioConfig ac; ac.device = rs.audioDevice; ac.mono = true; ac.level = rs.level;
            return std::unique_ptr<dect2::TxSink>(new RigTxSink(rig, dect2::makeAudioTxSink(ac), tc));
        };
    }
    debugPrint(c, signalSent(s, P), stations);
    if (P.msg.empty()) P.ctl.setPictures(P.pics);   // before the first segment is made
    P.ctl.setStationInfo(k.card().text());
    P.fileChecked.clear();
    updateSendFile(P);
    P.ctl.setBroadcastSound(k.broadcastSound);
    P.ctl.setAmLoudness(P.set.amLoudness);
    P.ctl.setUsbClean(P.set.usbClean);
    P.ctl.setAmSidebands(P.set.amSides);
    P.ctl.setHfText(k.hfText);
    P.ctl.setLiteText(k.hfText);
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
        P.pics = loadPictureSet();
        P.savedPics = pictureSetText(P.pics);   // a picture that cannot be read now (its disk is away) stays in the file until the set is changed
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
    const std::string pics = pictureSetText(P.pics);
    if (pics != P.savedPics) {
        savePictureSet(P.pics);
        P.savedPics = pics;
    }
}

// hands edits to the running broadcast
void applyLive(AppState& s, Panel& P) {
    if (!P.ctl.running()) return;
    const KaalmTxSettings& k = P.set;
    P.ctl.setAmLoudness(k.amLoudness);
    P.ctl.setUsbClean(k.usbClean);
    P.ctl.setAmSidebands(k.amSides);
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

void drawLinkSettings(AppState& s);   // ui.cpp

void drawKaalmTx(AppState& s) {
    KAAL_PERF("tx panel (all)");
    Panel& P = panel(s);
    KaalmTxSettings& k = P.set;
    updateFeed(P);
    static bool perfStarted = false;
    if (!perfStarted && perf::on() && getenv("KAAL_PERF_TX")) { perfStarted = true; k.liveInput[0] = true; startMusic(s, P); }   // developer: KAAL_PERF=1 KAAL_PERF_TX=1 starts the broadcast (live input, silent with --mute) at once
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
    const bool noLink = k.toWav || k.toRig;   // nothing goes to SimTX: its link is hidden
    const bool linkOk = noLink || linkTestState() == 1;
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
        const char* kind = k.kind == (int)TxKind::KaalAm ? "KAAL-AM" : k.kind == (int)TxKind::Usb ? "USB" : k.kind == (int)TxKind::Kaan ? "KAAN" : k.kind == (int)TxKind::KaanStereo ? "KAAN stereo" : k.kind == (int)TxKind::KaanTv ? "KAAN-TV" : k.kind == (int)TxKind::Kavl ? "KAVL" : k.kind == (int)TxKind::Kahy ? "KAHY-TV" : k.kind == (int)TxKind::KaalHf ? "KAAL-HF" : k.kind == (int)TxKind::Kasa ? "KASA" : k.kind == (int)TxKind::KaalLite ? "KAAL-Lite" : k.kind == (int)TxKind::Kacw ? "KACW" : k.kind == (int)TxKind::Kasi ? "KASI" : k.kind == (int)TxKind::KaanVoice ? "KAAN-Voice" : k.kind == (int)TxKind::KaanAm ? "KAAN-AM stereo" : k.kind == (int)TxKind::KaalFm ? "KAAL-FM" : "KAAL-M";
        snprintf(signalLabel, sizeof signalLabel, "Signal: %s%s###tsignal", kind, linkOk ? "" : " (!)");
    }
    ImGui::BeginTabBar("##txtabs");
    const bool kasaKind = k.kind == (int)TxKind::Kasa;
    const bool kasiKind = k.kind == (int)TxKind::Kasi;
    const bool hfOnly = k.kind == (int)TxKind::KaalHf || k.kind == (int)TxKind::Kacw || kasaKind || kasiKind;   // messages and files: no songs, services or pictures
    if (kasiKind && tab("Picture###tkasi", 0, "The picture and its size.")) { drawKasiSettings(P, k, run); endTab(); }
    if (hfOnly && !kasaKind && !kasiKind && tab("Message and file###thf", 0, "What is sent, and how fast.")) { drawHfSettings(P, k, run); endTab(); }
    if (kasaKind && tab("Satellite###tkasa", 0, "Callsign, values and picture.")) { drawKasaSettings(P, k, run); endTab(); }
    const bool kapsOnly = k.kind == (int)TxKind::Kaps;   // a position beacon: no songs
    if (kapsOnly && tab("Position###tkaps", 0, "Who you are, where you are and how often it is sent.")) { drawKapsSettings(P, k, run); endTab(); }
    const bool kavlOnly = k.kind == (int)TxKind::Kavl;
    if (kavlOnly && tab("Video###tkavl", 0, "The video, how it is sent and the station's name.")) { drawKavlSettings(s, P, k, run); endTab(); }
    const bool kahyOnly = k.kind == (int)TxKind::Kahy;
    if (kahyOnly && tab("Video###tkahy", 0, "The video and the station's name.")) { drawKahySettings(s, P, k, run); endTab(); }
    const bool tvOnly = k.kind == (int)TxKind::KaanTv || kavlOnly || kahyOnly;   // a video with its own sound: no song lists
    if (k.kind == (int)TxKind::KaanTv && tab("Video###ttv", 0, "The video, its picture and the station's name.")) { drawTvSettings(s, k, run); endTab(); }
    const bool voiceKind = k.kind == (int)TxKind::KaanVoice;
    const bool liteOnly = k.kind == (int)TxKind::KaalLite || (voiceKind && k.voiceMic);   // push to talk: no songs, services or pictures
    if (voiceKind && tab("Voice###tvoice", 0, "KAAN-Voice: the sound and Hold to talk.")) { drawVoiceSettings(s, P, k, run); endTab(); }
    if (k.kind == (int)TxKind::KaalLite && tab("Talk###tlite", 0, "Hold to talk, the text and the speed.")) { drawLiteSettings(s, P, k, run); endTab(); }
    if (!hfOnly && !tvOnly && !liteOnly && !kapsOnly && tab(musicLabel, 0, "What each service plays: songs, a live input, a web stream or data.")) {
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
            ImGui::SeparatorText(many ? "Name and text" : head);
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
                ImGui::SeparatorText("Sound");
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
                        const dect2::kaalm::BroadcastProfile* bigger = widerSignal(s, k, rates);
                        if (bigger && !run) {
                            char t[64];
                            snprintf(t, sizeof t, "Use a wider signal (%.0f kHz)", bigger->widthHz() / 1000);
                            if (ImGui::Button(t)) useWiderSignal(s, k, *bigger, rates);
                        }
                    }
                }
                const int kbpsNow = serviceKbps(k, s.settings.kaalmSlots[i]);
                if (kbpsNow >= 16) {
                    ImGui::BeginDisabled(planNow(s, P).fit.station[i].sent > 0);
                    ImGui::Checkbox("Mono (always the old KAVA)", &s.settings.kaalmSlots[i].mono);
                    ImGui::EndDisabled();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && planNow(s, P).fit.station[i].sent > 0) ImGui::SetTooltip("Not while listeners can skip songs.");
                } else ImGui::TextDisabled("Mono (this bitrate is always mono)");
            }
            ImGui::PushID(i);
            SlotConfig& slotCfg = s.settings.kaalmSlots[i];
            {   // what the service plays: one choice (three checkboxes that overrode each other hid which one won)
                ImGui::SeparatorText("Plays");
                int src = slotCfg.data ? 3 : slotCfg.web ? 1 : P.set.liveInput[i] ? 2 : 0;
                const int was = src;
                ImGui::BeginDisabled(run);
                static const char* kSrc[] = {"Songs", "Web stream", "Live input", "Data"};
                for (int j = 0; j < 4; j++) { if (j) ImGui::SameLine(0, 18); ImGui::RadioButton(kSrc[j], &src, j); }
                ImGui::EndDisabled();
                if (src != was) {
                    if (P.set.liveInput[i] && src != 2) stopLiveInput(i);   // back to songs (or another source): the input is closed
                    slotCfg.data = src == 3; slotCfg.web = src == 1; P.set.liveInput[i] = src == 2;
                }
            }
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
            if (P.set.liveInput[i]) {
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
            drawAlert(P);
        endTab();
    }
    if (!hfOnly && !liteOnly && tab("Pictures and more###textras", 2, "Optional: pictures, links, weather, the show schedule and a file for listeners.")) {
            ImGui::SeparatorText("Logo and slideshow");
            ImGui::TextDisabled("Album covers and .lrc lyrics next to your songs are sent by themselves.");
            if (drawPictureEditor(P.pics, s.backend, 2000, k.stations)) P.ctl.setPictures(P.pics);   // takes effect at the next segment, also while sending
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
        // one collapsible group per family of modes (mode_groups.h); the group holding the chosen kind opens when the choice changes
        static int shownKind = -1;
        const bool kindChanged = shownKind != k.kind;
        shownKind = k.kind;
        for (int gi = 0; gi < kModeGroupCount; gi++) {
            const ModeGroup& g = kModeGroups[gi];
            const ModeEntry* chosen = nullptr;
            for (int i = 0; i < g.count; i++) if (g.modes[i].txKind == k.kind) chosen = &g.modes[i];
            char head[96];
            if (chosen) snprintf(head, sizeof head, "%s - %s selected###modegroup%d", g.title, chosen->name, gi);
            else snprintf(head, sizeof head, "%s###modegroup%d", g.title, gi);
            if (s.expandAll || (kindChanged && chosen)) ImGui::SetNextItemOpen(true);
            if (ImGui::CollapsingHeader(head))
                for (int i = 0; i < g.count; i++) ImGui::RadioButton(g.modes[i].txText, &k.kind, g.modes[i].txKind);
        }
        ImGui::EndDisabled();
    }
    const bool analogKind = k.kind != (int)TxKind::KaalM;
    if (k.kind == (int)TxKind::Kaps) ImGui::TextDisabled("What is sent: on the Position page.");
    else if (hfOnly) ImGui::TextDisabled("What is sent and how fast: on the Message and file page (KASI: the Picture page).");
    else if (liteOnly) ImGui::TextDisabled("Your voice and text go out in one voice channel (2.4 kHz). Hold to talk: on the Talk page.");
    else if (analogKind) {
        if (k.kind == (int)TxKind::KaalFm) {
            ImGui::TextWrapped("Service 1 as FM stereo: any FM radio plays it. Services 2 and 3 are hidden inside the FM signal; only this app plays them. "
                               "Occupies \xC2\xB1%.0f kHz like any FM station.", kKaalFmEdgeHz / 1000);
        } else if (k.kind == (int)TxKind::Kahy)
            ImGui::TextWrapped("The video on the Video page, with its sound, as digital television 350 kHz wide. Listeners need OnAir KAAL 2.8 or newer and pick the mode KAHY-TV.");
        else if (k.kind == (int)TxKind::Kavl)
            ImGui::TextWrapped("The video on the Video page, with its sound, as digital television in a narrow channel (%.0f kHz for the picture size now chosen). "
                               "The station's name goes with it. Listeners need OnAir KAAL 2.7 or newer and pick the mode KAVL.", 1.02 * kavl::videoProfile(k.kavlProfile).symRate / 1000);
        else if (k.kind == (int)TxKind::KaanTv)
            ImGui::TextWrapped("The video on the Video page, with its sound%s, %.0f kHz wide around the frequency: 20 pictures a second, landscape "
                               "or portrait, colour or black and white. The station's name and picture go with it. On a waterfall it is a flat block. "
                               "Listeners need OnAir KAAL 2.6 or newer (2.8 for the narrower profiles), and SimTX's Bandwidth must be %.0f kHz or more.",
                               kaan::tvSoundChannels(k.tvProfile) == 2 ? " in stereo" : " in mono", kaan::tvChannelHz(k.tvProfile) / 1000, kaan::tvFs(k.tvProfile) / 1000);
        else if (k.kind == (int)TxKind::KaanAm) {
            ImGui::TextWrapped("Service 1 as AM for short wave and medium wave: ordinary AM radios play it in clean mono, this app plays it in stereo. "
                               "Listeners need OnAir KAAL 2.8 or newer and pick the mode KAAN-AM stereo with the same width. No names or pictures are sent.");
            ImGui::BeginDisabled(run);
            drawKaanAmWidth(k.kaanAmWidth);
            ImGui::EndDisabled();
            ImGui::TextDisabled("9 or 10 kHz fits a normal broadcast channel. Wider carries more treble.");
        }
        else if (k.kind == (int)TxKind::KaanStereo)
            ImGui::TextWrapped("Service 1 in stereo with sound to 15 kHz, %.1f kHz wide around the frequency. Every beat shows as a wave across the signal on "
                               "a waterfall, but other radios do not turn it into music. Listeners need OnAir KAAL 2.3 or newer. The signal follows the "
                               "sound by about 2 seconds. The station's name, the song and a small picture go with it, in the same width (shown by 2.5 and newer).", kaan::kStereoChannelHz / 1000);
        else if (k.kind == (int)TxKind::Kaan)
            ImGui::TextWrapped("Service 1 in mono with sound to 5 kHz, %.0f kHz wide around the frequency. Quiet passages come out much cleaner than "
                               "on USB. No names or pictures are sent.", kaan::kChannelHz / 1000);
        else if (k.kind == (int)TxKind::KaalAm) {
            if (ImGui::Checkbox("Digital sidebands", &k.amSides)) P.ctl.setAmSidebands(k.amSides);   // works while sending too
            if (k.amSides)
                ImGui::TextWrapped("Service 1 as AM: any AM radio plays it in mono with sound to 7.3 kHz. Two digital sidebands, one on each side of "
                                   "the carrier, carry it in stereo at 32 kbit/s, with the name, song and pictures, for this app. Occupies -%.1f to +%.1f kHz "
                                   "around the carrier.", kKaalAmDigitalHighEdgeHz / 1000, kKaalAmDigitalHighEdgeHz / 1000);
            else
                ImGui::TextWrapped("Plain AM: any AM radio plays it in mono with sound to 7.3 kHz. No digital sound, names or pictures. Occupies -%.1f to "
                                   "+%.1f kHz around the carrier.", kKaalAmPlainWidthHz / 2000, kKaalAmPlainWidthHz / 2000);
        }
        else
{
            ImGui::TextWrapped("Service A as upper sideband, 45 Hz to 11.75 kHz, no carrier.\nListeners with SDR++: bandwidth 12000 (it starts at 2800, which sounds like a telephone) and its volume at half or less "
                               "(higher, it cuts off the peaks and sounds rough).");
            if (ImGui::Checkbox("Cleanest sound", &k.usbClean)) P.ctl.setUsbClean(k.usbClean);   // works while sending too
            ImGui::SameLine();
            ImGui::TextDisabled("Listeners set AGC Attack and AGC Decay in SDR++ to 1.");
        }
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
        if (kaalmPoolOffered((dect2::kaalm::ProfileId)k.profile, k.oldSignal, k.protection)) {
            ImGui::Checkbox("Share bytes between services", &k.sharePool);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kaalmPoolText((dect2::kaalm::ProfileId)k.profile).c_str());
            if (k.sharePool && !planNow(s, P).pool) {
                ImGui::SameLine();
                ImGui::TextDisabled("(only when every service plays music in stereo)");
            }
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
        ImGui::Checkbox("Works with KAAL 1.9 and older", &k.oldSignal);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("On: every version of this app can play the station.\nOff: listeners need a newer version than 1.8. The signal gets through better and has more choices.");
        ImGui::EndDisabled();
    }

    }   // KAAL-M only
    // B. Occupied width, Start / Stop and the status
    if (analogKind || hfOnly || k.kind == (int)TxKind::Kams || k.kind == (int)TxKind::Kaps) {   // what to type into SimTX: the one number a user needs for every kind of signal
        const double need = linkRateNeeded(s, P), now = linkRateNow(s, P);
        ImGui::Text("SimTX sample rate for this signal: %.0f kS/s (%.0f Hz)", need / 1e3, need);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Set SimTX's Bandwidth / sample rate to this number.%s", s.settings.link.matchSignal ? "\nThe link already follows the signal." : "");
        if (!s.settings.link.matchSignal && now + 1 < need) {
            ImGui::PushStyleColor(ImGuiCol_Text, kWarn);
            ImGui::TextWrapped("The link is set to %.0f kS/s, too low for this signal: set it to %.0f kS/s, or turn on Match to signal.", now / 1e3, need / 1e3);
            ImGui::PopStyleColor();
        }
    }
    if (!analogKind && kaalmIsVariant(k.profile)) {
        const auto& cur = signalSent(s, P);
        const double rateNow = linkRateNow(s, P);
        if (s.settings.link.matchSignal) ImGui::Text("Occupies %s kHz - link rate follows the signal: %.0f Hz (set SimTX's Bandwidth to this)", kHzText(cur.widthHz()).c_str(), rateNow);
        else ImGui::Text("Occupies %s kHz - link carries up to %s kHz", kHzText(cur.widthHz()).c_str(), kHzText(kaalmLinkCarriesHz(rateNow)).c_str());
        const std::string msg = kaalmOutputMessage(cur, noLink, rateNow);   // the one warning of the page; Start is never refused
        if (!msg.empty()) { ImGui::PushStyleColor(ImGuiCol_Text, kWarn); ImGui::TextWrapped("%s", msg.c_str()); ImGui::PopStyleColor(); }
    }
    if (run && !noLink) {   // the link takes the signal slower than it is sent: one amber line, gone 3 s after it recovers; Start and Stop work as always
        const LinkThroughputWatch::State lt = P.ctl.linkThroughput();
        if (lt.slow) { ImGui::PushStyleColor(ImGuiCol_Text, kWarn); ImGui::TextWrapped("%s", kaalmSlowLinkMessage(lt.measuredHz, lt.rateHz).c_str()); ImGui::PopStyleColor(); }
    }
            ImGui::SeparatorText("Sound");
    if (ImGui::Checkbox("Broadcast sound (evens out the volume)", &k.broadcastSound)) P.ctl.setBroadcastSound(k.broadcastSound);
    if (ImGui::Checkbox("Microphone", &P.wantMic)) {
        if (P.wantMic) {
            auto mic = std::make_shared<LiveAudioSource>();
            std::string err;
            if (mic->startCapture(gMicId, err)) P.mic = mic; else { P.wantMic = false; P.msg = "Microphone: " + err; }
        } else P.mic.reset();   // a run in progress keeps its own reference
        if (P.ctl.running()) P.msg = "Stop and start the broadcast to use the microphone change.";
    }
            if (!noLink) {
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
                if (ImGui::Checkbox("Save to a WAV file instead of sending", &k.toWav) && k.toWav) k.toRig = false;
                if (ImGui::Checkbox("Output to the radio (sound card) instead of sending", &k.toRig) && k.toRig) k.toWav = false;
                if (k.toRig) {
                    const RigSignal rg = rigSignalNow(s, P);
                    ImGui::TextDisabled("The sound goes to the sound card of the Radio tab; the radio is keyed for you.");
                    if (const std::string wm = rigWidthMessage(rg.widthHz); !wm.empty()) { ImGui::PushStyleColor(ImGuiCol_Text, kWarn); ImGui::TextWrapped("%s", wm.c_str()); ImGui::PopStyleColor(); }
                }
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
    if (P.mic && !liteOnly) {
        ImGui::Button("Hold to talk", ImVec2(150, 46));
        P.talkHeld = ImGui::IsItemActive();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Your voice goes out a few seconds after you speak. Use headphones.");
        ImGui::SameLine();
    }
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
        else if (k.toRig) ImGui::TextDisabled("Sending to the radio");
        else if (P.ctl.status().rfind("sending", 0) == 0) ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "Sending to SimTX: connected");
        else if (P.ctl.status().rfind("connection lost", 0) == 0) ImGui::TextColored(kWarn, "Connection lost. Reconnecting...");
        else if (P.ctl.status() == "stopping") ImGui::TextColored(kWarn, "Stopping...");
        else ImGui::TextColored(kWarn, "Connecting to SimTX...");
        if (P.ctl.peak() >= 0.999f) ImGui::TextColored(kWarn, "The signal is clipping: lower Level under Radio, Advanced.");
    } else if (!P.msg.empty()) { ImGui::PushStyleColor(ImGuiCol_Text, kWarn); ImGui::TextWrapped("%s", P.msg.c_str()); ImGui::PopStyleColor(); }   // wraps at the window edge: the stalled-link text is long
    else ImGui::TextUnformatted("Stopped");
    ImGui::EndGroup();
    if (k.toWav) ImGui::TextDisabled("Output: a WAV file, nothing is sent to SimTX.");
    else if (k.toRig) ImGui::TextDisabled("Output: the radio, nothing is sent to SimTX.");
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
