// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAL-M music receive for the onair-kaal app: a KaalDecoder that KaalRtlInput can host (setDecoder). It brings the rtl_tcp IQ to 48 kHz baseband, runs the
// KAAL-M receiver (behind the small Engine adapter in kaalm_rx.cpp, so the receiver can be swapped), plays the selected slot, records it to a WAV file and
// keeps a snapshot the panel reads without blocking the decode thread. The signal is expected at the tuned centre (the receiver tolerates a carrier offset).
#pragma once
#include <cstdint>
#include "thumbs.h"
#include "station_info.h"
#include "alert.h"
#include "lyrics.h"
#include "send_file.h"
#include "dect2/kaal/kaal_decoder.h"
#include "dect2/kaalm/guide.h"
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/profile.h"
#include "dect2/kaalm/receiver.h"
#include "dect2/dsp/resampler.h"
#include <complex>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace dect2 { class AudioOut; }

namespace kaalapp {

struct KaalmSlotView {
    std::string name, callsign;     // service table entry
    bool controlOk = false;
    std::string format;             // "32 kbit/s stereo", empty until known
    // What this slot's own metadata says: every slot of the signal is decoded for it, not only the one that is playing.
    std::string stationName, nowPlaying, bio, serviceBio, country, language;   // bio: the station's; serviceBio: this service's own (empty when none)
    dect2::kaalm::ServiceTheme theme = dect2::kaalm::ServiceTheme::None;   // the look this service asks for
    dect2::kaalm::GuideView guide;  // this slot's song guide (valid = false when none is sent); elapsed time runs on between updates
    std::string sentWith;           // "sent with KAAL 1.9" once the sender's version is known, else empty
    std::string needVersion;        // "This signal needs OnAir KAAL 1.9 or newer (you have 1.8)." when this build cannot play it, else empty
};

// the received points of every station, for the constellation view
using Constellations = std::shared_ptr<const std::vector<std::vector<std::complex<float>>>>;

struct KaalmPicture {
    uint16_t id = 0;
    std::string title;
    std::vector<uint8_t> jpeg;
    int owner = 0;   // 0 the whole station, 1.. that service
    bool slide = false;   // one of the slideshow (kContentSlide), not the logo, a cover or a service's own picture
    int seconds = 0;      // a slide's display time
};

// Adds a received picture to the list. A song cover goes first (so it is the one shown for its service) and replaces the one of the song
// before; "no cover" only removes it. Call in the order the pictures arrived.
inline void addPicture(std::vector<KaalmPicture>& list, const KaalmPicture& k, int contentType) {
    if ((k.id & kLyricsIdBits) == kCoverIdBit) {
        for (size_t i = list.size(); i-- > 0;)
            if ((list[i].id & kLyricsIdBits) == kCoverIdBit && list[i].owner == k.owner) list.erase(list.begin() + (long)i);
        if (contentType == kContentJpeg) list.insert(list.begin(), k);
    } else if (contentType == kContentJpeg) list.push_back(k);
    else if (contentType == kContentSlide) { list.push_back(k); list.back().slide = true; }
}

// The picture to show for a service (0-based): its own, else the station's. -1: none.
inline int pictureFor(const std::vector<KaalmPicture>& p, int service) {
    for (size_t i = 0; i < p.size(); i++) if (!p[i].slide && p[i].owner == service + 1) return (int)i;
    for (size_t i = 0; i < p.size(); i++) if (!p[i].slide && p[i].owner == 0) return (int)i;
    return -1;
}

// What the large picture of a service (0-based) shows in turn: its song cover or own picture first, then its own slides, then the
// station's slides, in the order they arrived. Indexes into p.
inline std::vector<int> slideshowFor(const std::vector<KaalmPicture>& p, int service) {
    std::vector<int> s;
    const int own = pictureFor(p, service);
    if (own >= 0 && p[(size_t)own].owner != 0) s.push_back(own);
    for (size_t i = 0; i < p.size(); i++) if (p[i].slide && p[i].owner == service + 1) s.push_back((int)i);
    for (size_t i = 0; i < p.size(); i++) if (p[i].slide && p[i].owner == 0) s.push_back((int)i);
    return s;
}

struct KaalmRxView {
    bool locked = false, searching = false;   // locked: synchronised AND the control block of a slot decodes
    bool syncing = false;           // synchronised only (a signal with the right frame shape, maybe another profile)
    std::string profileName;        // "2x24 layered"
    std::string profileText;        // "2 x 24 kbit/s, 20 kHz"
    int baseNeedDb = 0, fullNeedDb = 0;   // measured thresholds of the profile (receiver-reported SNR), 0 = unknown
    double bandwidthHz = 0;
    double needDb = 0;              // the signal-to-noise this profile needs (0: not known)
    std::string levelName;          // the protection level found, "extra weak" (empty: a signal without levels)
    bool newerFormat = false;       // a station is there that this version cannot read: kept until a lock, a reset or a large retune
    int needsRate = 0;              // a station is there that needs a radio with at least this sample rate (0: none)
    int sampleRateHz = 48000;       // the profile's OFDM rate
    float snrDb = 0;
    double cfoHz = 0;
    int slots = 0, selected = 0;
    std::vector<KaalmSlotView> slotInfo;
    int audioLayersTotal = 0, audioLayersOk = 0;
    std::vector<bool> levelOk;
    bool speech = false;            // narrow speech profile
    std::string quality;            // "No audio" / "Mono base only" / "Stereo" / "Full"
    bool hasBackup = false;         // the signal brings a backup sound
    dect2::kaalm::M2Sound playing = dect2::kaalm::M2Sound::None;   // a signal with a backup sound: what is heard (None: another signal)
    uint64_t piecesFull = 0, piecesBackup = 0, piecesLost = 0;       // ... and how many pieces of 1.36 s came as each
    int audioChannels = 0;
    // selected slot metadata
    std::string broadcastName;   // the whole station; stationName is the selected service
    std::string stationName, callsign, nowPlaying, bio, serviceBio, country, language;   // bio: the station's; serviceBio: the selected service's own
    dect2::kaalm::ServiceTheme theme = dect2::kaalm::ServiceTheme::None;   // ... and its look
    uint64_t superframes = 0, lostSuperframes = 0, groupsConcealed = 0, frameErrors = 0;
    uint64_t soundGaps = 0;             // times the speaker ran dry: the sound came too late
    uint64_t decodeDrops = 0;       // async mode: frames dropped because the decode thread lagged by more than the queue limit
    float cpu = 0;                  // share of real time spent decoding (1 = the whole core)
    float level = 0;                // peak of the last audio block, 0..1
    dect2::kaalm::GuideView guide;  // song guide of the selected station (valid = false when none is sent); elapsed time runs on between updates
    Constellations points;
    std::vector<KaalmPicture> pictures;
    uint64_t pictureSeq = 0;        // grows when the picture list changed
    StationInfo info;               // schedule, links, weather, transmitter position (empty when none is sent)
    Alert alert;                    // the station's alert (alert.h); kind None: none
    Lyrics lyrics[8];               // per service, the newest received (empty when none is sent)
    std::vector<Thumb> thumbs[8];   // per service, the small covers of the next songs
    KaalmFile file;                 // the newest document received (empty when none is sent)
    dect2::kaalm::SkipState skip;   // offered, possible, the title it goes to, ahead: for the Skip and Back to live buttons. nowPlaying, guide, pictures and lyrics follow what is heard
    bool recording = false;
    std::string recordPath;
};

// One resampled copy of the input block per OFDM rate, shared by the receivers that listen to the same stream (auto mode runs ten of them on the
// same samples): the first to ask resamples, the others get the same output. begin() is called once per block, on the feeding thread.
class ResampleHub {
public:
    void begin(const dect2::cf32* iq, size_t n, double inRate);
    bool matches(const dect2::cf32* iq, size_t n, double inRate) const { return iq == iq_ && n == n_ && inRate == inRate_ && n_ != 0; }
    const std::vector<dect2::cf32>& get(int rate);
private:
    struct Lane { int rate = 0; dect2::RationalResampler rs; std::vector<dect2::cf32> out; bool done = false; };
    const dect2::cf32* iq_ = nullptr;
    size_t n_ = 0;
    double inRate_ = 0;
    std::vector<std::unique_ptr<Lane>> lanes_;
};

class KaalmRx : public dect2::KaalDecoder {
public:
    void setHub(ResampleHub* h);   // inline mode only (not with setAsync): the resampling is shared with the other receivers of the same stream
    explicit KaalmRx(dect2::kaalm::ProfileId id = dect2::kaalm::ProfileId::Layered2x24);
    ~KaalmRx() override;
    // KaalDecoder
    const char* name() const override { return "KAAL-M"; }
    void configure(double inputRateHz) override;
    void reset() override;
    void retuned(double deltaHz) override;      // thread safe: applied at the next feed()
    void feed(const dect2::cf32* iq, size_t n) override;
    bool status(dect2::KaalDecoderStatus& out) override;
    std::vector<dect2::KaalSlotInfo> slots() const override;
    int slotCount() const override;
    void setPlaySlot(int slot) override;
    void setVolume(float v) override;
    void setMuted(bool m) override;
    void setSilent(bool s) override;
    void setAudioTap(std::function<void(const int16_t*, size_t)> cb) override;
    // The messages of the data services of the signal: (service, bytes). Called on the decoding thread.
    using DataSink = std::function<void(int, const std::vector<uint8_t>&)>;
    void setDataSink(DataSink cb);

