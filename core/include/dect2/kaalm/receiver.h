// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M receiver: endless 48 kHz input -> lock, per-slot layered audio, metadata and pictures.
//
//   KaalmReceiver rx(ProfileId::Layered2x24);
//   rx.selectSlot(0);
//   rx.feed(samples, n);                         // real passband audio, or feedBaseband() with complex baseband (both 48 kHz)
//   std::vector<float> pcm = rx.takeAudio();     // interleaved 48 kHz, audioChannels() channels
//   rx.status(); rx.metadata(); rx.pictures();
//
// The whole channel is demodulated once per superframe (OfdmStream); the selected slot is decoded level by level with successive
// cancellation (level l re-uses the hard bits of the decoded lower levels when they all converged, otherwise the plain soft bits).
// Audio packets whose bytes fall inside a failed level are dropped, the layered decoder plays whatever layers arrived and conceals a
// group without layer 0. A lost superframe (fade, dropout) is concealed group by group, so the audio stays continuous.
// A service with KAVA music version 4 (music4.h) is heard 1.36 s after it came; now playing, guide() and pictures() wait for the sound.
// KAAL-M2 (m2.h, ProtectionLevel::StrongBackup): a piece of the sound comes full, as a backup (setBackupCodec) or not at all, and the sound changes between
// the two without a jump. Level 0 of the slot status is then the backup, level 1 the full part.
// The other slots' base level is decoded as well (cheap) so that the service table can list every slot name.
#pragma once
#include "dect2/kaalm/framing.h"
#include "dect2/kaalm/guide.h"
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/kava_codec.h"
#include "dect2/kaalm/ofdm_stream.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dect2::kaalm {

struct KaalmSlotStatus {
    bool controlOk = false;                 // a valid control block was read in the last superframe
    int levelsOk = 0;                       // levels of the last superframe whose codewords all converged
    int levels = 0;
    bool levelOk[kMaxLevels] = {};          // per level (0 = most robust)
    int audioLayersOk = 0;                  // audio layers received in the last superframe (smallest over its groups)
    uint64_t superframesDecoded = 0;        // superframes with at least level 0 ok
    uint64_t superframesFull = 0;           // all levels ok
    uint64_t knownTried = 0, knownSaved = 0;   // failed pieces tried again with known bits (known.h), and those that decoded so
    uint64_t superframesFailed = 0;         // level 0 failed
    uint64_t levelOkCount[kMaxLevels] = {}; // superframes in which each level converged (selected slot only: other slots run level 0)
    uint64_t codewordsOk = 0, codewordsBad = 0;   // totals over all levels
    uint64_t groupsConcealed = 0;           // 40 ms groups without a layer 0 (frame lost or level 0 failed)
    std::string name, callsign;             // service table entry
    int kbps = 0;                           // this service's own audio rate when the services differ, else 0
    bool data = false;                      // a data service (data_stream.h): its bytes come from takeData(), it has no audio
    uint64_t dataBytes = 0;                 // received in whole messages so far
    ServiceTheme theme = ServiceTheme::None;   // the look the service asks for; every station's, played or not
    int senderMajor = 0, senderMinor = 0;   // version of the app that sent it (control block, from 1.9); 0.0 = older or not known yet
    int earlyOf = -1;                       // not a station: the early copy of that slot's song list (skip_store.h)
    bool hasBackup = false;                 // a KAAL-M2 signal: the next four are its own
    M2Sound playing = M2Sound::None;        // what the newest sound came from (Lost: the gap is covered)
    uint64_t piecesFull = 0, piecesBackup = 0, piecesLost = 0;   // of 1.36 s of sound each, counted when they come, one piece before they are heard
    bool unsupported = false;               // the control block reads but its audio uses something this build cannot play (a newer sender)
};

// Plain words for the receiver status: "This signal needs OnAir KAAL 1.9 or newer (you have 1.8)." when the slot is unsupported (empty otherwise),
// and "sent with KAAL 1.9" when the sender's version is known (empty otherwise).
std::string versionNeededText(const KaalmSlotStatus& s);
std::string sentWithText(const KaalmSlotStatus& s);

struct KaalmStatus {
    bool locked = false;
    double cfoHz = 0;
    double driftPpm = 0;
    float snrDb = 0;                        // band SNR estimate, smoothed over the last superframes
    uint64_t superframes = 0;               // demodulated frames (good or not)
    uint64_t lostSuperframes = 0;           // bad frames plus gaps
    uint64_t searches = 0, relocks = 0;
    int selectedSlot = 0;
    bool newerFormat = false;               // a KAAL signal is there whose protection level or format this build does not know: it needs a newer version
    int needsSampleRate = 0;                // a signal of this bitrate is there at a level too wide for this receiver: one opened at this sample rate decodes it (0: none)
    std::vector<KaalmSlotStatus> slots;
};

// The listener's Skip on a station that also sends an early copy of its song list (skip_store.h).
struct SkipState {
    bool offered = false;    // the selected slot has an early copy
    bool possible = false;   // the next song has begun to arrive: skip() works
    bool ahead = false;      // what is heard comes from the early copy
    std::string title;       // of the song skip() goes to, "" until known
    int number = -1;         // the song counter of what is heard (GuideView::counter), -1 unknown
    int slot = -1;           // the one that carries the early copy
};

