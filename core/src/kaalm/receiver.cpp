// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "m2_player.h"
#include "dect2/kaalm/data_stream.h"
#include "dect2/kaalm/music4.h"
#include "dect2/kaalm/receiver.h"
#include "dect2/kaalm/known.h"
#include "dect2/kaalm/rxprof.h"
#include "dect2/kaalm/skip_store.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>

namespace dect2::kaalm {

namespace {
// What a slot's bits look like in one code family.
struct SlotCode {
    SlotCode(const BroadcastProfile& p, int slot, const SlotBudget& b)
        : mapper(p, slot), budget(b), layout(slotPayloadLayout(p, b)) {}
    MultilevelMapper mapper;
    SlotBudget budget;
    SlotPayloadLayout layout;
};
constexpr int kMusic4Groups = (int)(kMusic4Frames / 1920);   // 40 ms groups in the time of one packet
constexpr double kMusic4Seconds = (double)kMusic4Frames / 48000;
// What the station said one superframe ago.
struct Before {
    bool valid = false;
    std::string nowPlaying;
    GuideAssembler guide;
};
// Interleaved sound of `from` channels as `to` channels.
void rechannel(std::vector<float>& a, int from, int to) {
    if (from == to || a.empty()) return;
    std::vector<float> o;
    o.reserve(a.size() / (size_t)from * (size_t)to);
    if (to == 1) for (size_t i = 0; i + 1 < a.size(); i += 2) o.push_back(0.5f * (a[i] + a[i + 1]));
    else for (float v : a) { o.push_back(v); o.push_back(v); }
    a.swap(o);
}
struct SlotRx {
    std::shared_ptr<const SlotCode> code;   // of the family being received
    std::unique_ptr<Decoder> dec;
    std::unique_ptr<Music4Decoder> music4;   // instead of dec, for a service with that sound
    int channels = 0;
    ProfileInfo pi;
    std::vector<float> audio;
    MetadataAssembler meta;
    GuideAssembler guide;
    uint32_t lastSf = 0;
    ControlBlock ctl;
    bool haveCtl = false;
    DataUnpacker unpack;               // a data service
    std::vector<std::vector<uint8_t>> messages;
    int rate = 0, layers = 0;          // what the decoder was built for
    int newer = 0;                     // ... its KAVA version (0, 2, 3 or 4), kNoCodec after a service this build cannot play
    bool pool = false;                 // ... its packets are in a shared pool
    static constexpr int kNoCodec = -1;
    static constexpr int kM2Codec = -2;   // `newer` while m2 plays
    std::unique_ptr<M2Player> m2;      // instead of dec and music4, for KAAL-M2
    Before before;
    std::vector<uint8_t> payload;      // of the last superframe
    std::vector<uint8_t> okByte;       // per payload byte: its level converged

    bool saysMusic4() const { return haveCtl && !(ctl.audioChannels & kDataServiceFlag) && (ctl.audioChannels & kMusic4Flag); }
    // The end of the sound so far, which a new decoder would lose.
    void endMusic4() {
        if (m2) { m2->finish(audio); m2.reset(); }
        if (!music4) return;
        music4->finish();
        music4->read(audio);
        music4.reset();
    }
    // Forget the sound so far: what comes next is not its continuation.
    void dropMusic4() {
        if (!music4 && !m2) return;
        music4.reset();
        m2.reset();
        newer = kNoCodec;
    }
};
}  // namespace

struct KaalmReceiver::Impl {
    BroadcastProfile p;
    OfdmConfig oc;
    std::unique_ptr<OfdmStream> stream;
    std::vector<std::unique_ptr<SlotRx>> slots;
    const ProfileId opened;
    const int rate;          // sample rate it was opened with (0: the id's own)
    std::vector<BroadcastProfile> signals;   // what the stream looks for: the first family, then the strong one at each of its levels
    std::vector<std::vector<std::shared_ptr<const SlotCode>>> codes;   // per signal and slot; made when the first signal of the kind arrives
    int signal = 0;          // the one `p` is
    bool baseband = false;   // the stream takes baseband, with the signals of all levels around one centre
    int centreBin = 0;       // that the baseband is moved up to
    int tooWide[kCoreWords] = {};   // per preamble word: the sample rate of a level that does not fit this receiver's
    KaalmStatus st;
    PictureAssembler pics;   // one for the channel: every station carries different pieces of the same pictures
    size_t picsBefore = 0;   // complete before the newest superframe
    size_t picsHeld() const { return slots[(size_t)sel]->saysMusic4() ? pics.completeCount() - picsBefore : 0; }   // too new for the sound
    int sel = 0;
    SkipStore skip;          // of the selected slot, while it has an early copy
    int earlySlot = -1;      // the slot that carries it
    uint64_t unheard = 0;    // samples since the last good superframe
    uint64_t lastStart = 0;
    bool haveLast = false;
    int blind = 0;           // superframes in a row that looked like signal but gave no control block: a lock on the wrong place
    bool decoding = false;   // the newest superframe gave a control block
    uint64_t bbCount = 0;
    std::vector<std::complex<float>> osc;
    int frameSamples = 0;
    int aidedPasses = 1;
    bool useKnown = true;
    KnownBits known;
    double frameAt = 0;               // of the frame in hand, in superframes
    // KAAL-M2: which piece a frame brings. The numbers are those of the control blocks, the distance of the frames in the stream fills in between.
    struct M2Rx {
        explicit M2Rx(const M2Profile& f) : dec(f) {}
        M2Decoder dec;
        bool placed = false;      // the frame before this one is known: `at` is right
        double at = 0;            // where the next frame should start
        bool numbered = false;
        int64_t next = 0;         // the piece that ends in the next frame
    };
    std::unique_ptr<M2Rx> m2;     // made with the first frame of the kind
    M2BackupCodec backupCodec;
    bool isM2() const { return isBackupLevel(p.level); }
    const M2Profile& m2Profile() const { return m2->dec.format().profile(); }   // while m2 is there
    std::shared_ptr<const std::vector<std::vector<std::complex<float>>>> points;
    std::vector<uint8_t> pointSlot;   // which station each cell of a frame belongs to