    // Async mode (default off: feed() decodes inline, which is what the tests rely on): feed() only queues a copy of the IQ block and returns at once; a worker thread
    // does everything else (resampling, OFDM sync, FFT demodulation, the superframe decode, metadata, snapshot, audio output) on the same blocks in the same order, so the
    // results are identical. The queue holds at most 12 s of IQ (a worker that lags more drops the oldest blocks and counts them in view().decodeDrops). A hard retune
    // discards the queued blocks (they belong to the old station). Set it before the first feed(); switching it off drains the queue first. flush() waits for the queue.
    void setAsync(bool on);
    void flush();
    void setProfile(dect2::kaalm::ProfileId id);   // takes effect at the next feed()
    // Opens the receiver at a higher sample rate at the next feed(), until a reset. It does so by itself when the signal asks for it (KaalmStatus::needsSampleRate).
    void openAtRate(int sampleRate);
    int openedRate() const;
    // Stream time (seconds of IQ fed since the last reset) at which the first audio / the first audible audio (peak above 2 %) reached the output;
    // -1 until then. The output is the sound device, or nothing when silent (tests): the time is the same.
    double firstAudioSec() const;
    double firstAudibleSec() const;
    double lastAudibleSec() const;
    double streamSec() const;
    // The listener's Skip, on a service with an early copy (view().skip): the song after the one being heard starts within a moment, and again while ahead. Thread
    // safe, done at the next feed(). False: not possible now. What was on its way to the speaker is replaced; a recording has what was heard, the audio tap gets
    // the new sound after the old.
    bool skip();
    bool backToLive();                             // false when not ahead
    void setSpeaker(std::shared_ptr<dect2::AudioOut> o);   // the sound goes to this output, as the caller set it up, not to one of its own. Before the first feed()
    void setActive(bool a);                        // an inactive receiver decodes but its audio is not delivered
    // Recording of the selected slot's decoded audio to <dir>/kaalm-YYYYMMDD-HHMMSS.wav (16-bit, 48 kHz); the file is closed by stop or the destructor.
    void setRecordDir(const std::string& dir);
    void setRecording(bool on);
    KaalmRxView view() const;
    bool streamLocked() const;           // the frame sync is up (a good superframe may still be missing)
    uint64_t troubles() const;           // superframes lost or repaired so far (it only tells when something went wrong)
    bool lockInfo(float& snrDb) const;   // cheap: locked now, and the SNR (no picture copies)
    bool cannotRead(bool& newerFormat, int& needsRate) const;   // cheap: view().newerFormat and needsRate; true when one is set
    bool syncInfo(float& snrDb) const;   // cheap: frame sync only (view().syncing), and the SNR

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// 16-bit PCM WAV writer; the sizes in the header are fixed when the file is closed.
class WavWriter {
public:
    ~WavWriter() { close(); }
    bool open(const std::string& path, int channels, int rate);
    void write(const float* interleaved, size_t samples);
    void takeBack(uint64_t frames);   // the newest ones, to write others in their place
    void close();
    bool isOpen() const { return f_ != nullptr; }
    uint64_t frames() const { return frames_; }
private:
    FILE* f_ = nullptr;
    int ch_ = 1;
    uint64_t frames_ = 0;
};

}  // namespace kaalapp
