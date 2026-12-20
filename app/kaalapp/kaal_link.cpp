// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "kaal_link.h"
#include "auto_rx.h"
#include "tv_link.h"
#include "kaalm_tx_settings.h"
#include "kalink/kalink.h"
#include "kaan/kaan.h"
#include "kaan/stereo.h"
#include "kaan/tv.h"
#include "kaal_am.h"
#include "kaal_fm.h"
#include "hf_lane.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

namespace kaalapp {

const std::vector<LinkKind>& linkKinds() {
    static const std::vector<LinkKind> k = {
        {TxKind::KaalM, 1, "kaalm", "KAAL-M", "Digital music, 1 to 8 services, with pictures and text."},
        {TxKind::KaalAm, 2, "kaalam", "KAAL-AM", "AM radio with two small digital sidebands."},
        {TxKind::KaalFm, 3, "kaalfm", "KAAL-FM", "FM stereo with RDS and two small digital blocks."},
        {TxKind::Kaan, 4, "kaan", "KAAN", "Analog sound that sounds like noise on other radios."},
        {TxKind::KaanStereo, 5, "kaanstereo", "KAAN stereo", "KAAN in stereo, 38 kHz wide."},
        {TxKind::KaanTv, 6, "kaantv", "KAAN-TV", "Analog TV with sound, 470 kHz wide."},
        {TxKind::KaalHf, 7, "kaalhf", "KAAL-HF", "Messages and files over a weak short-wave signal."},
    };
    return k;
}
const char* const kUsbNote = "USB is a plain voice signal and has no link mode.";

static std::atomic<double> gKaalmWidth{0};
void setLinkKaalmWidth(double hz) { gKaalmWidth = hz; }

double linkKindWidthHz(TxKind k) {   // the same numbers as linkWidthFor in kaalm_tx_ui.cpp
    switch (k) {
        case TxKind::KaalAm: return 2 * kKaalAmDigitalHighEdgeHz;
        case TxKind::Usb: return 2 * kKaalUsbHiHz;
        case TxKind::Kaan: return kaan::kChannelHz;
        case TxKind::KaanStereo: return kaan::kStereoChannelHz;
        case TxKind::KaanTv: return kaan::kTvChannelHz;
        case TxKind::KaalHf: return 2 * kKaalHfHiHz;
        case TxKind::KaalFm: return 2 * (kKaalFmSideHz + kKaalFmSideWidthHz / 2);
        default: { const double w = gKaalmWidth; return w > 0 ? w : kaalmSignal(dect2::kaalm::ProfileId::Layered2x24, true, 0).widthHz(); }
    }
}
double linkKindRateHz(TxKind k) { return kaalmMatchRateHz(linkKindWidthHz(k)); }

namespace {

const LinkKind* kindById(const std::string& id) {
    for (const LinkKind& k : linkKinds()) if (id == k.id) return &k;
    return nullptr;
}

// The IQ the transmitter makes, waiting for OnAir's credit: write() waits while a few seconds are queued (the controller then makes no more), pull() takes.
class LinkTxSink : public dect2::TxSink {
public:
    explicit LinkTxSink(double rate) : rate_(rate) {}
    bool open(const dect2::TxTune&, std::string&) override { return true; }
    bool write(const dect2::cf32* x, size_t n, std::string& err) override {
        std::unique_lock<std::mutex> l(mu_);
        const size_t cap = (size_t)(rate_ * 2);
        cv_.wait(l, [&] { return closed_ || q_.size() < cap; });
        if (closed_) { err = "OnAir closed the link"; return false; }
        q_.insert(q_.end(), x, x + n);
        return true;
    }
    void close() override { { std::lock_guard<std::mutex> l(mu_); closed_ = true; } cv_.notify_all(); }
    double sampleRate() const override { return rate_; }
    bool realtime() const override { return false; }
    bool basebandOnly() const override { return true; }
    bool anyRate() const override { return true; }
    std::string name() const override { return "KA Link"; }
    size_t pull(dect2::cf32* out, size_t n) {
        std::lock_guard<std::mutex> l(mu_);
        n = std::min(n, q_.size());
        for (size_t i = 0; i < n; i++) { out[i] = q_.front(); q_.pop_front(); }
        cv_.notify_all();
        return n;
    }
private:
    double rate_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<dect2::cf32> q_;
    bool closed_ = false;
};

struct TxState { std::shared_ptr<LinkTxSink> sink; };

// The receiver of one channel: IQ comes in on the connection's thread, a worker feeds the receiver and sends what comes out.
struct RxState {
    AutoReceiver rx;
    std::thread th;
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::vector<dect2::cf32>> q;
    size_t queued = 0;
    bool stop = false;
    kalink::Channel* ch = nullptr;
    std::string lastName, lastNow, lastStatus;
    std::set<uint16_t> sentPics;
    uint64_t tvSeq = 0;
    std::vector<float> audio;
};

void publish(RxState& s) {
    kalink::Channel& ch = *s.ch;
    const std::shared_ptr<const AutoView> vp = s.rx.viewShared();
    const AutoView& v = *vp;
    const bool locked = v.kind == AutoKind::Music || v.tv;
    kalink::Json sig = kalink::Json::object();
    sig.set("snr_db", (double)v.snrDb);
    sig.set("locked", locked);
    ch.send_signal(sig);
    const std::string status = locked ? "Locked" : "Searching";
    if (status != s.lastStatus) {
        s.lastStatus = status;
        kalink::Json items = kalink::Json::array();
        kalink::Json it = kalink::Json::object();
        it.set("key", "Lock"); it.set("text", status); it.set("lamp", locked ? "good" : "warn");
        items.push(it);
        ch.send_status(items);
    }
    if (locked && (v.stationName != s.lastName || v.nowPlaying != s.lastNow)) {
        s.lastName = v.stationName; s.lastNow = v.nowPlaying;
        kalink::Json st = kalink::Json::object();
        st.set("name", v.stationName); st.set("now", v.nowPlaying); st.set("bio", v.bio);
        ch.send_station(st);
        ch.send_log("Station: " + v.stationName);
    }
    for (const KaalmPicture& p : v.pictures)
        if (!p.jpeg.empty() && s.sentPics.insert(p.id).second) ch.send_image(1, p.id, p.jpeg.data(), p.jpeg.size());
    if (v.tv) {
        if (const std::shared_ptr<TvFrames> f = s.rx.tvFrames()) {
            std::vector<uint8_t> yuv;
            kaan::TvShape shape = kaan::TvShape::Landscape;
            if (f->current(yuv, shape, s.tvSeq))
                ch.send_video(0, (uint16_t)kaan::tvWidth(shape), (uint16_t)kaan::tvHeight(shape), 0, yuv.data(), yuv.size());
        }
    }
}

void rxWorker(RxState* s) {
    auto last = std::chrono::steady_clock::now();
    for (;;) {
        std::vector<dect2::cf32> blk;
        {
            std::unique_lock<std::mutex> l(s->mu);
            s->cv.wait_for(l, std::chrono::milliseconds(200), [&] { return s->stop || !s->q.empty(); });
            if (s->stop) return;
            if (!s->q.empty()) { blk = std::move(s->q.front()); s->q.pop_front(); s->queued -= blk.size(); }
        }
        if (!blk.empty()) s->rx.feed(blk.data(), blk.size());
        const auto now = std::chrono::steady_clock::now();
        if (now - last > std::chrono::milliseconds(200)) { last = now; publish(*s); }
    }
}

}  // namespace

struct LinkBridge::Impl {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::shared_ptr<LinkWork>> q;
    bool down = false;
};
std::shared_ptr<LinkBridge::Impl> LinkBridge::impl() { static std::shared_ptr<Impl> i = std::make_shared<Impl>(); return i; }
bool LinkBridge::post(const std::shared_ptr<LinkWork>& w, int waitMs) {
    auto i = impl();
    std::unique_lock<std::mutex> l(i->mu);
    if (i->down) { w->err = "The app is closing."; return false; }
    i->q.push_back(w);
    if (wake_) wake_();
    const bool ok = i->cv.wait_for(l, std::chrono::milliseconds(waitMs), [&] { return w->done || i->down; }) && w->done;
    if (!ok) { i->q.erase(std::remove(i->q.begin(), i->q.end(), w), i->q.end()); if (w->err.empty()) w->err = "The app's window did not answer."; }
    return ok;
}
void LinkBridge::take(std::vector<std::shared_ptr<LinkWork>>& out) { auto i = impl(); std::lock_guard<std::mutex> l(i->mu); out.swap(i->q); i->q.clear(); }
void LinkBridge::finish(const std::shared_ptr<LinkWork>& w, bool ok, const std::string& err) { auto i = impl(); { std::lock_guard<std::mutex> l(i->mu); w->ok = ok; w->err = err; w->done = true; } i->cv.notify_all(); }
void LinkBridge::shutdown() { auto i = impl(); { std::lock_guard<std::mutex> l(i->mu); i->down = true; } i->cv.notify_all(); }
LinkBridge& linkBridge() { static LinkBridge b; return b; }
LinkTxStarter bridgeStarter() {
    return [](TxKind kind, double rate, std::function<std::unique_ptr<dect2::TxSink>()> sink, std::string& err) {
        auto w = std::make_shared<LinkWork>();
        w->kind = kind; w->rate = rate; w->sink = std::move(sink);
        const bool ok = linkBridge().post(w, 8000);
        if (!ok || !w->ok) { err = w->err; return false; }
        return true;
    };
}
LinkTxStopper bridgeStopper() {
    return [] { auto w = std::make_shared<LinkWork>(); w->start = false; linkBridge().post(w, 3000); };
}

struct KaLink {
    std::unique_ptr<kalink::Server> server;
    LinkTxStarter startTx;
    LinkTxStopper stopTx;
    std::function<void()> refresh;
};

std::shared_ptr<KaLink> startKaLink(LinkTxStarter start, LinkTxStopper stop, const std::string& manifestDir, std::string& err) {
    auto k = std::make_shared<KaLink>();
    k->startTx = std::move(start);
    k->stopTx = std::move(stop);
    kalink::ServerConfig cfg;
    cfg.app_id = "kaal";
    cfg.name = "OnAir KAAL";
    cfg.version = KAAL_APP_VERSION;
    cfg.manifest_dir = manifestDir;
    k->server = std::make_unique<kalink::Server>(cfg);
    KaLink* kp = k.get();
    auto addKinds = [kp] {
    for (const LinkKind& kind : linkKinds()) {
        const LinkKind* kd = &kind;
        const double rate = linkKindRateHz(kind.tx);
        kalink::Json m = kalink::Json::object();
        m.set("id", kind.id); m.set("name", kind.name); m.set("family", "KAAL"); m.set("group", "KA modes");
        m.set("rx", true); m.set("tx", true);
        m.set("rate", rate);
        m.set("rates", kalink::Json::array());
        m.set("width", linkKindWidthHz(kind.tx));
        kalink::Json out = kalink::Json::array();
        for (const char* o : {"audio", "status", "station", "signal", "image", "log"}) out.push(std::string(o));
        if (kind.tx == TxKind::KaanTv) out.push(std::string("video"));
        m.set("outputs", out);
        m.set("settings", kalink::Json::array());
        m.set("help", kind.help);
        kalink::ModeHandler h;
        h.open = [kp, kd, rate](kalink::Channel& ch, std::string& e) {
            if (ch.is_rx()) {
                auto s = std::make_shared<RxState>();
                s->ch = &ch;
                s->rx.setMode(kd->rxMode);
                s->rx.configure((double)ch.rate());
                RxState* sp = s.get();
                s->rx.setRatedTap([sp](const int16_t* p, size_t n, int r) {
                    sp->audio.resize(n);
                    for (size_t i = 0; i < n; i++) sp->audio[i] = p[i] / 32768.f;
                    sp->ch->send_audio(sp->audio.data(), n, (uint32_t)r, 1);
                });
                s->th = std::thread(rxWorker, sp);
                ch.user = s;
                return true;
            }
            auto t = std::make_shared<TxState>();
            t->sink = std::make_shared<LinkTxSink>((double)ch.rate());
            const std::shared_ptr<LinkTxSink> sink = t->sink;
            if (!kp->startTx || !kp->startTx(kd->tx, (double)ch.rate(), [sink] { struct W : dect2::TxSink {   // the controller owns what the factory returns; the link keeps the queue
                    std::shared_ptr<LinkTxSink> s;
                    bool open(const dect2::TxTune& t, std::string& e) override { return s->open(t, e); }
                    bool write(const dect2::cf32* x, size_t n, std::string& e) override { return s->write(x, n, e); }
                    void close() override { s->close(); }
                    double sampleRate() const override { return s->sampleRate(); }
                    bool realtime() const override { return false; }
                    bool basebandOnly() const override { return true; }
                    bool anyRate() const override { return true; }
                    std::string name() const override { return "KA Link"; }
                }; auto w = std::make_unique<W>(); w->s = sink; return std::unique_ptr<dect2::TxSink>(std::move(w)); }, e)) {
                if (e.empty()) e = "The app cannot send this now.";
                return false;
            }
            ch.user = t;
            return true;
        };
        h.close = [kp](kalink::Channel& ch) {
            if (ch.is_rx()) {
                auto s = std::static_pointer_cast<RxState>(ch.user);
                if (!s) return;
                { std::lock_guard<std::mutex> l(s->mu); s->stop = true; }
                s->cv.notify_all();
                if (s->th.joinable()) s->th.join();
            } else {
                auto t = std::static_pointer_cast<TxState>(ch.user);
                if (t) t->sink->close();
                if (kp->stopTx) kp->stopTx();
            }
            ch.user.reset();
        };
        h.on_iq = [](kalink::Channel& ch, const kalink::cf* iq, size_t n, uint64_t) {
            auto s = std::static_pointer_cast<RxState>(ch.user);
            if (!s) return;
            std::lock_guard<std::mutex> l(s->mu);
            if (s->queued > (size_t)ch.rate() * 2) return;   // the receiver is behind: drop (OnAir never waits for us)
            s->q.emplace_back(iq, iq + n);
            s->queued += n;
            s->cv.notify_one();
        };
        h.pull = [](kalink::Channel& ch, kalink::cf* out, size_t n) -> size_t {
            auto t = std::static_pointer_cast<TxState>(ch.user);
            return t ? t->sink->pull(out, n) : 0;
        };
        kp->server->add_mode(m, std::move(h));
    }
    };
    addKinds();
    k->refresh = [addKinds] { addKinds(); };
    if (!k->server->start(&err)) return nullptr;
    return k;
}
void kaLinkRefreshModes(KaLink& k) { if (k.refresh) k.refresh(); }
int kaLinkPort(const KaLink& k) { return k.server->port(); }
void stopKaLink(std::shared_ptr<KaLink>& k) { if (k) { k->server->stop(); k.reset(); } }

}  // namespace kaalapp
