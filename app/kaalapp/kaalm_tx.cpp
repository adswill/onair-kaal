// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "thumbs.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../third_party/stb/stb_image_write.h"
#include "kaalm_tx.h"
#include "kams_lane.h"
#include "kaan_data.h"
#include "playlist_source.h"
#include "music4_feed.h"
#include "music4_pool_feed.h"
#include "kaal_am.h"
#include "kaal_fm.h"
#include "station_info.h"
#include "cover_art.h"
#include "lyrics.h"
#include "picture_prep.h"
#include "broadcast_sound.h"
#include "dect2/audio/audioin.h"
#include "dect2/common/incognito.h"
#include "dect2/dsp/resampler.h"
#include "kaan/kaan.h"
#include "kaan/stereo.h"
#include "kaan/tv.h"
#include "tv_link.h"
#include "video_file.h"
#include "dect2/dsp/dsp_compat.h"
#include "dect2/kaalhf/carousel.h"
#include "hf_lane.h"
#include "dect2/kasa/kasa.h"
#include "kaalm_tx_settings.h"
#include <sstream>
#include "lite_tx.h"
#include "kaan/voice.h"
#include "kaan/amst_stream.h"
#include "kaanam_lane.h"
#include "lite_hf_tx.h"
#include "kacw_lane.h"
#include "kaan/kasi.h"
#include "kavl_tx.h"
#ifdef KAAL_HAVE_KAHY
#include "kahy_tx.h"
#endif
#include "dect2/kacw/kacw.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>

