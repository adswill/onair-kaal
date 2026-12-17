// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/imprint.h"
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/music4.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <stdexcept>

namespace dect2::kaalm {

namespace {
// The 1.5 codec is used from 8 kbit/s up (a base layer of 40 bytes or more): below that, the packet lengths it has to send cost too much.
// The very narrow profiles with a compact control block could not announce it either.
bool newCodec(const BroadcastProfile& p, const Config& c) {
    return !p.autoLayers && p.audioLayers > 0 && p.groupsPerSuperframe() <= 128 && profileInfo(c).layerBytes[0] >= 40;
}
}  // namespace

size_t music4PacketsPerSuperframe(const BroadcastProfile& channel, int kbps) {
    const size_t bytes = music4PacketBytes(kbps);
    const int ri = shareRateIndex(kbps);
    if (!bytes || ri < 0 || channel.family != CodeFamily::Strong || !channel.variantProfile || channel.autoLayers || channel.audioLayers <= 0) return 0;
    const size_t frames = (size_t)channel.groupsPerSuperframe() * 1920, n = frames / kMusic4Frames;
    return n * kMusic4Frames == frames && rateAudioBytes(channel, ri) == n * bytes ? n : 0;
}

struct Generator::SlotState {
    std::shared_ptr<DataPacker> data;
    const std::vector<uint8_t>* music4 = nullptr;   // ready packets (SlotInput::music4), not set: none
    int channels = 2;
    std::vector<std::vector<Packet>> groups;   // all groups of the whole broadcast
    std::shared_ptr<MultilevelMapper> mapper;
    SlotBudget budget;
    SlotPayloadLayout layout;
    std::vector<size_t> at;   // shared pool: where each packet of music4 begins, and its end
    int rate = 0;        // shared audio space: rate index + 1, else 0
    int layers = 0;      // audio layers of this slot's codec
};

Generator::Generator() : p_(profileById(ProfileId::Layered2x24)), in_(2) {}

void Generator::setProfile(ProfileId id, CodeFamily family) {
    useProfile(profileWithFamily(id, family));
}
void Generator::setProfile(ProfileId id, ProtectionLevel level) { useProfile(profileWithLevel(id, level)); }

void Generator::useProfile(const BroadcastProfile& np) {
    requireAvailable(np);
    p_ = np;
    in_.resize(p_.slots);
    st_.clear();
    m2_ = isM2() ? std::make_shared<M2Sender>(m2ProfileOf(p_)) : nullptr;
}

void Generator::setM2State(const M2Sender::State& s) {
    if (!m2_) throw std::invalid_argument("kaalm: this signal has no pieces");
    m2_->setState(s);
}

void Generator::setSlot(int i, const SlotInput& in) {
    if (i < 0 || i >= p_.slots) throw std::out_of_range("kaalm: slot index");
    if (in.channels != 1 && in.channels != 2) throw std::invalid_argument("kaalm: channels");
    in_[i] = in;
    if (p_.autoLayers && in.channels == 2) {   // the narrow audio ladder is mono: send the mid signal
        in_[i].channels = 1;
        in_[i].pcm.resize(in.pcm.size() / 2);
        for (size_t t = 0; t < in_[i].pcm.size(); t++) in_[i].pcm[t] = 0.5f * (in.pcm[2 * t] + in.pcm[2 * t + 1]);
    }
    st_.clear();
}

namespace {
uint32_t rd32(const uint8_t* d) { return d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24; }
uint16_t rd16(const uint8_t* d) { return (uint16_t)(d[0] | d[1] << 8); }
}  // namespace

void Generator::setSlotFromWav(int i, const std::string& path, const std::string& name, const std::string& callsign) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("cannot open " + path);
    std::vector<uint8_t> d;
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + n);
    std::fclose(f);
    if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) || std::memcmp(&d[8], "WAVE", 4)) throw std::runtime_error("not a WAV file: " + path);
    int fmt = 0, ch = 0, bits = 0, rate = 0;
    const uint8_t* data = nullptr;
    size_t dataLen = 0;
    for (size_t p = 12; p + 8 <= d.size();) {
        const size_t len = rd32(&d[p + 4]);
        if (!std::memcmp(&d[p], "fmt ", 4) && p + 8 + 16 <= d.size()) {
            fmt = rd16(&d[p + 8]); ch = rd16(&d[p + 10]); rate = (int)rd32(&d[p + 12]); bits = rd16(&d[p + 22]);
        } else if (!std::memcmp(&d[p], "data", 4)) {
            data = &d[p + 8];
            dataLen = std::min(len, d.size() - p - 8);
            break;
        }
        p += 8 + len + (len & 1);
    }
    if (!data || (ch != 1 && ch != 2) || rate < 8000 || !((fmt == 1 && bits == 16) || (fmt == 3 && bits == 32)))
        throw std::runtime_error("unsupported WAV (need 16-bit PCM or float32, mono or stereo): " + path);
    const size_t frames = dataLen / (size_t)(ch * bits / 8);
    std::vector<std::vector<double>> chan(ch, std::vector<double>(frames));
    for (size_t t = 0; t < frames; t++)
        for (int c = 0; c < ch; c++) {
            const uint8_t* s = data + (t * ch + c) * (bits / 8);
            if (bits == 16) chan[c][t] = (int16_t)rd16(s) / 32768.0;
            else { float v; uint32_t u = rd32(s); std::memcpy(&v, &u, 4); chan[c][t] = v; }
        }
    SlotInput in;
    in.channels = ch;
    in.name = name;
    in.callsign = callsign;
    std::vector<std::vector<double>> rs(ch);
    for (int c = 0; c < ch; c++) {
        if (rate == 48000) rs[c] = chan[c];
        else { Resampler r(rate, 48000); r.process(chan[c].data(), chan[c].size(), rs[c]); r.flush(rs[c]); }
    }
    in.pcm.resize(rs[0].size() * ch);
    for (size_t t = 0; t < rs[0].size(); t++)
        for (int c = 0; c < ch; c++) in.pcm[t * ch + c] = (float)std::max(-1.0, std::min(1.0, rs[c][t]));
    setSlot(i, in);
}

