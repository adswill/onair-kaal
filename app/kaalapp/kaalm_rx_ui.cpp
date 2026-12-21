// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "kaalm_rx_ui.h"
#include "qr.h"
#include <map>
#include <filesystem>
#include "rich_text.h"
#include "update_check.h"
#include "guide_ui.h"
#include "app_state.h"
#include "auto_rx.h"
#include "kaal_style.h"
#include "kaalm_rx.h"
#include "tv_screen.h"
#include "perf_timers.h"
#include "overview_ui.h"
#include "picture_prep.h"
#include "settings.h"
#include "../gfx/gfx.h"
#include "../ui/theme.h"
#include "christmas.h"
#include "dect2/kaalm/generator.h"
#include "imgui.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#include "dect2/common/incognito.h"
#include <fstream>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <ctime>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace kaalapp {

namespace {

struct Ui {
    gfx::Backend* backend = nullptr;
    std::unique_ptr<gfx::Image> pic;
    std::map<uint64_t, std::unique_ptr<gfx::Image>> thumbImages;   // small covers of Up next, by a hash of their bytes
    std::vector<std::pair<int, std::unique_ptr<gfx::Image>>> thumbOld;   // dropped covers: freed two frames later (a draw list may still use them)
    int picW = 0, picH = 0;
    uint64_t picSeq = ~0ull;
    int64_t picKey = -1;      // id + owner of the picture in the texture
    // the slideshow: the picture shown (id + owner), since when, and where it is in the list
    int64_t slideKey = -1, slideFirst = -1;
    double slideSince = 0;
    int slidePos = 0, slideCount = 0;
    std::unique_ptr<gfx::Image> stationPic;   // small, next to the station name, when the large one is a service's own
    int stationPicW = 0, stationPicH = 0;
    float volume = 0.8f;
    bool muted = false;
    std::string histKey;                                       // the station the played list belongs to
    std::vector<std::pair<std::string, std::string>> played;   // time, title: the last now-playing titles, newest last
};
Ui& U() { static Ui u; return u; }

void uploadPicture(const KaalmPicture& k) {
    int w = 0, h = 0;
    uint8_t* px = decodeReceived(k.jpeg.data(), k.jpeg.size(), w, h);
    if (!px) { setPicture(nullptr, 0, 0); return; }
    setPicture(px, w, h);
    freeDecoded(px);
}

// The texture of a song's small cover, made once and kept.
ImTextureID thumbTexture(const std::vector<Thumb>& list, const std::string& title) {
    Ui& u = U();
    const Thumb* t = thumbFor(list, title);
    if (!t || !u.backend) return ImTextureID(0);
    // keyed by a hash, not a copy of the JPEG made for every entry on every frame
    uint64_t key = 1469598103934665603ull ^ t->jpeg.size();
    for (uint8_t b : t->jpeg) key = (key ^ b) * 1099511628211ull;
    const int frame = ImGui::GetFrameCount();
    while (!u.thumbOld.empty() && u.thumbOld.front().first < frame - 2) u.thumbOld.erase(u.thumbOld.begin());
    auto it = u.thumbImages.find(key);
    if (it == u.thumbImages.end()) {
        if (u.thumbImages.size() >= 32) {   // a station that sends a cover per song: start over instead of showing none after 64 songs
            for (auto& e : u.thumbImages) u.thumbOld.emplace_back(frame, std::move(e.second));
            u.thumbImages.clear();
        }
        int w = 0, h = 0;
        uint8_t* px = decodeReceived(t->jpeg.data(), t->jpeg.size(), w, h);
        std::unique_ptr<gfx::Image> img;   // stays empty for a cover that cannot be read: remembered, not decoded again every frame
        if (px) {
            img.reset(u.backend->createImage(w, h, 0xff000000u));
            if (img) img->update(0, 0, w, h, reinterpret_cast<const uint32_t*>(px));
            freeDecoded(px);
        }
        it = u.thumbImages.emplace(key, std::move(img)).first;
    }
    return it->second ? (ImTextureID)it->second->texture() : ImTextureID(0);
}

void uploadStationPicture(const KaalmPicture& k) {
    Ui& u = U();
    int w = 0, h = 0;
    uint8_t* px = decodeReceived(k.jpeg.data(), k.jpeg.size(), w, h);
    if (px && h > 0 && u.backend) {
        u.stationPic.reset(u.backend->createImage(w, h, 0xff000000u));
        u.stationPicW = w; u.stationPicH = h;
        if (u.stationPic) u.stationPic->update(0, 0, w, h, reinterpret_cast<const uint32_t*>(px));
    }
    freeDecoded(px);
}

// ---- the demo: a synthetic two-station broadcast with metadata, a song guide and a picture, fed in a loop by a thread (screenshots, no radio) ----
struct DemoTrack { const char* title; int sec; };
struct DemoStation { const char* name; const char* callsign; const char* country; const char* lang; const char* bio; double hz; int doneSec; std::vector<DemoTrack> tracks; dect2::kaalm::ServiceTheme theme = dect2::kaalm::ServiceTheme::None; };
struct DemoSignal {
    std::unique_ptr<AutoReceiver> rx;
    std::thread th;
    std::atomic<bool> run{true};
    ~DemoSignal() { run = false; if (th.joinable()) th.join(); }
};
struct Demo {
    std::unique_ptr<DemoSignal> a, b;   // b: a second tuned signal, with ONAIR_KAALM_DEMO=4 (four channels in all)
};

void jpegBytes(void* ctx, void* data, int size) {
    auto* v = static_cast<std::vector<uint8_t>*>(ctx);
    v->insert(v->end(), (uint8_t*)data, (uint8_t*)data + size);
}

std::unique_ptr<DemoSignal> startDemoSignal(dect2::kaalm::ProfileId prof, const std::vector<DemoStation>& st, int playSlot,
                                            dect2::kaalm::ProtectionLevel level = dect2::kaalm::ProtectionLevel::Standard) {
    auto d = std::make_unique<DemoSignal>();
    d->rx = std::make_unique<AutoReceiver>();
    d->rx->setSilent(true);
    d->rx->configure(48000);
    if (playSlot >= 0) d->rx->setPlaySlot(playSlot);
    DemoSignal* dp = d.get();
    d->th = std::thread([dp, prof, st, level] {
        using namespace dect2::kaalm;
        const double sec = 36 * 2.4;   // long enough for the whole song guide to arrive (it is sent slowly) before the loop restarts
        Generator g;
        if (level == ProtectionLevel::Standard) g.setProfile(prof); else g.setProfile(prof, level);
        for (size_t i = 0; i < st.size(); i++) {
            std::vector<float> x((size_t)(sec * 48000) * 2);
            for (size_t k = 0; k < x.size() / 2; k++) {
                const float v = (float)(0.3 * std::sin(2 * M_PI * st[i].hz * (double)k / 48000.0));
                x[2 * k] = v; x[2 * k + 1] = v * 0.9f;
            }
            SlotInput in; in.pcm = std::move(x); in.name = st[i].name; in.callsign = st[i].callsign;
            g.setSlot((int)i, in);
            StationMetadata md;
            md.stationName = st[i].name; md.callsign = st[i].callsign; md.nowPlaying = st[i].tracks.empty() ? "" : st[i].tracks[0].title;
            md.country = st[i].country; md.language = st[i].lang; md.bio = st[i].bio; md.theme = st[i].theme;
            g.setSlotMetadata((int)i, md);
            GuideSchedule gs;
            gs.trackCount = (uint16_t)st[i].tracks.size();
            double start = -(double)st[i].doneSec;   // the first track is already this far along when the render starts
            for (size_t k = 0; k < st[i].tracks.size(); k++) {
                GuideTrack t; t.counter = (uint16_t)(k + 1); t.title = st[i].tracks[k].title; t.durationSec = (uint16_t)st[i].tracks[k].sec; t.startSec = start;
                gs.tracks.push_back(t);
                start += st[i].tracks[k].sec;
            }
            g.setSlotGuide((int)i, gs);
        }
        Picture pic;
        pic.id = 1; pic.title = "Test card";
        {
            std::vector<unsigned char> rgb(128 * 128 * 3);
            for (int y = 0; y < 128; y++)
                for (int x = 0; x < 128; x++) { rgb[(size_t)(y * 128 + x) * 3] = (unsigned char)(x * 2); rgb[(size_t)(y * 128 + x) * 3 + 1] = (unsigned char)(y * 2); rgb[(size_t)(y * 128 + x) * 3 + 2] = 160; }
            stbi_write_jpg_to_func(jpegBytes, &pic.data, 128, 128, 3, rgb.data(), 85);
        }
        std::vector<Picture> sent{pic};
        if (st[0].theme != ServiceTheme::None) {   // the first service also has a cover and the words of its song
            Picture cover = pic; cover.id = 2; cover.owner = 1; cover.title = st[0].tracks[0].title;
            Lyrics l; l.song = 1;
            for (int n = 0; n < 60; n++) {
                static const char* kWords[] = {"The lamps are lit along the street", "and quiet snow is coming down", "we hear the bells, we hear our feet", "and sing the long way home through town"};
                LyricLine line; line.at = n * 5.0; line.text = kWords[n % 4];
                l.lines.push_back(line);
            }
            const std::string p = packLyrics(l);
            Picture words; words.id = 3; words.owner = 1; words.contentType = (uint8_t)kContentLyrics; words.data.assign(p.begin(), p.end());
            sent = {cover, words, pic};
        }
        for (int s = 0; s < 2; s++) {   // two slides of the station
            Picture slide; slide.id = (uint16_t)(10 + s); slide.contentType = (uint8_t)kContentSlide; slide.displaySeconds = (uint8_t)slideSecondsCode(8);
            std::vector<unsigned char> rgb(160 * 120 * 3);
            for (int y = 0; y < 120; y++)
                for (int x = 0; x < 160; x++) { unsigned char* q = &rgb[(size_t)(y * 160 + x) * 3]; q[0] = (unsigned char)(s ? 40 + y : 200 - x / 2); q[1] = (unsigned char)(s ? 90 + x / 2 : 60 + y); q[2] = (unsigned char)(s ? 200 : 70); }
            stbi_write_jpg_to_func(jpegBytes, &slide.data, 160, 120, 3, rgb.data(), 85);
            sent.push_back(slide);
        }
        g.setPictures(sent);
        const std::vector<dect2::cf32> iq = g.renderBaseband();
        size_t o = 0;
        while (dp->run) {
            const size_t n = std::min<size_t>(4800, iq.size() - o);
            dp->rx->feed(iq.data() + o, n);
            o = (o + n) % iq.size();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    });
    return d;
}

std::unique_ptr<Demo> g_demo;
bool g_demoStopped = false;

Demo* demo() {
    std::unique_ptr<Demo>& d = g_demo;
    const char* e = std::getenv("ONAIR_KAALM_DEMO");
    if (!e || g_demoStopped) return nullptr;
    if (d) return d.get();
    d = std::make_unique<Demo>();
    const char* sl = std::getenv("ONAIR_KAALM_DEMO_SLOT");   // developer: open on slot N
    if (std::string(e) == "level" || std::string(e) == "rings") {   // one station of the new signal, 32 kbit/s, medium or strong with rings
        const bool rings = std::string(e) == "rings";
        d->a = startDemoSignal(dect2::kaalm::widthProfileId(1, 1, rings ? dect2::kaalm::SignalVariant::Strong : dect2::kaalm::SignalVariant::Weak), {
            {"Adstation", "KRIS", "LT", "lt", "A synthetic station for checking the layout of the receive panel.", 440, 83,
             {{"AC/DC - Thunderstruck", 292}, {"Queen - Don't Stop Me Now", 209}, {"Pink Floyd - Time", 413}}}}, -1, rings ? dect2::kaalm::ProtectionLevel::StrongRings : dect2::kaalm::ProtectionLevel::Medium);
        return d.get();
    }
    if (std::string(e) == "christmas") {   // service 1 with the Christmas theme, service 2 without
        d->a = startDemoSignal(dect2::kaalm::ProfileId::Layered2x24, {
            {"Winter Wave", "XMAS", "LT", "en", "A synthetic station for checking the look of a service with a theme.", 440, 83,
             {{"Adstation Choir - Snow over the Harbour", 292}, {"The Lanterns - Long Way Home", 209}, {"Northern Brass - Midnight Bells", 301}, {"Adstation Choir - First Frost", 241}},
             dect2::kaalm::ServiceTheme::Christmas},
            {"Second Wave", "WAVE", "GB", "en", "The second service of the pair, without a theme.", 660, 31, {{"Night Owls - Blue Hour", 447}, {"Night Owls - Last Train", 316}}}},
            sl ? std::atoi(sl) : -1);
        return d.get();
    }
    d->a = startDemoSignal(dect2::kaalm::ProfileId::Layered2x24, {
        {"Adstation", "KRIS", "LT", "lt", "A synthetic station for checking the layout of the receive panel: the text is long enough to need the scroll bar, so a listener can read all of it.", 440, 83,
         {{"AC/DC - Thunderstruck", 292}, {"Queen - Don't Stop Me Now", 209}, {"Daft Punk - Digital Love", 301}, {"Pink Floyd - Time", 413}, {"Moby - Porcelain", 241}, {"Radiohead - Nude", 255}}},
        {"Second Wave", "WAVE", "GB", "en", "The second station of the pair, with its own name, callsign, song and description.", 660, 31,
         {{"Joy Division - Blue Monday", 447}, {"New Order - Age of Consent", 316}, {"The Cure - Lovesong", 209}, {"Depeche Mode - Enjoy the Silence", 372}}}},
        sl ? std::atoi(sl) : -1);
    if (std::string(e) == "4")
        d->b = startDemoSignal(dect2::kaalm::ProfileId::Strong2x32, {
            {"Harbour FM", "HRBR", "LT", "lt", "Local news every hour, talk shows in the evening and old records at night.", 523, 152,
             {{"Morning News - Headlines", 330}, {"Kings of Leon - Use Somebody", 231}, {"Weather and Traffic", 120}}},
            {"Night Owl", "OWL", "LV", "en", "", 784, 12,
             {{"Massive Attack - Teardrop", 330}, {"Portishead - Roads", 302}}}},
            -1);
    return d.get();
}

}  // namespace

void kaalmRxSetBackend(gfx::Backend* b) { U().backend = b; }

void kaalmRxDemoStop() {   // before the program exits: the feeding threads must not run while the statics they use are torn down (exit code 139 at exit)
    g_demoStopped = true;
    g_demo.reset();
}

AutoReceiver* kaalmRxDemo() {
    Demo* d = demo();
    return d ? d->a->rx.get() : nullptr;
}

void kaalmRxDemoSkip(AutoView& v) {   // ONAIR_KAALM_DEMO_SKIP: 1 the next song is still on its way, 2 it is there, 3 skipped
    const char* e = std::getenv("ONAIR_KAALM_DEMO_SKIP");
    if (!e || !g_demo || v.kind == AutoKind::Searching) return;
    v.skip.offered = true; v.skip.possible = *e != '1'; v.skip.ahead = *e == '3';
    if (!v.guide.upcoming.empty()) v.skip.title = v.guide.upcoming[0].title;
}

std::vector<StationView> kaalmRxDemoStations() {
    std::vector<StationView> v;
    Demo* d = demo();
    if (!d) return v;
    auto add = [&](const DemoSignal& s, int id, double hz, bool selected) {
        const AutoView av = s.rx->view();
        StationView x;
        x.id = id; x.freqHz = hz; x.bwHz = 20000; x.snrDb = av.snrDb; x.state = av.kind == AutoKind::Searching ? 1 : 2; x.selected = selected;
        x.warm = av.kind != AutoKind::Searching; x.name = av.stationName; x.callsign = av.callsign; x.kind = "Audio";
        if (av.kind != AutoKind::Searching) { x.channels = channelTabs(av); x.slot = av.selected; }
        v.push_back(std::move(x));
    };
    add(*d->a, 1, 144.8e6, true);
    if (d->b) add(*d->b, 2, 145.2e6, false);
    return v;
}

void setPicture(const unsigned char* rgba, int w, int h) {
    Ui& u = U();
    if (!rgba || w <= 0 || h <= 0 || !u.backend) { u.pic.reset(); u.picW = u.picH = 0; return; }
    if (!u.pic || u.picW != w || u.picH != h) { u.pic.reset(u.backend->createImage(w, h, 0xff000000u)); u.picW = w; u.picH = h; }
    if (u.pic) u.pic->update(0, 0, w, h, reinterpret_cast<const uint32_t*>(rgba));
}


void drawSignalLine(const AutoView& v, bool on) {
    if (!on && v.kind == AutoKind::Searching) { ImGui::TextDisabled("Not connected."); return; }
    if (v.kind == AutoKind::Searching) {
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.f), "%s", v.status.empty() ? "Searching..." : v.status.c_str());
        if (!v.searchNote.empty()) { ImGui::SameLine(0, 12); ImGui::TextDisabled("%s", v.searchNote.c_str()); }
        return;
    }
    ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "Locked");
    if (!v.quality.empty()) { ImGui::SameLine(0, 12); ImGui::TextUnformatted(v.quality.c_str()); }
    ImGui::SameLine(0, 12);
    ImGui::ProgressBar(v.signal, ImVec2(110, ImGui::GetTextLineHeight()), "");
    ImGui::SameLine();
    if (const std::string t = signalText(v); !t.empty()) { ImGui::TextUnformatted(t.c_str()); ImGui::SameLine(0, 12); }
    if (v.needDb > 0) ImGui::TextDisabled("You have %.0f dB", (double)v.snrDb);
    else ImGui::TextDisabled("Signal %.0f dB", (double)v.snrDb);
    if (!v.status.empty()) { ImGui::SameLine(0, 12); ImGui::TextDisabled("%s", v.status.c_str()); }
}