#ifdef __APPLE__
#include <pthread.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <timeapi.h>
#endif
namespace kaalapp {
namespace {
// the transmit threads must not be starved by the window or other programs
void raiseThreadPriority() {
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
#elif defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
}
// The bitrate of the new KAVA sound for a service with this audio rate in this signal; 0: it goes out with the old sound.
int newSoundKbps(const dect2::kaalm::BroadcastProfile& p, int kbps) {
    return dect2::kaalm::kHasMusic4 && dect2::kaalm::music4PacketsPerSuperframe(p, kbps) ? kbps : 0;
}
// The songs of a list as the early copy's mark names them: where each is heard, counted from superframe 0. The sound of a song's first sample lies
// music4DelayFrames - 2 packets further on in the packets than it was pulled (measured: to the sample at all bitrates).
class MarkedSongs {
public:
    std::vector<dect2::kaalm::EarlySong> now(const PlaylistSource& src, int kbps, uint64_t firstGroup, const dect2::kaalm::GuideSchedule& tracks) {
        const PlaylistStatus st = src.status();
        const uint16_t newest = src.songNumber();
        for (const auto& t : tracks.tracks) if (!titles_.count(t.counter)) titles_[t.counter] = {t.title, t.durationSec};
        if (st.cur.index >= 0) titles_[newest] = {nowPlayingFor(st.cur.path, st.cur.title, st.cur.artist), (uint16_t)std::min(65535.0, std::max(0.0, st.cur.seconds))};
        std::vector<dect2::kaalm::EarlySong> out;
        const std::vector<PlaylistSource::SongStart> starts = src.starts();
        const double lag = (double)(dect2::kaalm::music4DelayFrames(kbps) - 2 * dect2::kaalm::kMusic4Frames);
        for (size_t i = starts.size() > 64 ? starts.size() - 64 : 0; i < starts.size(); i++) {
            const uint16_t n = (uint16_t)starts[i].number;
            const auto t = titles_.find(n);
            out.push_back({n, firstGroup + (uint64_t)((starts[i].frame + lag) / 1920), t == titles_.end() ? (uint16_t)0 : t->second.second, t == titles_.end() ? std::string() : t->second.first});
        }
        if (const auto e = src.ended()) out.push_back({(uint16_t)e->number, firstGroup + (uint64_t)std::ceil((e->frame + lag) / 1920), 0, std::string(), true});   // after the last sample
        while (titles_.size() > 256) titles_.erase(titles_.begin());
        return out;
    }
private:
    std::map<uint16_t, std::pair<std::string, uint16_t>> titles_;   // what the songs pulled so far are called, and their length
};
int m2TailFrames(const dect2::kaalm::BroadcastProfile& p) { return dect2::kaalm::m2ProfileOf(p).spread - 1; }   // KAAL-M2: what a piece comes later
// The tracks of one service, moved to where they are heard when the sound comes lagSec later. The track before stays in front until then.
class HeardTracks {
public:
    void shift(dect2::kaalm::GuideSchedule& g, double lagSec, double segmentSec) {
        if (lagSec <= 0 || g.tracks.empty()) { heard_.clear(); return; }
        const size_t here = (size_t)(std::find_if(g.tracks.begin(), g.tracks.end(), [&](const auto& t) { return t.startSec >= segmentSec; }) - g.tracks.begin());   // the rest only follow
        for (auto& t : g.tracks) t.startSec += lagSec;
        std::vector<dect2::kaalm::GuideTrack> all;
        for (const auto& t : heard_) {
            const bool again = std::any_of(g.tracks.begin(), g.tracks.end(), [&](const auto& u) { return u.counter == t.counter; });
            if (!again && t.startSec < g.tracks.front().startSec) all.push_back(t);
        }
        all.insert(all.end(), g.tracks.begin(), g.tracks.begin() + (long)here);
        while (all.size() > 1 && all[1].startSec <= 0) all.erase(all.begin());   // over before this segment
        heard_ = all;
        for (auto& t : heard_) t.startSec -= segmentSec;
        all.insert(all.end(), g.tracks.begin() + (long)here, g.tracks.end());
        g.tracks = std::move(all);
    }
private:
    std::vector<dect2::kaalm::GuideTrack> heard_;   // start times counted from the next segment
};
}  // namespace

using dect2::kaalm::ProfileId;

// ---- the file source ------------------------------------------------------------------------------------------------
struct FileAudioSource::Impl { dect2::AudioIn in; };
FileAudioSource::FileAudioSource() : p_(new Impl) {}
FileAudioSource::~FileAudioSource() = default;
bool FileAudioSource::open(const std::string& path, std::string& err) {
    if (path.empty()) { err = "no audio file was chosen"; return false; }
    return p_->in.start(dect2::AudioIn::File, 48000, path, 0, err);
}
double FileAudioSource::seconds() const { return p_->in.fileSeconds(); }
size_t FileAudioSource::read(float* x, size_t frames) { return (size_t)p_->in.read(x, (int)frames); }

// ---- the profile table (docs/KAAL-M.md section 8: base layer, AWGN) ---------------------------------------------------
const std::vector<KaalmProfileInfo>& kaalmProfileInfos() {
    using dect2::kaalm::profileById;
    static const std::vector<KaalmProfileInfo> v = {
        {ProfileId::Layered2x24, "2 x 24 kbit/s music, layered (default)", profileById(ProfileId::Layered2x24).channelHz(), (double)profileById(ProfileId::Layered2x24).baseThresholdDb, "two slots, three layers, pictures"},
        {ProfileId::Strong2x32, "2 x 22 kbit/s music (clearer signal)", profileById(ProfileId::Strong2x32).channelHz(), (double)profileById(ProfileId::Strong2x32).baseThresholdDb, "two slots, three layers, about 16 dB for full quality"},
        {ProfileId::Stereo1x72, "1 x 54 kbit/s stereo", profileById(ProfileId::Stereo1x72).channelHz(), (double)profileById(ProfileId::Stereo1x72).baseThresholdDb, "one slot, about 18 dB for full quality"},
        {ProfileId::Narrow1x32, "1 x 22 kbit/s at 10 kHz", profileById(ProfileId::Narrow1x32).channelHz(), (double)profileById(ProfileId::Narrow1x32).baseThresholdDb, "one slot, narrow channel, about 15 dB for full quality"},
        {ProfileId::Narrow1x16, "1 x 11 kbit/s at 5 kHz", profileById(ProfileId::Narrow1x16).channelHz(), (double)profileById(ProfileId::Narrow1x16).baseThresholdDb, "one slot, very narrow channel, about 15 dB for full quality"},
        {ProfileId::Ssb1x6, "1 x 8 kbit/s data in an SSB channel", profileById(ProfileId::Ssb1x6).channelHz(), 5, "one slot, 2.7 kHz voice channel"},
        {ProfileId::Audio1x12, "Narrow speech, about 4 kHz", profileById(ProfileId::Audio1x12).channelHz(), 4, "9.8 kbit/s, speech and light music"},
        {ProfileId::Audio1x8, "Narrow speech, 2.7 kHz (SSB)", profileById(ProfileId::Audio1x8).channelHz(), 6, "6.8 kbit/s, speech only"},
        {ProfileId::Audio1x6, "Narrow speech, 2 kHz", profileById(ProfileId::Audio1x6).channelHz(), 8, "5.6 kbit/s, speech only"},
        {ProfileId::Audio1x4, "Narrow speech, 1.5 kHz", profileById(ProfileId::Audio1x4).channelHz(), 6, "4 kbit/s, speech only"},
        {ProfileId::Audio1x2, "Narrow speech, 1 kHz", profileById(ProfileId::Audio1x2).channelHz(), 6, "2.8 kbit/s, speech only"},
    };
    return v;
}
namespace {
int variantStations(int id) {
    for (int st = 1; st <= kKaalmMaxUiStations; st++)
        for (dect2::kaalm::ProfileId i : dect2::kaalm::profileList(st)) if ((int)i == id) return st;
    return 0;
}
}  // namespace

bool kaalmIsVariant(int id) { return variantStations(id) > 0; }
int kaalmStationsOf(int id) { const int st = variantStations(id); return st > 0 ? st : 1; }

double kaalmLinkCarriesHz(double linkRateHz) { return kKaalmLinkFill * linkRateHz; }
double kaalmLinkMinRateHz(double widthHz) { return widthHz / kKaalmLinkFill; }
bool kaalmLinkFits(double widthHz, double linkRateHz) { return widthHz <= kaalmLinkCarriesHz(linkRateHz) + 1e-6; }

double kaalmMatchRateHz(double widthHz) {
    static const double usual[] = {48000, 96000, 192000, 384000, 768000, 1000000};
    for (double r : usual) if (kaalmLinkFits(widthHz, r)) return r;
    return usual[5];
}

double kaalmLinkRateFor(bool match, double chosenHz, double widthHz) { return match ? kaalmMatchRateHz(widthHz) : chosenHz; }

std::string kaalmLinkMessage(const dect2::kaalm::BroadcastProfile& p, double linkRateHz) {
    if (kaalmLinkFits(p.widthHz(), linkRateHz)) return "";
    char b[256];
    snprintf(b, sizeof b, "Part of this signal will be cut off at this link rate. Raise the link rate on the SimTX link tab to at least %.0f kHz for the whole signal.",
             std::ceil(kaalmLinkMinRateHz(p.widthHz()) / 1000));
    return b;
}

std::vector<KaalmRow> kaalmRows(int stations, bool strong, double linkRateHz) { return kaalmRowsFor(stations, true, strong ? 2 : 4, linkRateHz); }

std::vector<KaalmRow> kaalmRowsFor(int stations, bool oldSignal, int protection, double linkRateHz, bool backup, const KaalmTxConfig* early) {
    using namespace dect2::kaalm;
    const bool strong = kaalmStrongSide(protection);
    std::vector<KaalmRow> rows;
    for (ProfileId id : profileList(stations)) {
        if ((profileById(id).variant == SignalVariant::Strong) != strong) continue;
        ProfileId sent = id;
        if (early) {
            KaalmTxConfig c = *early;
            c.profile = id; c.oldSignal = oldSignal; c.protection = protection;
            sent = kaalmFitEarlyCopies(c).profile;
        }
        const BroadcastProfile& p = kaalmSignal(sent, oldSignal, protection, backup);
        KaalmRow r;
        r.id = id; r.kbps = p.netKbps; r.stations = stations; r.strong = strong;
        r.ok = true;
        r.widthHz = p.widthHz();
        r.needDb = p.level != ProtectionLevel::Standard ? (int)std::ceil(kaalmNeedDb(p)) : p.baseThresholdDb;
        if (linkRateHz > 0 && r.ok && !kaalmLinkFits(p.widthHz(), linkRateHz)) {
            char lb[96];
            snprintf(lb, sizeof lb, "needs a link rate of %.0f kHz or more", std::ceil(kaalmLinkMinRateHz(p.widthHz()) / 1000));
            r.linkReason = lb;
        }
        char b[160], need[40];
        if (r.needDb > 0) snprintf(need, sizeof need, "%d dB SNR", r.needDb); else snprintf(need, sizeof need, "SNR not measured yet");
        snprintf(b, sizeof b, "%d kbit/s x %d %s - %.*f kHz - %s - %s KAVA", r.kbps, r.stations, r.stations == 1 ? "service" : "services", r.widthHz >= 9950 ? 0 : 1, r.widthHz / 1000, need,
                 newSoundKbps(p, r.kbps) ? "new" : "old");
        r.text = b;
        rows.push_back(r);
    }
    return rows;
}

// The level with the backup that belongs to a plain one (the numbers of ProtectionLevel). Standard: there is none.
static dect2::kaalm::ProtectionLevel backupLevelOf(ProfileId id, int protection) {
    using namespace dect2::kaalm;
    const ProtectionLevel want = protection == (int)ProtectionLevel::Strong ? ProtectionLevel::StrongBackup : protection == (int)ProtectionLevel::Medium ? ProtectionLevel::MediumBackup
                               : protection == (int)ProtectionLevel::Weak ? ProtectionLevel::WeakBackup : ProtectionLevel::Standard;
    for (const LevelInfo& l : backupLevels(id)) if (l.level == want) return want;
    return ProtectionLevel::Standard;
}

bool kaalmBackupOffered(ProfileId id, bool oldSignal, int protection) {
    using namespace dect2::kaalm;
    return !oldSignal && hasKavaBackup() && kaalmStrongSide(protection) == (profileById(id).variant == SignalVariant::Strong) && backupLevelOf(id, protection) != ProtectionLevel::Standard;
}

std::string kaalmBackupText(ProfileId id, int protection) {
    if (!kaalmBackupOffered(id, false, protection)) return "";
    const dect2::kaalm::BroadcastProfile &with = kaalmSignal(id, false, protection, true), &plain = kaalmSignal(id, false, protection);
    char b[160];
    snprintf(b, sizeof b, "Keeps playing in lower quality when the signal fades, down to %.0f dB SNR. About %.0f %% wider.",
             std::ceil(dect2::kaalm::m2ProfileOf(with).backupNeedDb), 100 * (with.widthHz() / plain.widthHz() - 1));
    return b;
}

bool kaalmPoolOffered(ProfileId id, bool oldSignal, int protection) {
    using namespace dect2::kaalm;
    return !oldSignal && kHasMusic4 && kaalmStrongSide(protection) && protection != (int)ProtectionLevel::StrongRings && !poolLevels(id).empty();
}

bool kaalmPoolFits(const KaalmTxConfig& c) {
    if (c.kind != TxKind::KaalM || !c.slotB || !kaalmPoolOffered(c.profile, c.oldSignal, c.protection)) return false;
    const int n = dect2::kaalm::profileById(c.profile).slots;
    for (int i = 0; i < n && i < 8; i++) {
        const KaalmSlotConfig& s = c.slot[i];
        if (!s.source || s.data || s.mono || s.oldSound || s.earlyKbps || (s.kbps && s.kbps != 72)) return false;
    }
    return true;
}

std::string kaalmPoolText(ProfileId id) {
    if (!kaalmPoolOffered(id, false, 2)) return "";
    const dect2::kaalm::BroadcastProfile &with = kaalmSignal(id, false, 2, false, true), &plain = kaalmSignal(id, false, 2);
    char b[320];
    snprintf(b, sizeof b, "The services share their bytes: each gets what its music needs at the moment.\n%.1f kHz instead of %.1f kHz (%.0f %% narrower), the same sound and signal needed.\n"
             "Every service must play music in stereo. Encoding takes about twice the processor time.", with.widthHz() / 1000, plain.widthHz() / 1000, 100 * (1 - with.widthHz() / plain.widthHz()));
    return b;
}

const dect2::kaalm::BroadcastProfile& kaalmSignal(const KaalmTxConfig& c) {
    const KaalmSlotConfig& s = c.slot[0];
    return kaalmSignal(c.profile, c.oldSignal, c.protection, c.backupSound && s.source && !s.data, c.sharePool && kaalmPoolFits(c));
}

const dect2::kaalm::BroadcastProfile& kaalmSignal(ProfileId id, bool oldSignal, int protection, bool backup, bool pool) {
    using namespace dect2::kaalm;
    const BroadcastProfile& own = profileById(id);
    if (oldSignal || !own.variantProfile || !familyAvailable(own, CodeFamily::Strong)) return own;
    static std::mutex mu;
    static std::map<std::pair<int, int>, BroadcastProfile> made;
    std::lock_guard<std::mutex> l(mu);
    const ProtectionLevel withBackup = pool && kaalmPoolOffered(id, oldSignal, protection) ? ProtectionLevel::StrongPool
                                     : backup && kaalmBackupOffered(id, oldSignal, protection) ? backupLevelOf(id, protection) : ProtectionLevel::Standard;
    const auto key = std::make_pair((int)id, withBackup != ProtectionLevel::Standard ? (int)withBackup : protection);
    const auto it = made.find(key);
    if (it != made.end()) return it->second;
    ProtectionLevel level = withBackup;
    if (level == ProtectionLevel::Standard) for (const LevelInfo& i : protectionLevels(id)) if ((int)i.level == protection) level = i.level;
    return made.emplace(key, profileWithLevel(id, level)).first->second;   // Standard: the new signal's own strong or weak row
}

std::vector<KaalmLevelChoice> kaalmLevelChoices(ProfileId id, bool oldSignal, bool backup, const KaalmTxConfig* early) {
    std::vector<KaalmLevelChoice> out;
    static const char* const kName[10] = {"", "Extra strong", "Strong", "Medium", "Weak", "Extra weak", "", "", "", "Strong, rings"};
    const dect2::kaalm::BroadcastProfile& own = dect2::kaalm::profileById(id);
    const auto add = [&](int n) {   // the same numbers as the bit rate's row in the list below the menu
        for (const KaalmRow& r : kaalmRowsFor(own.slots, oldSignal, n, 0, backup, early)) {
            if (r.kbps != own.netKbps) continue;
            char b[120];
            if (r.needDb > 0) snprintf(b, sizeof b, "%s: %.1f kHz, %d dB SNR", kName[n], r.widthHz / 1000, r.needDb);
            else snprintf(b, sizeof b, "%s: %.1f kHz", kName[n], r.widthHz / 1000);
            out.push_back({n, b});
            return;
        }
        out.push_back({n, kName[n]});
    };
    if (!oldSignal) for (const auto& i : dect2::kaalm::protectionLevels(id)) if (kaalmIsProtection((int)i.level)) add((int)i.level);
    if (out.empty()) { add(2); add(4); }
    return out;
}

int kaalmLevelSent(ProfileId id, bool oldSignal, int protection) {
    const auto c = kaalmLevelChoices(id, oldSignal);
    for (const auto& l : c) if (l.protection == protection) return protection;
    return dect2::kaalm::profileById(id).variant == dect2::kaalm::SignalVariant::Weak ? 4 : 2;
}

std::string kaalmOutputMessage(const dect2::kaalm::BroadcastProfile& p, bool toWav, double linkRateHz) {
    if (!toWav) return kaalmLinkMessage(p, linkRateHz);
    if (p.sampleRate <= 48000) return "";
    char b[200];
    snprintf(b, sizeof b, "This signal is too wide for an ordinary 48 kHz sound card. The WAV file will be %d kHz.", p.sampleRate / 1000);
    return b;
}

void kaalmPickLevel(int& profile, int& protection, int stations, int wanted) {
    using namespace dect2::kaalm;
    protection = kaalmIsProtection(wanted) ? wanted : std::max(1, std::min(5, wanted));
    if (!kaalmIsVariant(profile)) profile = (int)widthProfileId(stations, 2, SignalVariant::Strong);   // an old narrow id has no levels: the page goes to 24 kbit/s, as before
    const BroadcastProfile& cur = profileById((ProfileId)profile);
    const SignalVariant v = kaalmStrongSide(protection) ? SignalVariant::Strong : SignalVariant::Weak;
    for (ProfileId i : profileList(kaalmStationsOf(profile))) { const BroadcastProfile& p = profileById(i); if (p.netKbps == cur.netKbps && p.variant == v) { profile = (int)i; return; } }
}

dect2::kaalm::ProfileId kaalmWithStations(int id, int stations) {
    using namespace dect2::kaalm;
    if (!kaalmIsVariant(id)) return (ProfileId)id;
    const BroadcastProfile& cur = profileById((ProfileId)id);
    const auto& list = profileList(stations);
    for (ProfileId i : list) { const BroadcastProfile& p = profileById(i); if (p.netKbps == cur.netKbps && p.variant == cur.variant) return i; }
    return list.empty() ? (ProfileId)id : list.front();
}

int kaalmMigrateProfile(int legacyProfile) { return (int)dect2::kaalm::migrateProfileId(legacyProfile); }

double kaalmNeedDb(const dect2::kaalm::BroadcastProfile& p) {
    if (dect2::kaalm::isBackupLevel(p.level)) return dect2::kaalm::m2ProfileOf(p).fullNeedDb;
    if (p.level != dect2::kaalm::ProtectionLevel::Standard)
        for (const auto& l : dect2::kaalm::protectionLevels(p.id)) if (l.level == p.level) return l.neededCnDb;
    if (p.baseThresholdDb > 0) return p.baseThresholdDb;
    return p.variantProfile ? (p.variant == dect2::kaalm::SignalVariant::Strong ? 14 : 10) : 15;   // the estimate until the table has a measurement
}
const KaalmProfileInfo& kaalmProfileInfo(ProfileId id) {
    for (const auto& i : kaalmProfileInfos()) if (i.id == id) return i;
    const auto& p = dect2::kaalm::profileById(id);
    if (p.variantProfile) {   // a width variant: the row comes from the profile table (width, rate, threshold), made once
        static std::mutex mu;
        static std::vector<std::unique_ptr<KaalmProfileInfo>> made;
        std::lock_guard<std::mutex> l(mu);
        for (const auto& i : made) if (i->id == id) return *i;
        made.emplace_back(new KaalmProfileInfo{id, p.name, p.widthHz(), kaalmNeedDb(p), "width variant"});
        return *made.back();
    }
    return kaalmProfileInfos().front();
}

// ---- WAV writer (16-bit mono, streamed, header patched at the end) -----------------------------------------------------
namespace {
class WavWriter {
public:
    ~WavWriter() { close(); }
    bool open(const std::string& path, int rate, std::string& err, int channels = 1) {
        f_ = dect2::saveFopen(path.c_str(), "wb");
        if (!f_) { err = "cannot write " + path; return false; }
        rate_ = rate;
        ch_ = channels;
        header();
        return true;
    }
    void write(const float* x, size_t n, float scale) {
        std::vector<int16_t> b(n);
        for (size_t i = 0; i < n; i++) b[i] = (int16_t)std::lrintf(std::max(-1.f, std::min(1.f, x[i] * scale)) * 32767.f);
        fwrite(b.data(), 2, n, f_);
        n_ += n;
    }
    void close() {
        if (!f_) return;
        fseek(f_, 0, SEEK_SET);
        header();
        fclose(f_);
        f_ = nullptr;
    }
private:
    void u32(uint32_t v) { for (int i = 0; i < 4; i++) fputc((int)((v >> (8 * i)) & 255), f_); }
    void u16(uint16_t v) { fputc(v & 255, f_); fputc(v >> 8, f_); }
    void header() {
        fwrite("RIFF", 1, 4, f_); u32(36 + (uint32_t)(n_ * 2)); fwrite("WAVEfmt ", 1, 8, f_);
        u32(16); u16(1); u16((uint16_t)ch_); u32((uint32_t)rate_); u32((uint32_t)rate_ * 2 * (uint32_t)ch_); u16((uint16_t)(2 * ch_)); u16(16);
        fwrite("data", 1, 4, f_); u32((uint32_t)(n_ * 2));
    }
    FILE* f_ = nullptr;
    int rate_ = 48000, ch_ = 1;
    size_t n_ = 0;   // values written (frames x channels)
};

// a source's frames as `ch` channels at 48 kHz (linear interpolation when the source runs at another rate)
std::vector<float> pull(IAudioSource& s, size_t frames48, int ch) {
    const int sc = std::max(1, s.channels());
    const double ratio = s.sampleRate() > 0 ? s.sampleRate() / 48000.0 : 1.0;
    std::vector<float> out(frames48 * ch);
    if (ratio == 1.0) {   // every source runs at 48 kHz: take exactly the frames needed (the +2 below threw two away per segment, a tiny click)
        std::vector<float> in(frames48 * sc, 0.f);
        s.read(in.data(), frames48);
        for (size_t t = 0; t < frames48; t++)
            if (ch == 1) { float m = 0; for (int c = 0; c < sc; c++) m += in[t * sc + c]; out[t] = m / sc; }
            else for (int c = 0; c < ch; c++) out[t * ch + c] = in[t * sc + std::min(c, sc - 1)];
        return out;
    }
    const size_t nIn = (size_t)std::ceil(frames48 * ratio) + 2;
    std::vector<float> in(nIn * sc, 0.f);
    s.read(in.data(), nIn);
    for (size_t t = 0; t < frames48; t++) {
        const double pos = t * ratio;
        const size_t i0 = std::min(nIn - 2, (size_t)pos);
        const float fr = (float)(pos - i0);
        auto at = [&](size_t i, int c) { return in[i * sc + std::min(c, sc - 1)] * (1 - fr) + in[(i + 1) * sc + std::min(c, sc - 1)] * fr; };
        if (ch == 1) {
            float m = 0;
            for (int c = 0; c < sc; c++) m += at(i0, c);
            out[t] = m / sc;
        } else {
            for (int c = 0; c < ch; c++) out[t * ch + c] = at(i0, c);
        }
    }
    return out;
}
}  // namespace

// ---- the link throughput watch ----------------------------------------------------------------------------------------
void LinkThroughputWatch::reset(double rateHz, double nowSec) {
    std::lock_guard<std::mutex> l(mu_);
    rate_ = rateHz; total_ = 0; winStart_ = nowSec; winTotal_ = 0; measured_ = rateHz; slowSince_ = okSince_ = -1; slow_ = false;
}
void LinkThroughputWatch::note(double nowSec, double totalSamples) {
    std::lock_guard<std::mutex> l(mu_);
    total_ = totalSamples;
    evaluate(nowSec);
}
LinkThroughputWatch::State LinkThroughputWatch::state(double nowSec) {
    std::lock_guard<std::mutex> l(mu_);
    evaluate(nowSec);
    return {slow_, measured_, rate_};
}
void LinkThroughputWatch::evaluate(double nowSec) {
    if (rate_ <= 0 || nowSec - winStart_ < kWindowSec) return;
    const double window = (total_ - winTotal_) / (nowSec - winStart_);
    const double from = winStart_, fromTotal = winTotal_;
    winStart_ = nowSec; winTotal_ = total_;
    if (window < kShare * rate_) {
        okSince_ = -1;
        if (slowSince_ < 0) { slowSince_ = from; slowTotal_ = fromTotal; }
        measured_ = (total_ - slowTotal_) / (nowSec - slowSince_);   // the average of the slow stretch: one window of a slow link can hold no whole block at all
        if (nowSec - slowSince_ >= kSlowSec - 0.05) slow_ = true;
    } else {
        measured_ = window;
        slowSince_ = -1;
        if (slow_) {
            if (okSince_ < 0) okSince_ = from;
            if (nowSec - okSince_ >= kClearSec - 0.05) { slow_ = false; okSince_ = -1; }
        }
    }
}
std::string kaalmSlowLinkMessage(double measuredHz, double rateHz) {
    char b[256];
    snprintf(b, sizeof b, "SimTX is taking the signal slower than it is sent (about %.0f of %.0f samples per second). Check the SimTX connection or lower the link rate.", measuredHz, rateHz);
    return b;
}

namespace {
double steadySec() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}
LinkThroughputWatch::State KaalmTxController::linkThroughput() { return watch_.state(steadySec()); }

// ---- the controller ----------------------------------------------------------------------------------------------------
std::string KaalmTxController::status() const { std::lock_guard<std::mutex> l(mu_); return status_; }
std::string KaalmTxController::lastError() const { std::lock_guard<std::mutex> l(mu_); return err_; }

void KaalmTxController::setPictures(const std::vector<std::vector<uint8_t>>& jpegs, const std::vector<int>& owners) {
    std::vector<dect2::kaalm::Picture> p;
    for (size_t i = 0; i < jpegs.size() && i < 64; i++) {
        dect2::kaalm::Picture pic;
        pic.id = (uint16_t)(i + 1);
        pic.data = jpegs[i];
        pic.owner = i < owners.size() ? (uint8_t)owners[i] : 0;
        p.push_back(std::move(pic));
    }
    std::lock_guard<std::mutex> l(mu_);
    pics_ = std::move(p);
}

void KaalmTxController::setPictures(const PictureSet& set) {
    const std::vector<std::vector<uint8_t>>& jpegs = set.jpegs();
    const std::vector<int> owners = set.owners();
    std::vector<dect2::kaalm::Picture> p;
    for (size_t i = 0; i < jpegs.size() && i < 64; i++) {
        dect2::kaalm::Picture pic;
        pic.id = (uint16_t)(i + 1);
        pic.data = jpegs[i];
        pic.owner = i < owners.size() ? (uint8_t)owners[i] : 0;
        if (i > 0 || !set.hasLogo()) {
            pic.contentType = (uint8_t)kContentSlide;
            pic.displaySeconds = (uint8_t)slideSecondsCode(set.slideSeconds);
        }
        p.push_back(std::move(pic));
    }
    std::lock_guard<std::mutex> l(mu_);
    pics_ = std::move(p);
}

void KaalmTxController::setStationInfo(const std::string& text) {
    std::lock_guard<std::mutex> l(mu_);
    if (text == info_) return;
    info_ = text;
    // a new id for every change, so a receiver takes the new card; it starts from the clock so a restarted transmitter does not repeat one
    if (!infoId_) infoId_ = (uint16_t)(std::chrono::system_clock::now().time_since_epoch() / std::chrono::seconds(1));
    infoId_++;
}

namespace {
void appendBytes(void* to, void* data, int n) {
    auto* v = (std::vector<uint8_t>*)to;
    v->insert(v->end(), (uint8_t*)data, (uint8_t*)data + n);
}
// A kThumbSide square from the middle of the cover; empty when it cannot be read.
std::vector<uint8_t> thumbnailJpeg(const std::vector<uint8_t>& cover) {
    Bitmap b;
    std::string err;
    std::vector<uint8_t> out;
    if (cover.empty() || !decodeImage(cover.data(), cover.size(), b, err) || b.empty()) return out;
    const int side = std::min(b.w, b.h), x0 = (b.w - side) / 2, y0 = (b.h - side) / 2;
    std::vector<uint8_t> rgb((size_t)kThumbSide * kThumbSide * 3);
    for (int y = 0; y < kThumbSide; y++)
        for (int x = 0; x < kThumbSide; x++) {
            const int ax = x0 + x * side / kThumbSide, bx = std::max(ax + 1, x0 + (x + 1) * side / kThumbSide);
            const int ay = y0 + y * side / kThumbSide, by = std::max(ay + 1, y0 + (y + 1) * side / kThumbSide);
            for (int c = 0; c < 3; c++) {
                unsigned sum = 0, n = 0;
                for (int yy = ay; yy < by && yy < b.h; yy++)
                    for (int xx = ax; xx < bx && xx < b.w; xx++) { sum += b.px[((size_t)yy * b.w + xx) * 4 + c]; n++; }
                rgb[((size_t)y * kThumbSide + x) * 3 + c] = (uint8_t)(n ? sum / n : 0);
            }
        }
    stbi_write_jpg_to_func(appendBytes, &out, kThumbSide, kThumbSide, 3, rgb.data(), 60);
    return out;
}
}  // namespace

// early: the pictures of an early copy are kept by song: every song sends its own, and the cover says its number.
void KaalmTxController::followSong(int service, const std::string& path, int number, bool early) {
    const std::string key = path + "#" + std::to_string(number);
    if (key == artSong_[service]) return;
    artSong_[service] = key;
    if (!artSeq_) artSeq_ = (uint16_t)(std::chrono::system_clock::now().time_since_epoch() / std::chrono::seconds(1));
    Lyrics lyr;
    lyr.song = number;
    if (number > 0 && !path.empty()) lyr.lines = lyricsFor(path);
    {
        std::lock_guard<std::mutex> l(mu_);
        words_[service] = dect2::kaalm::Picture();
        if (!lyr.empty()) {
            const std::string packed = packLyrics(lyr);
            words_[service].id = (uint16_t)(kLyricsIdBits | (++artSeq_ & 0x3FFF));
            words_[service].owner = (uint8_t)(service + 1);
            words_[service].contentType = (uint8_t)kContentLyrics;
            words_[service].data.assign(packed.begin(), packed.end());
        }
    }
    std::vector<uint8_t> jpeg;
    const std::vector<uint8_t> cover = path.empty() ? std::vector<uint8_t>() : coverFor(path);
    Bitmap bmp;
    std::string err;
    if (!cover.empty() && decodeImage(cover.data(), cover.size(), bmp, err)) jpeg = preparePicture(bmp, FitMode::Letterbox, kCoverTargetBytes).jpeg;
    dect2::kaalm::Picture p;
    p.owner = (uint8_t)(service + 1);
    p.contentType = (uint8_t)(jpeg.empty() ? kContentNoCover : kContentJpeg);
    p.data = jpeg.empty() ? std::vector<uint8_t>{0} : std::move(jpeg);   // "no cover" takes the one of the song before off the screen
    std::lock_guard<std::mutex> l(mu_);
    dect2::kaalm::Picture& now = art_[service];
    if (early) p.linkText = std::to_string(number);
    else if (!now.id && p.contentType == kContentNoCover) return;         // nothing to take off
    if (!early && now.id && now.contentType == p.contentType && now.data == p.data) return;   // same album: it is already on its way
    p.id = (uint16_t)(kCoverIdBit | (++artSeq_ & 0x3FFF));
    now = std::move(p);
}

void KaalmTxController::followUpcoming(int service, const dect2::kaalm::GuideSchedule& g) {
    std::string key;
    for (const auto& t : g.tracks) if (!t.path.empty()) key += t.path + "\n" + t.title + "\n";
    if (key == thumbKey_[service]) return;
    thumbKey_[service] = key;
    std::vector<Thumb> list;
    for (const auto& t : g.tracks) {
        if (t.path.empty() || list.size() >= 8) continue;
        auto it = thumbCache_.find(t.path);
        if (it == thumbCache_.end()) {
            if (thumbCache_.size() > 256) thumbCache_.clear();
            it = thumbCache_.emplace(t.path, thumbnailJpeg(coverFor(t.path))).first;
        }
        if (!it->second.empty()) list.push_back({t.title, it->second});
    }
    std::lock_guard<std::mutex> l(mu_);
    dect2::kaalm::Picture& now = thumbs_[service];
    if (list.empty()) { now = dect2::kaalm::Picture(); return; }
    std::vector<uint8_t> packed = packThumbs(list);
    if (now.id && now.data == packed) return;
    if (!thumbSeq_) thumbSeq_ = (uint16_t)(std::chrono::system_clock::now().time_since_epoch() / std::chrono::seconds(1));
    now.id = (uint16_t)(kThumbIdBit | (++thumbSeq_ & 0x0FFF));
    now.owner = (uint8_t)(service + 1);
    now.contentType = (uint8_t)kContentThumbs;
    now.data = std::move(packed);
}

void KaalmTxController::setFile(const KaalmFile& f) {
    std::lock_guard<std::mutex> l(mu_);
    if (f.data == file_.data && f.name == file_.title) return;
    file_ = dect2::kaalm::Picture();
    if (f.data.empty()) return;
    if (!fileSeq_) fileSeq_ = (uint16_t)(std::chrono::system_clock::now().time_since_epoch() / std::chrono::seconds(1));
    file_.id = (uint16_t)(kFileIdBit | (++fileSeq_ & 0x1FFF));
    file_.contentType = (uint8_t)kContentFile;
    file_.title = f.name;
    file_.data = f.data;
}

void KaalmTxController::setAlert(const Alert& want) {
    Alert a = want;
    a.text = alertText(a.text);
    std::lock_guard<std::mutex> l(mu_);
    if (a == alert_) return;
    const bool was = alert_.active();
    alert_ = a;
    if (!a.active() && !was) return;   // only the text of an alert not sent yet
    if (!alertSeq_) alertSeq_ = (uint16_t)(std::chrono::system_clock::now().time_since_epoch() / std::chrono::seconds(1));
    alertRec_ = dect2::kaalm::Picture();
    alertRec_.id = (uint16_t)(kAlertIdBit | (++alertSeq_ & 0x07FF));   // a new id: receivers take each record once
    alertRec_.contentType = (uint8_t)kContentAlert;
    const std::string s = packAlert(a);
    alertRec_.data.assign(s.begin(), s.end());
    if (!a.active()) alertEndAt_ = std::chrono::steady_clock::now() + std::chrono::seconds(kAlertEndSeconds);
    logLine(a.active() ? std::string("alert on air: ") + alertKindName(a.kind) + ": " + a.text : std::string("alert ended"));
}

Alert KaalmTxController::alert() const { std::lock_guard<std::mutex> l(mu_); return alert_; }

bool KaalmTxController::sendKams(const std::string& text) {
    if (!kamsOn_ || text.empty() || text.size() > 400) return false;
    std::lock_guard<std::mutex> l(mu_);
    kamsQ_.push_back(text);
    cv_.notify_all();
    return true;
}
std::vector<KaalmTxController::KamsSent> KaalmTxController::kamsSent() const { std::lock_guard<std::mutex> l(mu_); return kamsSent_; }
int KaalmTxController::kamsQueued() const { std::lock_guard<std::mutex> l(mu_); return (int)kamsQ_.size(); }

const KasaSize& kasaSize(int i) {
    static const KasaSize s[3] = {{12, 9, "96 x 72"}, {16, 12, "128 x 96"}, {20, 15, "160 x 120"}};
    return s[std::max(0, std::min(2, i))];
}

bool kasaLoadPicture(const std::string& path, int size, KasaSend& out, std::string& err) {
    Bitmap src;
    if (!loadImage(path, src, err)) return false;
    const KasaSize& z = kasaSize(size);
    const int w = z.w8 * 8, h = z.h8 * 8;
    const Bitmap b = resample(src, cropRect(src.w, src.h, w, h), w, h);
    if (b.empty()) { err = "this picture cannot be used"; return false; }
    out.w8 = z.w8; out.h8 = z.h8;
    out.rgb.resize((size_t)w * h * 3);
    for (size_t i = 0; i < (size_t)w * h; i++) for (int c = 0; c < 3; c++) out.rgb[i * 3 + (size_t)c] = b.px[i * 4 + (size_t)c];
    return true;
}

double kasaPassSeconds(const KasaSend& d, int speed) {
    if (d.rgb.empty()) return 0;
    dect2::kasa::Sender tx(speed ? dect2::kasa::Profile::Fast : dect2::kasa::Profile::Balanced);
    dect2::kasa::PictureParams pp; pp.w8 = d.w8; pp.h8 = d.h8;
    return tx.setPicture(d.rgb.data(), pp) ? tx.picturePassSeconds() : 0;
}

std::string kasaPush(KaalmTxController& ctl, const KaalmTxSettings& k) {
    KasaSend d;
    d.callsign = k.kasaCall;
    std::istringstream in(k.kasaValues);
    std::string line;
    while (std::getline(in, line) && d.values.size() < (size_t)kKasaMaxValues) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        d.values.push_back({line.substr(0, eq), (float)std::atof(line.c_str() + eq + 1)});
    }
    std::string err;
    if (!k.kasaPicture.empty() && !kasaLoadPicture(k.kasaPicture, k.kasaSize, d, err)) {
        d.rgb.clear();
        ctl.setKasa(d);
        return err;
    }
    ctl.setKasa(d);
    return err;
}