    static BroadcastProfile firstSignal(ProfileId id, int rate) {
        BroadcastProfile q = profileById(id);
        requireAvailable(q);
        if (rate && (rate < q.sampleRate || rate % 48000 || !std::has_single_bit((unsigned)(rate / 48000)))) throw std::invalid_argument("kaalm: receiver sample rate");
        if (rate) q.sampleRate = rate;
        return q;
    }
    Impl(ProfileId id, int sampleRate) : p(firstSignal(id, sampleRate)), oc(ofdmConfigFor(p)), opened(id), rate(sampleRate) {
        signals.push_back(p);
        std::vector<LevelInfo> levels = protectionLevels(id);
        for (const LevelInfo& l : backupLevels(id)) levels.push_back(l);
        for (const LevelInfo& l : poolLevels(id)) levels.push_back(l);
        size_t pooled = 0;   // a shared pool comes on top of the id's own strong signal
        for (const LevelInfo& l : levels) {
            BroadcastProfile q = profileWithLevel(id, l.level);
            if (q.sampleRate > p.sampleRate) { if (q.preambleWord >= 0) tooWide[(size_t)q.preambleWord] = q.sampleRate; continue; }
            q.sampleRate = p.sampleRate;   // the same carriers, sampled faster
            signals.push_back(q);
            pooled += l.level == ProtectionLevel::StrongPool;
        }
        if (signals.size() - pooled == 1 && familyAvailable(p, CodeFamily::Strong)) signals.push_back(profileWithFamily(id, CodeFamily::Strong));
        codes.resize(signals.size());
        centreBin = centre(p);
        if (hasLevels()) for (const BroadcastProfile& q : signals) centreBin = std::max(centreBin, reference(q));   // they share the baseband's centre: room for the widest above DC
        stream = makeStream();
        frameSamples = stream->layout().frameSamples();
        for (int s = 0; s < p.slots; s++) slots.emplace_back(new SlotRx());
        useSignal(0);
        const int N = oc.fftSize;
        const long long m = centreBin;
        osc.resize((size_t)N);
        for (int i = 0; i < N; i++)
            osc[(size_t)i] = std::polar(1.0f, (float)(2.0 * 3.14159265358979323846 * (double)((m * i) % N) / (double)N));
        st.selectedSlot = sel;
        st.slots.assign(p.slots, KaalmSlotStatus());
        for (auto& s : st.slots) s.levels = p.numLevels;
    }
    // The bin a signal's baseband is centred on (Generator::renderBaseband).
    static int centre(const BroadcastProfile& q) { const OfdmConfig c = ofdmConfigFor(q); return (int)std::llround(c.centerHz * (double)c.fftSize / c.fs); }
    // The bin its offset is counted from: for Strong and Weak that of the old family's signal, as before the levels (4 kbit/s Weak is centred one bin below it).
    static int reference(const BroadcastProfile& q) { return centre(q.preambleWord < 0 ? profileById(q.id) : q); }
    bool hasLevels() const { return signals.size() > 2; }
    std::unique_ptr<OfdmStream> makeStream() const {
        std::vector<OfdmConfig> c;
        for (const BroadcastProfile& q : signals) {
            c.push_back(ofdmConfigFor(q));
            if (baseband) c.back().rxShiftBins = centreBin - reference(q);
        }
        const OfdmConfig first = c[0];
        c.erase(c.begin());
        return std::make_unique<OfdmStream>(first, c);
    }
    // Take the bits of the coming superframes as this signal's. Names, pictures, metadata and the audio decoders go on.
    // A piece of a strong-family signal, right after its decoder: it counts only with the right checksum (the code alone lets wrong ones through near its limit).
    // If it failed, once more with what can be told beforehand.
    void finishPiece(const MultilevelMapper& m, const KnownBits::Places& w, int idx, const std::vector<float>& llr, MultilevelMapper::LevelDecode& d, bool retry = true) {
        if (d.allOk()) {
            if (KnownBits::open(w, d.infoBytes)) return;
            std::fill(d.wordOk.begin(), d.wordOk.end(), (uint8_t)0);   // any of them may be the wrong one
            d.codewordsOk = 0;
        }
        if (!useKnown || !retry) return;
        st.slots[(size_t)idx].knownTried++;
        st.slots[(size_t)idx].knownSaved += known.decode(m, llr, w, idx, frameAt, d);
    }
    void useSignal(int n) {
        signal = n;
        p = signals[(size_t)n];
        known = KnownBits(p.superframeSeconds(), isM2() ? m2ProfileOf(p).spread - 1 : 0);
        st.slots.resize((size_t)p.slots);
        for (auto& s : st.slots) { s.levels = isM2() ? 2 : p.numLevels; s.hasBackup = isM2(); }
        if (isM2()) {   // its frames have a decoder of their own
            if (!m2 || m2Profile().level != p.level) {
                m2 = std::make_unique<M2Rx>(m2ProfileOf(p));
                m2->dec.setAgain([this](const MultilevelMapper& m, bool backup, const std::vector<float>& llr, MultilevelMapper::LevelDecode& d) {
                    KnownBits::Places w;
                    w.zeros = true;
                    if (backup) { w.control = true; w.sealAt = kControlBytes - 2; w.bytes = w.zerosFrom = kM2BackupBytes; w.zerosTo = m.levels()[0].infoBytes; }
                    else {
                        const M2Profile& f = m2Profile();
                        for (int i = 0; i < f.pictureRecords(); i++) w.pictures.push_back(f.pictureAt(i));
                        w.sealAt = f.fullUsedBytes(); w.zerosFrom = w.sealAt + 2; w.zerosTo = m.levels()[0].infoBytes;
                    }
                    finishPiece(m, w, 0, llr, d);
                });
            }
            return;
        }
        m2.reset();
        auto& set = codes[(size_t)n];
        if (set.empty()) {
            const ProfileBudget b = computeBudget(p);
            for (int s = 0; s < p.slots; s++) set.push_back(std::make_shared<const SlotCode>(p, s, b.slots[(size_t)s]));
        }
        for (int s = 0; s < p.slots; s++) {
            slots[(size_t)s]->code = set[(size_t)s];
            if (p.autoLayers) slots[(size_t)s]->channels = 0;   // its audio layer sizes follow the code's capacity: a new audio decoder
        }
    }
    SlotRx& slotAt(int s) { return *slots.at(s < 0 ? sel : s); }
    const SlotRx& slotAt(int s) const { return *slots.at(s < 0 ? sel : s); }