// The listener's own position, for the distance to the transmitter; kept in a small file of its own.
std::string& myPosition() {
    static std::string pos = [] { std::ifstream f(configDir() + "/myposition.txt"); std::string l; std::getline(f, l); return l; }();
    return pos;
}

void centred(const std::string& t, bool bright) {
    const float w = ImGui::GetContentRegionAvail().x, tw = ImGui::CalcTextSize(t.c_str()).x;
    if (tw < w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - tw) * 0.5f);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(bright ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", t.c_str());
    ImGui::PopStyleColor();
}

// The line being sung, large, between the one before and the two that follow.
void drawLyrics(const Lyrics& l, double sec) {
    const int now = l.lineAt(sec);
    for (int i = now - 1; i <= now + 2; i++) {
        const bool on = i == now;
        ImGui::PushFont(nullptr, on ? 26.f : 19.f);
        centred(i >= 0 && i < (int)l.lines.size() ? l.lines[(size_t)i].text : std::string(" "), on);
        ImGui::PopFont();
    }
}

// Station text, word wrapped; a web address in it is clicked like in a browser.
void drawRich(const std::string& s, bool dim) {
    const float left = ImGui::GetCursorPosX(), right = left + ImGui::GetContentRegionAvail().x;
    float x = left;
    bool first = true;
    int n = 0;
    static std::map<std::string, std::vector<RichPart>> parsed;   // parsed once per text, not every frame
    if (parsed.size() > 16) parsed.clear();
    auto it = parsed.find(s);
    if (it == parsed.end()) it = parsed.emplace(s, parseRich(s)).first;
    for (const RichPart& part : it->second) {
        for (size_t i = 0; i < part.text.size();) {
            if (part.text[i] == '\n') { if (first) ImGui::NewLine(); first = true; x = left; i++; continue; }
            size_t end = part.text.find_first_of(" \n", i);
            if (end == std::string::npos) end = part.text.size();
            else if (part.text[end] == ' ') end++;
            const std::string word = part.text.substr(i, end - i);
            const float w = ImGui::CalcTextSize(word.c_str()).x;
            i = end;
            if (!first && x + w <= right) ImGui::SameLine(0, 0);
            else x = left;
            first = false;
            x += w;
            if (part.url.empty()) {
                if (dim) ImGui::TextDisabled("%s", word.c_str()); else ImGui::TextUnformatted(word.c_str());
                continue;
            }
            ImGui::PushID(n++);
            const ImVec4 blue(0.40f, 0.66f, 1.f, 1.f);
            ImGui::PushStyleColor(ImGuiCol_Text, blue);
            ImGui::TextUnformatted(word.c_str());
            ImGui::PopStyleColor();
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddLine(ImVec2(a.x, b.y), ImVec2(b.x, b.y), ImGui::GetColorU32(blue));
            if (ImGui::IsItemHovered()) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); ImGui::SetTooltip("Open in your browser"); }
            if (ImGui::IsItemClicked() && safeWebLink(part.url)) openInBrowser(part.url.c_str());
            ImGui::PopID();
        }
    }
}