void KaalmTxController::setKasa(const KasaSend& d) {
    std::lock_guard<std::mutex> l(mu_);
    if (d.rgb != kasa_.rgb || d.w8 != kasa_.w8 || d.h8 != kasa_.h8) kasaPicRev_++;
    kasa_ = d;
    if (kasa_.values.size() > (size_t)kKasaMaxValues) kasa_.values.resize((size_t)kKasaMaxValues);
    kasaRev_++;
}

void KaalmTxController::setHfText(const std::string& t) {
    std::lock_guard<std::mutex> l(mu_);
    hfText_ = t;
}

std::vector<dect2::kaalm::Picture> KaalmTxController::carousel() const {
    std::vector<dect2::kaalm::Picture> all;
    for (const auto& w : words_) if (w.id) all.push_back(w);   // first: they are small and wanted at the start of the song
    for (const auto& a : art_) if (a.id) all.push_back(a);
    for (const auto& t : thumbs_) if (t.id) all.push_back(t);
    all.insert(all.end(), pics_.begin(), pics_.end());
    if (file_.id) all.push_back(file_);
    if (alertRec_.id && (alert_.active() || std::chrono::steady_clock::now() < alertEndAt_)) {   // after every few records (often): within seconds
        all.insert(all.begin(), alertRec_);
        all.front().often = true;
    }
    std::vector<dect2::kaalm::Picture> small;   // small, so it is repeated after every picture and arrives quickly: the card
    if (!info_.empty()) {
        dect2::kaalm::Picture card;
        card.id = (uint16_t)(0x4000 | (infoId_ & 0x3FFF));
        card.contentType = (uint8_t)kContentStationInfo;
        card.data.assign(info_.begin(), info_.end());
        small.push_back(card);
    }
    if (small.empty()) return all;
    std::vector<dect2::kaalm::Picture> out = small;
    for (const auto& p : all) { out.push_back(p); out.insert(out.end(), small.begin(), small.end()); }
    if (!all.empty()) out.resize(out.size() - small.size());
    return out;
}

std::vector<dect2::kaalm::Picture> KaalmTxController::serviceCarousel(int service) const {
    std::vector<dect2::kaalm::Picture> all;
    for (const dect2::kaalm::Picture* p : {&words_[service], &art_[service], &thumbs_[service]})
        if (p->id) { all.push_back(*p); all.back().owner = 1; }
    return all;
}

void KaalmTxController::fail(const std::string& why) {
    logLine("broadcast failed: " + why);
    { std::lock_guard<std::mutex> l(mu_); err_ = why; status_ = why; }
    stopReq_ = true;
    cv_.notify_all();
}

void KaalmTxController::stopAsync() {
    if (!running()) return;
    logLine("broadcast: Stop pressed");
    stopReq_ = true;
    setStatus("stopping");
    cv_.notify_all();
}

void KaalmTxController::setSlotGuide(int slot, const dect2::kaalm::GuideSchedule& g) {
    if (slot < 0 || slot > 7) return;
    std::lock_guard<std::mutex> l(mu_);
    guide_[slot] = g;
}

std::string kaalmEarlyCopyRefusal(const KaalmTxConfig& c, int i) {
    const KaalmSlotConfig& s = c.slot[i];
    const std::string who = std::string("Skip for service ") + (char)('A' + i) + ": ";
    if (c.kind != TxKind::KaalM) return who + "only a KAAL-M signal can carry it.";
    if (c.mic) return who + "not while a microphone is mixed in.";
    if (s.data) return who + "not for a data stream.";
    if (s.source && s.source->isLive()) return who + "not for a live input, only for a list of songs.";
    if (!std::dynamic_pointer_cast<PlaylistSource>(s.source)) return who + "only for a list of songs.";
    if (s.mono) return who + "not in mono.";
    if (!dect2::kaalm::kHasMusic4) return who + "this version has no new KAVA sound.";
    const auto& p = kaalmSignal(c.profile, c.oldSignal, c.protection);
    for (const int kbps : {s.kbps ? s.kbps : p.netKbps, s.earlyKbps})
        if (!dect2::kaalm::music4PacketBytes(kbps)) return who + "only with 4, 8, 16, 32, 72 or 128 kbit/s, not " + std::to_string(kbps) + ".";
    if (!newSoundKbps(p, p.netKbps) && !newSoundKbps(p, s.kbps)) return who + "this signal cannot carry the new KAVA sound. Choose the new signal.";
    return std::string();
}

namespace {
// kaalmPlaceEarlyCopies without the sources: the services, their rates and the profile. `total`: the services with the early copies.
bool placeEarlyRates(KaalmTxConfig& c, int (&of)[8], int& total, std::string& err) {
    std::fill(std::begin(of), std::end(of), -1);
    const auto& own = kaalmSignal(c.profile, c.oldSignal, c.protection);
    const int stations = std::min(8, own.slots);
    const int most = dect2::kaalm::maxStationsForRate(dect2::kaalm::shareRateIndex(own.netKbps));   // 5 at 72 and 128 kbit/s
    total = stations;
    for (int i = 0; i < stations; i++) {
        if (c.slot[i].earlyKbps <= 0 || (i > 0 && !c.slotB)) continue;
        err = kaalmEarlyCopyRefusal(c, i);
        if (!err.empty()) return false;
        if (total >= most) { err = "Skip: a signal " + (most < 8 ? "at " + std::to_string(own.netKbps) + " kbit/s " : std::string()) + "has " + std::to_string(most) + " services at most, with the early copies."; return false; }
        of[total++] = i;
    }
    if (total == stations) return true;
    const ProfileId wider = kaalmWithStations((int)c.profile, total);
    const auto& p = kaalmSignal(wider, c.oldSignal, c.protection);
    if (!c.slotB) for (int i = 1; i < stations; i++) c.slot[i] = KaalmSlotConfig();
    c.slotB = true;
    std::vector<int> rates;
    for (int i = 0; i < total; i++) {
        if (of[i] >= 0) {
            c.slot[i] = KaalmSlotConfig();
            c.slot[i].kbps = c.slot[of[i]].earlyKbps;
        }
        rates.push_back(c.slot[i].kbps ? c.slot[i].kbps : p.netKbps);
    }
    const bool same = std::all_of(rates.begin(), rates.end(), [&](int r) { return r == p.netKbps; });
    if (p.slots != total || p.netKbps != kaalmSignal(c.profile, c.oldSignal, c.protection).netKbps || (!same && !dect2::kaalm::ratesFit(p, rates))) {
        err = "Skip: the early copy does not fit this signal. Choose a lower bit rate for it.";
        return false;
    }
    for (int i = 0; i < total; i++)
        if ((of[i] >= 0 || c.slot[i].earlyKbps > 0) && !newSoundKbps(p, rates[(size_t)i])) { err = "Skip: this signal cannot carry the new KAVA sound."; return false; }
    c.profile = wider;
    return true;
}
}  // namespace

bool kaalmPlaceEarlyCopies(KaalmTxConfig& c, int (&of)[8], std::string& err) {
    int total = 0;
    if (!placeEarlyRates(c, of, total, err)) return false;
    for (int i = 0; i < total; i++) {
        if (of[i] < 0) continue;
        const auto main = std::dynamic_pointer_cast<PlaylistSource>(c.slot[of[i]].source);
        const auto early = std::make_shared<PlaylistSource>(main->config());
        early->runAheadOf(main.get());
        c.slot[i].source = early;
        c.slot[i].songFn = [early] { return early->status().cur.path; };
        c.slot[i].songNumberFn = [early] { return (int)early->songNumber(); };
    }
    return true;
}

KaalmEarlyFit kaalmFitEarlyCopies(KaalmTxConfig& c) {
    KaalmEarlyFit f;
    f.profile = c.profile;
    const auto& p = kaalmSignal(c.profile, c.oldSignal, c.protection);
    const int stations = std::min(8, p.slots);
    KaalmTxConfig t;   // what decides, without the texts and the early copies
    t.kind = c.kind; t.profile = c.profile; t.oldSignal = c.oldSignal; t.protection = c.protection; t.mic = c.mic; t.slotB = c.slotB;
    std::vector<int> rates;
    bool own = false;
    for (int i = 0; i < stations; i++) {
        t.slot[i].source = c.slot[i].source; t.slot[i].data = c.slot[i].data; t.slot[i].mono = c.slot[i].mono; t.slot[i].kbps = c.slot[i].kbps;
        rates.push_back(c.slot[i].kbps ? c.slot[i].kbps : p.netKbps);
        own = own || rates.back() != p.netKbps;
    }
    if (own && !dect2::kaalm::ratesFit(p, rates))   // without the early copies these all go out at the profile's rate: with them too
        for (int i = 0; i < stations; i++) { t.slot[i].kbps = 0; rates[(size_t)i] = p.netKbps; }
    const auto options = [&](int i) {   // beside the early copies `t` has for the others
        KaalmEarlyFit::Station& s = f.station[i];
        const int had = t.slot[i].earlyKbps;
        s.own = rates[(size_t)i];
        s.rates.clear();
        t.slot[i].earlyKbps = s.own;
        s.refusal = kaalmEarlyCopyRefusal(t, i);
        if (s.refusal.empty())
            for (const int r : {s.own, 72, 32, 16, 8, 4}) {
                if (r > s.own || (!s.rates.empty() && r >= s.rates.back())) continue;
                KaalmTxConfig one = t;
                one.slot[i].earlyKbps = r;
                int of[8], total = 0;
                std::string err;
                if (placeEarlyRates(one, of, total, err)) s.rates.push_back(r);
                else if (s.refusal.empty()) s.refusal = err;
            }
        if (!s.rates.empty()) s.refusal.clear();
        t.slot[i].earlyKbps = had;
    };
    bool any = false;
    for (int i = 0; i < stations && (i == 0 || c.slotB); i++) {
        const int asked = c.slot[i].earlyKbps;
        if (!asked) continue;
        options(i);
        KaalmEarlyFit::Station& s = f.station[i];
        for (const int r : s.rates) if (!s.sent && (asked < 0 || r <= asked || r == s.rates.back())) s.sent = r;
        t.slot[i].earlyKbps = s.sent;
        any = any || s.sent;
    }
    for (int i = 0; i < stations && (i == 0 || c.slotB); i++) options(i);
    for (int i = 0; i < 8; i++) {
        if (c.slot[i].earlyKbps) c.slot[i].earlyKbps = i < stations ? f.station[i].sent : 0;
        if (any && i < stations) c.slot[i].kbps = t.slot[i].kbps;
    }
    f.all = rates;
    if (any) {
        int of[8], total = 0;
        std::string err;
        if (placeEarlyRates(t, of, total, err)) f.profile = t.profile;
        for (int i = stations; i < total; i++) f.all.push_back(t.slot[i].kbps);
    }
    return f;
}

#ifdef _WIN32
// Windows wakes a sleeping thread only every 15.6 ms unless a program asks for more: the sender keeps time with 1 ms
static void fineTimer() { static const bool once = timeBeginPeriod(1) == TIMERR_NOERROR; (void)once; }
#else
static void fineTimer() {}
#endif