    // Finds the selected slot's early copy in the newest superframe.
    void followEarly() {
        int e = -1;
        for (int s = 0; s < p.slots; s++) {
            const SlotRx& sr = *slots[(size_t)s];
            const bool early = sr.haveCtl && (sr.ctl.audioChannels & kEarlyCopyFlag);
            st.slots[(size_t)s].earlyOf = early ? sr.ctl.early.of : -1;
            if (early && s != sel && sr.ctl.early.of == sel && slots[(size_t)sel]->saysMusic4()) e = s;
        }
        if (e != earlySlot) leaveSkip();
        earlySlot = e;
        for (int s : {sel, e}) if (e >= 0 && st.slots[(size_t)s].controlOk && !skip.inTime(slots[(size_t)s]->ctl.superframe)) leaveSkip();
    }
    void leaveSkip() {   // forget it all; what is heard is live again
        std::vector<float> none;
        if (skip.ahead()) slots[(size_t)sel]->music4 = skip.goLive(none, none);
        skip.clear();
        earlySlot = -1;
    }
    // live: the service's own packets of the same time are there. Where the early copy's list has ended, the live sound goes on.
    void playAhead(int packets, bool live) {
        SlotRx& sr = *slots[(size_t)sel];
        const size_t had = sr.audio.size();
        skip.play(packets, sr.audio);
        if (skip.starved()) { leaveSkip(); return; }
        const size_t past = std::min((size_t)skip.pastEnd() * 2, sr.audio.size() - had);
        if (!live || !past) return;
        std::vector<float> rest(sr.audio.end() - (long)past, sr.audio.end());
        sr.music4 = skip.goLive(rest, {});
        std::copy(rest.begin(), rest.end(), sr.audio.end() - (long)past);
    }

    void concealGroups(int idx, int groups) {
        SlotRx& sr = *slots[idx];
        if (idx == sel && skip.ahead()) { playAhead(groups / kMusic4Groups, false); return; }
        if (sr.m2) return;   // m2Missing
        if (sr.music4) {
            for (int g = 0; g < groups; g += kMusic4Groups) sr.music4->lost();
            sr.music4->read(sr.audio);
            st.slots[idx].groupsConcealed += (uint64_t)groups;
            return;
        }
        if (!sr.dec) return;
        const std::vector<Packet> none((size_t)sr.layers);
        for (int g = 0; g < groups; g++) sr.dec->decodeGroup(none, sr.audio);
        st.slots[idx].groupsConcealed += (uint64_t)groups;
    }

    // The control block at the start of a payload: names, metadata, guide.
    void readControl(int idx, const std::vector<uint8_t>& payload) {
        SlotRx& sr = *slots[idx];
        KaalmSlotStatus& ss = st.slots[idx];
        ControlBlock cb;
        const bool compact = p.autoLayers;
        ss.controlOk = payload.size() >= p.controlBytes() && (compact ? ControlBlock::unpackCompact(payload.data(), cb) : ControlBlock::unpack(payload.data(), cb));
        if (ss.controlOk) {
            if (compact) cb.audioLayers = (uint8_t)p.audioLayers;
            sr.before.valid = !compact && (cb.audioChannels & kMusic4Flag) && sr.haveCtl && cb.superframe > sr.lastSf;   // else a new broadcast
            if (sr.before.valid) { sr.before.nowPlaying = sr.meta.metadata().nowPlaying; sr.before.guide = sr.guide; }
            if (!compact) known.control(idx, payload.data(), frameAt);
            sr.ctl = cb;
            sr.haveCtl = true;
            sr.lastSf = cb.superframe;
            ss.data = !compact && (cb.audioChannels & kDataServiceFlag) != 0;
            if (!compact) { ss.senderMajor = cb.senderMajor; ss.senderMinor = cb.senderMinor; }
            uint8_t vma = 0, vmi = 0;
            if (compact && readVersionChunk(cb.meta, vma, vmi)) { ss.senderMajor = vma; ss.senderMinor = vmi; }   // every 16 superframes: kept in between
            ss.kbps = canShareRates(p) && cb.rate >= 1 && cb.rate <= kNumWidthRates ? kWidthRates[cb.rate - 1] : 0;
            sr.meta.addBlock(cb, compact);
            if (cb.meta.len > 0) sr.guide.add(cb.meta, cb.superframe);
            const StationMetadata m = sr.meta.metadata();
            ss.theme = m.theme;
            if (compact) {
                ss.name = m.stationName;
                ss.callsign = m.callsign;
            } else {
                ss.name = cb.slotName;
                ss.callsign = cb.callsign;
            }
        }
    }

    void decodeSlot(int idx, const OfdmStreamFrame& sf, bool full) {
        SlotRx& sr = *slots[idx];
        KaalmSlotStatus& ss = st.slots[idx];
        const int nl = p.numLevels;
        ss.levelsOk = 0;
        for (int l = 0; l < kMaxLevels; l++) ss.levelOk[l] = false;
        const int maxLevel = full ? nl : 1;
        SlotDecodeOptions opt;
        opt.aidedPasses = full ? aidedPasses : 0;
        opt.stopOnFail = !decoding;   // no control block since the lock: likely noise, stop at the first failed level
        const auto recordsAt = [&] { return canShareRates(p) && sr.haveCtl && sr.ctl.rate != 0 ? sharedPictureOffsets(p, sr.code->budget) : sr.code->layout.pictureRecOff; };
        if (p.sealed()) opt.again = [&](int, const std::vector<float>& llr, MultilevelMapper::LevelDecode& d) {
            KnownBits::Places w;
            w.control = true;
            w.sealAt = p.controlBytes() - 2;
            w.pictures = recordsAt();
            finishPiece(sr.code->mapper, w, idx, llr, d, !p.autoLayers);
        };
        const SlotDecode sd = decodeSlotLevels(sr.code->mapper, sf.frame, maxLevel, opt,
                                               [&](const OfdmAid& aid) { return stream->refine(sf, aid); });
        std::vector<uint8_t> payload;
        std::vector<uint8_t> okByte;   // per payload byte: its level converged
        for (int l = 0; l < sd.levelsRun; l++) {
            const auto& d = sd.lv[l];
            ss.codewordsOk += (uint64_t)d.codewordsOk;
            ss.codewordsBad += (uint64_t)(d.codewords - d.codewordsOk);
            ss.levelOk[l] = d.allOk();
            if (d.allOk()) ss.levelOkCount[l]++;
            ss.levelsOk += d.allOk();
            payload.insert(payload.end(), d.infoBytes.begin(), d.infoBytes.end());
            okByte.insert(okByte.end(), d.infoBytes.size(), (uint8_t)d.allOk());
        }
        if (ss.levelOk[0]) ss.superframesDecoded++; else ss.superframesFailed++;
        if (ss.levelsOk == nl) ss.superframesFull++;

        readControl(idx, payload);
        // pictures: whole records, from every station (each carries different pieces); a record inside a failed level fails its CRC anyway
        for (size_t o : recordsAt())
            if (o + kPictureRecordBytes <= payload.size() && okByte[o] && okByte[o + kPictureRecordBytes - 1]) { pics.addRecord(&payload[o]); known.picture(&payload[o]); }
        sr.payload = std::move(payload);
        sr.okByte = std::move(okByte);
    }