int Generator::superframes() {
    const double sfFrames = p_.superframeSeconds() * 48000;
    size_t longest = 0;
    for (const auto& s : in_) longest = std::max(longest, s.pcm.size() / (size_t)s.channels);
    return std::max(1, (int)std::ceil((double)longest / sfFrames - 1e-9));
}

void Generator::prepare() {
    if (!st_.empty()) return;
    const int SF = superframes();
    const int G = SF * p_.groupsPerSuperframe();
    const ProfileBudget b = computeBudget(p_);
    std::vector<int> kbps;
    bool shared = false;
    for (int s = 0; s < p_.slots; s++) {
        kbps.push_back(in_[(size_t)s].kbps ? in_[(size_t)s].kbps : p_.netKbps);
        shared = shared || kbps.back() != p_.netKbps;
    }
    const bool pool = p_.level == ProtectionLevel::StrongPool;
    if (pool) for (int k : kbps) if (k != p_.netKbps) throw std::runtime_error("kaalm: a shared pool has every service at its rate");
    if (shared && !ratesFit(p_, kbps)) throw std::runtime_error("kaalm: these service rates do not fit the channel together");
    for (int s = 0; s < p_.slots; s++) {
        auto st = std::make_shared<SlotState>();
        st->channels = in_[s].channels;
        st->budget = b.slots[s];
        if (isM2()) {   // the backup, then the full part
            const M2Profile& m = m2_->format().profile();
            st->layout.total = kM2BackupBytes + m.fullUsedBytes();
            st->layout.pictureBytes = (size_t)m.pictureRecords() * kPictureRecordBytes;
            for (int i = 0; i < m.pictureRecords(); i++) st->layout.pictureRecOff.push_back(kM2BackupBytes + m.pictureAt(i));
            st->layout.fits = true;
        } else st->layout = slotPayloadLayout(p_, st->budget);
        if (!st->layout.fits && !pool) throw std::runtime_error("kaalm: audio does not fit the slot payload of this profile");   // the pool checks its own space below
        st->mapper = std::make_shared<MultilevelMapper>(p_, s);
        st->rate = shared || pool ? shareRateIndex(kbps[(size_t)s]) + 1 : 0;   // the pool is in the shared audio space too
        const BroadcastProfile& cp = st->rate ? rateProfile(p_, st->rate - 1) : p_;
        st->layers = cp.audioLayers;
        if (shared && !cp.stereo) st->channels = 1;
        st->data = in_[(size_t)s].data;
        if (st->data && (p_.autoLayers || p_.audioLayers == 0)) throw std::runtime_error("kaalm: this profile cannot carry a data service");
        if (!st->data && !in_[(size_t)s].music4.empty()) {
            const size_t perSf = music4PacketsPerSuperframe(p_, kbps[(size_t)s]);
            if (!perSf) throw std::runtime_error("kaalm: this profile cannot carry music version 4");
            const std::vector<uint32_t>& sizes = in_[(size_t)s].music4Sizes;
            if (pool) {
                if (sizes.size() != (size_t)SF * perSf) throw std::runtime_error("kaalm: wrong number of music packets");
                st->at.assign(1, 0);
                for (uint32_t n : sizes) st->at.push_back(st->at.back() + n);
                if (st->at.back() != in_[(size_t)s].music4.size()) throw std::runtime_error("kaalm: the music packets are not as long as their sizes say");
            } else if (in_[(size_t)s].music4.size() != (size_t)SF * perSf * music4PacketBytes(kbps[(size_t)s])) throw std::runtime_error("kaalm: wrong number of music packets");
            if (isM2() && !in_[(size_t)s].backup.empty() && in_[(size_t)s].backup.size() != (size_t)SF * kM2BackupAudioBytes) throw std::runtime_error("kaalm: wrong number of backup packets");
            st->music4 = &in_[(size_t)s].music4;
            st->channels = 2;   // always stereo, at every rate
        }
        if ((isM2() || pool) && !st->music4) throw std::runtime_error("kaalm: this signal sends ready music packets only");
        st_.push_back(st);
    }
    if (pool) {   // every superframe's packets and their sizes must fit the space
        const size_t n = music4PacketsPerSuperframe(p_, p_.netKbps);
        size_t space = 0;
        for (const auto& st : st_) space += sharedAudioBytes(p_, st->budget);
        for (int sf = 0; sf < SF; sf++) {
            size_t used = poolHeaderBytes(p_.slots, (int)n);
            for (const auto& st : st_) used += st->at[(size_t)(sf + 1) * n] - st->at[(size_t)sf * n];
            if (used > space) throw std::runtime_error("kaalm: the services' packets do not fit the shared pool");
        }
    }
    if (p_.audioLayers > 0 && !isM2()) {   // the slots' codec encodes are independent: one task per slot
        std::vector<std::future<void>> jobs;
        for (int s = 0; s < p_.slots; s++) {
            jobs.push_back(std::async(std::launch::async, [this, s, G] {
                SlotState& st = *st_[(size_t)s];
                if (!st.at.empty()) return;   // a shared pool: its packets go out as they are
                if (st.data || st.music4) {   // each superframe's audio space is filled with data blocks or ready music packets, then cut like audio packets so the layout stays the same
                    const ProfileInfo pi = profileInfo(codecConfigFor(st.rate ? rateProfile(p_, st.rate - 1) : p_, st.channels));
                    const int gps = p_.groupsPerSuperframe();
                    size_t bytes = 0;
                    for (int l = 0; l < st.layers; l++) bytes += (size_t)pi.layerBytes[l] * (size_t)gps;
                    for (int sf = 0; sf * gps < G; sf++) {
                        const size_t at = (size_t)sf * bytes;
                        const std::vector<uint8_t> area = st.data ? st.data->fill(bytes) : std::vector<uint8_t>(st.music4->begin() + (long)at, st.music4->begin() + (long)(at + bytes));
                        std::vector<std::vector<Packet>> one;
                        unpackAudio(area.data(), area.size(), pi, st.layers, gps, one);
                        st.groups.insert(st.groups.end(), one.begin(), one.end());
                    }
                    return;
                }
                std::vector<float> pcm = in_[(size_t)s].pcm;
                if (st.channels == 1 && in_[(size_t)s].channels == 2) {   // a mono rate: send the mid signal
                    for (size_t t = 0; t < pcm.size() / 2; t++) pcm[t] = 0.5f * (pcm[2 * t] + pcm[2 * t + 1]);
                    pcm.resize(pcm.size() / 2);
                }
                pcm.resize((size_t)G * 1920 * st.channels, 0.f);   // 40 ms = 1920 frames at 48 kHz
                Config cc = codecConfigFor(st.rate ? rateProfile(p_, st.rate - 1) : p_, st.channels);
                if (!simpleCodec_ && newCodec(p_, cc)) {   // a superframe's groups share their bytes
                    cc.version = 2;
                    cc.shareGroups = p_.groupsPerSuperframe();
                    const int kbps = (st.rate ? rateProfile(p_, st.rate - 1) : p_).netKbps;
                    if (codec3Fits(cc, kbps)) applyCodec3(cc, kbps);
                }
                Encoder enc(cc);
                st.groups = enc.encode(pcm);
                st.groups.resize((size_t)G, std::vector<Packet>(st.layers));
                for (auto& g : st.groups) g.resize((size_t)st.layers);
            }));
        }
        for (auto& j : jobs) j.get();
    }
}

