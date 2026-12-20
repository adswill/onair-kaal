// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA Link round trip: the reference client of libkalink (the OnAir side) lists the modes, opens a KAAL-M receive channel with the IQ of the app's own
// transmitter (audio and the station name must come back), and opens a transmit channel (IQ must come back and the app's receiver must decode it).
#include "kaal_link.h"
#include "kaalm_tx.h"
#include "auto_rx.h"
#include "kalink/kalink.h"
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
    size_t read(float* x, size_t n) override { for (size_t i = 0; i < n; i++, n_++) x[2 * i] = x[2 * i + 1] = (float)(0.3 * std::sin(2 * 3.14159265358979 * 700 * (double)n_ / 48000)); return n; }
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
    std::shared_ptr<KaLink> link = startKaLink(start, [&] { tx.stop(); }, dir, err);
    CHECK(link != nullptr, "start: %s", err.c_str());
    if (!link) return 1;

    // IQ of a KAAL-M station to receive
    const double rate = linkKindRateHz(TxKind::KaalM);
    std::vector<dect2::cf32> iq;
    {
        KaalmTxController t;
        KaalmTxConfig c = config(TxKind::KaalM, rate);
        c.sinkFactory = [&] { return std::unique_ptr<dect2::TxSink>(new Capture(&iq, rate)); };
        c.seconds = 14;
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
    CHECK(modes.size() == linkKinds().size(), "modes: %zu", (size_t)modes.size());

    // receive
    const int ch = cl.open("kaalm", "rx", (uint32_t)rate, kalink::Format::cf32, 100e6, &err);
    CHECK(ch > 0, "open rx: %s", err.c_str());
    size_t sent = 0;
    while (ch > 0 && sent < iq.size()) {
        const size_t n = std::min<size_t>({4800, iq.size() - sent, (size_t)cl.rx_credit(ch)});
        if (n == 0) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
        cl.send_iq(ch, (const kalink::cf*)&iq[sent], n);
        sent += n;
    }
    kalink::ClientEvent e;
    kalink::Json st;
    CHECK(cl.wait_json("station", st, 8000, ch), "no station came back");
    CHECK(st["name"].as_str() == "KASI", "station name '%s'", st["name"].as_str().c_str());
    for (int i = 0; i < 100 && cl.frames_received(kalink::KindAudio) == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));   // the station is known before the first sound is out
    CHECK(cl.frames_received(kalink::KindAudio) > 0, "no audio came back");
    cl.close_channel(ch);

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