    // The audio of one slot, after every slot of the superframe was decoded (a service's audio may lie in other slots' payloads).
    void playSlot(int idx) {
        SlotRx& sr = *slots[idx];
        KaalmSlotStatus& ss = st.slots[idx];
        if (p.audioLayers == 0) return;
        const int G = p.groupsPerSuperframe();
        const int rate = canShareRates(p) && sr.haveCtl ? sr.ctl.rate : 0;
        const uint8_t flags = sr.haveCtl && !p.autoLayers ? sr.ctl.audioChannels & kChannelFlags : 0;
        const int chans = sr.haveCtl ? sr.ctl.audioChannels & ~kChannelFlags : 0;
        const int newer = flags & kMusic4Flag ? 4 : !(flags & kNewCodecFlag) ? 0 : flags & kCodec3Flag ? 3 : 2;   // the KAVA version
        // Announced, but nothing this build can play: not ours to guess at, and the old decoder would play noise.
        auto cannotPlay = [&] {
            sr.endMusic4();
            sr.dec.reset();
            sr.newer = SlotRx::kNoCodec;
            ss.unsupported = true;
            ss.audioLayersOk = 0;
        };
        ss.unsupported = false;
        if (rate > kNumWidthRates) { cannotPlay(); return; }   // a rate this build does not know
        if (sr.haveCtl && chans != 1 && chans != 2) { cannotPlay(); return; }   // a flag this build does not know reads as a strange channel count
        if ((flags & kEarlyCopyFlag) && newer != 4) { cannotPlay(); return; }   // only music version 4 has early copies
        const int kbps = rate ? kWidthRates[rate - 1] : p.netKbps;
        const size_t packet = music4PacketBytes(kbps);
        const bool pool = (flags & kPoolFlag) != 0;   // a shared pool: the sizes of the packets come first in the shared space
        if (newer == 4 && (!kHasMusic4 || !packet || chans != 2 || (flags & ~(kEarlyCopyFlag | kPoolFlag)) != kMusic4Flag || G % kMusic4Groups)) { cannotPlay(); return; }
        if (pool && (newer != 4 || !rate || (flags & kEarlyCopyFlag))) { cannotPlay(); return; }
        if ((chans == 1 || chans == 2) && (chans != sr.channels || rate != sr.rate || newer != sr.newer || pool != sr.pool)) {
            sr.endMusic4();
            if (sr.channels) rechannel(sr.audio, sr.channels, chans);   // sound nobody has taken yet
            sr.newer = newer;
            sr.channels = chans;
            sr.rate = rate;
            sr.pool = pool;
            const BroadcastProfile& cp = rate ? rateProfile(p, rate - 1) : p;
            sr.layers = cp.audioLayers;
            Config cc = codecConfigFor(cp, sr.channels);
            sr.pi = profileInfo(cc);
            if (newer == 4) {
                sr.dec.reset();
                sr.music4 = std::make_unique<Music4Decoder>(kbps, pool);
            } else {
                if (newer) {
                    cc.version = 2;
                    cc.shareGroups = G;
                    if (newer == 3 && codec3Fits(cc, cp.netKbps)) applyCodec3(cc, cp.netKbps);
                    else if (newer == 3) { cannotPlay(); return; }   // announced for a service that cannot carry it
                }
                sr.dec.reset(new Decoder(cc));
            }
        }
        if (!sr.dec && !sr.music4) return;   // channel layout not known yet: nothing can be decoded

        // layer-major audio, and for every byte of it whether the code block it came in decoded
        std::vector<uint8_t> aud, good;
        std::vector<size_t> layerAt((size_t)sr.layers + 1, 0);
        for (int l = 0; l < sr.layers; l++) layerAt[(size_t)l + 1] = layerAt[(size_t)l] + (size_t)sr.pi.layerBytes[l] * (size_t)G;
        auto take = [&](const SlotRx& from, size_t o, size_t n) {
            for (size_t i = o; i < o + n; i++) {
                const bool there = i < from.payload.size();
                aud.push_back(there ? from.payload[i] : 0);
                good.push_back(there ? from.okByte[i] : 0);
            }
        };
        if (!sr.rate) {
            for (int l = 0; l < sr.layers; l++) take(sr, sr.code->layout.layerOff[l], sr.code->layout.layerLen[l]);
        } else if (sr.pool) {   // the whole space: where this service's packets are, their sizes say
            for (int s = 0; s < p.slots; s++) take(*slots[s], p.controlBytes(), sharedAudioBytes(p, slots[s]->code->budget));
        } else {
            size_t start = 0;   // where this service begins in the shared space
            for (int s = 0; s < idx; s++) {
                const SlotRx& o = *slots[s];
                if (!o.haveCtl || !o.ctl.rate || o.ctl.rate > kNumWidthRates) { concealGroups(idx, G); return; }
                start += rateAudioBytes(p, o.ctl.rate - 1);
            }
            size_t left = layerAt.back(), at = 0;
            for (int s = 0; s < p.slots && left; s++) {
                const size_t n = sharedAudioBytes(p, slots[s]->code->budget);
                if (start < at + n) {
                    const size_t o = start > at ? start - at : 0, m = std::min(left, n - o);
                    take(*slots[s], p.controlBytes() + o, m);
                    left -= m;
                }
                at += n;
            }
            aud.resize(layerAt.back(), 0);
            good.resize(layerAt.back(), 0);
        }
        if (ss.data) {   // the blocks check themselves
            std::vector<std::vector<uint8_t>> got;
            sr.unpack.feed(aud.data(), aud.size(), got);
            for (auto& m : got) {
                ss.dataBytes += m.size();
                sr.messages.push_back(std::move(m));
            }
            while (sr.messages.size() > 4096) sr.messages.erase(sr.messages.begin());   // nobody is taking them
            return;
        }
        if (sr.music4) {
            const int packets = G / kMusic4Groups;
            if (idx == earlySlot) { if (ss.controlOk) skip.early(sr.ctl, kbps, aud, good, packets); return; }
            if (idx == sel && earlySlot >= 0 && ss.controlOk) skip.live(sr.ctl.superframe, kbps, aud, good, packets);
            if (idx == sel && skip.ahead()) { playAhead(packets, ss.controlOk); ss.audioLayersOk = p.audioLayers; return; }
            const size_t had = sr.audio.size();
            int ok = 0;
            rxprof::RxStage stage(rxprof::Codec);
            if (sr.pool) {
                const size_t head = poolHeaderBytes(p.slots, packets);
                const bool sizes = aud.size() >= head && std::find(good.begin(), good.begin() + (long)head, 0) == good.begin() + (long)head;
                size_t o = head;
                for (int k = 0; k < packets; k++) {
                    size_t at = 0, len = 0;
                    for (int s = 0; sizes && s < p.slots; s++) {
                        const size_t n = aud[2 * ((size_t)k * (size_t)p.slots + (size_t)s)] | (size_t)aud[2 * ((size_t)k * (size_t)p.slots + (size_t)s) + 1] << 8;
                        if (s == idx) { at = o; len = n; }
                        o += n;
                    }
                    const bool whole = sizes && len && at + len <= aud.size() && std::find(good.begin() + (long)at, good.begin() + (long)(at + len), 0) == good.begin() + (long)(at + len);
                    if (!whole) sr.music4->lost();
                    if (whole && sr.music4->packet(&aud[at], len)) ok++;
                    else ss.groupsConcealed += kMusic4Groups;
                }
                sr.music4->read(sr.audio);
                if (idx == sel) skip.blend(sr.audio, had);
                ss.audioLayersOk = ok == packets ? p.audioLayers : 0;
                return;
            }
            for (int k = 0; k < packets; k++) {
                const size_t o = (size_t)k * packet;
                const bool whole = o + packet <= aud.size() && std::find(good.begin() + (long)o, good.begin() + (long)(o + packet), 0) == good.begin() + (long)(o + packet);
                if (!whole) sr.music4->lost();
                if (whole && sr.music4->packet(&aud[o], packet)) ok++;
                else ss.groupsConcealed += kMusic4Groups;
            }
            sr.music4->read(sr.audio);
            if (idx == sel) skip.blend(sr.audio, had);
            ss.audioLayersOk = ok == packets ? p.audioLayers : 0;   // it comes whole or not at all
            return;
        }
        std::vector<std::vector<Packet>> groups;
        unpackAudio(aud.data(), aud.size(), sr.pi, sr.layers, G, groups);
        for (int l = 0; l < sr.layers; l++) {
            const size_t sz = (size_t)sr.pi.layerBytes[l];
            for (int g = 0; g < G; g++) {
                // a packet is good when every code block covering its bytes converged
                bool ok = true;
                for (size_t i = layerAt[(size_t)l] + (size_t)g * sz, e = i + sz; i < e; i++) ok = ok && good[i];
                if (!ok) groups[g][l].clear();
            }
        }
        int minLayers = sr.layers;
        for (int g = 0; g < G; g++) {
            int have = 0;
            while (have < sr.layers && !groups[g][have].empty()) have++;
            minLayers = std::min(minLayers, have);
            if (have == 0) ss.groupsConcealed++;
            { rxprof::RxStage st(rxprof::Codec); sr.dec->decodeGroup(groups[g], sr.audio); }
        }
        ss.audioLayersOk = minLayers;
    }