void drawQr(const std::string& text) {
    static std::map<std::string, Qr> made;   // the code is built once per text, not every frame (it tries all eight masks)
    if (made.size() > 16) made.clear();
    auto it = made.find(text);
    if (it == made.end()) it = made.emplace(text, makeQr(text)).first;
    const Qr& q = it->second;
    if (!q.size) { ImGui::TextDisabled("Too long for a QR code."); return; }
    const float m = std::max(3.f, std::floor(220.f / (float)(q.size + 8))), side = m * (float)(q.size + 8);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + side, p.y + side), IM_COL32_WHITE);
    for (int y = 0; y < q.size; y++)
        for (int x = 0; x < q.size; x++)
            if (q.at(x, y)) dl->AddRectFilled(ImVec2(p.x + (float)(x + 4) * m, p.y + (float)(y + 4) * m), ImVec2(p.x + (float)(x + 5) * m, p.y + (float)(y + 5) * m), IM_COL32_BLACK);
    ImGui::Dummy(ImVec2(side, side));
}

void drawStationInfo(const StationInfo& i) {
    if (!i.weather.empty()) ImGui::TextWrapped("Weather: %s", i.weather.c_str());
    const std::pair<const char*, const std::string*> links[] = {{"Website", &i.website}, {"Email", &i.email}, {"Social", &i.social}};
    for (const auto& l : links) {
        if (l.second->empty()) continue;
        ImGui::PushID(l.first);
        // text from the air is only shown and copied, never opened by the program
        ImGui::Text("%s: %s", l.first, l.second->c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(l.second->c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("QR code")) ImGui::OpenPopup("qr");
        if (ImGui::BeginPopup("qr")) {   // scan it with a phone; the text stands under it so you see where it leads
            const bool mail = std::string(l.first) == "Email";
            drawQr((mail ? "mailto:" : "") + *l.second);
            ImGui::TextUnformatted(l.second->c_str());
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (i.hasPosition) {
        ImGui::Text("Transmitter: %.4f, %.4f", i.lat, i.lon);
        std::string& mine = myPosition();
        char b[48];
        snprintf(b, sizeof b, "%s", mine.c_str());
        ImGui::SetNextItemWidth(200);
        if (ImGui::InputTextWithHint("My position", "latitude, longitude", b, sizeof b)) {
            setMyListenPosition(b);
        }
        double lat = 0, lon = 0;
        if (parsePosition(mine, lat, lon)) {
            static const char* kPoint[8] = {"north", "north east", "east", "south east", "south", "south west", "west", "north west"};
            const double br = bearingDeg(lat, lon, i.lat, i.lon);
            ImGui::Text("%.1f km away, to the %s (%.0f degrees)", distanceKm(lat, lon, i.lat, i.lon), kPoint[(int)((br + 22.5) / 45) % 8], br);
        }
    }
    if (!i.schedule.empty()) {
        const std::time_t t = std::time(nullptr);
        std::tm ltv{};
#ifdef _WIN32
        localtime_s(&ltv, &t);
#else
        localtime_r(&t, &ltv);
#endif
        const std::tm* lt = &ltv;
        const int on = showAt(i.schedule, lt ? lt->tm_hour * 60 + lt->tm_min : 0);
        ImGui::TextDisabled("Schedule");
        for (size_t n = 0; n < i.schedule.size(); n++) {
            if ((int)n == on) ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s   on now", showText(i.schedule[n]).c_str());
            else ImGui::TextUnformatted(showText(i.schedule[n]).c_str());
        }
    }
}

// saved only when asked, never opened by the program
bool saveReceivedFile(const KaalmFile& file, std::string& path) {
    const std::string dir = configDir() + "/downloads";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    path = dir + "/" + safeFileName(file.name);
    dect2::SaveStream f(path, std::ios::trunc | std::ios::binary);
    if (f) f.write(reinterpret_cast<const char*>(file.data.data()), (std::streamsize)file.data.size());
    return (bool)f;
}

std::string myListenPosition() { return myPosition(); }
void setMyListenPosition(const std::string& p) {
    myPosition() = p;
    dect2::SaveStream f(configDir() + "/myposition.txt", std::ios::trunc);
    if (f) f << p << "\n";
}

static void drawFile(const KaalmFile& file) {
    static std::string saved, savedName;
    ImGui::Text("%s  (%zu KB)", file.name.c_str(), (file.data.size() + 1023) / 1024);
    ImGui::SameLine();
    if (ImGui::SmallButton("Save")) {
        if (!saveReceivedFile(file, saved)) saved = "The file could not be saved.";
        savedName = file.name;
    }
    if (!saved.empty() && savedName == file.name) ImGui::TextDisabled("%s", saved.c_str());
}

void drawKasaReceived(const KasaView& k) {
    const auto& v = k.v;
    if (v.packets <= 0) return;
    Ui& u = U();
    ImGui::Text("%s   %d packets, %s%s", v.callsign.empty() ? "KASA" : v.callsign.c_str(), v.packets, v.profile == dect2::narrow::Profile::Fast ? "Fast" : "Balanced", v.locked ? ", following the signal" : "");
    if (!v.tm.empty() && ImGui::BeginTable("##kasatm", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg, ImVec2(360, 0))) {
        for (const auto& r : v.tm) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(r.name.c_str());
            ImGui::TableNextColumn(); ImGui::Text("%.2f", (double)r.value);
            ImGui::TableNextColumn(); ImGui::TextDisabled("%s", r.unit.c_str());
        }
        ImGui::EndTable();
    }
    const int w = v.pp.width(), h = v.pp.height();
    static std::unique_ptr<gfx::Image> img;
    static int iw = 0, ih = 0, irev = -1;
    if (v.total > 0 && v.rgb.size() == (size_t)w * h * 3 && u.backend) {
        if (!img || iw != w || ih != h) { img.reset(u.backend->createImage(w, h, 0xff000000u)); iw = w; ih = h; irev = -1; }
        if (img && irev != v.pictureRev) {
            std::vector<uint32_t> px((size_t)w * h);
            for (size_t i = 0; i < px.size(); i++) px[i] = 0xff000000u | ((uint32_t)v.rgb[i * 3 + 2] << 16) | ((uint32_t)v.rgb[i * 3 + 1] << 8) | v.rgb[i * 3];
            img->update(0, 0, w, h, px.data());
            irev = v.pictureRev;
        }
        if (img) ImGui::Image((ImTextureID)img->texture(), ImVec2((float)w * 3.f, (float)h * 3.f));
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::Text("Picture %d of %d pieces", v.have, v.total);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const int per = 24;
        for (size_t i = 0; i < v.chunkMap.size(); i++) {
            const float x = p.x + (float)(i % per) * 9.f, y = p.y + (float)(i / per) * 9.f;
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + 7.f, y + 7.f), v.chunkMap[i] ? IM_COL32(90, 200, 120, 255) : IM_COL32(70, 70, 70, 255));
        }
        ImGui::Dummy(ImVec2((float)per * 9.f, (float)((v.chunkMap.size() + per - 1) / per) * 9.f + 4.f));
        ImGui::EndGroup();
    }
}

