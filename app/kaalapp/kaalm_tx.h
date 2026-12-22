// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the KAAL-M music transmit controller. Audio sources (IAudioSource) -> the KAAL-M generator (dect2::kaalm::Generator) in a worker
// thread, segment by segment (whole superframes, the next segment is made while the current one is sent) -> either the SimTX network sink
// (dect2::makeNetTxSink: complex baseband, written at the pace of its sample rate) or a 16-bit WAV file of the real passband (48 kHz).
// The sources loop: an end of file continues at its start.
#pragma once
#include <cstdint>
#include <deque>
#include "alert.h"
#include "dect2/narrow/kaps.h"
#include "app_log.h"
#include "audio_source.h"
#include "send_file.h"
#include "dect2/kaalm/generator.h"
#include "dect2/source/source.h"
#include "dect2/tx/tx_netsink.h"
#include <algorithm>
#include <map>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kaalapp {

class VideoSource;   // video_file.h

// A file (WAV, MP3, anything the app's audio reader opens: dect2::AudioIn, FFmpeg) as 48 kHz stereo.
class FileAudioSource : public IAudioSource {
public:
    FileAudioSource();
    ~FileAudioSource() override;
    bool open(const std::string& path, std::string& err);
    double seconds() const;
    size_t read(float* interleaved, size_t frames) override;
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

struct KaalmSlotConfig {
    std::shared_ptr<IAudioSource> source;   // null: the slot is silent
    std::string name, callsign;
    bool mono = false;                      // this station in mono (the narrow rates always are)
    int kbps = 0;                           // its own audio rate; 0: the profile's. A mix that does not fit is sent at the profile's rate
    int earlyKbps = 0;                      // a song list (PlaylistSource) also goes out ahead of itself at this rate, as one more service, so that a listener can skip; 0: not
    std::shared_ptr<dect2::kaalm::DataPacker> data;   // set: a data service, it has no sound
    bool oldSound = false;                  // the old KAVA although the signal has the new one at this rate (live sound on a slow computer)
    // when set and the service goes out with the new KAVA: appends the next n finished packets (1.36 s each). Asked right after the pull of `source`, whose
    // sound is then not used. Broadcast sound, volume and the microphone are not mixed in.
    std::function<void(size_t n, std::vector<uint8_t>& out)> readyMusicFn;
    std::function<std::string()> nowPlayingFn;   // when set, asked once per segment for this slot's now-playing text (slot 0 falls back to KaalmTxConfig::nowPlayingFn)
    std::function<std::string()> serviceBioFn;   // when set, asked once per segment for this service's own bio (sent as MetaItem::ServiceBio; empty = none)
    std::function<dect2::kaalm::ServiceTheme()> themeFn;   // when set, asked once per segment for the look this service asks for; else none
    std::function<std::string()> nameFn;   // when set, asked once per segment for the service name (it follows the current track); else `name`
    std::function<std::string()> songFn;   // when set, the file of the current song: its cover picture and lyrics are sent for this service
    std::function<int()> songNumberFn;     // the song guide's play counter of that song; without it no lyrics are sent
    std::function<dect2::kaalm::GuideSchedule()> guideFn;   // when set, asked once per segment right after the pull for this slot's song guide (PlaylistSource::guideSchedule)
};

// What the broadcast is: KAAL-M (digital, this app receives it), an analog signal any radio plays (kaal_am.h), KAAL-FM (kaal_fm.h): FM stereo
// with RDS any FM radio plays, and two small KAAL-M stations beside it, or KAAN (kaan/kaan.h): analog mono that sounds like noise on other radios
enum class TxKind { KaalM = 0, KaalAm = 1, Usb = 2, KaalFm = 3, Kaan = 4, KaalHf = 5, KaanStereo = 6, KaanTv = 7, Kams = 8, Kaps = 9, Kasa = 10, KaalLite = 11, Kacw = 12, Kasi = 13, Kavl = 14, Kahy = 15, KaanVoice = 16, KaanAm = 17 };   // KaanAm: KAAN-AM stereo, service A as AM any AM radio plays in mono (kaan/amst_stream.h)   // Kahy: KAHY-TV, a video with its sound as a digital signal 470 kHz wide (kahy_tx.h; macOS arm64 builds only for now)   // Kaps: a KAPS position beacon every kapsIntervalSec (dect2/narrow/kaps.h), 48 kHz wide link; Kacw: Morse, Ear or Machine text (dect2/kacw/kacw.h), sends setHfText()
//   // Kams: text chat, KA-NARROW bursts (kams_lane.h), 48 kHz wide link
//   // KaanStereo: service A in stereo to 15 kHz, 38 kHz wide (kaan/stereo.h); KaanTv: a video with its sound, 470 kHz wide (kaan/tv.h)
//   // KaanStereo: service A in stereo to 15 kHz, 38 kHz wide (kaan/stereo.h); KaanTv: a video with its sound, 470 kHz wide (kaan/tv.h)
// KASA: what a satellite or balloon sends. values: up to kKasaMaxValues named values (name up to 8 characters, -327 .. 327, two decimals);
// rgb: w8*8 x h8*8 pixels, 3 bytes each (empty: no picture)
constexpr int kKasaMaxValues = 6;
// Audio-band signals (made as 300 to 2700 Hz upper-sideband audio): the radio gets them as they are, no shift up. Everything else is centred on 0 Hz.
inline bool txKindIsAudioBand(int kind) { return kind == (int)TxKind::Usb || kind == (int)TxKind::KaalHf || kind == (int)TxKind::KaalLite || kind == (int)TxKind::Kacw || kind == (int)TxKind::Kasi || kind == (int)TxKind::KaanVoice; }
constexpr double kKasaWidthHz = 16000;     // the link the signal needs: the tone sits 6 kHz above the middle, the Doppler shift is the receiver's business
struct KasaSend {
    std::string callsign;
    std::vector<std::pair<std::string, float>> values;
    std::vector<uint8_t> rgb;
    int w8 = 12, h8 = 9;
};
struct KaalmTxSettings;
struct KasaSize { int w8, h8; const char* label; };
const KasaSize& kasaSize(int i);           // 0 96 x 72, 1 128 x 96, 2 160 x 120 (i is kept in range)
// Loads the picture at path, crops it to the size's shape and scales it; false and err (plain words) on failure
bool kasaLoadPicture(const std::string& path, int size, KasaSend& out, std::string& err);
// Seconds one round of the picture takes at this speed (0 without a picture)
double kasaPassSeconds(const KasaSend& d, int speed);
class KaalmTxController;
// Hands the KASA fields of the settings to the controller (callsign, named values, picture); "" when it worked, else the reason in plain words
std::string kasaPush(KaalmTxController& ctl, const KaalmTxSettings& k);
struct KaalmTxConfig {
    TxKind kind = TxKind::KaalM;            // KaalAm / Usb / Kaan: service A's sound only (stereo; Kaan sends it in mono), at 48 kHz; the KAAL-M fields below are not used
                                            // KaalFm: slot 0 = A (FM, its name and now playing as RDS), slot 1 = C (left block), slot 2 = D (right
                                            // block), each a KAAL-M station of kKaalFmSideProfile; a slot without a source has its block off
    dect2::kaalm::ProfileId profile = dect2::kaalm::ProfileId::Layered2x24;
    bool oldSignal = true;                   // the first signal (KAAL 1.9 and older receive it); false: the new one, at `protection` (see kaalmSignal)
    int protection = 0;
    bool backupSound = false;                // KAAL-M2: a second, small copy of the sound that gets through with less signal. Only where kaalmBackupOffered()
    bool sharePool = true;                   // the services share one pool of bytes (ProtectionLevel::StrongPool): about 14 % narrower, the same sound. Only where kaalmPoolFits()
    std::string tvFile;                      // KaanTv: the video (its sound too, unless slot 0 has a source)
    std::shared_ptr<VideoSource> tvVideo;    // KaanTv, tests: the pictures instead of tvFile
    bool tvColour = true;                    // KaanTv: false sends black and white
    int tvProfile = 0;                       // KaanTv: 0..5, 470 / 235 / 117.5 / 58 / 30 / 440 kHz (kaan/tv.h)
    int tvShape = 0;                         // KaanTv: 0 follows the video (taller than wide: portrait), 1 landscape, 2 portrait
    int kamsProfile = 1;                     // Kams: 0 Ultra, 1 Balanced, 2 Fast (dect2::narrow::Profile)
    double kamsOffsetHz = 0;                 // Kams: where in the 48 kHz band the signal sits (audio offset)
    std::string kamsCall;                    // Kams: callsign in front of every message ("" none)
    int kasaSpeed = 0;                       // Kasa: 0 Balanced (works down to about -10 dB), 1 Fast. It sends setKasa(), no sound
    bool liteHf = false;                     // KaalLite: the Fading HF speed (LiteHfTx: Far voice, long interleaving, about 2.7 s delay; liteFar is ignored)
    bool liteFar = true;                     // KaalLite: Far (K1_2 voice, for fading) else Clear (K2_4). Push to talk: setTalking(), the microphone is c.mic; the callsign is slot 0's
    dect2::kaps::Beacon kapsBeacon;          // Kaps: what is sent (callsign, position, ...)
    int kapsProfile = 1;                     // Kaps: 0 Ultra (weakest signals), 1 Balanced
    int kapsChannel = 0;                     // Kaps: -5 .. +5, 4 kHz apart around the carrier
    double kapsIntervalSec = 60;             // Kaps: seconds from one beacon to the next
    int hfSpeed = 1;                         // KaalHf: 0 very weak .. 3 fast (dect2::kaalhf::Speed). It sends setHfText() and setFile(), no sound
    bool voiceMic = false;                   // KaanVoice: the microphone (hold to talk) instead of service A's sound
    int kaanAmWidth = 9;                     // KaanAm: channel width in kHz: 9, 10, 12, 16 or 20
    int kacwMode = 0;                        // Kacw: 0 Morse, 1 Ear, 2 Machine
    int kacwWpm = 20;                        // Kacw: 5 .. 40
    int kacwPitch = 700;                     // Kacw: the (lower) tone in Hz, 300 .. 2400
    bool kacwRepeat = true;                  // Kacw: again and again; off: once, then the run ends
    std::string kasiFile;                    // Kasi: the picture file (KA Still Image, one SSB voice channel, no sound)
    int kasiSize = 0;                        // Kasi: 0 2k, 1 4k, 2 8k, 3 16k, 4 32k, 5 48k (kasi::kModes)
    bool kasiRepeat = true;                  // Kasi: again and again; off: once, then the run ends
    int kasiQuality = 0;                     // Kasi: 0 Normal, 1 High (2x time), 2 Best (4x time): same picture, more detail
    int kasiReach = 0;                       // Kasi: 0 Normal, 1 Far (2x time, about 3 dB weaker signal), 2 Very far (4x time, about 6 dB)
    int kavlProfile = 7;                     // Kavl: kavl::videoProfile index (7: 720p30, 38 kHz wide); the video is kavlFile, the station is slot 0's name and callsign
    std::string kavlFile;                    // Kavl: the video
    bool kavlLoop = true;                    // Kavl: the video again and again; off: once, then the run ends
    int kavlSource = 0;                      // Kavl: 0 the video file, 1 the camera
    int kavlCamera = 0;                      // Kavl: the camera's number (-1: a test picture, no camera is opened)
    int kavlMic = -1;                        // Kavl: the microphone's number (-1: none)
    std::string kahyFile;                    // Kahy: the video (empty: a test picture with a tone)
    bool kahyLoop = true;                    // Kahy: the video again and again; off: once, then the run ends
    bool kahyPrepareFirst = false;           // Kahy: encode the whole video before sending (best picture); off: streaming, on air at once
    KaalmSlotConfig slot[8];                 // one per station (kKaalmMaxUiStations)
    bool slotB = true;                       // false: only station A is sent, the others are silent
    dect2::kaalm::StationMetadata meta;
    std::function<std::string()> nowPlayingFn;   // when set, asked once per segment for the now-playing text; else meta.nowPlaying
    float level = 0.8f;                      // times the signal, 0 .. 1
    std::shared_ptr<IAudioSource> mic;       // the presenter's microphone (stereo, 48 kHz, live), mixed in while setTalking(true); null: none
    std::string imprint;                     // letters shown on a waterfall (dect2/kaalm/imprint.h), "" none
    bool sendGuide = true;                   // the song guide (now playing clock, upcoming titles) in the metadata cells; off: none is sent
    // output: a WAV file (toWav) or the network sink
    bool toWav = false;
    std::string wavPath;
    double seconds = 0;                      // 0: until stop(); else stop after this many seconds of signal (a WAV file needs it)
    dect2::TxNetConfig net;                  // used when no sinkFactory
    double sampleRateHz = 48000;             // the sink's rate (SimTX's Bandwidth setting)
    std::function<std::unique_ptr<dect2::TxSink>()> sinkFactory;   // tests: a stand-in for the network sink
    bool reconnect = false;                  // the link drops while sending: keep trying, then carry on where it stopped
    int segmentSuperframes = 12;             // superframes per segment (a live input ignores this: kKaalmLiveSegmentSeconds)
    std::function<void(double)> beforeSegment;   // tests: runs in the producer thread before each segment is made (argument: seconds produced so far); a sleep here is a lag spike
    std::function<void()> beforeMusicPacket;     // tests: runs in a service's sound encoder before each packet of the new KAVA sound; a sleep here is a slow computer
};

// The texts of a broadcast that can be changed while it runs (KaalmTxController::setText)
struct KaalmLiveText {
    std::string name[8], callsign[8];
    bool mono[8] = {};
    dect2::kaalm::StationMetadata meta;
};

// What the panel shows next to a profile
struct KaalmProfileInfo {
    dect2::kaalm::ProfileId id;
    const char* label;        // "2 x 24 kbit/s music (default)"
    double bandwidthHz;       // occupied channel
    double requiredSnrDb;     // base layer, AWGN (docs/KAAL-M.md section 8)
    const char* note;
};
const std::vector<KaalmProfileInfo>& kaalmProfileInfos();
const KaalmProfileInfo& kaalmProfileInfo(dect2::kaalm::ProfileId id);   // also for the width variants (made from the profile table)
double kaalmNeedDb(const dect2::kaalm::BroadcastProfile& p);   // the measured base threshold, or the estimate (strong 14, weak 10 dB) when not measured

// ---- the rate list of the Transmit page: the width-variant profile table, for 1..8 stations ---------------------------------
constexpr int kKaalmMaxUiStations = 8;
constexpr double kKaalmLiveSegmentSeconds = 4.8;   // a live input is gathered and sent in pieces of this length
struct KaalmRow {
    dect2::kaalm::ProfileId id = dect2::kaalm::ProfileId::Layered2x24;   // what Start sends
    int kbps = 0, stations = 1;
    bool strong = true;
    bool ok = false;
    std::string reason;                 // why it is greyed (plain words), "" when ok
    std::string linkReason;             // "" when the current link rate carries it; else a short reason (the row stays usable: warn only)
    double widthHz = 0;
    int needDb = 0;                     // measured base threshold, in the receiver's reported SNR; 0 = not measured yet
    std::string text;                   // "16 kbit/s x 3 stations - 24 kHz - 12 dB SNR"
};
// The rows of the table for a number of stations and one signal variant, in the table's order (nothing hidden: rows over the width cap are listed, not ok).
// linkRateHz > 0 also fills linkReason for the rows the link to SimTX cannot carry at that rate.
// Every text ends with " - new KAVA" or " - old KAVA": the sound that goes out at this bit rate with this signal (a service set to mono always has the old one).
std::vector<KaalmRow> kaalmRows(int stations, bool strong, double linkRateHz = 0);
// The same for the signal and the level (1 .. 5) picked on the Transmit page: the widths and needs of what Start would send.
// early: the services as Start would send them (KaalmTxConfig, its profile is not used); the widths and needs then have room for the early copies they ask for.
struct KaalmTxConfig;
std::vector<KaalmRow> kaalmRowsFor(int stations, bool oldSignal, int protection, double linkRateHz = 0, bool backup = false, const KaalmTxConfig* early = nullptr);

// ---- old or new signal, and how strong it must arrive --------------------------------------------------------------------------
// `protection` is dect2::kaalm::ProtectionLevel as a number. Extra strong and strong are sent under the strong id of the bit rate, the others under the weak one.
inline bool kaalmStrongSide(int protection) { return protection <= 2 || protection == (int)dect2::kaalm::ProtectionLevel::StrongRings; }
inline bool kaalmIsProtection(int n) { return (n >= 1 && n <= 5) || n == (int)dect2::kaalm::ProtectionLevel::StrongRings; }   // a number of the Signal menu
// What is sent for an id: the old signal, or the new one at the level. Bit rates without the five levels have the id's own strong or weak signal only; the few
// without a new signal, and the old narrow ids, are always sent as the old one. The reference stays good (made once).
// backup: with the backup sound, where it is offered; elsewhere it changes nothing.
// pool: the shared pool, where kaalmPoolOffered (else it changes nothing).
const dect2::kaalm::BroadcastProfile& kaalmSignal(dect2::kaalm::ProfileId id, bool oldSignal, int protection, bool backup = false, bool pool = false);
const dect2::kaalm::BroadcastProfile& kaalmSignal(const KaalmTxConfig& c);   // what start() sends: no backup for a data service
// The backup sound works with one service, the new signal at a level that has it (16 kbit/s: Strong, Medium, Weak; 32 kbit/s: Strong), and a KAVA library that has it.
bool kaalmBackupOffered(dect2::kaalm::ProfileId id, bool oldSignal, int protection);
std::string kaalmBackupText(dect2::kaalm::ProfileId id, int protection);
// The shared pool: the new signal, strong, 2 to 5 services of 72 kbit/s, a KAVA library that has it.
bool kaalmPoolOffered(dect2::kaalm::ProfileId id, bool oldSignal, int protection);
// ... and every service of c plays music in stereo with the new sound (no data service, mono, old sound or early copy): then start() sends it when c.sharePool.
bool kaalmPoolFits(const KaalmTxConfig& c);
std::string kaalmPoolText(dect2::kaalm::ProfileId id);   // what it brings and costs, for the page; "" where it is not offered   // what it brings and costs there, for the page; "" where it is not offered
struct KaalmLevelChoice {
    int protection = 0;
    std::string text;                   // "Medium: 7.1 kHz, 11 dB SNR"
};
// What the page offers for an id: five levels where the new signal has them, else strong and weak.
std::vector<KaalmLevelChoice> kaalmLevelChoices(dect2::kaalm::ProfileId id, bool oldSignal, bool backup = false, const KaalmTxConfig* early = nullptr);
// The one of those choices that is sent for a saved level: a bit rate without it uses strong or weak, whichever side the id is on.
int kaalmLevelSent(dect2::kaalm::ProfileId id, bool oldSignal, int protection);
// Picks a level: the id moves to its strong or weak side.
void kaalmPickLevel(int& profile, int& protection, int stations, int wanted);
// The page's warning when the signal does not fit where it goes (the link to SimTX, or a WAV file for a sound card); empty when it does.
std::string kaalmOutputMessage(const dect2::kaalm::BroadcastProfile& p, bool toWav, double linkRateHz);
// The link to SimTX is a complex (I and Q) stream centred on the signal, so a link at rate R holds a band of -R/2 .. +R/2 around the centre,
// less the resampler's transition band: kKaalmLinkFill of R in width (measured in test_kaalapp_kaalm_tx: in-band droop and fold-over).
constexpr double kKaalmLinkFill = 0.90;
// What a link at this sample rate carries (Hz of channel width): kKaalmLinkFill x the rate, so 43.2 kHz at 48 kHz, 90 kHz at 100 kHz.
double kaalmLinkCarriesHz(double linkRateHz);
// The smallest link rate (Hz) that carries a signal of this width.
double kaalmLinkMinRateHz(double widthHz);
// True when a link at linkRateHz carries a signal of widthHz whole.
bool kaalmLinkFits(double widthHz, double linkRateHz);
// The smallest usual rate (48000, 96000, 192000, 384000, 768000, 1000000) that carries the width; the largest one when none does.
double kaalmMatchRateHz(double widthHz);
// The rate Start uses: the matched usual rate when match is on, else the rate the user chose.
double kaalmLinkRateFor(bool match, double chosenHz, double widthHz);
// "" when a link at linkRateHz carries the profile; else one plain amber line (never a refusal: Start always starts).
std::string kaalmLinkMessage(const dect2::kaalm::BroadcastProfile& p, double linkRateHz);
// True when the id is a width variant of the table (as opposed to an old profile number).
bool kaalmIsVariant(int id);
// The same rate and variant for another number of stations (the first row of that list when the rate does not exist there); other ids unchanged.
dect2::kaalm::ProfileId kaalmWithStations(int id, int stations);
// The number of stations of a variant id (1 for the old profiles).
int kaalmStationsOf(int id);
// Variant id from the old saved ids (the table's migration); ids that stay legacy come back unchanged.
int kaalmMigrateProfile(int legacyProfile);

// How fast the link takes the signal. The sender writes at the pace of the sample rate, so a healthy link takes the rate; a far end that reads slower
// (a loaded SimTX, a weak network) makes the writes wait and the throughput falls under it. Measured in windows of 1 s of wall time: slow after 3 s in a
// row under 90% of the rate, back to normal after 3 s in a row at or above it. Thread safe: the sender notes what it wrote, the window thread asks.
class LinkThroughputWatch {
public:
    static constexpr double kShare = 0.90, kWindowSec = 1.0, kSlowSec = 3.0, kClearSec = 3.0;
    struct State { bool slow = false; double measuredHz = 0, rateHz = 0; };
    void reset(double rateHz, double nowSec);                 // a new run starts counting here
    void note(double nowSec, double totalSamples);            // samples handed to the link so far
    State state(double nowSec);                               // evaluates the elapsed window too, so a link that stopped taking anything shows at once
private:
    void evaluate(double nowSec);
    std::mutex mu_;
    double rate_ = 0, total_ = 0, winStart_ = 0, winTotal_ = 0, measured_ = 0, slowSince_ = -1, slowTotal_ = 0, okSince_ = -1;
    bool slow_ = false;
};
// The one amber line of the Transmit page while the link takes the signal slower than it is sent.
std::string kaalmSlowLinkMessage(double measuredHz, double rateHz);

// The early copies asked for (KaalmSlotConfig::earlyKbps) become services of their own behind the stations: the profile gets room for them. Start does this.
// False: one cannot be sent, `err` says why in plain words. Without any, nothing is changed. `of`: for each slot the station it is the early copy of, -1 none.
bool kaalmPlaceEarlyCopies(KaalmTxConfig& c, int (&of)[8], std::string& err);
// The reason a station cannot have an early copy, "" when it can: for the Transmit page.
std::string kaalmEarlyCopyRefusal(const KaalmTxConfig& c, int station);

// "Let listeners skip songs" of the Transmit page: what each station can have, and what is sent.
struct KaalmEarlyFit {
    struct Station {
        std::vector<int> rates;   // the bit rates of an early copy that fit beside everything else that is sent; the station's own one first, then lower ones
        std::string refusal;      // why there are none
        int own = 0, sent = 0;    // the station's own rate; the early copy's, 0: none is sent
    } station[8];
    dect2::kaalm::ProfileId profile = dect2::kaalm::ProfileId::Layered2x24;   // of the signal with the early copies; none sent: the config's own
    std::vector<int> all;         // the rates of every service of that signal, the early copies last
};
// Takes c.slot[].earlyKbps as it is set on the page (kEarlySameKbps or a rate) and leaves the rate Start sends. A rate that does not fit (any more) becomes the
// next lower one that does; an early copy that cannot be sent is left out, so it never keeps a broadcast from starting. Nothing asked for: c is not changed.
KaalmEarlyFit kaalmFitEarlyCopies(KaalmTxConfig& c);

struct PictureSet;   // picture_prep.h

class KaalmTxController {
public:
    ~KaalmTxController() { stop(); }
    bool start(const KaalmTxConfig& c, std::string& err);   // false: nothing started, err in plain words
    void stop();
    void setBroadcastSound(bool on) { sound_ = on; }   // loudness processing of every service, also while sending
    void setTalking(bool on) { talking_ = on; }        // the microphone is open and the music dips
    void setAmSidebands(bool on) { amSides_ = on; }    // KAAL-AM: the two digital sidebands (off: plain AM only), also while sending
    void setUsbClean(bool on) { usbClean_ = on; }      // USB for receivers with their automatic volume turned down, also while sending
    void setAmLoudness(float l) { amLoud_ = l; }       // KAAL-AM and USB: 0 natural .. 1 loud (kKaalAmLoudnessDefault), also while sending
    // true from start() until both threads are done: after stopAsync() it stays true while the producer finishes the segment it is making
    bool running() const { return running_.load() || prodAlive_.load(); }
    // Ends the run without waiting for anything (the window thread's Stop): the sender leaves a stalled link at once, the producer ends after its segment.
    void stopAsync();
    std::string status() const;
    // Forwarded to the generator's picture carousel (JPEG bytes, one entry per picture); takes effect at the next segment.
    void setPictures(const std::vector<std::vector<uint8_t>>& jpegs, const std::vector<int>& owners = {});   // owners: 0 station, 1.. service
    // The station's own pictures: the logo, then the others as a slideshow with the set's display time.
    void setPictures(const PictureSet& set);
    // New station names, callsigns and station texts; takes effect at the next segment.
    void setText(const KaalmLiveText& t);
    // A fixed song guide for a slot (a single file, or tests); used while the slot has no guideFn. Takes effect at the next segment.
    void setSlotGuide(int slot, const dect2::kaalm::GuideSchedule& g);
    // The station information card (StationInfo::text()), sent between the pictures; empty: none.
    void setStationInfo(const std::string& text);
    // A document sent along with the broadcast; empty data: none.
    void setFile(const KaalmFile& f);
    // KAMS: a message to send (queued, one burst each, silence between); false when it is not running as KAMS or the text is empty
    bool sendKams(const std::string& text);
    struct KamsSent { double atSec = 0; std::string call, text; int speed = 0; double offsetHz = 0; };   // atSec: seconds since the epoch when it went on air
    std::vector<KamsSent> kamsSent() const;
    int kamsQueued() const;
    void setKasa(const KasaSend& d);                   // KASA: callsign, named values and picture, also while sending
    void setLiteText(const std::string& t);            // KAAL-Lite: the text that goes with the voice, also while sending
    void sendLiteText(const std::string& t);           // KAAL-Lite: one burst without the microphone (when not talking)
    int liteState() const { return liteState_.load(); }      // KAAL-Lite: 0 idle, 1 talking, 2 finishing (the end of the over is still going out)
    float liteMicLevel() const { return liteMic_.load(); }   // KAAL-Lite: microphone peak 0 .. 1
    void setHfText(const std::string& t);              // KAAL-HF: the message, also while sending ("" none)
    // The station's alert (alert.h), on air within seconds, also while sending; kind None ends the one on air. KAAL-M, the digital part of
    // KAAL-AM and KAAL-FM, and KAAN stereo carry it.
    void setAlert(const Alert& a);
    Alert alert() const;
    double hfRounds() const { return hfRounds_; }      // KAAL-HF: times the whole message and file have gone out
    // Superframes of signal made since the run started: where the next segment continues the metadata and picture carousels.
    uint64_t carouselPosition() const { return carouselSf_.load(); }
    // Start the carousels at superframe n instead of 0 (call before start()).
    void setCarouselPosition(uint64_t n) { startSf_ = n; }

