// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// The one receiver of the onair-kaal app: the same IQ goes to a music receiver for each of the five old profiles and to the KAAL-AM lane, all in
// parallel; the width variants get a receiver only when the cheap detector (width_detect.h) names them. The best lock drives the view; it switches only when another receiver is clearly better for a few seconds (no flip-flopping).
#pragma once
#include <cstdint>
#include "thumbs.h"
#include "lyrics.h"
#include "send_file.h"
#include "hf_lane.h"
#include "kams_lane.h"
#include "kasa_lane.h"
#include "lite_lane.h"
#include "lite_hf_lane.h"
#include "kacw_lane.h"
#include "kaps_lane.h"
#include "kasi_lane.h"
#include "kvoice_lane.h"
#include "kaanam_lane.h"
#include "kavl_lane.h"
#include "dect2/kaal/kaal_decoder.h"
#include "kaalm_rx.h"
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

class TvFrames;   // tv_link.h

enum class AutoKind { Searching, Music };

// One channel (slot) of the signal. Every slot of the locked signal is decoded for its metadata and guide, not only the one that is playing.
struct AutoStationTab {
    std::string name;                   // the tab title: the station's name (service table entry until the metadata arrives)
    bool live = false;                  // the slot's control block is decoded (it has audio)
    std::string callsign, nowPlaying, bio, serviceBio;   // bio: the station's; serviceBio: this service's own
    dect2::kaalm::ServiceTheme theme = dect2::kaalm::ServiceTheme::None;   // the look this service asks for
    std::string format;                 // "32 kbit/s stereo"
    dect2::kaalm::GuideView guide;      // this slot's own song guide (valid = false: none is sent)
};

struct AutoView {
    dect2::kaalm::SkipState skip;   // KaalmRxView::skip of a KAAL-M station
    AutoKind kind = AutoKind::Searching;
    std::string profileText;            // for a tooltip only
    std::string broadcastName;   // the whole station; stationName is the selected service
    std::string stationName, callsign, nowPlaying, bio, country, language;
    std::string serviceBio;             // the selected service's own bio (bio is the station's); empty when the service sends none
    dect2::kaalm::ServiceTheme theme = dect2::kaalm::ServiceTheme::None;   // the selected service's look
    std::string format;                 // of the station being heard: "32 kbit/s stereo"
    std::string status;                 // while nothing is picked: "Searching..." / "Found signal, syncing..."; picked but silent yet: "Locked, buffering..."
    std::string sentWith;               // of the station being heard: "sent with KAAL 1.9" (empty: an older sender, or not known yet)
    std::string quality;                // "Mono" / "Stereo" / "Full quality"
    float snrDb = 0, signal = 0;        // signal 0..1 for the bar
    uint64_t concealed = 0;
    uint64_t soundGaps = 0;             // times the speaker ran dry: the sound came too late
    double bandwidthHz = 0;
    std::string levelName;              // the protection level of the received signal, "extra weak" (empty: a signal without levels)
    double detectedWidthHz = 0;         // the occupied width the detector measures on the input (0: nothing seen), shown by the Receive box before a lock
    double needDb = 0;                  // the signal-to-noise the received profile needs (0: not known)
    float level = 0;
    std::vector<AutoStationTab> stations;   // two-station signals: Station 1 / Station 2
    int selected = 0;
    dect2::kaalm::GuideView guide;      // the playing station's song guide (valid = false: none is sent)
    Constellations points;              // the constellation of each station (empty while not locked)
    std::vector<KaalmPicture> pictures;
    StationInfo info;               // schedule, links, weather, transmitter position
    Alert alert;                    // the station's alert (alert.h); kind None: none
    Lyrics lyrics[8];               // per service
    std::vector<Thumb> thumbs[8];   // per service, the small covers of the next songs
    KaalmFile file;                 // the newest document received
    KamsView kams;                  // KAMS (mode 8 only): the messages heard
    LiteView lite;                  // KAAL-Lite: the newest over heard stays here
    KaalHfView hf;                  // KAAL-HF: what was received stays here after the signal is gone
    KasaView kasa;                  // KASA: telemetry and the picture so far, also after the signal is gone
    KvoiceView kvoice;              // KAAN-Voice (Listen mode KAAN-Voice only): locked, signal, quality
    KaanAmView kaanam;              // KAAN-AM stereo (Listen mode KAAN-AM stereo only): locked, stereo, signal
    KasiView kasi;                  // KASI (Listen mode KASI only): the pictures heard
    KavlView kavl;                  // KAVL (Listen mode KAVL only): the newest picture and the station
    KacwView kacw;                  // KACW (Listen mode KACW only): the text heard in each way
    KapsView kaps;                  // KAPS (mode 9 only): the stations heard and their tracks
    uint64_t pictureSeq = 0;
    bool tv = false, tvPortrait = false, tvColour = true;   // KAAN-TV: the pictures come through AutoReceiver::tvFrames()
    bool recording = false;
    std::string recordPath;
    std::string searchNote;             // while Searching: best SNR seen and how many receivers see a signal
};