bool KaalmTxController::start(const KaalmTxConfig& asked, std::string& err) {
    fineTimer();
    if (running_) { err = "already sending"; return false; }
    if (prodAlive_) { err = "the last broadcast is still ending, try again in a moment"; return false; }
    stop();
    KaalmTxConfig c = asked;
    if (!kaalmPlaceEarlyCopies(c, earlyOf_, err)) return false;
    const auto& p = kaalmSignal(c);
    const bool analog = c.kind != TxKind::KaalM;
    bool any = false;
    for (int i = 0; i < p.slots && i < 8; i++) any = any || ((c.slot[i].source || c.slot[i].data) && (i == 0 || c.slotB));
    if (analog) any = c.slot[0].source != nullptr;   // KAAL-FM: A is needed, C and D may be off
    const bool tv = c.kind == TxKind::KaanTv;
    if (c.kind == TxKind::KaalLite || (c.kind == TxKind::KaanVoice && c.voiceMic)) any = true;   // push to talk: silence until the microphone is opened
    if (tv) any = c.tvVideo || !c.tvFile.empty();   // the video brings its own sound
    if (c.kind == TxKind::Kams) { std::lock_guard<std::mutex> l(mu_); kamsQ_.clear(); kamsSent_.clear(); kamsOn_ = true; any = true; }
    if (c.kind == TxKind::Kaps) {
        if (!dect2::kaps::validCall(c.kapsBeacon.call)) { err = "type a callsign first (letters, digits, - and /, up to 8)"; return false; }
        any = true;
    }
    if (c.kind == TxKind::KaalHf) {
        std::lock_guard<std::mutex> l(mu_);
        if (hfText_.empty() && file_.data.empty()) { err = "type a message or choose a file first"; return false; }
        any = true;
        hfRounds_ = 0;
    }
    if (c.kind == TxKind::Kasa) {
        std::lock_guard<std::mutex> l(mu_);
        if (kasa_.rgb.empty() && kasa_.values.empty()) { err = "add a picture or a value first"; return false; }
        any = true;
    }
    if (c.kind == TxKind::Kasi) {
        if (c.kasiFile.empty()) { err = "choose a picture first"; return false; }
        any = true;
    }
    if (c.kind == TxKind::Kavl) {
        if (c.kavlSource == 0 && c.kavlFile.empty()) { err = "choose a video first"; return false; }
        any = true;
    }
    if (c.kind == TxKind::Kahy) {   // no file: a test picture with a tone
#ifndef KAAL_HAVE_KAHY
        err = "KAHY-TV is not in this build yet"; return false;
#endif
        any = true;
    }
    if (c.kind == TxKind::Kacw) {
        std::lock_guard<std::mutex> l(mu_);
        if (hfText_.empty()) { err = "type a message first"; return false; }
        any = true;
    }
    if (!any) { err = tv ? "choose a video first" : analog ? "choose songs or an input for service A" : "choose an audio file for slot A"; return false; }
    if (c.toWav && c.wavPath.empty()) { err = "choose where to save the WAV file"; return false; }
    if (c.toWav && c.seconds <= 0) { err = "a WAV file needs a length in seconds"; return false; }
    // the generator runs at the profile's own OFDM rate (48 / 96 / 192 kHz) and the output is resampled to the link rate: a link that is too
    // narrow cuts the signal's edges (the panel says so) but never stops Start
    const bool fm = c.kind == TxKind::KaalFm;
    const double genRate = c.kind == TxKind::Kasi ? (double)kasi::sampleRate(kasi::kModes[std::max(0, std::min(kasi::kSizes - 1, c.kasiSize))]) : c.kind == TxKind::Kavl ? kavl::kSps * kavl::videoProfile(c.kavlProfile).symRate : c.kind == TxKind::Kahy ? 512000.0 : tv ? kaan::tvFs(c.tvProfile) : fm ? (double)kKaalFmRate : analog ? (double)kKaalAmRate : (double)p.sampleRate;
    const double linkRate = c.toWav ? genRate : (c.sinkFactory ? c.sampleRateHz : dect2::txListenerRate(c.sampleRateHz, genRate));
    const std::string what = c.kind == TxKind::KaalAm ? std::string("KAAL-AM") : c.kind == TxKind::Usb ? std::string("USB") : c.kind == TxKind::Kaan ? std::string("KAAN") : c.kind == TxKind::KaanStereo ? std::string("KAAN stereo") : tv ? std::string("KAAN-TV") : c.kind == TxKind::KaalHf ? std::string("KAAL-HF") : c.kind == TxKind::Kams ? std::string("KAMS") : c.kind == TxKind::Kasa ? std::string("KASA") : c.kind == TxKind::Kaps ? std::string("KAPS") : c.kind == TxKind::Kasi ? std::string("KASI") : c.kind == TxKind::Kavl ? std::string("KAVL") : c.kind == TxKind::Kahy ? std::string("KAHY-TV") : c.kind == TxKind::KaalLite ? std::string("KAAL-Lite") : c.kind == TxKind::Kacw ? std::string("KACW") : c.kind == TxKind::KaanVoice ? std::string("KAAN-Voice") : c.kind == TxKind::KaanAm ? std::string("KAAN-AM stereo") : fm ? std::string("KAAL-FM") : std::string(p.name);
    logLine("broadcast: start, " + what + (c.toWav ? ", to a WAV file" : ", link " + std::to_string((long)linkRate) + " Hz"));
    stopReq_ = false; prodDone_ = false; running_ = true; prodAlive_ = true; maxGapMs_ = 0;
    carouselSf_ = startSf_.load(); underruns_ = 0; sentSamples_ = 0; cpu_ = 0; produced_ = 0; peak_ = 0; musicGivenUp_ = 0; onAir_ = false;
    for (auto& l : lag_) l = 0;
    occupiedHz_ = c.kind == TxKind::KaalAm ? (amSides_ ? kKaalAmDigitalWidthHz : kKaalAmPlainWidthHz) : c.kind == TxKind::Usb ? kKaalUsbHiHz - kKaalUsbLoHz : c.kind == TxKind::Kaan ? kaan::kChannelHz : c.kind == TxKind::KaanStereo ? kaan::kStereoChannelHz : tv ? kaan::tvChannelHz(c.tvProfile) : c.kind == TxKind::KaalHf || c.kind == TxKind::Kacw ? kKaalHfHiHz - kKaalHfLoHz : c.kind == TxKind::Kavl ? 1.02 * kavl::videoProfile(c.kavlProfile).symRate : c.kind == TxKind::Kahy ? 350000.0 : c.kind == TxKind::Kasi ? kasi::variantMode(kasi::kModes[std::max(0, std::min(kasi::kSizes - 1, c.kasiSize))], std::max(0, std::min(2, c.kasiQuality)), std::max(0, std::min(2, c.kasiReach))).nc * kasi::DF : c.kind == TxKind::KaanAm ? 1000.0 * kaanAmWidth(c.kaanAmWidth) : c.kind == TxKind::Kasa ? kKasaWidthHz : c.kind == TxKind::KaalLite || c.kind == TxKind::KaanVoice ? 2400.0 : c.kind == TxKind::Kams ? dect2::narrow::widthHz((dect2::narrow::Profile)std::max(0, std::min(2, c.kamsProfile)))
                : c.kind == TxKind::Kaps ? dect2::kaps::kChannelHz
                : fm ? 2 * (c.slot[1].source || c.slot[2].source ? kKaalFmEdgeHz : kKaalFmEdgeHz) : p.widthHz();
    rate_ = linkRate;
    { std::lock_guard<std::mutex> l(mu_); queue_.clear(); err_.clear(); status_ = c.toWav ? "preparing" : "connecting"; haveText_ = false; }
    prod_ = std::thread([this, c] { if (c.kind == TxKind::KaalM) produce(c); else if (c.kind == TxKind::KaalFm) produceFm(c); else if (c.kind == TxKind::KaalHf) produceHf(c); else if (c.kind == TxKind::Kams) produceKams(c); else if (c.kind == TxKind::Kaps) produceKaps(c); else if (c.kind == TxKind::Kasa) produceKasa(c); else if (c.kind == TxKind::KaalLite) produceLite(c); else if (c.kind == TxKind::Kacw) produceKacw(c); else if (c.kind == TxKind::KaanVoice) produceKaanVoice(c); else if (c.kind == TxKind::Kasi) produceKasi(c); else if (c.kind == TxKind::Kavl) produceKavl(c); else if (c.kind == TxKind::Kahy) produceKahy(c); else if (c.kind == TxKind::KaanTv) produceTv(c); else produceAnalog(c); });
    cons_ = std::thread([this, c] { consume(c); });
    return true;
}

void KaalmTxController::stop() {
    stopReq_ = true;
    cv_.notify_all();
    if (prod_.joinable()) prod_.join();
    if (cons_.joinable()) cons_.join();
}

void KaalmTxController::setText(const KaalmLiveText& t) {
    std::lock_guard<std::mutex> l(mu_);
    text_ = t;
    haveText_ = true;
}