std::vector<std::vector<uint8_t>> Generator::slotLevelBytes(int slot, int sf) {
    prepare();
    const uint64_t gsf = sfBase_ + (uint64_t)sf;   // carousel position over all renders
    SlotState& st = *st_.at(slot);
    const int gps = p_.groupsPerSuperframe();
    std::vector<uint8_t> payload(st.layout.total, 0xFF);
    ControlBlock cb;
    cb.profile = (uint8_t)p_.id;
    cb.slot = (uint8_t)slot;
    cb.slots = (uint8_t)p_.slots;
    cb.audioLayers = (uint8_t)st.layers;
    cb.rate = (uint8_t)st.rate;
    appVersion(cb.senderMajor, cb.senderMinor);
    {
        const BroadcastProfile& cp = st.rate ? rateProfile(p_, st.rate - 1) : p_;
        const Config cc = codecConfigFor(cp, st.channels);
        const bool newer = !st.data && !st.music4 && p_.audioLayers > 0 && !simpleCodec_ && newCodec(p_, cc);
        cb.audioChannels = (uint8_t)(st.channels | (st.data ? kDataServiceFlag : 0) | (st.music4 ? kMusic4Flag : 0) | (!st.at.empty() ? kPoolFlag : 0) | (newer ? kNewCodecFlag : 0) | (newer && codec3Fits(cc, cp.netKbps) ? kCodec3Flag : 0));
    }
    cb.superframe = (uint32_t)gsf;
    const uint64_t sentIn = gsf + (isM2() ? (uint64_t)m2_->format().profile().spread - 1 : 0);   // a backup goes out with the last part of its piece
    cb.utcSeconds = utc_ + (uint32_t)(sentIn * p_.superframeSeconds());
    const auto bf = slotBefore_.find(slot);
    const bool before = bf != slotBefore_.end() && sf < bf->second.superframes;
    const std::string& name = before ? bf->second.name : in_[slot].name;
    cb.slotName = name;
    cb.callsign = in_[slot].callsign;
    cb.pictureBytes = (uint16_t)st.layout.pictureBytes;
    const auto smd = slotMd_.find(slot);
    const StationMetadata& baseMd = before ? bf->second.md : smd != slotMd_.end() ? smd->second : md_;
    std::vector<MetaChunk> guide;
    const auto sg = slotGuide_.find(slot);
    if (sg != slotGuide_.end()) guide = guideChunks(sg->second, (double)sf * p_.superframeSeconds(), guideSettingsFor(p_), p_.autoLayers ? 8 : kMetaChunkPayload);
    if (p_.autoLayers) {   // compact control block: the station name and callsign travel as metadata items
        StationMetadata md = baseMd;
        md.serviceBio.clear();   // items 16 and up do not fit the compact control block, so a bio there is the first 255 bytes
        if (md.bio.size() > kBioItemBytes) md.bio.resize(kBioItemBytes);
        if (!name.empty()) md.stationName = name;
        if (!in_[slot].callsign.empty()) md.callsign = in_[slot].callsign;
        const uint32_t every = md.theme == ServiceTheme::None ? kVersionEvery : kThemeEvery;
        if (!versionChunk_) scheduleMetadataCompact(metadataChunks(md, 8), (uint32_t)gsf, cb, guide);   // as 1.8 and older send
        else if (versionSuperframe((uint32_t)gsf, every)) cb.meta = versionChunk(cb.senderMajor, cb.senderMinor, md.theme);
        else scheduleMetadataCompact(metadataChunks(md, 8), metaSuperframe((uint32_t)gsf, every), cb, guide);
        const auto ctl = cb.packCompact();
        std::copy(ctl.begin(), ctl.end(), payload.begin());
    } else {
        if (baseMd.theme == ServiceTheme::None) scheduleMetadata(metadataChunks(baseMd), (uint32_t)gsf, cb, guide);
        else if (themeSuperframe((uint32_t)gsf)) cb.meta = themeChunk(baseMd.theme);
        else scheduleMetadata(metadataChunks(baseMd), metaSuperframe((uint32_t)gsf, kThemeEvery), cb, guide);
        if (const auto e = slotEarly_.find(slot); e != slotEarly_.end() && st.music4 && st.at.empty()) {
            const uint64_t groups = (uint64_t)gps, end = (gsf + 1) * groups;
            const auto newest = [&](const std::vector<EarlySong>& songs) {
                const EarlySong* n = nullptr;
                for (const EarlySong& s : songs) if (s.startGroup < end) n = &s;
                return n;
            };
            cb.audioChannels |= kEarlyCopyFlag;
            cb.early = EarlyMark();
            cb.early.of = (uint8_t)e->second.of;
            cb.meta = MetaChunk();
            if (const EarlySong* s = newest(e->second.early)) {
                cb.early.number = s->number; cb.early.startSf = (uint32_t)(s->startGroup / groups); cb.early.startGroup = (uint8_t)(s->startGroup % groups); cb.early.seconds = s->seconds;
                cb.early.ended = s->ended;
                StationMetadata title;
                title.nowPlaying = s->title;
                const std::vector<MetaChunk> c = metadataChunks(title);
                GuideSchedule ahead;
                ahead.tracks.emplace_back();   // in the place of this song: only the entries are sent
                for (const GuideTrack& t : e->second.ahead.tracks) if (!s->ended && (int16_t)(uint16_t)(t.counter - s->number) > 0) { ahead.tracks.push_back(t); ahead.tracks.back().startSec = 1e9; }
                std::vector<MetaChunk> next = guideChunks(ahead, 0, guideSettingsFor(p_), kMetaChunkPayload);
                std::erase_if(next, [](const MetaChunk& m) { return (uint8_t)m.item == kGuideNowItem; });
                const size_t round = c.size() + (next.empty() ? 0 : 1), at = round ? (size_t)(gsf % round) : 0;
                if (at < c.size()) cb.meta = c[at];
                else if (!next.empty()) cb.meta = next[(size_t)(gsf / round) % next.size()];
            }
            if (const EarlySong* s = newest(e->second.live)) { cb.early.liveNumber = s->number; cb.early.liveStartSf = (uint32_t)(s->startGroup / groups); cb.early.liveStartGroup = (uint8_t)(s->startGroup % groups); }
        }
        if (controlHook_) controlHook_(cb);
        const auto ctl = cb.pack();
        std::copy(ctl.begin(), ctl.end(), payload.begin());
    }
    if (isM2()) {
        const SlotInput& in = in_[(size_t)slot];
        const auto copy = [&](const std::vector<uint8_t>& from, size_t bytes, size_t to) { std::copy_n(from.begin() + (long)((size_t)sf * bytes), bytes, payload.begin() + (long)to); };
        if (in.backup.empty()) std::fill_n(payload.begin() + (long)kControlBytes, kM2BackupAudioBytes, (uint8_t)0);
        else copy(in.backup, kM2BackupAudioBytes, kControlBytes);
        copy(in.music4, m2_->format().profile().audioBytes(), kM2BackupBytes);
    } else if (!st.at.empty()) {   // the shared pool: the sizes of this superframe's packets, then the packets, packet time first; this slot carries its stretch of it
        const size_t n = music4PacketsPerSuperframe(p_, p_.netKbps);
        std::vector<uint8_t> pool;
        for (size_t k = 0; k < n; k++)
            for (const auto& o : st_) {
                const size_t len = o->at[(size_t)sf * n + k + 1] - o->at[(size_t)sf * n + k];
                pool.push_back((uint8_t)(len & 0xFF));
                pool.push_back((uint8_t)(len >> 8));
            }
        for (size_t k = 0; k < n; k++)
            for (const auto& o : st_) pool.insert(pool.end(), o->music4->begin() + (long)o->at[(size_t)sf * n + k], o->music4->begin() + (long)o->at[(size_t)sf * n + k + 1]);
        size_t before = 0;
        for (int s = 0; s < slot; s++) before += sharedAudioBytes(p_, st_[(size_t)s]->budget);
        const size_t mine = sharedAudioBytes(p_, st.budget);
        if (before < pool.size()) std::copy(pool.begin() + (long)before, pool.begin() + (long)std::min(pool.size(), before + mine), payload.begin() + (long)p_.controlBytes());
    } else if (st.rate) {   // all services' audio in one space; this slot carries its stretch of it
        std::vector<uint8_t> pool;
        size_t before = 0, mine = 0;
        for (int s = 0; s < p_.slots; s++) {
            const SlotState& o = *st_[(size_t)s];
            const std::vector<std::vector<Packet>> slice(o.groups.begin() + (size_t)sf * gps, o.groups.begin() + (size_t)(sf + 1) * gps);
            const std::vector<uint8_t> a = packAudio(slice, o.layers);
            pool.insert(pool.end(), a.begin(), a.end());
            if (s < slot) before += sharedAudioBytes(p_, o.budget);
            if (s == slot) mine = sharedAudioBytes(p_, o.budget);
        }
        if (before < pool.size()) std::copy(pool.begin() + before, pool.begin() + std::min(pool.size(), before + mine), payload.begin() + p_.controlBytes());
    } else if (p_.audioLayers > 0) {
        const std::vector<std::vector<Packet>> slice(st.groups.begin() + (size_t)sf * gps, st.groups.begin() + (size_t)(sf + 1) * gps);
        const std::vector<uint8_t> a = packAudio(slice, p_.audioLayers);
        size_t src = 0;
        for (int l = 0; l < p_.audioLayers; l++) {
            std::copy(a.begin() + src, a.begin() + src + st.layout.layerLen[l], payload.begin() + st.layout.layerOff[l]);
            src += st.layout.layerLen[l];
        }
    }
    const std::vector<size_t> recOff = st.rate ? sharedPictureOffsets(p_, st.budget) : st.layout.pictureRecOff;
    if (!recOff.empty() && !pics_.empty()) {
        if (recs_.empty()) recs_ = pictureRecords(pics_);
        const auto& recs = recs_;
        const size_t nrec = recOff.size();
        for (size_t i = 0; i < nrec; i++) {
            const auto& r = recs[(((size_t)gsf * (size_t)p_.slots + (size_t)slot) * nrec + i) % recs.size()];   // each station sends its own pieces
            std::copy(r.begin(), r.end(), payload.begin() + recOff[i]);
        }
        stats_.pictureRecordsSent += nrec;
    }
    if (isM2()) return {{payload.begin(), payload.begin() + (long)kM2BackupBytes}, {payload.begin() + (long)kM2BackupBytes, payload.end()}};
    return splitIntoLevels(payload, st.budget);
}