// Status of a locked music signal that is not audible yet: "Locked, buffering...", or, when the station being heard uses something this
// build cannot play, "This signal needs OnAir KAAL 1.9 or newer (you have 1.8)."
std::string lockedStatus(const KaalmRxView& k);

// "Medium: 7.1 kHz, 11 dB SNR": the level (when the signal has one), the width of what is received and the signal-to-noise it needs (when known); empty when the
// width is not known.
std::string signalText(const AutoView& v);
// Skip and Back to live, for a station that also sends its next songs early (SkipState::offered); nothing is drawn for any other.
struct SkipButtons { bool skip = false, enabled = false, back = false; std::string tip; };
SkipButtons skipButtons(const dect2::kaalm::SkipState& s);
// What a station this build cannot read needs: a newer version, or a radio with a higher sample rate. Empty: nothing of the kind was seen.
std::string cannotReadText(bool newerFormat, int needsRate);

// The channels of a view for the overview: one entry per slot, or a single entry built from the view's own fields for a one-station signal.
std::vector<AutoStationTab> channelTabs(const AutoView& v);

class AutoReceiver : public dect2::KaalDecoder {
public:
    AutoReceiver();
    ~AutoReceiver() override;
    const char* name() const override { return "KAAL"; }
    void configure(double inputRateHz) override;
    void reset() override;
    void retuned(double deltaHz) override;
    void feed(const dect2::cf32* iq, size_t n) override;
    bool status(dect2::KaalDecoderStatus& out) override;
    std::vector<dect2::KaalSlotInfo> slots() const override;
    int slotCount() const override;
    void setPlaySlot(int slot) override;
    void setVolume(float v) override;
    void setMuted(bool m) override;
    void setSilent(bool s) override;
    // 0 finds the kind of signal by itself; 1 KAAL-M, 2 KAAL-AM, 3 KAAL-FM, 4 KAAN, 5 KAAN stereo, 6 KAAN-TV, 7 KAAL-HF, 8 KAMS, 9 KAPS, 10 KASA, 11 KAAL-Lite, 12 KACW, 13 KASI, 14 KAVL, 15 KAHY-TV, 16 KAAN-Voice, 17 KAAN-AM stereo: only that kind is looked for
    void setMode(int mode);
    int mode() const;
    int musicReceivers() const;   // how many KAAL-M receivers exist now (built when Auto or KAAL-M listens, released for any other mode)
    void setKaanAmWidth(int kHz);    // KAAN-AM stereo: 9, 10, 12, 16 or 20 kHz, as the sender
    void setKamsCentre(double hz);   // KAMS: the middle of the search, Hz from the middle of the input band (0 default)
    void setAudioTap(std::function<void(const int16_t*, size_t)> cb) override;
    // The audio of the picked receiver with its sample rate (48000); the receivers that are not picked deliver nothing.
    void setRatedTap(std::function<void(const int16_t*, size_t, int)> cb);
    void setDataSink(KaalmRx::DataSink cb);   // the data services of the picked receiver
    void setRecordDir(const std::string& dir);
    void setRecording(bool on);
    // Async mode: every music receiver decodes its superframes on its own worker thread (see KaalmRx::setAsync); flush() waits for the queued ones.
    void setAsync(bool on);
    void flush();
    std::shared_ptr<TvFrames> tvFrames() const;   // KAAN-TV: the pictures to show (the same object for the receiver's life)
    bool skip();         // the listener's Skip, KaalmRx::skip; view().skip says what is possible
    bool backToLive();
    AutoView view() const;   // a copy of the newest snapshot; never waits for the receivers
    std::shared_ptr<const AutoView> viewShared() const;   // the snapshot itself (no copy): replaced by the feeding thread at the end of every feed()
    // Stream time (seconds of IQ since the last reset) of the first audio / first audible audio the picked receiver delivered; -1 until then.
    double firstAudioSec() const;
    double firstAudibleSec() const;
    double lastAudibleSec() const;
    // Width variants that have a full receiver right now, and the profiles the detector named last (tests, status line).
    int variantReceivers() const;
    std::vector<dect2::kaalm::ProfileId> detectorCandidates() const;

    // The switching rule (pure). Index 0 is unused (never locked), 1.. the music receivers; active -1 is none. Returns the index to use now.
    struct Cand { bool locked = false; float snr = 0; double lockedFor = 0; };
    static int choose(int active, const std::vector<Cand>& c, double activeLostFor, double& betterFor, int& betterIdx, double dt);

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
