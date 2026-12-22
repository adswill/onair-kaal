// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KA Link round trip: the reference client of libkalink (the OnAir side) lists the modes, opens a KAAL-M receive channel with the IQ of the app's own
// transmitter (audio and the station name must come back), and opens a transmit channel (IQ must come back and the app's receiver must decode it).
#include "kaal_link.h"
#include "kaan/tv.h"
#include "kaalm_tx.h"
#include "auto_rx.h"
#include "kalink/kalink.h"
#include "picture_prep.h"
#include "video_file.h"
#include <cstring>
#include <mutex>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <thread>
using namespace kaalapp;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

class Tone : public IAudioSource {
public:
    size_t read(float* x, size_t n) override { for (size_t i = 0; i < n; i++, n_++) { x[2 * i] = (float)(0.3 * std::sin(2 * 3.14159265358979 * 700 * (double)n_ / 48000)); x[2 * i + 1] = (float)(0.2 * std::sin(2 * 3.14159265358979 * 3000 * (double)n_ / 48000)); } return n; }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint64_t n_ = 0;
};
class Capture : public dect2::TxSink {   // keeps everything it is given
public:
    std::vector<dect2::cf32>* out;
    explicit Capture(std::vector<dect2::cf32>* o, double r) : out(o), rate_(r) {}
    bool open(const dect2::TxTune&, std::string&) override { return true; }
    bool write(const dect2::cf32* x, size_t n, std::string&) override { out->insert(out->end(), x, x + n); return true; }
    void close() override {}
    double sampleRate() const override { return rate_; }
    bool realtime() const override { return false; }
    bool basebandOnly() const override { return true; }
    bool anyRate() const override { return true; }
private:
    double rate_;
};

class Grad : public VideoSource {   // dark on the left, bright on the right
public:
    int width() const override { return 640; }
    int height() const override { return 360; }
    bool next(double, int w, int h, uint8_t* yuv) override {
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) yuv[(size_t)y * w + x] = (uint8_t)(16 + x * 200 / w + (((x / 8 + y / 8) & 1) * 20));
        std::memset(yuv + (size_t)w * h, 128, (size_t)w * h / 2);
        return true;
    }
    bool rewind() override { return true; }
};

static std::vector<dect2::cf32> makeSignal(KaalmTxConfig c, double rate, double seconds) {
    std::vector<dect2::cf32> iq;
    std::string err;
    KaalmTxController t;
    c.sinkFactory = [&] { return std::unique_ptr<dect2::TxSink>(new Capture(&iq, rate)); };
    c.seconds = seconds;
    c.sampleRateHz = rate;
    if (!t.start(c, err)) { std::printf("FAIL make signal: %s\n", err.c_str()); fails++; return iq; }
    for (int i = 0; i < 3000 && t.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    t.stop();
    return iq;
}
// OnAir sends in real time or faster; the app drops what it cannot keep up with (and counts it). The test sends at three times real time: the same
// samples reach the receiver, only sooner (faster than that the receiver drops samples).
static void pace(size_t n, double rate) { std::this_thread::sleep_for(std::chrono::microseconds((long)(n * 1e6 / rate / 3))); }
static void feed(kalink::Client& cl, int ch, const std::vector<dect2::cf32>& iq, size_t limit, double rate) {
    size_t sent = 0;
    for (int spin = 0; ch > 0 && sent < iq.size() && spin < 20000; ) {
        const size_t n = std::min<size_t>({4800, iq.size() - sent, (size_t)cl.rx_credit(ch)});
        if (n == 0) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); spin++; continue; }
        cl.send_iq(ch, (const kalink::cf*)&iq[sent], n);
        sent += n;
        pace(n, rate);
        if (sent >= limit) break;
    }
}