std::vector<float> Generator::render() {
    const auto t0 = std::chrono::steady_clock::now();
    st_.clear();
    sfBase_ += lastSf_;
    prepare();
    stats_ = RenderStats();
    const int SF = superframes();
    lastSf_ = (uint64_t)SF;
    const OfdmConfig oc = ofdmConfigFor(p_);
    const OfdmModulator mod(oc);
    const size_t bpf = mod.layout().bitsPerFrame();
    const std::string letters = p_.widthHz() >= kImprintMinWidthHz ? imprintClean(imprint_) : std::string();
    std::vector<float> out;
    out.reserve((size_t)SF * mod.layout().frameSamples());
    for (int sf = 0; sf < SF; sf++) {
        std::vector<uint8_t> bits(bpf, 0);
        if (isM2()) {
            auto piece = slotLevelBytes(0, sf);
            sealM2Backup(piece[0].data());
            piece[1].resize(m2_->format().fullBytes(), 0);
            sealPiece(piece[1].data(), piece[1].size(), m2_->format().profile().fullUsedBytes());
            bits = m2_->next(piece[1], piece[0]);
        } else for (int s = 0; s < p_.slots; s++) {
            auto piece = slotLevelBytes(s, sf);
            if (p_.sealed()) sealPiece(piece[0].data(), piece[0].size(), p_.controlBytes() - 2);
            st_[s]->mapper->encode(piece, bits);
        }
        std::function<float(int, int)> gain;
        if (!letters.empty()) {
            const double symbolSeconds = (double)mod.layout().symbolLen() / oc.fs;
            const uint64_t first = (sfBase_ + (uint64_t)sf) * (uint64_t)(oc.nSymbols + 1);
            gain = [&, first, symbolSeconds](int t, int k) { return imprintGain(letters, (k + 0.5f) / (float)oc.numCarriers, (double)(first + (uint64_t)t) * symbolSeconds); };
        }
        const std::vector<float> fr = mod.modulateFrame(bits, gain);
        out.insert(out.end(), fr.begin(), fr.end());
    }
    stats_.superframes = SF;
    stats_.audioSeconds = (double)out.size() / mod.layout().cfg().fs;
    stats_.wallSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    stats_.realtimeFactor = stats_.wallSeconds > 0 ? stats_.audioSeconds / stats_.wallSeconds : 0;
    return out;
}