    static constexpr int kMaxBlind = 3;

    // Goes to the sound of KAAL-M2, after what came before it.
    void m2Start() {
        SlotRx& sr = *slots[0];
        if (sr.m2) return;
        sr.endMusic4();
        sr.dec.reset();
        if (sr.channels) rechannel(sr.audio, sr.channels, 2);
        sr.channels = 2;
        sr.rate = 0;
        sr.newer = SlotRx::kM2Codec;
        sr.m2 = std::make_unique<M2Player>(backupCodec, p.netKbps);
    }
    // The piece that ended in this frame.
    void m2Piece(const M2Piece& d) {
        const int64_t n = m2->next++;
        picsBefore = pics.completeCount();
        if (!m2->numbered) return;
        m2Start();
        SlotRx& sr = *slots[0];
        KaalmSlotStatus& ss = st.slots[0];
        const auto anything = [](const std::vector<uint8_t>& v, size_t from) { return std::any_of(v.begin() + (long)from, v.end(), [](uint8_t b) { return b != 0; }); };
        // Zeros are no piece: the sender fills the superframes before the first one and after the last one with them.
        if ((d.backupOk && !anything(d.backup, 0)) || (d.fullOk && !anything(d.full, 0))) {
            sr.m2->finish(sr.audio);
            ss.playing = M2Sound::None;
            m2->numbered = false;   // the next programme counts anew, and the superframes heard since belong to its first pieces
            return;
        }
        if (d.fullOk) for (int i = 0; i < m2Profile().pictureRecords(); i++) { const uint8_t* r = &d.full[m2Profile().pictureAt(i)]; pics.addRecord(r); known.picture(r); }
        const uint8_t* full = d.fullOk && kHasMusic4 ? d.full.data() : nullptr;
        const uint8_t* backup = d.backupOk && backupCodec.decoder && anything(d.backup, kControlBytes) ? d.backup.data() + kControlBytes : nullptr;
        const uint64_t f0 = sr.m2->fullPieces, b0 = sr.m2->backupPieces, l0 = sr.m2->lostPieces;
        { rxprof::RxStage stage(rxprof::Codec); sr.m2->piece(n, full, backup, sr.audio); }
        ss.playing = sr.m2->playing();
        ss.piecesFull += sr.m2->fullPieces - f0;
        ss.piecesBackup += sr.m2->backupPieces - b0;
        ss.piecesLost += sr.m2->lostPieces - l0;
        ss.groupsConcealed += (sr.m2->lostPieces - l0) * kMusic4Groups;
        ss.audioLayersOk = full ? p.audioLayers : 0;
        ss.unsupported = !kHasMusic4 && !backupCodec.decoder;
    }
    void m2Missing() {
        m2Piece(m2->dec.pushMissing());
        m2->at += frameSamples;
    }
    void m2Lost() { if (m2) m2->placed = false; }   // the next frame may be any
    // A frame of KAAL-M2, or the time of one (not good). Superframes in between that nobody saw go in as missing, so the parts of every piece stay in step.
    void m2Frame(const OfdmStreamFrame& f) {
        KaalmSlotStatus& ss = st.slots[0];
        M2Rx& m = *m2;
        const double off = (double)f.startSample - m.at;
        const int64_t apart = std::llround(off / frameSamples);   // superframes between the last one and this one
        const bool near = m.placed && apart >= -1 && apart <= M2Player::kMaxGap;
        ss.levelsOk = 0;
        for (bool& ok : ss.levelOk) ok = false;
        ss.controlOk = false;
        if (!f.good) {
            ss.superframesFailed++;
            ss.audioLayersOk = 0;
            if (near) for (int64_t k = 0; k <= apart; k++) m2Missing();
            else m.placed = false;
            return;
        }
        M2Piece b = m.dec.backupOf(f.frame.llr);
        ss.levelOk[0] = b.backupOk;
        ss.codewordsOk += b.backupOk;
        ss.codewordsBad += !b.backupOk;
        if (b.backupOk) { ss.levelOkCount[0]++; ss.superframesDecoded++; } else ss.superframesFailed++;
        ControlBlock cb;
        const bool told = b.backupOk && ControlBlock::unpack(b.backup.data(), cb);
        bool known = near && std::fabs(off - (double)apart * frameSamples) < 2 * oc.cpLen;
        int64_t gap = apart;
        if (told && m.numbered) {
            gap = (int64_t)cb.superframe - m.next;
            known = gap >= -1 && gap <= M2Player::kMaxGap;
        }
        if (!known) {   // another programme, or after a gap of unknown length: the pieces begun before are gone
            m.dec.reset();
            m.numbered = false;
            gap = 0;
        }
        m.placed = true;
        if (gap >= 0) {
            for (int64_t k = 0; k < gap; k++) m2Missing();
            if (told) { m.next = cb.superframe; m.numbered = true; readControl(0, b.backup); }
            const M2Piece d = m.dec.push(f.frame.llr, &b);
            ss.levelOk[1] = d.fullOk;
            (d.fullOk ? ss.codewordsOk : ss.codewordsBad) += (uint64_t)m.dec.format().full().levels()[0].codewords;
            if (d.fullOk) { ss.levelOkCount[1]++; if (b.backupOk) ss.superframesFull++; }
            m2Piece(d);
        }   // else its time has been counted as missing already (a wrong lock between the two): the next one is in step again
        m.at = (double)f.startSample + frameSamples;
        ss.levelsOk = ss.levelOk[0] + ss.levelOk[1];
        decoding = ss.levelsOk > 0;
        blind = decoding ? 0 : blind + 1;
        if (decoding) stream->confirm();
        if (decoding || !points) keepPoints(f.frame.eqCells);   // a frame of which nothing was read (half of it after the end of the signal) shows no signal
    }