void drawKasiReceived(const KasiView& k) {
    Ui& u = U();
    if (k.pictures.empty() && !k.arriving) { ImGui::TextDisabled(k.on ? "Listening for a picture..." : "Waiting for sound..."); return; }
    static std::vector<std::unique_ptr<gfx::Image>> imgs(5);   // 0..3 the pictures, 4 the send still arriving
    static int revs[5] = {-1, -1, -1, -1, -1}, ws[5] = {}, hs[5] = {};
    const size_t total = k.pictures.size() + (k.arriving ? 1 : 0);
    for (size_t n = 0; n < total; n++) {
        const bool live = k.arriving && n == 0;
        const size_t i = live ? 4 : n - (k.arriving ? 1 : 0);   // image slot
        const KasiPicture& p = live ? k.live : k.pictures[i];
        if (u.backend && p.w > 0 && p.rgb.size() == (size_t)p.w * p.h * 3) {
            if (!imgs[i] || ws[i] != p.w || hs[i] != p.h) { imgs[i].reset(u.backend->createImage(p.w, p.h, 0xff000000u)); ws[i] = p.w; hs[i] = p.h; revs[i] = -1; }
            if (imgs[i] && revs[i] != p.rev) {
                std::vector<uint32_t> px((size_t)p.w * p.h);
                for (size_t j = 0; j < px.size(); j++) px[j] = 0xff000000u | ((uint32_t)p.rgb[j * 3 + 2] << 16) | ((uint32_t)p.rgb[j * 3 + 1] << 8) | p.rgb[j * 3];
                imgs[i]->update(0, 0, p.w, p.h, px.data());
                revs[i] = p.rev;
            }
            const float sc = n == 0 ? std::min(2.f, 480.f / (float)p.w) : std::min(1.f, 160.f / (float)p.w);
            if (imgs[i]) ImGui::Image((ImTextureID)imgs[i]->texture(), ImVec2((float)p.w * sc, (float)p.h * sc));
        }
        ImGui::Text("%s  %s  %d x %d  signal %.0f dB", p.callsign.empty() ? "(no callsign)" : p.callsign.c_str(), p.mode.c_str(), p.w, p.h, p.snrDb);
        ImGui::TextDisabled("%s", kasiVariantText(p.quality, p.reach).c_str());
        if (live) ImGui::Text("Arriving: heard %.0f %%", p.heard * 100.0);
        else if (p.heard < 0.99 || p.takes > 1) {
            std::string t;
            if (p.heard < 0.99) t = "heard " + std::to_string((int)std::lround(p.heard * 100.0)) + " %";
            if (p.takes > 1) t += std::string(t.empty() ? "" : ", ") + std::to_string(p.takes) + " sends combined";
            ImGui::Text("%s", t.c_str());
        }
        if (live) { ImGui::Separator(); continue; }
        char b[40]; snprintf(b, sizeof b, "Save picture##kasi%zu", i);
        if (ImGui::Button(b)) saveKasiPicture(p, "kasi_" + (p.callsign.empty() ? std::string("picture") : p.callsign) + "_" + std::to_string(p.rev) + ".png");
        ImGui::Separator();
    }
}