void KaalmTxController::produce(KaalmTxConfig c) {
    raiseThreadPriority();
    try {
        // the resample to the link rate, the level and the clip are done here, never on the sender's thread: the sender only copies
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        const auto& prof = kaalmSignal(c);
        const bool m2 = dect2::kaalm::isBackupLevel(prof.level);
        dect2::kaalm::M2Sender::State m2State;   // its pieces that are only partly sent at the end of a segment
        if (!c.toWav && linkRate != (double)prof.sampleRate && !rs.configure((double)prof.sampleRate, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        std::vector<dect2::cf32> resampled;
        const size_t sfFrames = (size_t)std::llround(prof.superframeSeconds() * 48000);
        // A live input: short segments, each made only when its audio has arrived. The first one is silence, one superframe longer than the
        // others, and gives the sender its head start.
        std::vector<IAudioSource*> lives;   // every station may have its own input
        for (int i = 0; i < prof.slots && i < 8; i++)
            if (c.slot[i].source && (i == 0 || c.slotB) && c.slot[i].source->isLive()) lives.push_back(c.slot[i].source.get());
        if (c.mic) lives.push_back(c.mic.get());   // the voice must go out soon after it is spoken: the whole broadcast works in short segments
        const bool liveSrc = !lives.empty();
        std::vector<BroadcastSound> sound(8);
        std::vector<TalkOver> talk(8);
        for (int i = 0; i < 8; i++) { artSong_[i].clear(); std::lock_guard<std::mutex> l(mu_); art_[i] = words_[i] = thumbs_[i] = dect2::kaalm::Picture(); thumbKey_[i].clear(); }
        const size_t liveSfs = (size_t)std::max(1L, std::lround(kKaalmLiveSegmentSeconds / prof.superframeSeconds()));
        const size_t segSfCount = liveSrc ? liveSfs : (size_t)std::max(1, c.segmentSuperframes);
        for (IAudioSource* a : lives) a->beginLive();
        bool leadIn = liveSrc;
        const int ch = prof.variantProfile ? (prof.stereo ? 2 : 1) : (c.profile == ProfileId::Stereo1x72 ? 2 : 1);   // the old ids keep their layout
        double elapsed = 0;
        const uint32_t utc0 = (uint32_t)std::time(nullptr);
        std::unique_ptr<Music4Feed> feed[8];   // the new sound, for the services that have it
        std::unique_ptr<Music4PoolFeed> poolFeed;   // ... all of them together, in a shared pool
        const bool pooled = prof.level == dect2::kaalm::ProtectionLevel::StrongPool;
        HeardTracks heard[8];
        int early[8];
        std::copy(std::begin(earlyOf_), std::end(earlyOf_), early);
        MarkedSongs marked[8];
        const uint64_t firstGroup = carouselSf_.load() * (uint64_t)prof.groupsPerSuperframe();   // of this run
        struct Before { bool set = false; std::string name; dect2::kaalm::StationMetadata meta; } before[8];   // each service's texts in the segment before
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {   // room for two more (the sender holds the one it plays): a slow render has two segments (4.8 s) to catch up before a gap
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            const size_t frames = sfFrames * (segSfCount + (leadIn ? 1 : 0));
            if (liveSrc && !leadIn) {   // wait for the audio; a device that stopped delivering is given 2 s extra, then silence goes out
                const double want = (double)frames / 48000 + 0.15;
                const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(want + 2);
                const auto waiting = [&] { for (IAudioSource* a : lives) if (a->readySeconds() < want) return true; return false; };
                while (!stopReq_ && waiting() && std::chrono::steady_clock::now() < until)
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                if (stopReq_) break;
            }
            if (c.beforeSegment) c.beforeSegment(elapsed);
            {
                std::lock_guard<std::mutex> l(mu_);
                if (haveText_) {
                    for (int i = 0; i < 8; i++) {
                        if (early[i] >= 0) continue;
                        c.slot[i].name = text_.name[i]; c.slot[i].callsign = text_.callsign[i]; c.slot[i].mono = text_.mono[i] && !c.slot[i].earlyKbps;
                    }
                    c.meta = text_.meta;
                }
            }
            dect2::kaalm::Generator g;
            if (prof.level != dect2::kaalm::ProtectionLevel::Standard) g.setProfile(c.profile, prof.level); else g.setProfile(c.profile, prof.family);
            g.setImprint(c.imprint);
            std::vector<int> rates;
            for (int i = 0; i < prof.slots; i++) rates.push_back(i < 8 && c.slot[i].kbps ? c.slot[i].kbps : prof.netKbps);
            const bool mixed = dect2::kaalm::ratesFit(prof, rates);
            std::vector<float> voice;
            if (c.mic && !leadIn) voice = pull(*c.mic, frames, 2);
            const double segSec = (double)frames / 48000;
            std::vector<dect2::kaalm::SlotInput> inputs;
            double lag[8] = {};   // how much later each service is heard than it is sent
            for (int i = 0; i < prof.slots && i < 8; i++) {
                dect2::kaalm::SlotInput in;
                const bool stereoRate = mixed ? rates[(size_t)i] >= 16 : ch == 2;
                const bool hasSound = c.slot[i].source && (i == 0 || c.slotB) && !c.slot[i].data;
                const int kava = hasSound && (m2 || (!c.slot[i].mono && !c.slot[i].oldSound)) ? newSoundKbps(prof, mixed ? rates[(size_t)i] : prof.netKbps) : 0;
                const int sch = kava ? 2 : c.slot[i].mono || !stereoRate ? 1 : 2;   // the new sound is stereo at every rate
                in.kbps = mixed ? rates[(size_t)i] : 0;
                in.channels = sch;
                in.callsign = c.slot[i].callsign;
                if (c.slot[i].source && (i == 0 || c.slotB) && !(leadIn && c.slot[i].source->isLive())) in.pcm = pull(*c.slot[i].source, frames, sch);
                else in.pcm.assign(frames * sch, 0.f);
                if (m2 && c.slot[i].mono) for (size_t k = 0; k + 1 < in.pcm.size(); k += 2) in.pcm[k] = in.pcm[k + 1] = 0.5f * (in.pcm[k] + in.pcm[k + 1]);   // it has the new sound only
                if (sound_) sound[(size_t)i].process(in.pcm.data(), in.pcm.size() / (size_t)sch, sch);
                if (voice.size() >= in.pcm.size() / (size_t)sch * 2) talk[(size_t)i].mix(in.pcm.data(), voice.data(), in.pcm.size() / (size_t)sch, sch, talking_);
                in.name = c.slot[i].nameFn ? c.slot[i].nameFn() : c.slot[i].name;   // after the pull: the track that fills the segment
                if (c.slot[i].songFn && (i == 0 || c.slotB)) followSong(i, c.slot[i].songFn(), c.slot[i].songNumberFn ? c.slot[i].songNumberFn() : 0, early[i] >= 0);
                if (i == 0 || c.slotB) in.data = c.slot[i].data;
                if (pooled) {   // all services' sound goes to the pool below
                    if (!kava) throw std::runtime_error("a shared pool needs the new sound on every service");
                    lag[i] = Music4Feed::lagSeconds(kava);
                } else if (!kava) feed[i].reset();
                else if (c.slot[i].readyMusicFn && !m2) { feed[i].reset(); c.slot[i].readyMusicFn(frames / dect2::kaalm::kMusic4Frames, in.music4); }
                else {
                    if (!feed[i]) feed[i] = std::make_unique<Music4Feed>(kava, raiseThreadPriority, c.beforeMusicPacket, m2);
                    feed[i]->push(in.pcm);   // all services first: their encoders work side by side
                    lag[i] = Music4Feed::lagSeconds(kava);
                }
                lag_[i] = lag[i];
                inputs.push_back(std::move(in));
            }
            if (pooled) {
                if (!poolFeed) poolFeed = std::make_unique<Music4PoolFeed>(prof.netKbps, prof.slots, dect2::kaalm::poolBytes(prof), raiseThreadPriority, c.beforeMusicPacket);
                std::vector<const std::vector<float>*> all;
                for (const auto& in : inputs) all.push_back(&in.pcm);
                poolFeed->push(all);
            }
            dect2::kaalm::StationMetadata meta = c.meta;
            if (c.nowPlayingFn) meta.nowPlaying = c.nowPlayingFn();
            g.setMetadata(meta);
            for (int i = 0; i < prof.slots && i < 8; i++) {   // each slot's control stream carries that slot's own station name, callsign and now-playing text
                dect2::kaalm::StationMetadata m = meta;
                if (!c.slot[i].name.empty()) m.stationName = c.slot[i].name;
                if (!c.slot[i].callsign.empty()) m.callsign = c.slot[i].callsign;
                if (c.slot[i].nowPlayingFn) m.nowPlaying = c.slot[i].nowPlayingFn();
                m.serviceBio = c.slot[i].serviceBioFn ? c.slot[i].serviceBioFn() : std::string();
                m.theme = c.slot[i].themeFn ? c.slot[i].themeFn() : dect2::kaalm::ServiceTheme::None;
                g.setSlotMetadata(i, m);
                if (lag[i] > 0 && before[i].set) g.setSlotBefore(i, (int)std::lround(lag[i] / prof.superframeSeconds()), before[i].name, before[i].meta);
                before[i] = {true, inputs[(size_t)i].name, m};
            }
            if (c.sendGuide) {
                for (int i = 0; i < prof.slots; i++) {
                    dect2::kaalm::GuideSchedule gs;
                    if (c.slot[i].guideFn && c.slot[i].source && (i == 0 || c.slotB)) { gs = c.slot[i].guideFn(); followUpcoming(i, gs); }
                    else { std::lock_guard<std::mutex> l(mu_); gs = guide_[i]; }
                    if (i < 8) heard[i].shift(gs, lag[i], segSec);
                    if (!gs.tracks.empty()) g.setSlotGuide(i, gs);
                }
            }
            for (int i = 0; i < prof.slots && i < 8; i++) {
                if (early[i] < 0) continue;
                const auto songs = [&](int s) {
                    PlaylistSource& src = static_cast<PlaylistSource&>(*c.slot[s].source);
                    return marked[s].now(src, inputs[(size_t)s].kbps ? inputs[(size_t)s].kbps : prof.netKbps, firstGroup, src.guideSchedule(0));
                };
                g.setSlotEarly(i, early[i], songs(i), songs(early[i]), static_cast<PlaylistSource&>(*c.slot[i].source).guideSchedule(8));
            }
            // The packets of the new sound. A file waits for them. On air, a packet still missing when the rest of the signal is nearly sent is
            // given up (the time to make the signal itself is kept free).
            const auto tooLate = [&] { return onAir_ && produced_ - sentSamples_ / rate_ < 1.0 + cpu_ * segSec; };
            if (poolFeed) {
                int missed = 0;
                Music4PoolFeed::Set set;
                for (size_t n = frames / dect2::kaalm::kMusic4Frames; n > 0 && !stopReq_; n--) {
                    const Music4PoolFeed::Take t = poolFeed->take(set, tooLate, [&] { return stopReq_.load(); });
                    if (t == Music4PoolFeed::Take::Stopped) break;
                    missed += t == Music4PoolFeed::Take::Silence;
                    for (size_t i = 0; i < inputs.size() && i < set.size(); i++) {
                        inputs[i].music4.insert(inputs[i].music4.end(), set[i].begin(), set[i].end());
                        inputs[i].music4Sizes.push_back((uint32_t)set[i].size());
                    }
                }
                if (missed) {
                    musicGivenUp_ += (uint64_t)missed;
                    logLine("broadcast: this computer was too slow for the shared sound, " + std::to_string(missed) + " x 1.36 s of silence sent");
                }
            }
            for (size_t i = 0; i < inputs.size(); i++) {
                int missed = 0;
                for (size_t n = frames / dect2::kaalm::kMusic4Frames; feed[i] && n > 0 && !stopReq_; n--)
                    if (feed[i]->take(inputs[i].music4, inputs[i].backup, tooLate, [&] { return stopReq_.load(); }) == Music4Feed::Take::Silence) missed++;
                if (missed) {
                    musicGivenUp_ += (uint64_t)missed;
                    logLine("broadcast: this computer was too slow for the sound of service " + std::to_string(i + 1) + ", " + std::to_string(missed) + " x 1.36 s of silence sent");
                }
                g.setSlot((int)i, inputs[i]);
            }
            if (stopReq_) break;
            // the carousels and the UTC clock continue over the segments: every segment is a new generator that starts at the run's superframe count
            g.setCarouselPosition(carouselSf_.load());
            g.setUtcStart(utc0);
            if (m2) g.setM2State(m2State);
            uint64_t segSf = (uint64_t)g.superframes();
            { std::lock_guard<std::mutex> l(mu_); g.setPictures(carousel()); }
            Segment seg;
            const auto t0 = std::chrono::steady_clock::now();
            if (c.toWav) seg.real = g.render();
            else seg.iq = g.renderBaseband();
            if (m2 && c.seconds > 0 && elapsed + segSec >= c.seconds) {   // the end of the programme: the frames that bring the last pieces whole
                if (c.toWav) { const auto x = g.flush(); seg.real.insert(seg.real.end(), x.begin(), x.end()); }
                else { const auto x = g.flushBaseband(); seg.iq.insert(seg.iq.end(), x.begin(), x.end()); }
                segSf += (uint64_t)m2TailFrames(prof);
            }
            if (m2) m2State = g.m2State();
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const size_t n = c.toWav ? seg.real.size() : seg.iq.size();
            const double sec = (double)n / (double)prof.sampleRate;
            const double load = sec > 0 ? wall / sec : 0;
            cpu_ = cpu_.load() > 0 ? 0.7 * cpu_.load() + 0.3 * load : load;
            if (!c.toWav) {
                std::vector<dect2::cf32>* v = &seg.iq;
                if (!rs.passthrough()) { resampled.clear(); rs.process(seg.iq.data(), seg.iq.size(), resampled); seg.iq.swap(resampled); }
                for (auto& x : *v) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));   // saturate, never wrap
                }
            }
            leadIn = false;
            elapsed += sec;
            produced_ = elapsed;
            carouselSf_ += segSf;
            {
                std::lock_guard<std::mutex> l(mu_);
                queue_.push_back(std::move(seg));
            }
            cv_.notify_all();
        }
        for (auto& f : feed) if (f) f->end();   // all at once: Stop then waits for one packet, not for one of each service
        if (poolFeed) poolFeed->end();
    } catch (const std::exception& e) {
        fail(std::string("the music encoder stopped: ") + e.what());
    }
    for (auto& s : c.slot) if (s.source) s.source->endLive();
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KAAL-AM and USB: service A's sound (stereo, 48 kHz) through the broadcast processing and the modulator, in pieces; the sender is the same as KAAL-M's.
// KAAN: service A in mono, down to the modem's 24 kHz, through kaan::Modulator (its own compressor), back up to 48 kHz, then as USB.
// KAAL-AM (1.8 layout) also carries service A as a small KAAL-M block below the carrier, made per piece by its own generator in whole superframes.
void KaalmTxController::produceAnalog(KaalmTxConfig c) {
    raiseThreadPriority();
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != (double)kKaalAmRate && !rs.configure((double)kKaalAmRate, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        const bool am = c.kind == TxKind::KaalAm;   // from 1.8: the AM part plus a KAAL-M block below the carrier (kaal_am.h)
        KaalAmModulator mod(am ? KaalAmMode::Digital : KaalAmMode::Usb);
        const bool kaanKind = c.kind == TxKind::Kaan;
        std::unique_ptr<kaan::Modulator> kaanMod;
        dect2::RationalResampler kaanDown, kaanUp;   // 48 kHz audio -> the modem's 24 kHz (its low-pass keeps the audio below 12 kHz); 24 kHz baseband -> 48 kHz
        if (kaanKind) {
            kaanMod = std::make_unique<kaan::Modulator>();
            if (!kaanDown.configure((double)kKaalAmRate, kaan::kFs) || !kaanUp.configure(kaan::kFs, (double)kKaalAmRate)) {
                fail("this sample rate cannot be made");
                prodDone_ = true; prodAlive_ = false; cv_.notify_all();
                return;
            }
        }
        // KAAN stereo: service A at 48 kHz (left real, right imaginary) -> 51.2 kHz -> kaan::StereoModulator -> 51.2 kHz baseband -> 48 kHz. The sender
        // hands over whole 0.64 s pieces: a queue in between, filled for two pieces before anything goes out (silence until then), never runs dry.
        const bool stereoKind = c.kind == TxKind::KaanStereo;
        std::unique_ptr<kaan::StereoModulator> stereoMod;
        dect2::RationalResampler stereoIn, stereoOut;
        std::vector<dect2::cf32> stereoLr, stereoSig, stereoQueue;
        std::vector<float> stereoPcm;
        bool stereoPrimed = false;
        KaanDataSender stereoData;   // the station's name, the song and a small picture, next to the sound
        uint64_t stereoPicKey = ~0ull;
        std::vector<uint8_t> stereoPic;
        if (stereoKind) {
            stereoMod = std::make_unique<kaan::StereoModulator>(dect2::fftSplit);
            if (!stereoIn.configure((double)kKaalAmRate, kaan::kStereoFs) || !stereoOut.configure(kaan::kStereoFs, (double)kKaalAmRate)) {
                fail("this sample rate cannot be made");
                prodDone_ = true; prodAlive_ = false; cv_.notify_all();
                return;
            }
        }
        // KAAN-AM stereo: the library's sender at 48 kHz in and out. Its carrier is 1 and the sound swings it up to about 1.8: halved, it fits
        std::unique_ptr<kaan::AmstTx> amstTx;
        std::vector<float> amstL, amstR;
        std::vector<kaan::cd> amstOut;
        bool amstPrimed = false;
        if (c.kind == TxKind::KaanAm) amstTx = std::make_unique<kaan::AmstTx>(kaan::AmstConfig{.widthKHz = kaanAmWidth(c.kaanAmWidth)}, (double)kKaalAmRate, (double)kKaalAmRate);
        std::vector<dect2::cf32> kaanAudio, kaanBb;
        std::vector<float> kaanMono;
        IAudioSource& src = *c.slot[0].source;
        std::vector<IAudioSource*> lives;
        if (src.isLive()) lives.push_back(&src);
        if (c.mic) lives.push_back(c.mic.get());
        const bool liveSrc = !lives.empty();
        // KAAL-AM: whole superframes of the block's profile, as KAAL-FM's blocks; USB: short pieces, a live voice goes out soon after it is spoken
        const auto blockPid = (dect2::kaalm::ProfileId)kKaalAmBlockProfile;
        const auto& bp = dect2::kaalm::profileById(blockPid);
        const size_t sfFrames = (size_t)std::llround(bp.superframeSeconds() * kKaalAmRate);
        const size_t liveSfs = (size_t)std::max(1L, std::lround(kKaalmLiveSegmentSeconds / bp.superframeSeconds()));
        const size_t frames = am ? sfFrames * (liveSrc ? liveSfs : (size_t)std::max(1, c.segmentSuperframes))
                                 : (size_t)(kKaalAmRate * (liveSrc ? 0.4 : 1.0));
        if (am) for (int i = 0; i < 8; i++) { artSong_[i].clear(); std::lock_guard<std::mutex> l(mu_); art_[i] = words_[i] = thumbs_[i] = dect2::kaalm::Picture(); thumbKey_[i].clear(); }
        for (IAudioSource* a : lives) a->beginLive();
        TalkOver talk;
        BroadcastSound blockSound;
        bool leadIn = liveSrc;   // the first piece is silence: the sender's head start while the input fills
        double elapsed = 0;
        std::vector<dect2::cf32> iq, resampled, block;   // block: the KAAL-M block's baseband not sent yet
        uint64_t blockSf = startSf_.load();   // the block's carousel position
        const uint32_t utc0 = (uint32_t)std::time(nullptr);
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            if (liveSrc && !leadIn) {   // wait for the audio; a device that stopped delivering is given 2 s extra, then silence goes out
                const double want = (double)frames / kKaalAmRate + 0.15;
                const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(want + 2);
                const auto waiting = [&] { for (IAudioSource* a : lives) if (a->readySeconds() < want) return true; return false; };
                while (!stopReq_ && waiting() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(10));
                if (stopReq_) break;
            }
            if (c.beforeSegment) c.beforeSegment(elapsed);
            std::vector<float> pcm = leadIn && src.isLive() ? std::vector<float>(frames * 2, 0.f) : pull(src, frames, 2);
            if (c.mic && !leadIn) { const std::vector<float> voice = pull(*c.mic, frames, 2); talk.mix(pcm.data(), voice.data(), frames, 2, talking_); }
            if (c.slot[0].songFn) followSong(0, c.slot[0].songFn(), c.slot[0].songNumberFn ? c.slot[0].songNumberFn() : 0);
            Segment seg;
            const auto t0 = std::chrono::steady_clock::now();
            const bool sides = am && amSides_.load();   // plain AM: no block is made at all
            if (am) occupiedHz_ = sides ? kKaalAmDigitalWidthHz : kKaalAmPlainWidthHz;
            if (!sides) block.clear();
            if (sides) {   // the block: the same programme in digital stereo with the station text, pictures and guide; after the pull, so it follows the song
                {
                    std::lock_guard<std::mutex> l(mu_);
                    if (haveText_) { c.slot[0].name = text_.name[0]; c.slot[0].callsign = text_.callsign[0]; c.slot[0].mono = text_.mono[0]; c.meta = text_.meta; }
                }
                dect2::kaalm::Generator g;   // no imprint, as KAAL-FM's blocks
                g.setProfile(blockPid);
                g.setSimpleCodec(true);   // as KAAL-FM's blocks: real time on a small machine
                dect2::kaalm::SlotInput in;
                in.channels = c.slot[0].mono ? 1 : 2;
                in.callsign = c.slot[0].callsign;
                in.name = c.slot[0].nameFn ? c.slot[0].nameFn() : c.slot[0].name;
                if (in.channels == 2) in.pcm = pcm;
                else { in.pcm.resize(frames); for (size_t i = 0; i < frames; i++) in.pcm[i] = 0.5f * (pcm[2 * i] + pcm[2 * i + 1]); }
                if (sound_) blockSound.process(in.pcm.data(), frames, in.channels);   // the AM part has the modulator's own processing
                g.setSlot(0, in);
                dect2::kaalm::StationMetadata m = c.meta;
                m.stationName = in.name.empty() ? (c.slot[0].name.empty() ? c.meta.stationName : c.slot[0].name) : in.name;
                if (!c.slot[0].callsign.empty()) m.callsign = c.slot[0].callsign;
                m.nowPlaying = c.slot[0].nowPlayingFn ? c.slot[0].nowPlayingFn() : c.nowPlayingFn ? c.nowPlayingFn() : c.meta.nowPlaying;
                g.setMetadata(m);
                g.setSlotMetadata(0, m);
                if (c.sendGuide) {
                    dect2::kaalm::GuideSchedule gs;
                    if (c.slot[0].guideFn) { gs = c.slot[0].guideFn(); followUpcoming(0, gs); }
                    else { std::lock_guard<std::mutex> l(mu_); gs = guide_[0]; }
                    if (!gs.tracks.empty()) g.setSlotGuide(0, gs);
                }
                g.setCarouselPosition(blockSf);
                g.setUtcStart(utc0);
                blockSf += (uint64_t)g.superframes();
                { std::lock_guard<std::mutex> l(mu_); g.setPictures(carousel()); }   // the station's pictures and card, and service A's covers and lyrics
                const std::vector<dect2::cf32> bb = g.renderBaseband();
                block.insert(block.end(), bb.begin(), bb.end());
                if (block.size() < frames) block.resize(frames);
            }
            iq.clear();
            if (stereoKind) {
                stereoLr.resize(frames);
                for (size_t i = 0; i < frames; i++) stereoLr[i] = dect2::cf32(pcm[2 * i], pcm[2 * i + 1]);
                kaanAudio.clear();
                stereoIn.process(stereoLr.data(), frames, kaanAudio);
                stereoPcm.resize(2 * kaanAudio.size());
                for (size_t i = 0; i < kaanAudio.size(); i++) { stereoPcm[2 * i] = kaanAudio[i].real(); stereoPcm[2 * i + 1] = kaanAudio[i].imag(); }
                {
                    std::string name = c.slot[0].nameFn ? c.slot[0].nameFn() : c.slot[0].name, callsign = c.slot[0].callsign;
                    uint64_t key = 0;
                    std::vector<uint8_t> image;
                    {
                        std::lock_guard<std::mutex> l(mu_);
                        if (haveText_) { if (name.empty()) name = text_.name[0]; if (callsign.empty()) callsign = text_.callsign[0]; }
                        if (art_[0].id && art_[0].contentType == (uint8_t)kContentJpeg) { key = art_[0].id; if (key != stereoPicKey) image = art_[0].data; }   // the song's cover, else the station's first picture
                        else for (const auto& p : pics_) if (p.contentType == (uint8_t)kContentJpeg && p.owner == 0) { key = 0x10000ull | p.id; if (key != stereoPicKey) image = p.data; break; }
                    }
                    if (name.empty()) name = c.meta.stationName;
                    if (callsign.empty()) callsign = c.meta.callsign;
                    if (key != stereoPicKey) { stereoPicKey = key; stereoPic = kaanPicture(image); }
                    { std::lock_guard<std::mutex> l(mu_); stereoData.setAlert(alert_); }
                    stereoData.set(name, callsign, c.slot[0].nowPlayingFn ? c.slot[0].nowPlayingFn() : c.nowPlayingFn ? c.nowPlayingFn() : c.meta.nowPlaying, key, stereoPic);
                    while (stereoMod->packetsWaiting() < 2) { const std::vector<uint8_t> pk = stereoData.next(); if (!stereoMod->sendPacket(pk.data(), pk.size())) break; }
                }
                stereoMod->process(stereoPcm.data(), kaanAudio.size(), stereoQueue);
                const size_t need = kaanAudio.size(), piece = (size_t)std::lround(0.64 * kaan::kStereoFs);
                if (!stereoPrimed && stereoQueue.size() >= piece + need) stereoPrimed = true;
                stereoSig.assign(need, dect2::cf32(0));
                if (stereoPrimed) {
                    const size_t take = std::min(need, stereoQueue.size());
                    std::copy(stereoQueue.begin(), stereoQueue.begin() + (long)take, stereoSig.begin());
                    stereoQueue.erase(stereoQueue.begin(), stereoQueue.begin() + (long)take);
                }
                stereoOut.process(stereoSig.data(), stereoSig.size(), iq);
            } else if (amstTx) {
                amstL.resize(frames); amstR.resize(frames);
                for (size_t i = 0; i < frames; i++) { amstL[i] = std::max(-1.f, std::min(1.f, pcm[2 * i])); amstR[i] = std::max(-1.f, std::min(1.f, pcm[2 * i + 1])); }
                amstTx->push(amstL.data(), amstR.data(), frames);
                const size_t have = amstTx->available(), lead = amstPrimed || have + 16 >= frames + 32 ? 0 : frames + 32 - have;   // the plain carrier until the sound comes, and 32 samples in hand
                amstPrimed = true;
                iq.assign(frames, dect2::cf32(0.5f));
                amstOut.resize(frames - std::min(frames, lead));
                const size_t got = amstTx->pull(amstOut.data(), amstOut.size());
                for (size_t i = 0; i < got; i++) iq[frames - amstOut.size() + i] = dect2::cf32(0.5f * (float)amstOut[i].real(), 0.5f * (float)amstOut[i].imag());
            } else if (kaanKind) {   // mono (L+R)/2 -> 24 kHz -> KAAN baseband -> 48 kHz
                std::vector<dect2::cf32> mono(frames);
                for (size_t i = 0; i < frames; i++) mono[i] = dect2::cf32(0.5f * (pcm[2 * i] + pcm[2 * i + 1]), 0.f);
                kaanAudio.clear();
                kaanDown.process(mono.data(), frames, kaanAudio);
                kaanMono.resize(kaanAudio.size());
                for (size_t i = 0; i < kaanAudio.size(); i++) kaanMono[i] = kaanAudio[i].real();
                kaanBb.resize(kaanMono.size());
                kaanMod->process(kaanMono.data(), kaanMono.size(), kaanBb.data());
                kaanUp.process(kaanBb.data(), kaanBb.size(), iq);
            } else {
                mod.setLoudness(amLoud_.load());
                mod.setUsbClean(usbClean_.load());
                mod.process(pcm.data(), frames, iq, sides ? block.data() : nullptr);
            }
            if (sides) { block.erase(block.begin(), block.begin() + (long)frames); carouselSf_ = blockSf; }
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const double sec = (double)frames / kKaalAmRate;
            cpu_ = cpu_.load() > 0 ? 0.7 * cpu_.load() + 0.3 * wall / sec : wall / sec;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            leadIn = false;
            elapsed += sec;
            produced_ = elapsed;
            {
                std::lock_guard<std::mutex> l(mu_);
                queue_.push_back(std::move(seg));
            }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the AM encoder stopped: ") + e.what());
    }
    for (auto& s : c.slot) if (s.source) s.source->endLive();
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KAAN-TV (kaan/tv.h): the video's pictures (VideoFile, or tvVideo in tests) and its sound (TrackDecoder, or service A's source when one is
// given) in groups of four pictures and 0.2 s of sound, 512 kHz baseband; when the video ends, pictures and sound start again together. The
// station's name, the video's name as the song and the station's picture go in the data blocks, as KAAN stereo sends them. A segment is 1 s.
void KaalmTxController::produceTv(KaalmTxConfig c) {
    raiseThreadPriority();
    const auto quit = [this](const std::string& why) { fail(why); prodDone_ = true; prodAlive_ = false; cv_.notify_all(); };
    try {
        dect2::RationalResampler rs, down;
        const int prof = kaan::tvClamp(c.tvProfile);
        const double linkRate = rate_.load(), genFs = kaan::tvFs(prof);
        if ((!c.toWav && linkRate != genFs && !rs.configure(genFs, linkRate)) || !down.configure((double)kKaalAmRate, kaan::tvSoundFs(prof))) return quit("this sample rate cannot be made");
        std::shared_ptr<VideoSource> video = c.tvVideo;
        if (!video) {
            auto f = std::make_shared<VideoFile>();
            std::string e;
            if (!f->open(c.tvFile, e)) return quit(e);
            video = f;
        }
        std::unique_ptr<TrackDecoder> track;   // the video's own sound
        const auto openSound = [&] {
            track.reset();
            if (c.slot[0].source || c.tvFile.empty()) return;
            auto t = std::make_unique<TrackDecoder>();
            std::string e;
            if (t->open(c.tvFile, kKaalAmRate, e)) track = std::move(t);   // a video without sound sends silence
        };
        openSound();
        const bool portrait = c.tvShape == 2 || (c.tvShape == 0 && video->height() > video->width());
        const kaan::TvShape shape = portrait ? kaan::TvShape::Portrait : kaan::TvShape::Landscape;
        const int W = kaan::tvWidth(shape, prof), H = kaan::tvHeight(shape, prof);
        const size_t fsz = kaan::tvFrameBytes(shape, prof);
        const int soundPerGroup = kaan::tvSoundPerGroup(prof);
        const bool monoSound = kaan::tvSoundChannels(prof) == 1;
        kaan::TvModulator mod;
        mod.setProfile(prof);
        mod.setShape(shape);
        mod.setColour(c.tvColour);
        std::string title = c.tvFile.substr(c.tvFile.find_last_of("/\\") + 1);
        if (const size_t dot = title.find_last_of('.'); dot != std::string::npos && dot > 0) title.resize(dot);
        std::vector<uint8_t> frames(fsz * kaan::kTvGroup);
        const size_t pullFrames = (size_t)kKaalAmRate / 5;   // 0.2 s
        std::vector<float> pcm, lr(2 * (size_t)soundPerGroup);
        std::vector<dect2::cf32> pcmC(pullFrames), snd, sndQ, iq, resampled;
        KaanDataSender data;
        TvDataCutter cut;
        cut.setRoom(kaan::tvDataBytes(prof));
        uint64_t picKey = ~0ull;
        std::vector<uint8_t> pic;
        double vt = 0, elapsed = 0;   // where the video is; seconds made
        constexpr int kGroupsPerSegment = 5;
        constexpr float kScale = 0.2f;   // the modulator's output: RMS 1.1, peaks up to about 4.5 times that; 0.2 keeps them inside full scale
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            if (c.beforeSegment) c.beforeSegment(elapsed);
            const auto t0 = std::chrono::steady_clock::now();
            iq.clear();
            for (int g = 0; g < kGroupsPerSegment; g++) {
                bool ok = true;
                for (int k = 0; k < kaan::kTvGroup && ok; k++) ok = video->next(vt + k * 0.05, W, H, frames.data() + (size_t)k * fsz);
                if (!ok) {   // the end: from the start, the sound too
                    if (!video->rewind()) throw std::runtime_error("the video cannot be read again");
                    openSound();
                    sndQ.clear();
                    vt = 0;
                    for (int k = 0; k < kaan::kTvGroup; k++)
                        if (!video->next(k * 0.05, W, H, frames.data() + (size_t)k * fsz)) throw std::runtime_error("the video has no pictures");
                }
                vt += 0.2;
                while (sndQ.size() < (size_t)soundPerGroup) {
                    if (c.slot[0].source) pcm = pull(*c.slot[0].source, pullFrames, 2);
                    else {
                        pcm.assign(pullFrames * 2, 0.f);
                        if (track && track->read(pcm.data(), (int)pullFrames) < (int)pullFrames) track.reset();   // the sound ended first: silence until the pictures end
                    }
                    for (size_t i = 0; i < pullFrames; i++) pcmC[i] = dect2::cf32(pcm[2 * i], pcm[2 * i + 1]);
                    snd.clear();
                    down.process(pcmC.data(), pullFrames, snd);
                    sndQ.insert(sndQ.end(), snd.begin(), snd.end());
                }
                for (int i = 0; i < soundPerGroup; i++) {
                    const float l = sndQ[(size_t)i].real(), r = sndQ[(size_t)i].imag();
                    lr[2 * (size_t)i] = monoSound ? 0.5f * (l + r) : l;   // the mono profiles send one channel: both sides' mix
                    lr[2 * (size_t)i + 1] = monoSound ? lr[2 * (size_t)i] : r;
                }
                sndQ.erase(sndQ.begin(), sndQ.begin() + soundPerGroup);
                if (cut.waiting() < 2) {   // the station's name, the video's name, the station's picture (or the alert)
                    std::string name = c.slot[0].nameFn ? c.slot[0].nameFn() : c.slot[0].name, callsign = c.slot[0].callsign;
                    uint64_t key = 0;
                    std::vector<uint8_t> image;
                    {
                        std::lock_guard<std::mutex> l(mu_);
                        if (haveText_) { if (name.empty()) name = text_.name[0]; if (callsign.empty()) callsign = text_.callsign[0]; }
                        for (const auto& p : pics_) if (p.contentType == (uint8_t)kContentJpeg && p.owner == 0) { key = 0x10000ull | p.id; if (key != picKey) image = p.data; break; }
                        data.setAlert(alert_);
                    }
                    if (name.empty()) name = c.meta.stationName;
                    if (callsign.empty()) callsign = c.meta.callsign;
                    if (key != picKey) { picKey = key; pic = kaanPicture(image); }
                    std::string song = c.nowPlayingFn ? c.nowPlayingFn() : c.meta.nowPlaying;
                    if (song.empty()) song = title;
                    data.set(name, callsign, song, key, pic);
                    while (cut.waiting() < 4) cut.add(data.next());
                }
                const std::vector<uint8_t> blk = cut.next();
                mod.group(frames.data(), lr.data(), blk.data(), blk.size(), iq);
            }
            for (auto& x : iq) x *= kScale;
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const double sec = 0.2 * kGroupsPerSegment;
            cpu_ = cpu_.load() > 0 ? 0.7 * cpu_.load() + 0.3 * wall / sec : wall / sec;
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += sec;
            produced_ = elapsed;
            {
                std::lock_guard<std::mutex> l(mu_);
                queue_.push_back(std::move(seg));
            }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KAAN-TV sender stopped: ") + e.what());
    }
    for (auto& s : c.slot) if (s.source) s.source->endLive();
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KAVL (kavl_tx.h): a video file or the camera is encoded by ffmpeg as it is sent (Windows encodes a file first, the status says how far), and the IQ is
// pulled as it is made, in pieces of about 0.1 s live (0.25 s otherwise), and resampled to the link rate. A video that is not looped ends the run once
// everything was sent.
void KaalmTxController::produceKavl(KaalmTxConfig c) {
    raiseThreadPriority();
    const auto quit = [this](const std::string& why) { fail(why); prodDone_ = true; prodAlive_ = false; cv_.notify_all(); };
    try {
        KavlTx::Settings ks;
        ks.profile = c.kavlProfile;
        ks.source = c.kavlSource;
        ks.file = c.kavlFile;
        ks.camera = c.kavlCamera;
        ks.mic = c.kavlMic;
        ks.callsign = c.slot[0].callsign.empty() ? c.meta.callsign : c.slot[0].callsign;
        ks.station = c.slot[0].name.empty() ? c.meta.stationName : c.slot[0].name;
        ks.loop = c.kavlLoop;
        KavlTx tx(ks);
        const double genRate = tx.sampleRate();
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != genRate && !rs.configure(genRate, linkRate)) return quit("this sample rate cannot be made");
        const bool live = !tx.usesPrepare();
        if (live) setStatus("starting the encoder");
        else tx.prepare();
        while (!stopReq_ && tx.preparing()) {
            setStatus("encoding the video, " + std::to_string((int)std::lround(100.0 * tx.progress())) + " %");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        if (stopReq_) { tx.stop(); }
        else {
            if (!tx.ready() || !tx.start()) return quit(tx.message().empty() ? std::string("the video could not be encoded") : tx.message());
            const size_t piece = std::max<size_t>(1024, (size_t)(genRate * (live ? 0.1 : 0.25)));
            std::vector<kavl::cf> buf(piece);
            std::vector<dect2::cf32> iq, resampled;
            double elapsed = 0;
            while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
                {
                    std::unique_lock<std::mutex> l(mu_);
                    cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                    if (stopReq_) break;
                }
                iq.clear();
                int idle = 0;
                while (iq.size() < piece && !stopReq_) {
                    const size_t n = tx.read(buf.data(), std::min(buf.size(), piece - iq.size()));
                    if (n) { iq.insert(iq.end(), buf.begin(), buf.begin() + (long)n); idle = 0; }
                    else if (tx.finished()) break;
                    else { tx.wait(50); if (++idle > 1200) throw std::runtime_error("the encoder gave no more signal"); }
                }
                const bool last = iq.size() < piece && tx.finished();
                if (last && iq.empty() && elapsed == 0) { tx.stop(); return quit(tx.message().empty() ? std::string("the video could not be encoded") : tx.message()); }
                if (!iq.empty()) {
                    Segment seg;
                    if (c.toWav) {
                        seg.real.resize(2 * iq.size());
                        for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
                    } else {
                        if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                        else seg.iq.swap(iq);
                        for (auto& x : seg.iq) {
                            x *= c.level;
                            x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                        }
                    }
                    elapsed += (double)(c.toWav ? seg.real.size() / 2 : piece) / (c.toWav ? genRate : genRate);
                    produced_ = elapsed;
                    { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
                    cv_.notify_all();
                }
                if (last) break;
            }
            tx.stop();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KAVL sender stopped: ") + e.what());
    }
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KAHY-TV (kahy_tx.h): a video file (or a test picture) is encoded as it is sent, one KAHY frame every 0.2 s; the IQ is made at 512 kS/s and
// resampled to the link rate like KAAN-TV's. A video that is not looped ends the run once everything was sent.
void KaalmTxController::produceKahy(KaalmTxConfig c) {
    raiseThreadPriority();
    const auto quit = [this](const std::string& why) { fail(why); prodDone_ = true; prodAlive_ = false; cv_.notify_all(); };
#ifndef KAAL_HAVE_KAHY
    (void)c;
    return quit("KAHY-TV is not in this build yet");
#else
    try {
        KahyTx::Settings ks;
        ks.file = c.kahyFile;
        ks.loop = c.kahyLoop;
        ks.prepareFirst = c.kahyPrepareFirst;
        KahyTx tx(ks);
        const double genRate = KahyTx::kRate;
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != genRate && !rs.configure(genRate, linkRate)) return quit("this sample rate cannot be made");
        setStatus(c.kahyPrepareFirst ? "Preparing the video: 0 %" : "Starting the video");
        std::atomic<bool> started{false}, startOk{false};
        std::thread starter([&] { startOk = tx.start(); started = true; });
        while (!started) { setStatus(tx.message()); if (stopReq_) break; std::this_thread::sleep_for(std::chrono::milliseconds(200)); }
        starter.join();
        if (stopReq_) return quit("stopped");
        if (!startOk) return quit(tx.message().empty() ? std::string("the video could not be encoded") : tx.message());
        setStatus("sending");
        const size_t piece = (size_t)(genRate * 0.1);
        std::vector<std::complex<float>> buf(piece);
        std::vector<dect2::cf32> iq, resampled;
        double elapsed = 0;
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            iq.clear();
            int idle = 0;
            while (iq.size() < piece && !stopReq_) {
                const size_t n = tx.read(buf.data(), std::min(buf.size(), piece - iq.size()));
                if (n) { iq.insert(iq.end(), buf.begin(), buf.begin() + (long)n); idle = 0; }
                else if (tx.finished()) break;
                else { std::this_thread::sleep_for(std::chrono::milliseconds(20)); if (++idle > 1500) throw std::runtime_error("the encoder gave no more signal"); }
            }
            const bool last = iq.size() < piece && tx.finished();
            if (last && iq.empty() && elapsed == 0) { tx.stop(); return quit(tx.message().empty() ? std::string("the video could not be encoded") : tx.message()); }
            if (!iq.empty()) {
                Segment seg;
                if (c.toWav) {
                    seg.real.resize(2 * iq.size());
                    for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
                } else {
                    if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                    else seg.iq.swap(iq);
                    for (auto& x : seg.iq) {
                        x *= c.level;
                        x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                    }
                }
                elapsed += (double)(c.toWav ? seg.real.size() / 2 : piece) / genRate;
                produced_ = elapsed;
                { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
                cv_.notify_all();
            }
            if (last) break;
        }
        tx.stop();
    } catch (const std::exception& e) {
        fail(std::string("the KAHY-TV sender stopped: ") + e.what());
    }
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
#endif
}

// KACW: the message as Morse, Ear or Machine (dect2/kacw/kacw.h) at 48 kHz, again and again (or once). A changed message is taken from the next round.
void KaalmTxController::produceKacw(KaalmTxConfig c) {
    raiseThreadPriority();
    namespace kc = dect2::kacw;
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != kc::kFs && !rs.configure(kc::kFs, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        const size_t frames = (size_t)kc::kFs;
        const size_t gap = (size_t)(2.0 * kc::kFs);   // silence between rounds
        const double wpm = std::max(5, std::min(40, c.kacwWpm));
        const double pitch = std::max(300, std::min(2400, c.kacwPitch));
        std::vector<dect2::cf32> air, iq, resampled;
        size_t at = 0;
        bool once = false, last = false;
        double elapsed = 0;
        while (!stopReq_ && !last && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            iq.clear();
            while (iq.size() < frames) {
                if (at >= air.size()) {
                    if (once && !c.kacwRepeat) { iq.resize(frames); last = true; break; }
                    std::string text;
                    { std::lock_guard<std::mutex> l(mu_); text = hfText_; }
                    text = kc::cleanText(text);
                    const std::string call = kc::cleanText(c.slot[0].callsign);
                    if (c.kacwMode == 2) air = kc::modulateMachine(call.empty() ? "KAAL" : call, text, kc::MachineParams{wpm, 3, pitch});
                    else if (c.kacwMode == 1) air = kc::modulateEar(text, kc::EarParams{{wpm, 0}, pitch, pitch + 200});
                    else air = kc::modulateMorse(text, kc::MorseParams{{wpm, 0}, pitch});
                    for (auto& x : air) x *= 0.9f;
                    air.resize(air.size() + gap);
                    at = 0;
                    once = true;
                }
                const size_t n = std::min(frames - iq.size(), air.size() - at);
                iq.insert(iq.end(), air.begin() + (long)at, air.begin() + (long)(at + n));
                at += n;
            }
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += 1.0;
            produced_ = elapsed;
            { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KACW encoder stopped: ") + e.what());
    }
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KAAN-Voice (kaan/voice.h): service A's sound, or the microphone while Hold to talk is pressed, as a 2.7 kHz voice channel at 48 kHz (analytic, USB).
// Pieces of 0.25 s. The sound is mono (L+R)/2; the sender sends its own silence frames while nothing is pushed.
void KaalmTxController::produceKaanVoice(KaalmTxConfig c) {
    raiseThreadPriority();
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != 48000.0 && !rs.configure(48000.0, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        kaan::VoiceTx tx;
        const size_t frames = 12000;   // 0.25 s
        const double want = (double)frames / 48000.0;
        std::shared_ptr<IAudioSource> mic = c.voiceMic ? c.mic : nullptr;
        std::shared_ptr<IAudioSource> src = c.voiceMic ? nullptr : c.slot[0].source;
        if (mic) { mic->setLowLatency(true); mic->beginLive(); }
        if (src && src->isLive()) src->beginLive();
        std::vector<float> mono(frames);
        std::vector<std::complex<float>> air(frames);
        std::vector<dect2::cf32> iq, resampled;
        float held = 0;
        double elapsed = 0;
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            if (mic) {   // the next 0.25 s of the microphone; a device that stopped delivering is given 2 s extra, then silence goes out
                const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(want + 2);
                while (!stopReq_ && mic->readySeconds() < want && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                if (stopReq_) break;
            }
            if (c.beforeSegment) c.beforeSegment(elapsed);
            const auto t0 = std::chrono::steady_clock::now();
            std::fill(mono.begin(), mono.end(), 0.f);
            bool talk = true;
            if (mic) {
                const std::vector<float> v = pull(*mic, frames, 1);   // read every step: the meter moves and an over starts with fresh sound
                talk = talking_.load();
                float pk = 0;
                for (float x : v) pk = std::max(pk, std::fabs(x));
                held = std::max(pk, held * 0.8f);
                liteMic_ = held;
                if (talk) std::copy(v.begin(), v.begin() + (long)std::min(v.size(), frames), mono.begin());
                liteState_ = talk ? 1 : 0;
            } else if (src) {
                const std::vector<float> st = pull(*src, frames, 2);
                for (size_t i = 0; i < frames && 2 * i + 1 < st.size(); i++) mono[i] = 0.5f * (st[2 * i] + st[2 * i + 1]);
            }
            if (talk) tx.push(mono.data(), frames);
            tx.pullBaseband(air.data(), frames);
            iq.assign(air.begin(), air.end());
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / want;
            cpu_ = cpu_.load() > 0 ? 0.9 * cpu_.load() + 0.1 * wall : wall;
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += want;
            produced_ = elapsed;
            { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KAAN-Voice sender stopped: ") + e.what());
    }
    if (c.mic && c.voiceMic) { c.mic->endLive(); c.mic->setLowLatency(false); }
    if (c.slot[0].source) c.slot[0].source->endLive();
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KAAL-HF: the message and the file as an endless run of bursts (dect2/kaalhf/carousel.h), 300 to 3000 Hz above the carrier as USB, no sound.
// A burst is made at once and goes out in pieces of a second; a changed message or file is taken from the next burst on.
// KAMS: the queued messages, one burst each (callsign in front), silence between and while there is nothing to send. Pieces of a second.
void KaalmTxController::produceKams(KaalmTxConfig c) {
    raiseThreadPriority();
    namespace nr = dect2::narrow;
    kamsOn_ = true;
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != nr::kFsAir && !rs.configure(nr::kFsAir, linkRate)) {
            fail("this sample rate cannot be made");
            kamsOn_ = false; prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        const nr::Profile prof = (nr::Profile)std::max(0, std::min(2, c.kamsProfile));
        constexpr size_t kGap = (size_t)(0.5 * nr::kFsAir);   // silence after a burst
        const size_t frames = (size_t)nr::kFsAir;
        std::vector<dect2::cf32> air, iq, resampled;
        size_t at = 0, phase = 0;   // phase: samples sent in all, for the offset's carrier
        double elapsed = 0;
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            iq.clear();
            while (iq.size() < frames) {
                if (at >= air.size()) {
                    std::string text;
                    { std::lock_guard<std::mutex> l(mu_); if (!kamsQ_.empty()) { text = kamsQ_.front(); kamsQ_.pop_front(); } }
                    at = 0;
                    if (text.empty()) { air.assign(frames - iq.size() > 0 ? frames - iq.size() : frames, dect2::cf32(0, 0)); }
                    else {
                        air = nr::modulateText(prof, kamsWire(c.kamsCall, text));
                        float pk = 1e-6f;
                        for (const auto& x : air) pk = std::max(pk, std::abs(x));
                        for (auto& x : air) x *= 0.9f / pk;
                        air.resize(air.size() + kGap);
                        std::lock_guard<std::mutex> l(mu_);
                        kamsSent_.push_back({(double)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count() / 1000.0, c.kamsCall, text, c.kamsProfile, c.kamsOffsetHz});
                    }
                }
                const size_t n = std::min(frames - iq.size(), air.size() - at);
                iq.insert(iq.end(), air.begin() + (long)at, air.begin() + (long)(at + n));
                at += n;
            }
            if (c.kamsOffsetHz != 0) {
                for (size_t i = 0; i < iq.size(); i++) {
                    const double ph = 2 * 3.14159265358979 * std::fmod(c.kamsOffsetHz * (double)(phase + i) / nr::kFsAir, 1.0);
                    iq[i] *= dect2::cf32((float)std::cos(ph), (float)std::sin(ph));
                }
            }
            phase += iq.size();
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += 1.0;
            produced_ = elapsed;
            { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KAMS encoder stopped: ") + e.what());
    }
    kamsOn_ = false;
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

void KaalmTxController::produceHf(KaalmTxConfig c) {
    raiseThreadPriority();
    namespace hf = dect2::kaalhf;
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != hf::kFsAir && !rs.configure(hf::kFsAir, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        const hf::Speed speed = (hf::Speed)std::max(0, std::min(3, c.hfSpeed));
        const hf::KaalHfModulator mod(speed);
        hf::Carousel car;
        const size_t frames = (size_t)hf::kFsAir;
        constexpr size_t kGap = (size_t)(0.4 * hf::kFsAir);   // silence between bursts
        std::vector<dect2::cf32> air, iq, resampled;
        size_t at = 0;
        double elapsed = 0;
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            const auto t0 = std::chrono::steady_clock::now();
            iq.clear();
            while (iq.size() < frames) {
                if (at >= air.size()) {
                    std::vector<hf::Item> items;
                    {
                        std::lock_guard<std::mutex> l(mu_);
                        hf::Item it;
                        it.callsign = haveText_ ? text_.callsign[0] : c.slot[0].callsign;
                        it.station = haveText_ ? text_.name[0] : c.slot[0].name;
                        if (!hfText_.empty()) { it.data.assign(hfText_.begin(), hfText_.end()); items.push_back(it); }
                        if (!file_.data.empty()) { it.type = hf::Item::Type::File; it.name = file_.title; it.data = file_.data; items.push_back(it); }
                    }
                    car.set(items);
                    at = 0;
                    if (car.empty()) air.assign(frames, dect2::cf32(0, 0));   // all taken away while sending: silence until there is something
                    else {
                        air = mod.modulate(car.burst(speed, hf::burstFrames(speed)));
                        float pk = 1e-6f;
                        for (const auto& x : air) pk = std::max(pk, std::abs(x));
                        for (auto& x : air) x *= 0.98f / pk;
                        air.resize(air.size() + kGap);
                        double r = 1e9;
                        for (size_t i = 0; i < items.size(); i++) if (car.symbols(i)) r = std::min(r, (double)car.sent(i) / (double)car.symbols(i));
                        hfRounds_ = r;
                    }
                }
                const size_t n = std::min(frames - iq.size(), air.size() - at);
                iq.insert(iq.end(), air.begin() + (long)at, air.begin() + (long)(at + n));
                at += n;
            }
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            cpu_ = cpu_.load() > 0 ? 0.7 * cpu_.load() + 0.3 * wall : wall;
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += 1.0;
            produced_ = elapsed;
            { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KAAL-HF encoder stopped: ") + e.what());
    }
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KAPS: one position beacon (dect2/narrow/kaps.h) every kapsIntervalSec, the first at once, silence between. The sound of a beacon goes out in pieces of a second.
void KaalmTxController::produceKaps(KaalmTxConfig c) {
    raiseThreadPriority();
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        constexpr double kFs = dect2::narrow::kFsAir;
        if (!c.toWav && linkRate != kFs && !rs.configure(kFs, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        const auto prof = c.kapsProfile == 0 ? dect2::narrow::Profile::Ultra : dect2::narrow::Profile::Balanced;
        std::vector<dect2::cf32> burst = dect2::kaps::modulate(prof, c.kapsBeacon, c.kapsChannel);
        float pk = 1e-6f;
        for (const auto& x : burst) pk = std::max(pk, std::abs(x));
        for (auto& x : burst) x *= 0.98f / pk;
        const size_t every = (size_t)(std::max(5.0, c.kapsIntervalSec) * kFs), frames = (size_t)kFs;
        size_t at = 0, sent = 0;   // sample in the cycle
        double elapsed = 0;
        std::vector<dect2::cf32> iq, resampled;
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            iq.assign(frames, dect2::cf32(0, 0));
            for (size_t i = 0; i < frames; i++, at++) {
                if (at >= every) { at = 0; sent++; }
                if (at < burst.size()) iq[i] = burst[at];
            }
            hfRounds_ = (double)sent + (at >= burst.size() ? 1 : 0);
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += 1.0;
            produced_ = elapsed;
            { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KAPS encoder stopped: ") + e.what());
    }
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KASA: bursts of telemetry and picture chunks (dect2/kasa/kasa.h) one after the other, 0.1 s apart, centred on the carrier; no sound.
// A changed callsign, value or picture is taken from the next burst on.
void KaalmTxController::produceKasa(KaalmTxConfig c) {
    raiseThreadPriority();
    namespace ks = dect2::kasa;
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != 48000.0 && !rs.configure(48000.0, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        ks::Sender tx(c.kasaSpeed ? ks::Profile::Fast : ks::Profile::Balanced);
        const size_t frames = 48000;
        constexpr size_t kGap = 4800;
        std::vector<dect2::cf32> air, iq, resampled;
        size_t at = 0;
        double elapsed = 0;
        uint64_t seenRev = 0, seenPic = 0;
        bool first = true;
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            const auto t0 = std::chrono::steady_clock::now();
            iq.clear();
            while (iq.size() < frames) {
                if (at >= air.size()) {
                    KasaSend d;
                    uint64_t rev, pic;
                    { std::lock_guard<std::mutex> l(mu_); d = kasa_; rev = kasaRev_; pic = kasaPicRev_; }
                    if (first || rev != seenRev) {
                        tx.setCallsign(d.callsign.empty() ? c.slot[0].callsign : d.callsign);
                        tx.clearChannels();
                        int id = 16;
                        for (const auto& v : d.values) { tx.setChannel(id, v.second); tx.setLabel(id, v.first); id++; }
                        seenRev = rev;
                    }
                    if (first || pic != seenPic) {
                        if (d.rgb.empty()) tx.clearPicture();
                        else { ks::PictureParams pp; pp.w8 = d.w8; pp.h8 = d.h8; tx.setPicture(d.rgb.data(), pp); }
                        seenPic = pic;
                    }
                    first = false;
                    air = tx.nextBurst();
                    float pk = 1e-6f;
                    for (const auto& x : air) pk = std::max(pk, std::abs(x));
                    for (auto& x : air) x *= 0.98f / pk;
                    air.resize(air.size() + kGap);
                    at = 0;
                }
                const size_t n = std::min(frames - iq.size(), air.size() - at);
                iq.insert(iq.end(), air.begin() + (long)at, air.begin() + (long)(at + n));
                at += n;
            }
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            cpu_ = cpu_.load() > 0 ? 0.7 * cpu_.load() + 0.3 * wall : wall;
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += 1.0;
            produced_ = elapsed;
            { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KASA sender stopped: ") + e.what());
    }
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KASI: a picture as OFDM in one SSB voice channel (kaan/kasi.h, closed library): one send per round, again and again (or once). The audio is
// made analytic (upper sideband) and cut into one-second pieces like the other single-channel kinds.
void KaalmTxController::produceKasi(KaalmTxConfig c) {
    raiseThreadPriority();
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        const kasi::Mode mode = kasi::variantMode(kasi::kModes[std::max(0, std::min(kasi::kSizes - 1, c.kasiSize))], std::max(0, std::min(2, c.kasiQuality)), std::max(0, std::min(2, c.kasiReach)));
        const double genRate = (double)kasi::sampleRate(mode);   // 48 kHz audio for 2k to 16k, 96 kHz for 32k, 192 kHz for 48k (the wide sizes are for an SDR or SimTX link)
        if (!c.toWav && linkRate != genRate && !rs.configure(genRate, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        Bitmap src; std::string err;
        if (!loadImage(c.kasiFile, src, err)) { fail("the picture: " + err); prodDone_ = true; prodAlive_ = false; cv_.notify_all(); return; }
        kasi::Image img; img.w = src.w; img.h = src.h; img.rgb.resize((size_t)src.w * src.h * 3);
        for (size_t i = 0; i < (size_t)src.w * src.h; i++) for (int k = 0; k < 3; k++) img.rgb[i * 3 + (size_t)k] = src.px[i * 4 + (size_t)k];
        std::string call = c.slot[0].callsign.substr(0, 12);
        const std::vector<float> audio = kasi::encode(kasi::fitImage(img, mode.pixels), mode, call.empty() ? "KAAL" : call);
        const std::vector<kasi::cd> an = kasi::analytic(audio, mode.scale);
        std::vector<dect2::cf32> air(an.size());
        float pk = 1e-6f;
        for (size_t i = 0; i < an.size(); i++) { air[i] = dect2::cf32((float)an[i].real(), (float)an[i].imag()); pk = std::max(pk, std::abs(air[i])); }
        for (auto& x : air) x *= 0.9f / pk;
        air.resize(air.size() + (size_t)(3 * genRate));   // a pause between sends
        const size_t frames = (size_t)genRate;
        std::vector<dect2::cf32> iq, resampled;
        size_t at = 0;
        bool last = false;
        double elapsed = 0;
        while (!stopReq_ && !last && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            iq.clear();
            while (iq.size() < frames) {
                if (at >= air.size()) {
                    if (!c.kasiRepeat) { iq.resize(frames); last = true; break; }   // once: the picture was sent whole
                    at = 0;
                }
                const size_t n = std::min(frames - iq.size(), air.size() - at);
                iq.insert(iq.end(), air.begin() + (long)at, air.begin() + (long)(at + n));
                at += n;
            }
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += 1.0;
            produced_ = elapsed;
            { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KASI encoder stopped: ") + e.what());
    }
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

void KaalmTxController::setLiteText(const std::string& t) { std::lock_guard<std::mutex> l(mu_); liteText_ = t; liteTextNew_ = true; }
void KaalmTxController::sendLiteText(const std::string& t) { std::lock_guard<std::mutex> l(mu_); liteSend_ = t; liteSendNew_ = true; }

// KAAL-Lite: push to talk (lite_tx.h). Not talking: zero samples, the link stays up. Talking: the microphone (c.mic) goes out as voice, 300 to 2700 Hz
// above the carrier as USB. Low delay: 20 ms steps. Each step waits for 20 ms of microphone (a live input), so the first sample of the over leaves
// within one step of the key going down. The queue to the link holds 3 steps (the link takes 2 before it starts); the sender is paced by the link:
// when the microphone runs ahead by more than 100 ms (a sound card a little fast, or the link stalled) 20 ms of microphone are dropped, and when it
// is short while the link is about to run dry its missing part is silence: the air is never empty in the middle of an over.
// KAAL-Lite, the Fading HF speed: the old sender (lite_hf_tx.h), 1 s steps; the voice goes out in blocks of 2.16 s, so it is heard about 2.7 s later.
void KaalmTxController::produceLiteHf(KaalmTxConfig c) {
    raiseThreadPriority();
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != 48000.0 && !rs.configure(48000.0, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        LiteHfTx lite;
        std::vector<dect2::cf32> iq, resampled;
        double elapsed = 0;
        const size_t frames = 48000;
        std::shared_ptr<IAudioSource> mic = c.mic;
        const bool live = mic && mic->isLive();
        if (mic) mic->beginLive();
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            if (live) {   // a live input: wait for a second of sound (a device that stopped delivering is given 2 s extra, then silence goes out)
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!stopReq_ && mic->readySeconds() < 1.0 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                if (stopReq_) break;
            }
            if (c.beforeSegment) c.beforeSegment(elapsed);
            const auto t0 = std::chrono::steady_clock::now();
            std::string text, send, call; bool newText = false, newSend = false;
            {
                std::lock_guard<std::mutex> l(mu_);
                call = haveText_ ? text_.callsign[0] : c.slot[0].callsign;
                newText = liteTextNew_; text = liteText_; liteTextNew_ = false;
                newSend = liteSendNew_; send = liteSend_; liteSendNew_ = false;
            }
            lite.setCallsign(call);
            if (newText) lite.setText(text);
            if (newSend) lite.sendText(send);
            const bool talk = talking_.load() && mic;
            lite.setPtt(talk);
            std::vector<float> voice;
            if (mic) voice = pull(*mic, frames, 1);   // read every step: the meter moves and the next over starts with fresh sound
            const std::vector<dect2::narrow::cf> air = lite.step(frames, talk ? voice.data() : nullptr);
            liteMic_ = lite.micLevel();
            liteState_ = talk ? 1 : lite.inOver() ? 2 : 0;
            iq.assign(air.begin(), air.end());
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            cpu_ = cpu_.load() > 0 ? 0.7 * cpu_.load() + 0.3 * wall : wall;
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += 1.0;
            produced_ = elapsed;
            { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KAAL-Lite sender stopped: ") + e.what());
    }
    if (c.mic) c.mic->endLive();
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

void KaalmTxController::produceLite(KaalmTxConfig c) {
    if (c.liteHf) { produceLiteHf(c); return; }   // the Fading HF speed has its own sender and 1 s steps
    raiseThreadPriority();
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != 48000.0 && !rs.configure(48000.0, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        LiteTx lite(c.liteFar);
        std::vector<dect2::cf32> iq, resampled;
        double elapsed = 0;
        const size_t frames = 960;   // 20 ms
        const double want = (double)frames / 48000.0, dt = want;
        std::shared_ptr<IAudioSource> mic = c.mic;
        const bool live = mic && mic->isLive();
        if (mic) mic->setLowLatency(true);
        if (mic) mic->beginLive();   // a live input buffers nothing until the broadcast starts it
        float held = 0;
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 3; });
                if (stopReq_) break;
            }
            if (live) {   // the next 20 ms of the microphone; a link that is about to run dry gets silence instead of a wait
                while (!stopReq_ && mic->readySeconds() < want) {
                    if (onAir_.load()) { std::lock_guard<std::mutex> l(mu_); if (queue_.empty()) break; }
                    std::this_thread::sleep_for(std::chrono::microseconds(500));
                }
                if (stopReq_) break;
                if (mic->readySeconds() > want + 0.1) pull(*mic, frames, 1);   // ahead of the link: the oldest 20 ms are dropped
            }
            if (c.beforeSegment) c.beforeSegment(elapsed);
            const auto t0 = std::chrono::steady_clock::now();
            std::string text, send, call; bool newText = false, newSend = false;
            {
                std::lock_guard<std::mutex> l(mu_);
                call = haveText_ ? text_.callsign[0] : c.slot[0].callsign;
                newText = liteTextNew_; text = liteText_; liteTextNew_ = false;
                newSend = liteSendNew_; send = liteSend_; liteSendNew_ = false;
            }
            lite.setCallsign(call);
            if (newText) lite.setText(text);
            if (newSend) lite.sendText(send);
            const bool talk = talking_.load() && mic;
            lite.setPtt(talk);
            std::vector<float> voice;
            if (mic) voice = pull(*mic, frames, 1);   // read every step, talking or not: the meter moves and the next over starts with fresh sound
            float pk = 0;
            for (float v : voice) pk = std::max(pk, std::fabs(v));
            const std::vector<dect2::narrow::cf> air = lite.step(frames, talk ? voice.data() : nullptr);
            held = std::max(pk, held * 0.9f);   // a step is 20 ms: the meter holds the peak a little
            liteMic_ = held;
            liteState_ = talk ? 1 : lite.inOver() ? 2 : 0;
            iq.assign(air.begin(), air.end());
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / dt;
            cpu_ = cpu_.load() > 0 ? 0.98 * cpu_.load() + 0.02 * wall : wall;
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            elapsed += dt;
            produced_ = elapsed;
            { std::lock_guard<std::mutex> l(mu_); queue_.push_back(std::move(seg)); }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the KAAL-Lite sender stopped: ") + e.what());
    }
    if (c.mic) { c.mic->endLive(); c.mic->setLowLatency(false); }
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

// KAAL-FM: service A as FM stereo with RDS, and services C and D (slots 1 and 2) as two KAAL-M stations of kKaalFmSideProfile beside it, each made
// by its own generator in whole superframes; a block's baseband waits in a buffer until A's piece takes it. The sender is the same as KAAL-M's.
void KaalmTxController::produceFm(KaalmTxConfig c) {
    raiseThreadPriority();
    try {
        dect2::RationalResampler rs;
        const double linkRate = rate_.load();
        if (!c.toWav && linkRate != (double)kKaalFmRate && !rs.configure((double)kKaalFmRate, linkRate)) {
            fail("this sample rate cannot be made");
            prodDone_ = true; prodAlive_ = false; cv_.notify_all();
            return;
        }
        const auto sidePid = (dect2::kaalm::ProfileId)kKaalFmSideProfile;
        const auto& sp = kaalmSignal(sidePid, false, 0);   // the new signal's own row: it carries the new KAVA sound
        const int sideKava = newSoundKbps(sp, kKaalFmSideKbps);   // 16 kbit/s KAVA music for services 2 and 3; 0: the old sound
        std::unique_ptr<Music4Feed> feed[3];
        const unsigned sideFlag[3] = {0, kKaalFmSideC, kKaalFmSideD};
        unsigned sides = 0;
        for (int i = 1; i < 3; i++) if (c.slot[i].source) sides |= sideFlag[i];
        KaalFmModulator mod(50, sides);
        std::vector<IAudioSource*> lives;
        for (int i = 0; i < 3; i++) if (c.slot[i].source && c.slot[i].source->isLive()) lives.push_back(c.slot[i].source.get());
        if (c.mic) lives.push_back(c.mic.get());
        const bool liveSrc = !lives.empty();
        for (int i = 0; i < 8; i++) { artSong_[i].clear(); std::lock_guard<std::mutex> l(mu_); art_[i] = words_[i] = thumbs_[i] = dect2::kaalm::Picture(); thumbKey_[i].clear(); }
        const size_t sfFrames = (size_t)std::llround(sp.superframeSeconds() * 48000);
        const size_t liveSfs = (size_t)std::max(1L, std::lround(kKaalmLiveSegmentSeconds / sp.superframeSeconds()));
        const size_t frames = sfFrames * (liveSrc ? liveSfs : (size_t)std::max(1, c.segmentSuperframes));
        for (IAudioSource* a : lives) a->beginLive();
        std::vector<BroadcastSound> sound(3);
        std::vector<TalkOver> talk(3);
        std::vector<dect2::cf32> side[3], iq, resampled;   // side[1], side[2]: C's and D's baseband not sent yet
        uint64_t sideSf[3] = {startSf_.load(), startSf_.load(), startSf_.load()};   // each block's own carousel position
        bool leadIn = liveSrc;
        double elapsed = 0;
        const uint32_t utc0 = (uint32_t)std::time(nullptr);
        while (!stopReq_ && (c.seconds <= 0 || elapsed < c.seconds)) {
            {
                std::unique_lock<std::mutex> l(mu_);
                cv_.wait(l, [&] { return stopReq_.load() || queue_.size() < 2; });
                if (stopReq_) break;
            }
            if (liveSrc && !leadIn) {   // wait for the audio; a device that stopped delivering is given 2 s extra, then silence goes out
                const double want = (double)frames / 48000 + 0.15;
                const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(want + 2);
                const auto waiting = [&] { for (IAudioSource* a : lives) if (a->readySeconds() < want) return true; return false; };
                while (!stopReq_ && waiting() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(10));
                if (stopReq_) break;
            }
            if (c.beforeSegment) c.beforeSegment(elapsed);
            {
                std::lock_guard<std::mutex> l(mu_);
                if (haveText_) {
                    for (int i = 0; i < 3; i++) { c.slot[i].name = text_.name[i]; c.slot[i].callsign = text_.callsign[i]; }
                    c.meta = text_.meta;
                }
            }
            std::vector<float> voice;
            if (c.mic && !leadIn) voice = pull(*c.mic, frames, 2);
            std::vector<float> pcm[3];
            for (int i = 0; i < 3; i++) {
                if (!c.slot[i].source) continue;
                pcm[i] = leadIn && c.slot[i].source->isLive() ? std::vector<float>(frames * 2, 0.f) : pull(*c.slot[i].source, frames, 2);
                if (i > 0 && sound_) sound[(size_t)i].process(pcm[i].data(), frames, 2);   // A has the FM modulator's own broadcast processing
                if (voice.size() >= frames * 2) talk[(size_t)i].mix(pcm[i].data(), voice.data(), frames, 2, talking_);
                if (c.slot[i].songFn) followSong(i, c.slot[i].songFn(), c.slot[i].songNumberFn ? c.slot[i].songNumberFn() : 0);
            }
            {   // A's station text goes out as RDS: the name as PS, the now playing text as RadioText, the clock as 4A
                KaalFmText t;
                t.ps = c.slot[0].nameFn ? c.slot[0].nameFn() : c.slot[0].name;
                if (t.ps.empty()) t.ps = c.meta.stationName;
                t.radioText = c.slot[0].nowPlayingFn ? c.slot[0].nowPlayingFn() : c.nowPlayingFn ? c.nowPlayingFn() : c.meta.nowPlaying;
                mod.setText(t);
            }
            const auto t0 = std::chrono::steady_clock::now();
            if (sideKava)   // both services' encoders work side by side
                for (int i = 1; i < 3; i++) {
                    if (!c.slot[i].source) continue;
                    if (!feed[i]) feed[i] = std::make_unique<Music4Feed>(sideKava, raiseThreadPriority, c.beforeMusicPacket, false);
                    feed[i]->push(pcm[i]);
                }
            for (int i = 1; i < 3; i++) {
                if (!c.slot[i].source) continue;
                dect2::kaalm::Generator g;   // no imprint: KAAL-FM's blocks carry no letters
                if (sp.level != dect2::kaalm::ProtectionLevel::Standard) g.setProfile(sidePid, sp.level); else g.setProfile(sidePid, sp.family);
                if (!sideKava) g.setSimpleCodec(true);   // old sound: 16x less encoding for 0.6 dB
                dect2::kaalm::SlotInput in;
                in.channels = 2;
                in.kbps = sideKava;
                in.callsign = c.slot[i].callsign;
                in.name = c.slot[i].nameFn ? c.slot[i].nameFn() : c.slot[i].name;
                in.pcm = pcm[i];
                if (sideKava) {
                    std::vector<uint8_t> unusedBackup;
                    int missed = 0;
                    for (size_t n = frames / dect2::kaalm::kMusic4Frames; n > 0 && !stopReq_; n--)
                        if (feed[i]->take(in.music4, unusedBackup, [&] { return false; }, [&] { return stopReq_.load(); }) == Music4Feed::Take::Silence) missed++;
                    if (stopReq_) break;
                    if (missed) musicGivenUp_ += (uint64_t)missed;
                }
                g.setSlot(0, in);
                dect2::kaalm::StationMetadata m = c.meta;
                m.stationName = in.name.empty() ? c.slot[i].name : in.name;
                m.callsign = c.slot[i].callsign;
                m.nowPlaying = c.slot[i].nowPlayingFn ? c.slot[i].nowPlayingFn() : std::string();
                m.serviceBio = c.slot[i].serviceBioFn ? c.slot[i].serviceBioFn() : std::string();
                m.theme = c.slot[i].themeFn ? c.slot[i].themeFn() : dect2::kaalm::ServiceTheme::None;
                g.setMetadata(m);
                g.setSlotMetadata(0, m);
                if (c.sendGuide && c.slot[i].guideFn) {
                    const dect2::kaalm::GuideSchedule gs = c.slot[i].guideFn();
                    followUpcoming(i, gs);
                    if (!gs.tracks.empty()) g.setSlotGuide(0, gs);
                }
                g.setCarouselPosition(sideSf[i]);
                g.setUtcStart(utc0);
                sideSf[i] += (uint64_t)g.superframes();
                { std::lock_guard<std::mutex> l(mu_); g.setPictures(serviceCarousel(i)); }
                const std::vector<dect2::cf32> bb = g.renderBaseband();
                side[i].insert(side[i].end(), bb.begin(), bb.end());
                if (side[i].size() < frames) side[i].resize(frames);
            }
            iq.clear();
            mod.process(pcm[0].data(), frames, iq, c.slot[1].source ? side[1].data() : nullptr, c.slot[2].source ? side[2].data() : nullptr);
            for (int i = 1; i < 3; i++) if (side[i].size() >= frames) side[i].erase(side[i].begin(), side[i].begin() + (long)frames);
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const double sec = (double)frames / 48000;
            cpu_ = cpu_.load() > 0 ? 0.7 * cpu_.load() + 0.3 * wall / sec : wall / sec;
            Segment seg;
            if (c.toWav) {
                seg.real.resize(2 * iq.size());
                for (size_t i = 0; i < iq.size(); i++) { seg.real[2 * i] = iq[i].real(); seg.real[2 * i + 1] = iq[i].imag(); }
            } else {
                if (!rs.passthrough()) { resampled.clear(); rs.process(iq.data(), iq.size(), resampled); seg.iq.swap(resampled); }
                else seg.iq.swap(iq);
                for (auto& x : seg.iq) {
                    x *= c.level;
                    x = dect2::cf32(std::max(-1.f, std::min(1.f, x.real())), std::max(-1.f, std::min(1.f, x.imag())));
                }
            }
            leadIn = false;
            elapsed += sec;
            produced_ = elapsed;
            carouselSf_ = sideSf[1] > sideSf[2] ? sideSf[1] : sideSf[2];
            {
                std::lock_guard<std::mutex> l(mu_);
                queue_.push_back(std::move(seg));
            }
            cv_.notify_all();
        }
    } catch (const std::exception& e) {
        fail(std::string("the FM encoder stopped: ") + e.what());
    }
    for (auto& s : c.slot) if (s.source) s.source->endLive();
    prodDone_ = true;
    prodAlive_ = false;
    cv_.notify_all();
}

void KaalmTxController::consume(KaalmTxConfig c) {
    raiseThreadPriority();
    std::unique_ptr<dect2::TxSink> sink;
    WavWriter wav;
    std::string err;
    const double rate = rate_.load();
    const bool analog = c.kind != TxKind::KaalM;
    const double genRate = c.kind == TxKind::Kasi ? (double)kasi::sampleRate(kasi::kModes[std::max(0, std::min(kasi::kSizes - 1, c.kasiSize))]) : c.kind == TxKind::Kavl ? kavl::kSps * kavl::videoProfile(c.kavlProfile).symRate : c.kind == TxKind::Kahy ? 512000.0 : c.kind == TxKind::KaanTv ? kaan::tvFs(c.tvProfile) : c.kind == TxKind::KaalFm ? (double)kKaalFmRate : analog ? (double)kKaalAmRate : (double)kaalmSignal(c.profile, c.oldSignal, c.protection).sampleRate;
    const int wavCh = analog ? 2 : 1;   // KAAL-AM, USB and KAAL-FM: I and Q, as SDR++ opens a baseband file
    bool realtime = false;
    if (c.toWav) {
        if (!wav.open(c.wavPath, (int)genRate, err, wavCh)) { fail(err); running_ = false; return; }
        setStatus("writing " + c.wavPath);
    } else {
        c.net.cancel = &stopReq_;   // a write that waits on a stalled link ends when Stop is pressed
        if (c.kind == TxKind::KaalLite || c.kind == TxKind::Kavl || c.kind == TxKind::Kahy) { c.net.leadSec = c.kind == TxKind::Kavl || c.kind == TxKind::Kahy ? 0.3 : 0.06; c.net.startAheadSec = 0; }   // made as it is sent: a lead of seconds written ahead would be seconds of silence in front of the voice (the push-to-talk delay): a small fixed one
        sink = c.sinkFactory ? c.sinkFactory() : dect2::makeNetTxSink(c.net);
        dect2::TxTune tune;
        tune.sampleRate = rate;
        if (!sink->open(tune, err)) { if (!stopReq_) fail(err); running_ = false; cv_.notify_all(); return; }   // cancelled while connecting: not an error
        realtime = sink->realtime();
        if (!stopReq_) setStatus("sending at " + std::to_string((long)rate) + " Hz");
    }
    const auto& prof = kaalmSignal(c);
    const bool tail = c.kind == TxKind::KaalM && dect2::kaalm::isBackupLevel(prof.level);   // whole segments and the frames after them
    const double segSec = prof.superframeSeconds() * std::max(1, c.segmentSuperframes);
    const double length = tail ? std::ceil(c.seconds / segSec - 1e-9) * segSec + m2TailFrames(prof) * prof.superframeSeconds() : c.seconds;
    const size_t limit = c.seconds > 0 ? (size_t)std::llround(length * rate) : (size_t)-1;
    size_t sent = 0;
    std::vector<dect2::cf32> block;
    const size_t B = c.kind == TxKind::KaalLite ? 960 : 4096;   // Lite works in 20 ms steps: a late step costs 20 ms of silence, not 85
    if (realtime) {   // do not send the first sample before the buffer is full (two finished segments): a late start costs nothing, a gap on the air does
        setStatus("buffering");
        std::unique_lock<std::mutex> l(mu_);
        cv_.wait(l, [&] { return stopReq_.load() || queue_.size() >= 2 || prodDone_.load(); });
        l.unlock();
        if (!stopReq_) setStatus("sending at " + std::to_string((long)rate) + " Hz");
        onAir_ = true;
    }
    // Lite and KAVL make their signal as it is sent, at the clock's pace, so the queue is empty now and then without the link being short of signal: the net sink
    // holds a long lead (leadSec) and takes zero blocks as fast as they come until it is full, which put about 2 s of silence in front of the voice, and every
    // block of silence put in later is a hole in the signal. They wait for the next piece instead of putting a block of silence into the stream.
    const bool liveMade = c.kind == TxKind::KaalLite || c.kind == TxKind::Kavl || c.kind == TxKind::Kahy;
    const bool waitLate = liveMade || (!c.sinkFactory && c.net.toListener && c.net.leadSec > 0);   // a sink with a lead (SimTX) covers a late piece with what it holds: silence put in instead is a hole in the signal
    double written = 0;   // samples the sink has taken (silence blocks too): the link's throughput is this per wall second
    watch_.reset(rate, steadySec());
    auto lastWrite = std::chrono::steady_clock::time_point{};
    auto noteWrite = [&] {   // the gap between two sink writes: the number that shows on the spectrum when it is long
        const auto now = std::chrono::steady_clock::now();
        if (lastWrite.time_since_epoch().count() != 0) {
            const double ms = std::chrono::duration<double, std::milli>(now - lastWrite).count();
            if (ms > maxGapMs_.load()) maxGapMs_ = ms;
        }
        lastWrite = now;
    };
    const auto dbgT0 = std::chrono::steady_clock::now();
    auto wallNow = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - dbgT0).count(); };
    size_t qLeft = 0;
    bool inUnderrun = true;   // the wait for the first segment is the start-up, not an underrun
    const bool dbg = getenv("KAAL_TX_DEBUG") && getenv("KAAL_TX_DEBUG")[0] == '1';
    dect2::cf32 prev(0, 0);   // last sample sent: the step to the next one is the click meter
    float maxStep = 0;
    // One block to the sink. When the link drops and reconnect is on, the sink is opened again until it works and the same block is sent: the songs
    // wait (the producer stops when its queue is full), so the broadcast carries on from where it was cut. false: the run is over.
    auto writeBlock = [&](const dect2::cf32* x, size_t n) {
        while (!sink->write(x, n, err)) {
            if (stopReq_) return false;
            if (!c.reconnect) { fail(err); return false; }
            setStatus("connection lost, reconnecting");
            sink->close();
            dect2::TxTune again;
            again.sampleRate = rate;
            for (;;) {
                for (int i = 0; i < 20 && !stopReq_; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (stopReq_) return false;
                sink = c.sinkFactory ? c.sinkFactory() : dect2::makeNetTxSink(c.net);
                std::string why;
                if (sink->open(again, why)) break;
                sink->close();
            }
            setStatus("sending at " + std::to_string((long)rate) + " Hz");
            written = 0;
            watch_.reset(rate, steadySec());
            lastWrite = {};
        }
        return true;
    };
    while (!stopReq_ && sent < limit) {
        Segment seg;
        bool have = false;
        {
            std::unique_lock<std::mutex> l(mu_);
            if (queue_.empty() && realtime && !prodDone_ && waitLate) {   // the next piece is due within a step or two: wait for it, never fill the stream with silence
                const auto pred = [&] { return stopReq_.load() || !queue_.empty() || prodDone_.load(); };
                if (!cv_.wait_for(l, std::chrono::milliseconds(c.kind == TxKind::Kavl || c.kind == TxKind::Kahy ? 150 : 40), pred)) {   // a late producer: counted once, the far end's own buffer covers it
                    if (!inUnderrun) { underruns_++; inUnderrun = true; if (dbg) fprintf(stderr, "[kaal-tx] underrun %llu at %.2f s sent\n", (unsigned long long)underruns_.load(), (double)sent / rate); }
                    cv_.wait(l, pred);
                }
            }
            if (queue_.empty() && realtime && !prodDone_ && !waitLate) {
                // the sink is paced by its clock: do not wait, keep it fed with silence and count the gap once
                if (!inUnderrun) {
                    underruns_++; inUnderrun = true;
                    if (dbg) fprintf(stderr, "[kaal-tx] underrun %llu at %.2f s sent\n", (unsigned long long)underruns_.load(), (double)sent / rate);
                }
            } else {
                cv_.wait(l, [&] { return stopReq_.load() || !queue_.empty() || prodDone_.load(); });
            }
            if (!queue_.empty()) { seg = std::move(queue_.front()); queue_.erase(queue_.begin()); have = true; inUnderrun = false; }
            qLeft = queue_.size();
        }
        cv_.notify_all();
        if (stopReq_) break;
        if (!have) {
            if (prodDone_) break;
            if (realtime) {   // silence for one block
                if (dbg) fprintf(stderr, "[kaal-tx] %.3f s ZERO-FILLED block (queue empty) at %.2f s sent\n", wallNow(), (double)sent / rate);
                block.assign(B, dect2::cf32(0, 0));
                zeroBlocks_++;
                noteWrite();
                if (!writeBlock(block.data(), block.size())) break;
                sentSamples_ = sentSamples_.load() + (double)B;
                written += (double)B; watch_.note(steadySec(), written);
            }
            continue;
        }
        if (c.toWav) {
            const size_t n = std::min(seg.real.size() / (size_t)wavCh, limit - sent);   // frames
            wav.write(seg.real.data(), n * (size_t)wavCh, c.level);
            float pk = 0;
            for (size_t i = 0; i < n * (size_t)wavCh; i++) pk = std::max(pk, std::fabs(seg.real[i] * c.level));
            peak_ = pk;
            sent += n;
            sentSamples_ = (double)sent;
            continue;
        }
        // the segment is finished (link rate, level, clip): copy it to the sink in blocks, nothing else
        if (dbg) { size_t z = 0; for (const auto& v : seg.iq) { if (v.real() == 0.f && v.imag() == 0.f) z++; else break; } fprintf(stderr, "[kaal-tx] %.3f s segment join at %.2f s sent, %zu samples, queue left %zu, %zu leading zeros\n", wallNow(), (double)sent / rate, seg.iq.size(), qLeft, z); }
        const std::vector<dect2::cf32>& src = seg.iq;
        for (size_t o = 0; o < src.size() && !stopReq_ && sent < limit; o += B) {
            const size_t n = std::min({B, src.size() - o, limit - sent});
            const dect2::cf32* b = src.data() + o;
            float pk = 0;
            for (size_t i = 0; i < n; i++) {
                pk = std::max(pk, std::max(std::fabs(b[i].real()), std::fabs(b[i].imag())));
                if (dbg) { maxStep = std::max(maxStep, std::abs(b[i] - prev)); prev = b[i]; }
            }
            peak_ = pk;
            noteWrite();
            const auto tw = std::chrono::steady_clock::now();
            if (!writeBlock(b, n)) break;
            if (dbg) {   // a write takes its own pace time (n / rate); report the excess
                const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tw).count();
                const double own = 1000.0 * (double)n / rate;
                if (took > own + 20) fprintf(stderr, "[kaal-tx] %.3f s slow write: %.1f ms (own pace %.1f ms) at %.2f s sent\n", wallNow(), took, own, (double)sent / rate);
            }
            sent += n;
            sentSamples_ = (double)sent;
            written += (double)n; watch_.note(steadySec(), written);
        }
    }
    if (dbg) fprintf(stderr, "[kaal-tx] %.1f s sent, %llu underruns, largest sample-to-sample step %.4f, longest gap between writes %.1f ms\n", (double)sent / rate, (unsigned long long)underruns_.load(), maxStep, maxGapMs_.load());
    if (sink) sink->close();
    wav.close();
    stopReq_ = true;   // the producer ends too
    cv_.notify_all();
    peak_ = 0;
    if (lastError().empty()) setStatus("stopped");
    running_ = false;
}

}  // namespace kaalapp