    double seconds() const { return sentSamples_.load() / (rate_.load() > 0 ? rate_.load() : 1.0); }   // signal sent / written so far
    // How far into a service's songs the signal sent so far has come: what the sender still has to send is left out.
    double songSeconds(int slot) const { return std::max(0.0, std::min(seconds(), produced_.load()) - lag_[slot & 7].load()); }
    double maxWriteGapMs() const { return maxGapMs_.load(); }      // longest time between two sink writes while sending (test and KAAL_TX_DEBUG)
    uint64_t underruns() const { return underruns_.load(); }      // segments that were not ready in time
    uint64_t zeroBlocks() const { return zeroBlocks_.load(); }    // blocks of silence put into the stream because no segment was ready (a hole in the signal)
    double cpuLoad() const { return cpu_.load(); }                // generator time / signal time: 1.0 = exactly real time
    double renderSpeed() const { double c = cpu_.load(); return c > 0 ? 1.0 / c : 0; }   // times real time
    uint64_t musicGivenUp() const { return musicGivenUp_.load(); } // packets of the new KAVA sound that were not ready in time (silence sent in their place)
    float peak() const { return peak_.load(); }
    double occupiedHz() const { return occupiedHz_.load(); }
    LinkThroughputWatch::State linkThroughput();                   // slow = true while the link takes the signal slower than it is sent (never stops the run)
    double producedSeconds() const { return produced_.load(); }
    // The most recent text of why a run ended ("" while running or when it ended on request)
    std::string lastError() const;

private:
    void produce(KaalmTxConfig c);
    int earlyOf_[8] = {-1, -1, -1, -1, -1, -1, -1, -1};   // set by start()
    void produceAnalog(KaalmTxConfig c);   // KAAL-AM and USB
    void produceHf(KaalmTxConfig c);
    void produceKams(KaalmTxConfig c);
    void produceLite(KaalmTxConfig c);
    void produceLiteHf(KaalmTxConfig c);
    void produceKacw(KaalmTxConfig c);
    void produceKaanVoice(KaalmTxConfig c);
    void produceKaps(KaalmTxConfig c);
    void produceKasi(KaalmTxConfig c);
    void produceKavl(KaalmTxConfig c);   // KAVL video (kavl_tx.h)
    void produceKahy(KaalmTxConfig c);   // KAHY-TV (kahy_tx.h)
    void produceFm(KaalmTxConfig c);       // KAAL-FM
    void produceTv(KaalmTxConfig c);       // KAAN-TV
    void produceKasa(KaalmTxConfig c);     // KASA
    void consume(KaalmTxConfig c);
    // iq: finished for the link (resampled to the link rate, level applied, clipped): the sender only copies it to the sink
    // real: the WAV file's samples (KAAL-M: the real passband; KAAL-AM, USB and KAAL-FM: I and Q interleaved)
    struct Segment { std::vector<float> real; std::vector<dect2::cf32> iq; };
    std::thread prod_, cons_;
    std::atomic<bool> running_{false}, stopReq_{false}, prodDone_{false}, prodAlive_{false};
    std::atomic<uint64_t> underruns_{0}, zeroBlocks_{0}, musicGivenUp_{0};
    std::atomic<bool> onAir_{false};   // a real-time link has started to take the signal: from here on a segment can come too late
    std::atomic<double> sentSamples_{0}, rate_{0}, cpu_{0}, produced_{0}, occupiedHz_{0};
    std::atomic<double> lag_[8] = {};   // how much later each service's sound is in the signal than its songs were read (the new KAVA sound)
    std::atomic<float> peak_{0};
    std::atomic<double> maxGapMs_{0};
    LinkThroughputWatch watch_;
    mutable std::mutex mu_;
    std::string status_ = "stopped", err_;
    std::vector<dect2::kaalm::Picture> pics_;
    std::string info_;
    std::string hfText_;   // guarded by mu_
    std::deque<std::string> kamsQ_;   // guarded by mu_
    std::vector<KamsSent> kamsSent_;   // guarded by mu_
    std::atomic<bool> kamsOn_{false};
    KasaSend kasa_;        // guarded by mu_
    uint64_t kasaRev_ = 0, kasaPicRev_ = 0;   // what changed since the sender last looked; guarded by mu_
    std::atomic<double> hfRounds_{0};
    std::string liteText_, liteSend_;   // guarded by mu_
    bool liteTextNew_ = false, liteSendNew_ = false;
    std::atomic<float> liteMic_{0};
    std::atomic<int> liteState_{0};
    dect2::kaalm::Picture file_;   // id 0: none; guarded by mu_
    uint16_t fileSeq_ = 0;
    Alert alert_;                       // what was asked for; guarded by mu_
    dect2::kaalm::Picture alertRec_;    // its carousel record (id 0: none); after an end, the end record until alertEndAt_
    uint16_t alertSeq_ = 0;
    std::chrono::steady_clock::time_point alertEndAt_{};
    std::atomic<bool> sound_{false}, talking_{false};
    std::atomic<float> amLoud_{0.5f};
    std::atomic<bool> usbClean_{false};
    std::atomic<bool> amSides_{true};
    uint16_t infoId_ = 0;
    std::vector<dect2::kaalm::Picture> carousel() const;   // the cover pictures, then the pictures with the information card between them; call with mu_ held
    std::vector<dect2::kaalm::Picture> serviceCarousel(int service) const;   // one service's lyrics, cover and next covers as service 1 of its own signal (KAAL-FM's blocks); mu_ held
    void followSong(int service, const std::string& path, int number, bool early = false);   // producer thread: a new song brings its cover and lyrics
    dect2::kaalm::Picture words_[8];   // the lyrics on air for each service, id 0: none; guarded by mu_
    void followUpcoming(int service, const dect2::kaalm::GuideSchedule& g);   // producer thread: the covers of the next songs
    std::string thumbKey_[8];
    std::map<std::string, std::vector<uint8_t>> thumbCache_;   // by file; producer thread only
    dect2::kaalm::Picture thumbs_[8];   // the small covers on air for each service, id 0: none; guarded by mu_
    uint16_t thumbSeq_ = 0;
    dect2::kaalm::Picture art_[8];   // the cover on air for each service, id 0: none yet; guarded by mu_
    std::string artSong_[8];         // producer thread only
    uint16_t artSeq_ = 0;            // producer thread only
    KaalmLiveText text_;       // guarded by mu_
    bool haveText_ = false;
    dect2::kaalm::GuideSchedule guide_[8];   // one per station (kKaalmMaxUiStations)
    std::atomic<uint64_t> carouselSf_{0}, startSf_{0};
    std::vector<Segment> queue_;   // at most 2 finished segments waiting, and the sender does not start before both are there
    std::condition_variable cv_;
    void setStatus(const std::string& t) { logLine("broadcast: " + t); std::lock_guard<std::mutex> l(mu_); status_ = t; }
    void fail(const std::string& why);
};

}  // namespace kaalapp