void drawKavlReceived(const KavlView& k, gfx::Backend* backend, GLFWwindow* window, float maxW, float maxH) {
    if (!k.on && !k.nv12) { ImGui::TextDisabled("Listening for KAVL video..."); return; }
    ImGui::Text("%s%s%s", k.station.empty() ? "KAVL" : k.station.c_str(), k.callsign.empty() ? "" : "   ", k.callsign.c_str());
    if (k.kahyLevel >= 0) { static const char* const kNames[] = {"basic", "fair", "good", "best"}; ImGui::Text("Picture: %s   (signal %.0f dB)", kNames[std::min(3, k.kahyLevel)], k.snrDb); }
    ImGui::TextDisabled("%s%s%s   %ld packets lost%s", k.profile.empty() ? "finding the profile..." : k.profile.c_str(), k.sound.empty() ? "" : "   Sound: ", k.sound.c_str(), k.lost, k.on ? "" : "   (signal gone)");
    if (k.w <= 0 || !k.nv12 || !backend) return;
    // the same screen as KAAN-TV (Full screen, Pop out, Esc or double-click to leave); the GPU turns the NV12 picture into colour
    TvScreenIn ti;
    ti.backend = backend;
    ti.window = window;
    ti.title = k.station.empty() ? "KAVL" : k.station;
    const int w = k.w, h = k.h, rev = k.pictureRev;
    const auto pic = k.nv12;
    ti.source = [pic, w, h, rev](int& ow, int& oh, uint64_t& seq) -> std::shared_ptr<const std::vector<uint8_t>> {
        if (seq == (uint64_t)rev) return nullptr;
        seq = (uint64_t)rev; ow = w; oh = h;
        return pic;
    };
    const float roomH = maxH - ImGui::GetCursorPosY() + ImGui::GetCursorStartPos().y;
    const float width = std::min(ImGui::GetContentRegionAvail().x, maxW);
    drawTvScreen(ti, width, std::max(60.f, std::min(roomH, (float)k.h * (width / (float)k.w) + ImGui::GetFrameHeightWithSpacing() + 4.f)));
}

