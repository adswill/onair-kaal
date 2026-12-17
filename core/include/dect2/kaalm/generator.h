// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M transmit chain: profile + per-slot audio + metadata + pictures -> real passband audio (48 kHz) or complex baseband.
//
//   Generator g; g.setProfile(ProfileId::Layered2x24); g.setSlot(0, src); g.setMetadata(md); g.setPictures(pics);
//   std::vector<float> audio = g.render();
// Each slot's audio is encoded once with the layered music codec, cut into 2.4 s superframes (60 groups of 40 ms), packed into the
// slot payload (framing.h), split over the multilevel codeword sets (multilevel.h) and modulated by the OFDM modem (ofdm.h). The
// output has one 2.4 s superframe per 2.4 s of the longest slot input; shorter inputs continue with silence.
#pragma once
#include "dect2/kaalm/data_stream.h"
#include "dect2/kaalm/framing.h"
#include "dect2/kaalm/guide.h"
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/multilevel.h"
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace dect2::kaalm {

struct SlotInput {
    std::vector<float> pcm;     // interleaved samples at 48 kHz in [-1, 1]
    int channels = 2;           // 1 or 2
    std::string name;           // service table name (16)
    std::string callsign;       // (12)
    int kbps = 0;               // audio rate of this service; 0 = the channel's. Others share the channel (framing.h, ratesFit)
    std::vector<uint8_t> music4;        // ready packets of KAVA music version 4 (music4.h), one after the other, one for every 1.36 s: sent as they are; pcm only sets the length. Only where music4PacketsPerSuperframe() is not 0, and exactly enough for the whole render
    std::vector<uint32_t> music4Sizes;  // ProtectionLevel::StrongPool only (and there always): the size of each packet in music4 (Music4Pool)
    std::vector<uint8_t> backup;        // ProtectionLevel::StrongBackup only: ready packets of the backup audio (kM2BackupAudioBytes each, M2BackupCodec), one for every one in music4, or none at all: then the backup only says the names
    std::shared_ptr<DataPacker> data;   // set: a data service (data_stream.h) of that rate; pcm only sets the length
};

// Packets of KAVA music version 4 in one superframe of a service with this audio rate in this channel (1 or 2); 0: the new sound cannot go out
// there (the first code family, a narrow old profile, another rate).
size_t music4PacketsPerSuperframe(const BroadcastProfile& channel, int kbps);

struct RenderStats {
    int superframes = 0;
    double audioSeconds = 0;     // length of the output
    double wallSeconds = 0;      // time spent in render()
    double realtimeFactor = 0;   // audioSeconds / wallSeconds
    size_t pictureRecordsSent = 0;
};

class Generator {
public:
    Generator();
    // family: the code family to send (profile.h). Receivers older than the strong family do not lock on it. Throws std::invalid_argument when the profile has no such code.
    void setProfile(ProfileId id, CodeFamily family = CodeFamily::First);
    // The strong family at a protection level (profileWithLevel).
    // StrongBackup (KAAL-M2) sends ready packets only (SlotInput::music4 and backup). Every superframe holds parts of the last M2Profile::spread pieces: pass
    // m2State() on to the next generator, and end with flush().
    void setProfile(ProfileId id, ProtectionLevel level);
    const BroadcastProfile& profile() const { return p_; }
    // Slot i of the profile (throws std::out_of_range otherwise).
    void setSlot(int i, const SlotInput& in);
    // Same, reading a 16-bit PCM or float WAV file (mono or stereo, any rate: resampled to 48 kHz). Throws std::runtime_error on failure.
    void setSlotFromWav(int i, const std::string& path, const std::string& name, const std::string& callsign);
    void setMetadata(const StationMetadata& m) { md_ = m; }
    // The metadata of one slot, when it differs from the shared setMetadata (each slot has its own control stream, so its own name, callsign, now playing).
    void setSlotMetadata(int i, const StationMetadata& m) { slotMd_[i] = m; }
    // The name and metadata of one slot for the first superframes of the next render: the sound of the render before is still playing then
    // (music version 4 is heard later than it is sent). The ones of setSlot and setSlotMetadata follow.
    void setSlotBefore(int i, int superframes, const std::string& name, const StationMetadata& m) { slotBefore_[i] = {superframes, name, m}; }
    // The song guide of one slot (guide.h): the tracks of this render with their start times, then the ones that follow. Not set: no guide.
    void setSlotGuide(int i, const GuideSchedule& g) { slotGuide_[i] = g; }
    // Slot i (music packets) is the early copy of slot `of`: the songs of both, in the order they are played. ahead: the songs after the early copy's.
    void setSlotEarly(int i, int of, const std::vector<EarlySong>& early, const std::vector<EarlySong>& live, const GuideSchedule& ahead) { slotEarly_[i] = {of, early, live, ahead}; }
    void setPictures(const std::vector<Picture>& p) { pics_ = p; recs_.clear(); }
    // Letters shown on the waterfall (imprint.h), "" for none. Signals under 9 kHz wide never carry them.
    void setImprint(const std::string& text) { imprint_ = text; }
    // true: the codec's first bit stream even where the profile would use the shared-groups one: about 16x less encoding work for
    // about 0.6 dB less SNR; every receiver plays both (the control block says which)
    void setSimpleCodec(bool on) { simpleCodec_ = on; }
    void setUtcStart(uint32_t utcSeconds) { utc_ = utcSeconds; }
    // Tests: change every full control block before it is packed (to play a future sender: another version, a flag this build does not know).
    void setControlHook(std::function<void(ControlBlock&)> f) { controlHook_ = std::move(f); }
    // Tests: off = the compact control block without the version chunk (framing.h), scheduled exactly as 1.8 and older send it.
    void setVersionChunk(bool on) { versionChunk_ = on; }
    int superframes();
    // The picture and metadata carousels, the control block's superframe counter and the UTC time continue across render() calls
    // (a long programme rendered in segments keeps cycling through the records). Superframe index of the first frame of the next /
    // current render; resetCarousel() restarts from 0.
    uint64_t carouselPosition() const { return sfBase_; }
    void resetCarousel() { sfBase_ = 0; lastSf_ = 0; }
    // A new Generator per segment continues the carousels where the last one stopped: pass the sum of the earlier renders' superframes.
    void setCarouselPosition(uint64_t superframes) { sfBase_ = superframes; lastSf_ = 0; }
    // Real passband audio at 48 kHz (RMS 0.2).
    std::vector<float> render();
    // Complex baseband at 48 kHz: the passband signal's analytic form shifted to the channel centre.
    std::vector<cf> renderBaseband();
    // KAAL-M2: the pieces that are only partly sent after the last render. A new Generator per segment takes them over (after setProfile, beside
    // setCarouselPosition), and the signal is the same as that of one long render.
    M2Sender::State m2State() const { return m2_ ? m2_->state() : M2Sender::State(); }
    void setM2State(const M2Sender::State& s);
    // KAAL-M2: the end of a broadcast. The spread - 1 superframes that bring the last pieces whole; they count in carouselPosition(). Nothing for other signals.
    std::vector<float> flush();
    std::vector<cf> flushBaseband() { return toBaseband(flush()); }
    // Centre frequency of the occupied band in the passband output (Hz).
    double centerHz() const;
    const RenderStats& stats() const { return stats_; }
    // Level byte vectors of one superframe of one slot (what a receiver must recover): for tests. KAAL-M2: the backup and the full part of that piece.
    std::vector<std::vector<uint8_t>> slotLevelBytes(int slot, int superframe);
private:
    std::function<void(ControlBlock&)> controlHook_;
    bool versionChunk_ = true;
    bool simpleCodec_ = false;
    BroadcastProfile p_;
    std::vector<SlotInput> in_;
    StationMetadata md_;
    std::map<int, StationMetadata> slotMd_;
    struct Before { int superframes = 0; std::string name; StationMetadata md; };
    std::map<int, Before> slotBefore_;
    std::map<int, GuideSchedule> slotGuide_;
    struct Early { int of = 0; std::vector<EarlySong> early, live; GuideSchedule ahead; };
    std::map<int, Early> slotEarly_;
    std::vector<Picture> pics_;
    std::vector<std::array<uint8_t, kPictureRecordBytes>> recs_;   // pictureRecords(pics_), cut once (it was cut and CRC'd again for every station in every superframe)
    std::string imprint_;
    uint32_t utc_ = 0;
    uint64_t sfBase_ = 0;   // superframes sent by the renders before the current one
    uint64_t lastSf_ = 0;   // length of the current render
    RenderStats stats_;
    struct SlotState;
    std::vector<std::shared_ptr<SlotState>> st_;
    std::shared_ptr<M2Sender> m2_;   // KAAL-M2 only
    bool isM2() const { return isBackupLevel(p_.level); }
    std::vector<cf> toBaseband(const std::vector<float>& x) const;
    void prepare();
    void useProfile(const BroadcastProfile& p);
};

}  // namespace dect2::kaalm