    void onFrame(const OfdmStreamFrame& f) {
        st.superframes++;
        picsBefore = pics.completeCount();
        // gap since the previous frame (relock after a long dropout): conceal the missing superframes
        if (haveLast && f.startSample > lastStart) {
            const long long gaps = (long long)std::llround((double)(f.startSample - lastStart) / frameSamples) - 1;
            for (long long k = 0; k < std::min<long long>(gaps, 10); k++)
                for (int s = 0; s < p.slots; s++) if (s != sel || !skip.ahead()) concealGroups(s, p.groupsPerSuperframe());   // ahead: it goes on where it was
            if (gaps > 0) st.lostSuperframes += (uint64_t)gaps;
        }
        lastStart = f.startSample;
        frameAt = (double)f.startSample / frameSamples;
        haveLast = true;
        if (!f.good) {
            decoding = false;
            st.lostSuperframes++;
            if (isM2()) { m2Frame(f); return; }
            for (int s = 0; s < p.slots; s++) {
                KaalmSlotStatus& ss = st.slots[s];
                ss.levelsOk = 0;
                for (int l = 0; l < kMaxLevels; l++) ss.levelOk[l] = false;
                ss.controlOk = false;
                ss.audioLayersOk = 0;
                ss.superframesFailed++;
                concealGroups(s, p.groupsPerSuperframe());
            }
            return;
        }
        unheard = 0;
        if (f.signal != signal) useSignal(f.signal);
        st.snrDb = st.snrDb == 0 ? f.frame.snrDb : 0.7f * st.snrDb + 0.3f * f.frame.snrDb;
        if (isM2()) { m2Frame(f); return; }
        for (int s = 0; s < p.slots; s++) decodeSlot(s, f, s == sel || s == earlySlot || st.slots[s].data);
        followEarly();
        decoding = false;
        for (int s = 0; s < p.slots; s++) decoding = decoding || st.slots[s].controlOk;
        blind = decoding ? 0 : blind + 1;
        if (decoding) stream->confirm();
        if (earlySlot >= 0) playSlot(earlySlot);   // into the store
        playSlot(sel);
        for (int s = 0; s < p.slots; s++)
            if (s != sel && st.slots[s].data) playSlot(s);
        if (decoding || !points) keepPoints(f.frame.eqCells);   // a frame of which nothing was read (half of it after the end of the signal) shows no signal
    }