void drawKacwReceived(const KacwView& k) {
    ImGui::PushTextWrapPos(0);
    if (!k.on && k.morse.empty() && k.ear.empty() && k.machine.empty()) ImGui::TextDisabled("Listening for Morse, Ear and Machine text...");
    else if (k.tones) ImGui::TextDisabled("Tone at %.0f Hz, about %.0f words a minute", k.pitchHz, k.wpm);
    ImGui::SeparatorText("Morse");
    ImGui::TextUnformatted(k.morse.empty() ? "-" : k.morse.c_str());
    ImGui::SeparatorText("Ear");
    ImGui::TextUnformatted(k.ear.empty() ? "-" : k.ear.c_str());
    ImGui::SeparatorText("Machine");
    if (k.machine.empty()) ImGui::TextUnformatted("-");
    for (const std::string& m : k.machine) ImGui::TextUnformatted(m.c_str());
    ImGui::PopTextWrapPos();
}

void drawHfReceived(const KaalHfView& h) {
    if (h.texts.empty() && h.file.data.empty() && h.need == 0) return;
    ImGui::PushTextWrapPos(0);
    for (size_t i = 0; i < h.texts.size(); i++) {
        ImGui::PushID((int)i);
        if (i == 0) { ImGui::PushFont(nullptr, 24.f); ImGui::TextUnformatted(h.texts[i].c_str()); ImGui::PopFont(); }
        else { if (i == 1) ImGui::SeparatorText("Earlier"); ImGui::TextUnformatted(h.texts[i].c_str()); }
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(h.texts[i].c_str());
        ImGui::PopID();
    }
    ImGui::PopTextWrapPos();
    if (!h.file.data.empty()) { ImGui::SeparatorText("File"); drawFile(h.file); }
    if (h.need > 0) {
        ImGui::Spacing();
        ImGui::TextDisabled("Receiving: %d of %d pieces", h.have, h.need);
        ImGui::ProgressBar((float)h.have / (float)h.need, ImVec2(std::min(420.f, ImGui::GetContentRegionAvail().x), 0));
    }
}

void drawStationTab(const AutoView& v) {
    if (const Ui& u = U(); u.stationPic && u.stationPicH > 0) ImGui::Image(u.stationPic->texture(), ImVec2(96.f * u.stationPicW / u.stationPicH, 96.f));
    if (!v.broadcastName.empty()) { ImGui::PushFont(nullptr, 24.f); ImGui::TextUnformatted(v.broadcastName.c_str()); ImGui::PopFont(); }
    if (!v.country.empty() || !v.language.empty()) ImGui::TextDisabled("%s", (v.country + (v.country.empty() || v.language.empty() ? "" : " / ") + v.language).c_str());
    if (!v.bio.empty()) { ImGui::PushID("about"); drawRich(v.bio, false); ImGui::PopID(); }
    if (v.profileText == "KAAL-HF") ImGui::TextDisabled("Messages and files over short wave.");
    else if (v.info.empty() && v.bio.empty() && v.file.data.empty()) ImGui::TextDisabled("This station has not sent any information.");
    else if (!v.info.empty()) { ImGui::Spacing(); drawStationInfo(v.info); }
    if (!v.file.data.empty() && v.profileText != "KAAL-HF") { ImGui::SeparatorText("File from the station"); drawFile(v.file); }
    Ui& u = U();
    if (!u.played.empty()) {
        ImGui::SeparatorText("Played so far");
        for (size_t i = u.played.size(); i-- > 0;) { ImGui::TextDisabled("%s", u.played[i].first.c_str()); ImGui::SameLine(); ImGui::TextWrapped("%s", u.played[i].second.c_str()); }
    }
}

