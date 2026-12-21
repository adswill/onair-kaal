// KAHY-TV ("v6") streaming library: video + sound bytes in, 512 kHz IQ out (KahyTx); IQ in, frames + sound bytes + status out (KahyRx).
// One 350 kHz OFDM signal with four superposed layers (power split 0.52 / 0.20 / 0.20 / 0.08 on all cells). Each layer carries its own AV1 stream
// (SVT-AV1 in, dav1d out), always 30 fps, 4 s key frames:
//   level 0 "floor" 320x180  ~33 kbit/s  decodes down to -4 dB cell SNR, carries the sound bytes too
//   level 1         512x288  ~57 kbit/s  3 dB
//   level 2         768x432  ~200 kbit/s 8 dB
//   level 3         768x432  ~349 kbit/s 16 dB
// The receiver decodes every level it can and shows, per frame, the highest level that has it. Lower levels are always decoded, so switching down is
// seamless; switching up happens at that level's next key frame.
// Per layer, per 0.2 s group, the layer bytes are split in LDPC codewords, each with an 8-byte header [group u16][index u8][used u16][first u16][crc8]
// and a byte stream of units [type:4 | flags:4][len u16][pts u16][data] (first = offset of the first unit start in this codeword, so a receiver resyncs
// after a lost codeword). Copyright (c) 2026 adswill. All rights reserved. See LICENSE-KAAN.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace kaan::kahy {

using cf = std::complex<float>;
constexpr double kFs = 512000;                       // IQ sample rate of KahyTx::read / KahyRx::process
constexpr int kW = 768, kH = 432, kFps = 30;         // picture of every output frame
constexpr size_t kFrameBytes = (size_t)kW * kH * 3 / 2;   // I420
constexpr int kLevels = 4;
constexpr size_t kGroupSamples = 102400;             // 0.2 s
constexpr double kStartupSec = 3.0;                  // a frame with pts p is on air by p/30 + kStartupSec after the first data group (the app buffers this much)

struct LevelInfo { int w, h; double videoKbps; double thresholdDb; };   // nominal; videoKbps = net layer rate
LevelInfo levelInfo(int level);

struct Frame {
    uint32_t pts = 0;              // 1/30 s ticks since the start of the stream
    int level = 0;                 // highest level that had this frame (0 floor .. 3)
    std::vector<uint8_t> i420;     // kW x kH (lower levels lanczos-upscaled)
};
struct SoundChunk { uint32_t pts = 0; std::vector<uint8_t> data; };   // opaque bytes (a KAVA packet); pts = chunk counter

struct TxConfig {
    int soundKbps = 8;             // sound rate reserved in the floor layer (a low-rate KAVA stream); the floor video gets the rest, below ~27 kbit/s of video it runs at 15 or 10 fps and the receiver repeats frames
    bool live = false;             // true: 1-pass real-time encoders (4 ffmpeg/SVT-AV1 processes) fed by pushFrame; false: file mode (see prepareFile)
    int livePreset = 10;           // SVT-AV1 preset in live mode
    int fileThreads = 2;           // SvtAv1EncApp processes running at once in prepareFile (1 thread each)
    int filePreset = 4;            // twoPass only
    // File mode. Default: streaming. prepareFile() returns within 2-3 s and the four levels are encoded just ahead of the transmitter in real time (the file is read
    // like pushFrame would, no up-front work). prepareFirst: encode the whole video before sending, fast (all levels, 1-pass, split in 8 s pieces run in parallel
    // on 'threads' cores, fastPreset), better quality than streaming. twoPass (with prepareFirst): the slow best-quality 2-pass preset-filePreset pre-encode of old.
    bool prepareFirst = false;
    bool twoPass = false;
    int threads = 0;               // prepareFirst: cores to use, 0 = all
    int fastPreset = 10;           // prepareFirst: SVT-AV1 preset (8 best quality .. 12 fastest)
    int streamPreset[kLevels] = {10, 10, 10, 10};   // streaming: SVT-AV1 preset of each level (real time with margin on 2 threads)
    std::string ffmpeg, svt;       // paths; empty: search PATH and the Homebrew folders
    std::string workDir;           // temporary files of prepareFile (empty: TMPDIR); removed afterwards
};

class KahyTx {
public:
    explicit KahyTx(const TxConfig& cfg = {});
    ~KahyTx();
    // File mode: [startSec, startSec+durSec) of any video file (durSec 0: to the end). Streaming (default): starts the encoders and returns when the first picture of
    // every level is ready (2-3 s), read() then transmits as the encoders go. prepareFirst: blocks until everything is encoded (about 3 s per minute of video on 10 cores
    // with fastPreset 10), progress(0..1). false if a tool is missing or the encode failed.
    bool prepareFile(const std::string& path, double startSec = 0, double durSec = 0, const std::function<void(double)>& progress = {});
    // Live mode (cfg.live): one kW x kH I420 frame, 30 per second.
    bool pushFrame(const uint8_t* i420);
    void pushSound(const uint8_t* d, size_t n);   // one opaque chunk; sent whole in the floor layer (a chunk must be < 250 bytes)
    void finish();                                // live: no more frames; read() then sends what is left and idles
    // Fills n IQ samples (RMS 1, 512 kHz). Live mode: a group not ready after waitMs goes out idle (underrun). Always returns n.
    size_t read(cf* out, size_t n, int waitMs = 300);
    bool drained();                               // everything is on air (file mode: the file; live: after finish())
    struct Stats { uint64_t groups = 0, idleGroups = 0, underruns = 0, droppedSound = 0, soundChunksSent = 0, frames = 0; double kbps[kLevels] = {}; double soundBacklogBytes = 0; };
    Stats stats();
    double cpuSeconds() const;                    // this process plus its finished children (encoders), for tests
    double videoSeconds() const;                  // file mode: length of the prepared video
private:
    struct Impl; std::unique_ptr<Impl> p_;
};

struct RxConfig { bool unsharp = true; };         // 5x5 unsharp (amount 0.4) on the luma of every shown frame

class KahyRx {
public:
    explicit KahyRx(const RxConfig& cfg = {});
    ~KahyRx();
    void process(const cf* in, size_t n);
    bool takeFrame(Frame& f);                     // frames in pts order, as soon as every level that is decodable has them
    bool takeSound(SoundChunk& s);
    struct Status {
        bool locked = false;
        double snrDb = 0, cfoHz = 0;              // cell SNR from the pilots, carrier offset
        int levelShown = -1;                      // level of the last frame handed out
        bool layerOk[kLevels] = {};               // last group: every codeword of the layer decoded
        bool levelSynced[kLevels] = {};           // the level's AV1 decoder is running (has seen a key frame, no loss since)
        uint64_t framesShown = 0, framesByLevel[kLevels] = {}, groups = 0, soundChunks = 0;
    };
    Status status();
private:
    struct Impl; std::unique_ptr<Impl> p_;
};

}  // namespace kaan::kahy