    void keepPoints(const std::vector<std::complex<float>>& cells) {
        if (cells.empty()) return;
        if (pointSlot.size() != cells.size()) pointSlot = slotOfCells(cells.size(), p.slots);
        std::vector<size_t> have((size_t)p.slots, 0), taken((size_t)p.slots, 0);
        for (uint8_t s : pointSlot) have[s]++;
        auto out = std::make_shared<std::vector<std::vector<std::complex<float>>>>((size_t)p.slots);
        std::vector<size_t> seen((size_t)p.slots, 0);
        for (size_t i = 0; i < cells.size(); i++) {
            const size_t s = pointSlot[i], step = std::max<size_t>(1, have[s] / 600);
            if (seen[s]++ % step == 0 && (*out)[s].size() < 600) (*out)[s].push_back(cells[i]);
        }
        points = out;
    }

    void pump() {
        OfdmStreamFrame f;
        while (stream->pop(f)) {
            onFrame(f);
            // only the played slot's audio is ever taken: a slot played once kept its decoder and filled its buffer for good (about 1 MB per bad superframe)
            for (size_t s = 0; s < slots.size(); s++) if ((int)s != sel) slots[s]->audio.clear();
        }
        if (blind >= kMaxBlind) {   // a station a few kHz off can look locked (the tracker's quality estimate stays just above its floor) and never decode: search again
            stream->reset();
            haveLast = false;
            blind = 0;
            m2Lost();
        }
        if (earlySlot >= 0 && unheard > (uint64_t)(SkipStore::kMaxGap + 1) * (uint64_t)frameSamples) leaveSkip();
        const OfdmStreamStatus& os = stream->status();
        st.locked = os.locked;
        st.cfoHz = os.cfoHz;
        st.driftPpm = os.driftPpm;
        st.searches = os.searches;
        st.relocks = os.relocks;
        st.needsSampleRate = os.newerFormat && os.newerWord >= 0 ? tooWide[(size_t)os.newerWord] : 0;
        st.newerFormat = os.newerFormat && !st.needsSampleRate;
        st.selectedSlot = sel;
    }
};

KaalmReceiver::KaalmReceiver(ProfileId id, int sampleRate) : p_(new Impl(id, sampleRate)) {}
KaalmReceiver::~KaalmReceiver() = default;
std::string versionNeededText(const KaalmSlotStatus& s) {
    if (!s.unsupported) return std::string();
    uint8_t ma = 0, mi = 0;
    appVersion(ma, mi);
    char t[160];
    if (s.senderMajor > ma || (s.senderMajor == ma && s.senderMinor > mi))
        std::snprintf(t, sizeof t, "This signal needs OnAir KAAL %d.%d or newer (you have %d.%d).", s.senderMajor, s.senderMinor, ma, mi);
    else
        std::snprintf(t, sizeof t, "This signal needs a newer OnAir KAAL (you have %d.%d).", ma, mi);
    return t;
}

std::string sentWithText(const KaalmSlotStatus& s) {
    if (s.senderMajor == 0 && s.senderMinor == 0) return std::string();
    return "sent with KAAL " + std::to_string(s.senderMajor) + "." + std::to_string(s.senderMinor);
}

const BroadcastProfile& KaalmReceiver::profile() const { return p_->p; }

void KaalmReceiver::reset() {
    const int sel = p_->sel;
    const ProfileId id = p_->opened;
    const int rate = p_->rate;
    const M2BackupCodec codec = p_->backupCodec;
    p_.reset(new Impl(id, rate));
    p_->backupCodec = codec;
    selectSlot(sel);
}

void KaalmReceiver::retuned(double deltaHz) {
    Impl& m = *p_;
    // a small step keeps a working lock; anything the receiver is not decoding is dropped, so the new tuning is searched from the start
    const bool hard = std::fabs(deltaHz) >= m.p.channelHz() || (deltaHz != 0 && !m.decoding);
    m.stream->retuned(deltaHz, hard);
    if (!hard) { m.pump(); return; }
    m.leaveSkip();
    m.m2Lost();
    if (m.m2) m.m2->numbered = false;
    for (auto& s : m.slots) { s->dropMusic4(); s->audio.clear(); s->before = Before(); }
    m.known = KnownBits(m.p.superframeSeconds(), m.isM2() ? m2ProfileOf(m.p).spread - 1 : 0);
    m.haveLast = false;
    m.blind = 0;
    m.pump();
}

void KaalmReceiver::selectSlot(int slot) {
    if (slot < 0 || slot >= p_->p.slots) return;
    if (slot != p_->sel) p_->leaveSkip();
    if (slot != p_->sel) for (auto& s : p_->slots) s->dropMusic4();   // picked again later, it would go on with the sound of then
    p_->sel = slot;
    p_->st.selectedSlot = slot;
}
int KaalmReceiver::selectedSlot() const { return p_->sel; }
void KaalmReceiver::setBackupCodec(const M2BackupCodec& c) { p_->backupCodec = c; }
void KaalmReceiver::setKnownBits(bool on) { p_->useKnown = on; }
void KaalmReceiver::setAidedPasses(int n) { p_->aidedPasses = std::max(0, n); }

void KaalmReceiver::feed(const float* x, size_t n) {
    p_->unheard += n;
    p_->stream->feed(x, n);
    p_->pump();
}

void KaalmReceiver::feedBaseband(const std::complex<float>* iq, size_t n) {
    if (!p_->baseband && p_->hasLevels()) {   // a stream takes one kind of input for its whole life
        p_->baseband = true;
        p_->stream = p_->makeStream();
    }
    // The baseband goes up to the OFDM's centre frequency as a complex signal and stays complex (feeding the real part would fold the band at DC for a negative carrier offset).
    std::vector<std::complex<float>> x(n);
    for (size_t i = 0; i < n; i++) x[i] = iq[i] * p_->osc[(size_t)((p_->bbCount + i) % p_->osc.size())];
    p_->bbCount += n;
    p_->unheard += n;
    p_->stream->feedComplex(x.data(), n);
    p_->pump();
}

const KaalmStatus& KaalmReceiver::status() const { return p_->st; }
SkipState KaalmReceiver::skipState() const {
    SkipState s;
    if (p_->earlySlot < 0) return s;
    s.offered = true;
    s.possible = p_->skip.possible();
    s.ahead = p_->skip.ahead();
    s.title = p_->skip.nextTitle();
    s.number = p_->skip.heardNumber();
    s.slot = p_->earlySlot;
    return s;
}
bool KaalmReceiver::skip(std::vector<float>* unplayed) {
    Impl& m = *p_;
    SlotRx& sr = *m.slots[(size_t)m.sel];
    std::vector<float>& old = unplayed ? *unplayed : sr.audio;
    if (m.earlySlot < 0 || !m.skip.possible(std::max(SkipStore::kNeed, (int64_t)old.size() / 2))) return false;
    std::vector<float> after;
    if (m.skip.ahead()) after = m.skip.following();
    else if (sr.music4) { sr.music4->finish(); sr.music4->read(after); }   // it is made anew for the live sound
    m.skip.skip(old, after);
    return true;
}
bool KaalmReceiver::backToLive(std::vector<float>* unplayed) {
    Impl& m = *p_;
    if (!m.skip.ahead()) return false;
    SlotRx& sr = *m.slots[(size_t)m.sel];
    sr.music4 = m.skip.goLive(unplayed ? *unplayed : sr.audio, m.skip.following());
    return true;
}
std::shared_ptr<const std::vector<std::vector<std::complex<float>>>> KaalmReceiver::constellation() const { return p_->points; }

std::vector<std::vector<uint8_t>> KaalmReceiver::takeData(int slot) {
    std::vector<std::vector<uint8_t>> out;
    out.swap(p_->slotAt(slot).messages);
    return out;
}

std::vector<float> KaalmReceiver::takeAudio(int slot) {
    SlotRx& s = p_->slotAt(slot);
    std::vector<float> out;
    out.swap(s.audio);
    return out;
}
int KaalmReceiver::audioChannels(int slot) const {
    const auto& s = p_->slotAt(slot);
    if (s.channels) return s.channels;
    // a station that is not being played: its control block says it all the same
    const int c = s.haveCtl ? s.ctl.audioChannels & ~kChannelFlags : 0;
    return c == 1 || c == 2 ? c : 0;
}
// Music version 4 is heard one packet after it came. What belongs to the sound waits with it: until the next superframe, the steps all of this comes in.
StationMetadata KaalmReceiver::metadata(int slot) const {
    const SlotRx& s = p_->slotAt(slot);
    StationMetadata m = s.meta.metadata();
    if (s.saysMusic4() && s.before.valid && !s.before.nowPlaying.empty()) m.nowPlaying = s.before.nowPlaying;
    if (p_->skip.ahead() && (slot < 0 || slot == p_->sel)) m.nowPlaying = p_->skip.heardTitle();
    return m;
}
GuideView KaalmReceiver::guide(int slot) const {
    const SlotRx& s = p_->slotAt(slot);
    const double sf = profile().superframeSeconds();
    if (p_->skip.ahead() && (slot < 0 || slot == p_->sel)) return p_->skip.guide(s.guide.view(s.lastSf, 0, sf));
    if (!s.saysMusic4()) return s.guide.view(s.lastSf, 0, sf);
    if (s.before.valid) {
        const GuideView v = s.before.guide.view(s.lastSf - 1, sf - kMusic4Seconds, sf);
        if (v.valid) return v;
    }
    GuideView v = s.guide.view(s.lastSf, 0, sf);
    v.elapsedSec = std::max(0.0, v.elapsedSec - kMusic4Seconds);
    return v;
}
std::vector<Picture> KaalmReceiver::pictures(int) const {
    std::vector<Picture> v = p_->pics.pictures();   // the newest at the end
    v.resize(v.size() - std::min(v.size(), p_->picsHeld()));
    return v;
}
size_t KaalmReceiver::pictureCount() const { return p_->pics.completeCount() - p_->picsHeld(); }
bool KaalmReceiver::lastControl(ControlBlock& out, int slot) const {
    const SlotRx& s = p_->slotAt(slot);
    if (!s.haveCtl) return false;
    out = s.ctl;
    return true;
}

KaalmAutoReceiver::KaalmAutoReceiver() { nextTry_ = 4 * 115200; }

bool KaalmAutoReceiver::discover() {
    struct H { ProfileId id; int K; };
    std::vector<H> hyp;
    for (int c = 0; c < kNumStationRates; c++)
        for (int n = 1; n <= kMaxStations; n++) {
            BroadcastProfile p;
            if (multiSlotProfile(n, (StationRate)c, p)) hyp.push_back({p.id, p.numCarriers});
        }
    std::stable_sort(hyp.begin(), hyp.end(), [](const H& a, const H& b) { return a.K < b.K; });
    int lockedK = -1, deadK = -1;
    for (const H& h : hyp) {
        if (h.K == deadK) continue;
        auto rx = std::make_unique<KaalmReceiver>(h.id);
        for (size_t i = 0; i < buf_.size(); i += 9600) rx->feed(buf_.data() + i, std::min<size_t>(9600, buf_.size() - i));
        ControlBlock cb;
        if (rx->lastControl(cb, 0) && cb.profile == (uint8_t)h.id) {
            rate_ = multiSlotRate(h.id);
            rx_ = std::move(rx);
            rx_->selectSlot(std::min(sel_, rx_->profile().slots - 1));
            return true;
        }
        if (h.K != lockedK) {   // first hypothesis of this width: no frame at all means the width is not there
            if (rx->status().superframes == 0) deadK = h.K; else lockedK = h.K;
        }
    }
    return false;
}

void KaalmAutoReceiver::feed(const float* x, size_t n) {
    if (rx_) { rx_->feed(x, n); return; }
    buf_.insert(buf_.end(), x, x + n);
    if (buf_.size() < nextTry_) return;
    if (discover()) {
        std::vector<float> keep;
        keep.swap(buf_);
        rx_->reset();   // replay from the start so the audio and metadata of the buffered superframes are not lost
        rx_->selectSlot(sel_ < rx_->profile().slots ? sel_ : 0);
        for (size_t i = 0; i < keep.size(); i += 9600) rx_->feed(keep.data() + i, std::min<size_t>(9600, keep.size() - i));
        return;
    }
    nextTry_ = buf_.size() + 2 * 115200;
    const size_t cap = 12 * 115200;   // keep the newest 12 superframes while searching
    if (buf_.size() > cap) { buf_.erase(buf_.begin(), buf_.end() - cap); nextTry_ = buf_.size() + 2 * 115200; }
}

}  // namespace dect2::kaalm