void drawOnAir(const AutoView& v, OnAirIO& io, OnAirOut& out) {
    Ui& u = U();
    if (v.kind == AutoKind::Searching) return;
    if (v.profileText == "KAAL-HF") {
        ImGui::PushFont(nullptr, 30.f);
        ImGui::TextUnformatted(v.stationName.c_str());
        ImGui::PopFont();
        ImGui::TextDisabled("%s%s%s", v.callsign.empty() || v.callsign == v.stationName ? "" : v.callsign.c_str(), v.callsign.empty() || v.callsign == v.stationName ? "" : "  -  ", v.format.c_str());
        ImGui::Spacing();
        drawHfReceived(v.hf);
        return;
    }
    if (v.alert.active()) {   // the station's alert, above everything: red for an emergency, amber for traffic, blue otherwise
        const ImU32 bg = v.alert.kind == AlertKind::Emergency ? IM_COL32(190, 30, 30, 255) : v.alert.kind == AlertKind::Traffic ? IM_COL32(205, 130, 0, 255) : IM_COL32(40, 95, 185, 255);
        const float w = ImGui::GetContentRegionAvail().x, pad = 10.f;
        const std::string head = std::string(alertKindName(v.alert.kind)) + (v.alert.text.empty() ? "" : ":");
        ImGui::PushFont(nullptr, 20.f);
        const ImVec2 hs = ImGui::CalcTextSize(head.c_str());
        ImGui::PopFont();
        const ImVec2 ts = ImGui::CalcTextSize(v.alert.text.c_str(), nullptr, false, w - 2 * pad);
        const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + w, p0.y + hs.y + (v.alert.text.empty() ? 0 : ts.y + 4) + 2 * pad);
        ImDrawList* bl = ImGui::GetWindowDrawList();
        bl->AddRectFilled(p0, p1, bg, 6.f);
        ImGui::PushFont(nullptr, 20.f);
        bl->AddText(ImVec2(p0.x + pad, p0.y + pad), IM_COL32_WHITE, head.c_str());
        ImGui::PopFont();
        if (!v.alert.text.empty()) bl->AddText(nullptr, 0.f, ImVec2(p0.x + pad, p0.y + pad + hs.y + 4), IM_COL32_WHITE, v.alert.text.c_str(), nullptr, w - 2 * pad);
        ImGui::Dummy(ImVec2(w, p1.y - p0.y));
        ImGui::Spacing();
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // what is playing: the carrier's now-playing text, else the title of the slot that is playing
    std::string now = v.nowPlaying;
    if (now.empty() && (size_t)v.selected < v.stations.size()) now = v.stations[(size_t)v.selected].name;
    {
        const std::string key = v.stationName + "|" + v.callsign;
        if (key != u.histKey) { u.histKey = key; u.played.clear(); }
        if (!now.empty() && (u.played.empty() || u.played.back().second != now)) {
            char tm[16]; const std::time_t t = std::time(nullptr); std::tm lt{};
#ifdef _WIN32
            localtime_s(&lt, &t);
#else
            localtime_r(&t, &lt);
#endif
            std::strftime(tm, sizeof tm, "%H:%M:%S", &lt);
            u.played.emplace_back(tm, now);
            if (u.played.size() > 10) u.played.erase(u.played.begin());
        }
    }
    {   // the slot chooser: Station 1 .. N of the signal you listen to, a dot on the live ones; a click picks the one to listen to
        const std::vector<overview::Row> none;
        const std::vector<overview::Row>& rows = io.rows ? *io.rows : none;
        size_t mine = 0;
        for (const auto& r : rows) if (!r.other) mine++;
        if (mine > 1) {
            ImGui::TextDisabled("Service:");
            for (size_t i = 0; i < rows.size(); i++) {
                const overview::Row& r = rows[i];
                if (r.other) continue;
                ImGui::PushID((int)i);
                char lab[64];
                std::snprintf(lab, sizeof lab, "%s%s%s%s", r.live ? "o  " : "   ", r.name.c_str(), r.format.empty() ? "" : "  -  ", r.format.c_str());
                const ImVec4 ac = ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram);
                if (r.playing) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(ac.x, ac.y, ac.z, 0.45f));
                ImGui::SameLine();   // a button that does not fit goes to the next line
                if (ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(lab).x + ImGui::GetStyle().FramePadding.x * 2) ImGui::NewLine();
                if (ImGui::Button(lab)) { out.pickStation = r.slot; out.pickStationId = r.stationId; }
                if (r.playing) ImGui::PopStyleColor();
                ImGui::PopID();
            }
            ImGui::NewLine();
        }
    }
    // picture
    KAAL_PERF("rx on-air picture+text");
    // the large picture: the song's cover or the service's own picture, then the slides, in turn (the station's logo has its own place)
    const std::vector<int> show = slideshowFor(v.pictures, v.selected);
    const auto keyOf = [&](int i) { return (int64_t)v.pictures[(size_t)i].id | (int64_t)v.pictures[(size_t)i].owner << 16; };
    const double tNow = ImGui::GetTime();
    {
        const int n = (int)show.size();
        int pos = -1;
        for (int i = 0; i < n; i++) if (keyOf(show[(size_t)i]) == u.slideKey) pos = i;
        const int64_t first = n ? keyOf(show[0]) : -1;
        if (pos < 0 || (first != u.slideFirst && !v.pictures[(size_t)show[0]].slide)) { pos = 0; u.slideSince = tNow; }   // a new song's cover comes at once
        u.slideFirst = first;
        if (n > 1) {
            const KaalmPicture& cur = v.pictures[(size_t)show[(size_t)pos]];
            int secs = cur.slide ? cur.seconds : 0;
            for (size_t i = 1; !secs && i < show.size(); i++) secs = v.pictures[(size_t)show[i]].seconds;   // a cover stays as long as a slide
            if (tNow - u.slideSince >= std::max(secs, kSlideMinSeconds)) { pos = (pos + 1) % n; u.slideSince = tNow; }
        }
        u.slidePos = n ? pos : 0;
        u.slideCount = n;
        u.slideKey = n ? keyOf(show[(size_t)pos]) : -1;
    }
    const int shown = show.empty() ? -1 : show[(size_t)u.slidePos];
    const int64_t shownKey = shown >= 0 ? keyOf(shown) : -1;
    if (v.pictureSeq != u.picSeq || shownKey != u.picKey) {
        const bool listChanged = v.pictureSeq != u.picSeq;
        u.picSeq = v.pictureSeq;
        u.picKey = shownKey;
        if (shown >= 0) uploadPicture(v.pictures[(size_t)shown]); else setPicture(nullptr, 0, 0);
        if (listChanged) {
            u.stationPic.reset();
            for (const KaalmPicture& k : v.pictures)
                if (k.owner == 0 && !k.slide) { uploadStationPicture(k); break; }
        }
    }
    const float avail = ImGui::GetContentRegionAvail().x;
    const float side = std::max(120.f, std::min(std::min(240.f, avail * 0.38f), ImGui::GetContentRegionAvail().y - 130.f));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(p, ImVec2(p.x + side, p.y + side), ImGui::GetColorU32(ImGuiCol_FrameBg), 10.f);
    if (u.pic) {
        const float s = std::min(side / (float)u.picW, side / (float)u.picH);
        const float iw = (float)u.picW * s, ih = (float)u.picH * s;
        ImGui::SetCursorScreenPos(ImVec2(p.x + (side - iw) * 0.5f, p.y + (side - ih) * 0.5f));
        ImGui::Image(u.pic->texture(), ImVec2(iw, ih));
        ImGui::SetCursorScreenPos(p);
    } else {
        const char* t = "No picture yet";
        const ImVec2 ts = ImGui::CalcTextSize(t);
        dl->AddText(ImVec2(p.x + (side - ts.x) * 0.5f, p.y + (side - ts.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), t);
    }
    if (u.slideCount > 1) {   // a slideshow: a dot for each picture; a click shows the next one (on the left third, the one before)
        ImGui::InvisibleButton("##slides", ImVec2(side, side));
        if (ImGui::IsItemHovered()) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); ImGui::SetTooltip("Picture %d of %d. Click for the next one.", u.slidePos + 1, u.slideCount); }
        if (ImGui::IsItemClicked()) {
            const bool back = ImGui::GetIO().MousePos.x < p.x + side / 3;
            const int to = (u.slidePos + (back ? u.slideCount - 1 : 1)) % u.slideCount;
            u.slideKey = keyOf(show[(size_t)to]);
            u.slideSince = tNow;
        }
        const float gap = 11.f, w = gap * (float)(u.slideCount - 1), cy = p.y + side - 10.f;
        if (w < side - 24.f) {
            for (int i = 0; i < u.slideCount; i++) {
                const ImVec2 c(p.x + side * 0.5f - w * 0.5f + gap * (float)i, cy);
                dl->AddCircleFilled(c, 4.5f, IM_COL32(0, 0, 0, 110));
                dl->AddCircleFilled(c, 3.f, i == u.slidePos ? IM_COL32(255, 255, 255, 235) : IM_COL32(255, 255, 255, 95));
            }
        } else {
            char t[16];
            std::snprintf(t, sizeof t, "%d / %d", u.slidePos + 1, u.slideCount);
            const ImVec2 ts = ImGui::CalcTextSize(t), at(p.x + side - ts.x - 12.f, p.y + side - ts.y - 8.f);
            dl->AddRectFilled(ImVec2(at.x - 5, at.y - 2), ImVec2(at.x + ts.x + 5, at.y + ts.y + 2), IM_COL32(0, 0, 0, 140), 6.f);
            dl->AddText(at, IM_COL32(255, 255, 255, 230), t);
        }
    } else ImGui::Dummy(ImVec2(side, side));
    ImGui::SameLine(0, 20);
    ImGui::BeginGroup();
    const std::string name = !v.stationName.empty() ? v.stationName : !v.callsign.empty() ? v.callsign : "On air";
    if (u.stationPic) { ImGui::Image(u.stationPic->texture(), ImVec2(24.f * u.stationPicW / u.stationPicH, 24.f)); ImGui::SameLine(0, 8); }
    ImGui::TextDisabled("%s", (v.broadcastName.empty() || v.broadcastName == name ? name : v.broadcastName + "  -  " + name).c_str());
    ImGui::PushFont(nullptr, 30.f);
    ImGui::PushTextWrapPos(0);
    ImGui::PushStyleColor(ImGuiCol_Text, christmas::title(ImGui::GetStyleColorVec4(ImGuiCol_Text)));
    ImGui::TextUnformatted(now.empty() ? name.c_str() : now.c_str());
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    if (!v.format.empty() || !v.sentWith.empty())   // "32 kbit/s stereo  -  sent with KAAL 1.9"
        ImGui::TextDisabled("%s", (v.format + (v.format.empty() || v.sentWith.empty() ? "" : "  -  ") + v.sentWith).c_str());
    if (const SkipButtons b = skipButtons(v.skip); b.skip) {
        ImGui::BeginDisabled(!b.enabled);
        if (ImGui::Button("Skip")) out.skip = true;
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", b.tip.c_str());
        if (b.back) {
            ImGui::SameLine();
            if (ImGui::Button("Back to live")) out.backToLive = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Returns to what is on air now.");
            ImGui::SameLine(0, 12);
            ImGui::TextDisabled("Ahead of live");
        }
    }
    const std::vector<Thumb>* thumbs = v.selected >= 0 && v.selected < 8 ? &v.thumbs[v.selected] : &v.thumbs[0];
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, christmas::songBar(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram)));
    drawGuide(v.guide, [thumbs](const std::string& title) { return thumbTexture(*thumbs, title); });   // progress and the list of the next songs
    ImGui::PopStyleColor();
    ImGui::EndGroup();
    ImGui::Spacing();
    ImGui::Spacing();
    const Lyrics* words = v.selected >= 0 && v.selected < 8 ? &v.lyrics[v.selected] : nullptr;
    if (words && !words->empty() && v.guide.valid && (uint16_t)words->song == v.guide.counter) drawLyrics(*words, v.guide.elapsedSec);
    else if (!v.serviceBio.empty()) drawRich(v.serviceBio, true);   // this service's own text; the station's bio is on the Station tab (no repeat here)
}

}  // namespace kaalapp