static void queueAndScale() {
    LinkOutQueue q;
    const auto t0 = std::chrono::steady_clock::now();
    int taken = 0;
    for (int i = 0; i < 20; i++) taken += q.push(LinkOutQueue::Picture, [] {});
    CHECK(taken == 16 && q.dropped(LinkOutQueue::Picture) == 4, "pictures kept %d, dropped %d", taken, (int)q.dropped(LinkOutQueue::Picture));
    int v = 0;
    for (int i = 0; i < 10; i++) v += q.push(LinkOutQueue::Video, [] {});
    CHECK(v == 3 && q.dropped(LinkOutQueue::Video) == 7, "video kept %d", v);
    int a = 0;
    for (int i = 0; i < 50; i++) a += q.push(LinkOutQueue::Audio, [] {}, 2400);
    CHECK(a == 40 && q.dropped(LinkOutQueue::Audio) == 10, "audio kept %d", a);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1), "a full queue made the sender wait");
    int order = 0;
    q.push(LinkOutQueue::Other, [&] { order = 1; });
    std::function<void()> job;
    for (int i = 0; i < 16 + 3 + 40; i++) CHECK(q.pop(job, 10), "pop %d", i);
    CHECK(q.pop(job, 10), "the last one");
    job();
    CHECK(order == 1, "first in, first out");
    CHECK(q.push(LinkOutQueue::Picture, [] {}), "space again after taking");
    CHECK(q.dropped() == 21, "total dropped %d", (int)q.dropped());
    int w = 0, h = 0;
    CHECK(parseVideoSize("640x360", w, h) && w == 640 && h == 360, "size 640x360");
    CHECK(parseVideoSize("321x181", w, h) && w == 320 && h == 180, "odd sizes go down to even");
    CHECK(!parseVideoSize("640", w, h) && !parseVideoSize("8x8", w, h) && !parseVideoSize("640x360x2", w, h), "bad sizes");
    std::vector<uint8_t> src(64 * 32 * 3 / 2, 128), dst;
    for (int y = 0; y < 32; y++) for (int x = 0; x < 64; x++) src[y * 64 + x] = (uint8_t)(x < 32 ? 20 : 220);
    scaleI420(src.data(), 64, 32, 32, 16, dst);
    CHECK(dst.size() == 32 * 16 * 3 / 2 && dst[8] < 40 && dst[24] > 200 && dst[32 * 16] == 128, "scaled picture: %zu bytes, %d %d", dst.size(), dst[8], dst[24]);
}

static KaalmTxConfig config(TxKind k, double rate) {
    KaalmTxConfig c;
    c.kind = k;
    c.slot[0].source = std::make_shared<Tone>();
    c.slot[0].name = "KASI";
    c.meta.stationName = "KASI";
    c.slotB = false;
    c.sampleRateHz = rate;
    return c;
}