// Finds and decodes both code families of its profile (profile.h) by itself, and every protection level of the strong one (protectionLevels), also when the
// sender changes family or level.
class KaalmReceiver {
public:
    // sampleRate: of the input (48000 times a power of two); 0 = the id's own (profileById(id).sampleRate). Levels too wide for it are not looked for
    // (LevelInfo::sampleRate), so a higher one than the id's own is needed for the widest levels of 32 and 72 kbit/s. Throws std::invalid_argument when the id's own signal does not fit.
    explicit KaalmReceiver(ProfileId id = ProfileId::Layered2x24, int sampleRate = 0);
    ~KaalmReceiver();
    // The profile with the code family and protection level of the signal last received (the first family until something is). The id is then the one of
    // that level's row, not always the one the receiver was opened with.
    const BroadcastProfile& profile() const;
    void reset();
    // Slot whose audio, metadata and pictures are decoded in full (others: service table only). Clears nothing.
    void selectSlot(int slot);
    // The radio's centre moved by deltaHz. A move smaller than the channel keeps the lock and shifts the carrier offset; a larger one drops the lock and
    // the undelivered audio at once (the stream now holds another station, or none).
    void retuned(double deltaHz);
    int selectedSlot() const;
    // Aided channel re-estimation passes between levels (default 1; 0 = off). For measurements.
    void setAidedPasses(int n);
    // Pieces that fail are tried again with the bytes that can be told beforehand (known.h; default on). For measurements.
    void setKnownBits(bool on);
    // The decoder for the backup audio of KAAL-M2. Without one only its full sound is played. Takes effect with the next start of the sound; reset() keeps it.
    void setBackupCodec(const M2BackupCodec& c);

    void feed(const float* passband, size_t n);
    // Complex baseband at the receiver's sample rate as produced by Generator::renderBaseband (the channel centre at 0 Hz).
    void feedBaseband(const std::complex<float>* iq, size_t n);

    const KaalmStatus& status() const;
    SkipState skipState() const;
    // Plays the song after the one being heard, from its start, out of what was received early; it works again while ahead. `unplayed`: the sound (stereo) taken but not
    // heard yet; it is replaced by as much of the new sound, with 40 ms of overlap. Null: there is none. False and nothing changed when it is not possible (yet).
    // metadata() and guide() of the selected slot follow what is heard. A hard retune, selectSlot to another one and a signal lost for 10 superframes go back to live.
    bool skip(std::vector<float>* unplayed = nullptr);
    bool backToLive(std::vector<float>* unplayed = nullptr);   // false when not ahead
    // The received data points of each station (equalised cells, unit average power), from the last good superframe: what a constellation
    // view draws. At most 600 per station, spread over the frame. Empty until the first good superframe.
    std::shared_ptr<const std::vector<std::vector<std::complex<float>>>> constellation() const;
    // Decoded audio of a slot (default: the selected one) since the last call; interleaved samples at 48 kHz.
    std::vector<float> takeAudio(int slot = -1);
    // The messages of a data service since the last call. Data services are decoded whichever slot is selected.
    std::vector<std::vector<uint8_t>> takeData(int slot);
    int audioChannels(int slot = -1) const;     // 0 until the first control block of the slot was read
    StationMetadata metadata(int slot = -1) const;
    // The song guide of a slot (guide.h): empty (valid = false) until the transmitter's clock chunk was read. Elapsed time is as of the newest control block.
    GuideView guide(int slot = -1) const;
    // Completely received pictures (all chunks present, in order of completion).
    std::vector<Picture> pictures(int slot = -1) const;
    size_t pictureCount() const;   // how many pictures() would return, without assembling them
    // Control block of the last good superframe of a slot.
    bool lastControl(ControlBlock& out, int slot = -1) const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// Receiver that learns the many-station layout (number of stations N and the rate, profile.h) from the signal: it buffers the
// first superframes, finds the occupied width with one cheap decode per width (hypotheses sharing a width share the lock verdict),
// then accepts the (N, rate) whose slot-0 control block passes its CRC and names itself in the profile byte. From then on it behaves
// like the KaalmReceiver of that profile (receiver()): slots 0..N-1 give names, callsigns, now-playing and the audio of each station.
class KaalmAutoReceiver {
public:
    KaalmAutoReceiver();
    void feed(const float* passband, size_t n);
    bool found() const { return rx_ != nullptr; }
    int stations() const { return found() ? rx_->profile().slots : 0; }
    StationRate stationRate() const { return rate_; }
    double channelHz() const { return found() ? rx_->profile().channelHz() : 0; }
    KaalmReceiver* receiver() { return rx_.get(); }
    int selectedSlot() const { return sel_; }
    void selectSlot(int s) { sel_ = s; if (rx_) rx_->selectSlot(s); }
private:
    std::vector<float> buf_;
    std::unique_ptr<KaalmReceiver> rx_;
    StationRate rate_ = StationRate::K4;
    int sel_ = 0;
    size_t nextTry_ = 0;
    bool discover();
};

}  // namespace dect2::kaalm