double Generator::centerHz() const { return ofdmConfigFor(p_).centerHz; }

std::vector<float> Generator::flush() {
    std::vector<float> out;
    if (!m2_ || m2_->state().empty()) return out;
    const OfdmModulator mod(ofdmConfigFor(p_));
    sfBase_ += lastSf_;
    lastSf_ = (uint64_t)m2_->format().profile().spread - 1;
    for (uint64_t i = 0; i < lastSf_; i++) {
        const std::vector<float> fr = mod.modulateFrame(m2_->next({}, {}));
        out.insert(out.end(), fr.begin(), fr.end());
    }
    m2_->setState({});
    st_.clear();
    return out;
}

std::vector<cf> Generator::renderBaseband() { return toBaseband(render()); }

std::vector<cf> Generator::toBaseband(const std::vector<float>& x) const {
    if (x.empty()) return {};
    std::vector<cf> z = analyticSignal(x.data(), x.size());
    // exact phase: centre = m * fs / N, so the oscillator repeats every N samples (N = fs / 23.4375 Hz)
    const OfdmConfig oc = ofdmConfigFor(p_);
    const int N = oc.fftSize;
    const long long m = std::llround(centerHz() * (double)N / oc.fs);
    std::vector<cf> osc((size_t)N);
    for (int i = 0; i < N; i++) osc[(size_t)i] = std::polar(1.0f, (float)(-2.0 * 3.14159265358979323846 * (double)((m * i) % N) / (double)N));
    // it goes on from render to render: a broadcast sent in segments has no phase step where they meet
    const size_t start = (size_t)((sfBase_ * (uint64_t)llround(p_.superframeSeconds() * p_.sampleRate)) % (uint64_t)N);
    for (size_t n = 0; n < z.size(); n++) z[n] *= osc[(start + n) % (size_t)N];
    return z;
}

}  // namespace dect2::kaalm