int main() {
    // the table: every kind the app can send has a mode, with a rate that carries it
    for (int i = 0; i <= (int)TxKind::KaanTv; i++) {
        const TxKind k = (TxKind)i;
        if (k == TxKind::Usb) continue;
        int n = 0;
        for (const LinkKind& l : linkKinds()) n += l.tx == k;
        CHECK(n == 1, "kind %d has %d entries in the link table", i, n);
        CHECK(linkKindRateHz(k) >= 48000 && kaalmLinkFits(linkKindWidthHz(k), linkKindRateHz(k)), "kind %d rate %.0f", i, linkKindRateHz(k));
    }
    for (const TxKind k : {
#ifdef KAAL_HAVE_KAHY
             TxKind::Kahy,
#endif
             TxKind::KaanVoice, TxKind::KaanAm }) {
        int n = 0;
        for (const LinkKind& l : linkKinds()) n += l.tx == k;
        CHECK(n == 1, "kind %d has %d entries in the link table", (int)k, n);
        CHECK(linkKindRateHz(k) >= 48000 && kaalmLinkFits(linkKindWidthHz(k), linkKindRateHz(k)), "kind %d rate %.0f", (int)k, linkKindRateHz(k));
    }
    const std::string dir = (std::filesystem::temp_directory_path() / ("kalink_test_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()))).string();
    std::filesystem::create_directories(dir);

    // the app's own transmitter, as the window side wires it: the IQ goes to the link's sink
    KaalmTxController tx;
    LinkTxStarter start = [&](TxKind k, double rate, std::function<std::unique_ptr<dect2::TxSink>()> sink, std::string& err) {
        KaalmTxConfig c = config(k, rate);
        c.sinkFactory = sink;
        return tx.start(c, err);
    };
    std::string err;
    queueAndScale();
    std::mutex setMu;
    std::vector<std::string> sets;
    LinkSetter setter = [&](bool app, const std::string& key, const std::string& value, std::string& e) {
        std::lock_guard<std::mutex> l(setMu);
        if (key == "refused") { e = "No."; return false; }
        sets.push_back(std::string(app ? "app " : "station ") + key + "=" + value);
        return true;
    };
    std::shared_ptr<KaLink> link = startKaLink(start, [&] { tx.stop(); }, dir, err, setter);
    CHECK(link != nullptr, "start: %s", err.c_str());
    if (!link) return 1;

    // IQ of a KAAL-M station to receive
    const double rate = linkKindRateHz(TxKind::KaalM);
    std::vector<dect2::cf32> iq;
    {
        KaalmTxController t;
        KaalmTxConfig c = config(TxKind::KaalM, rate);
        {   // a picture for the station: it must come over the link
            Bitmap b; b.w = 160; b.h = 120; b.px.assign((size_t)160 * 120 * 4, 200);
            const PreparedPicture p = preparePicture(b, FitMode::Crop, 600);   // the smallest the encoder makes
            std::printf("picture: %zu bytes\n", p.jpeg.size());
            t.setPictures(std::vector<std::vector<uint8_t>>{p.jpeg});
        }
        c.sinkFactory = [&] { return std::unique_ptr<dect2::TxSink>(new Capture(&iq, rate)); };
        c.seconds = 36;   // a picture of ~1.8 KB needs ~7 records
        CHECK(t.start(c, err), "make signal: %s", err.c_str());
        for (int i = 0; i < 3000 && t.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        t.stop();
    }
    std::printf("signal: %zu samples at %.0f\n", iq.size(), rate);

    kalink::Client cl;
    const auto apps = kalink::Client::discover(dir);
    CHECK(apps.size() == 1, "manifests: %zu", apps.size());
    if (apps.size() != 1 || !cl.connect(apps[0], &err)) { std::printf("FAIL connect %s\n", err.c_str()); return 1; }
    const kalink::Json& modes = cl.welcome()["modes"];
    CHECK(modes.size() == linkKinds().size() + (kaan::kTvProfiles - 1), "modes: %zu (one entry per KAAN-TV profile above 0 besides the kinds)", (size_t)modes.size());
    for (int p = 0; p < kaan::kTvProfiles; p++) {   // KAAN-TV 2.8: each profile is its own entry, its rate and width follow tvChannelHz(profile)
        const std::string id = p == 0 ? "kaantv" : "kaantv" + std::to_string(p);
        bool seen = false;
        for (size_t i = 0; i < modes.size(); i++) if (modes.at(i)["id"].as_str() == id) {
            seen = true;
            CHECK(modes.at(i)["width"].as_num() == kaan::tvChannelHz(p), "%s width %.0f", id.c_str(), modes.at(i)["width"].as_num());
            CHECK(kaalmLinkFits(kaan::tvChannelHz(p), modes.at(i)["rate"].as_num()), "%s rate %.0f", id.c_str(), modes.at(i)["rate"].as_num());
        }
        CHECK(seen, "no mode %s", id.c_str());
    }

    // receive
    const int ch = cl.open("kaalm", "rx", (uint32_t)rate, kalink::Format::cf32, 100e6, &err);
    CHECK(ch > 0, "open rx: %s", err.c_str());
    size_t sent = 0;
    while (ch > 0 && sent < iq.size()) {
        const size_t n = std::min<size_t>({4800, iq.size() - sent, (size_t)cl.rx_credit(ch)});
        if (n == 0) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
        cl.send_iq(ch, (const kalink::cf*)&iq[sent], n);
        sent += n;
        pace(n, rate);
    }
    kalink::ClientEvent e;
    kalink::Json st;
    CHECK(cl.wait_json("station", st, 8000, ch), "no station came back");
    CHECK(st["name"].as_str() == "KASI", "station name '%s'", st["name"].as_str().c_str());
    for (int i = 0; i < 100 && cl.frames_received(kalink::KindAudio) == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));   // the station is known before the first sound is out
    CHECK(cl.frames_received(kalink::KindAudio) > 0, "no audio came back");
    {   // the status has the count of what was dropped, and the picture came
        kalink::Json js;
        bool found = false;
        for (int i = 0; i < 20 && !found && cl.wait_json("status", js, 1000, ch); i++)
            for (size_t k = 0; k < js["items"].size(); k++) found = found || js["items"].at(k)["key"].as_str() == "Dropped";
        CHECK(found, "no 'Dropped' item in the status");
    }
    {
        kalink::ClientEvent im;
        // A loaded machine can make the receiver drop samples (it never waits), so the picture can miss one pass of the signal: the picture is
        // sent again and again by the station, so the signal is played again (up to two more times) with a deadline, not a fixed sleep. What is
        // checked (a JPEG of the right size arrives over the link) is unchanged.
        bool gotPic = cl.wait_kind(kalink::KindImage, im, 8000, ch);
        for (int again = 0; !gotPic && again < 2; again++) { feed(cl, ch, iq, iq.size(), rate); gotPic = cl.wait_kind(kalink::KindImage, im, 8000, ch); }
        CHECK(gotPic, "no picture came over the link");
        CHECK(im.data.size() > 100 && im.data.size() < 5000, "picture bytes %zu", im.data.size());
        bool jpeg = false;
        for (size_t i = 0; i + 1 < im.data.size() && i < 32; i++) jpeg = jpeg || (im.data[i] == 0xFF && im.data[i + 1] == 0xD8);
        CHECK(jpeg, "the picture is a JPEG");
    }
    cl.close_channel(ch);

    // settings: the mode lists them, and a change goes through (a channel's, the app's, and a refused one comes back as an error)
    for (size_t i = 0; i < modes.size(); i++) if (modes.at(i)["id"].as_str() == "kaantv") CHECK(modes.at(i)["settings"].size() >= 3, "kaantv settings %zu", modes.at(i)["settings"].size());
    {
        const int sch = cl.open("kaan", "tx", (uint32_t)linkKindRateHz(TxKind::Kaan), kalink::Format::cf32, 100e6, &err);
        CHECK(sch > 0, "open for settings: %s", err.c_str());
        cl.set(sch, "stationname", kalink::Json("Link FM"));
        cl.set(0, "textsize", kalink::Json(150));
        cl.set(sch, "level", kalink::Json(0.5));
        cl.set(sch, "tvfile", kalink::Json("x.mp4"));   // not a setting of KAAN
        kalink::Json er;
        CHECK(cl.wait_json("error", er, 3000, sch) && er["code"].as_str() == "setting", "a setting the mode lacks must come back as an error");
        for (int i = 0; i < 40; i++) { { std::lock_guard<std::mutex> l(setMu); if (sets.size() >= 3) break; } std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
        std::lock_guard<std::mutex> l(setMu);
        auto has = [&](const char* s) { for (const auto& x : sets) if (x == s) return true; return false; };
        CHECK(has("station stationname=Link FM") && has("app textsize=150") && has("station level=0.5"), "settings seen: %zu", sets.size());
        CHECK(!has("station tvfile=x.mp4"), "a setting the mode lacks was passed on");
        cl.close_channel(sch);
    }

    // KAAN-TV video: raw pictures, 640x360 for a client without AV1, as asked with video_size, else as they are
    {
        const double trate = linkKindRateHz(TxKind::KaanTv);
        KaalmTxConfig c = config(TxKind::KaanTv, trate);
        c.tvVideo = std::make_shared<Grad>();
        c.slot[0].callsign = "LY3TV";
        c.nowPlayingFn = [] { return std::string("Gradient"); };
        const std::vector<dect2::cf32> tviq = makeSignal(c, trate, 8);
        CHECK(tviq.size() > trate * 7, "TV signal %zu", tviq.size());
        struct Case { bool av1; const char* size; int w, h; };
        for (const Case k : {Case{false, "", 640, 360}, Case{false, "320x180", 320, 180}, Case{true, "", kaan::tvWidth(kaan::TvShape::Landscape, 0), kaan::tvHeight(kaan::TvShape::Landscape, 0)}}) {
            kalink::ClientOptions o;
            if (!k.av1) { o.caps.erase(std::remove(o.caps.begin(), o.caps.end(), std::string("video_av1")), o.caps.end()); }
            kalink::Client vc(o);
            if (!vc.connect(apps[0], &err)) { CHECK(false, "connect: %s", err.c_str()); continue; }
            const int vch = vc.open("kaantv", "rx", (uint32_t)trate, kalink::Format::cf32, 100e6, &err);
            CHECK(vch > 0, "open kaantv: %s", err.c_str());
            if (*k.size) vc.set(vch, "video_size", kalink::Json(k.size));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            feed(vc, vch, tviq, tviq.size(), trate);
            kalink::ClientEvent ev;
            const bool got = vc.wait_kind(kalink::KindVideo, ev, 8000, vch);
            CHECK(got, "no video (av1 %d, size '%s')", k.av1, k.size);
            if (got && ev.data.size() > 5) {
                const int w = ev.data[1] | (ev.data[2] << 8), h = ev.data[3] | (ev.data[4] << 8);
                CHECK(w == k.w && h == k.h, "video %dx%d, wanted %dx%d", w, h, k.w, k.h);
                const size_t off = ev.data.size() - (size_t)w * h * 3 / 2;
                CHECK(off == 13, "video header %zu bytes", off);
                if (off == 13 && w * h > 0) {
                    const uint8_t* y = ev.data.data() + off;
                    const int row = h / 2;
                    CHECK(y[row * w + w / 8] + 60 < y[row * w + w * 7 / 8], "the picture is dark on the left, bright on the right (%d, %d)", y[row * w + w / 8], y[row * w + w * 7 / 8]);
                }
            }
            vc.disconnect();
        }
    }

    // transmit: IQ comes back
    const int tch = cl.open("kaan", "tx", (uint32_t)linkKindRateHz(TxKind::Kaan), kalink::Format::cf32, 100e6, &err);
    CHECK(tch > 0, "open tx: %s", err.c_str());
    std::vector<kalink::cf> got(48000);
    double energy = 0;
    if (tch > 0) {
        cl.start(tch);
        for (int i = 0; i < 40 && energy == 0; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            cl.read_tx(tch, got.data(), got.size());
            for (const auto& s : got) energy += std::norm(s);
        }
        CHECK(energy > 1.0, "tx energy %.3f", energy);
        CHECK(cl.tx_received(tch) > 0, "no tx samples");
        cl.close_channel(tch);
    }
    cl.disconnect();
    stopKaLink(link);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("ok\n");
    return 0;
}
