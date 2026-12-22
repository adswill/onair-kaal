// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kaal_link.h"
#include "api_settings.h"
#include "auto_rx.h"
#include "tv_link.h"
#include "kaalm_tx_settings.h"
#include "kalink/kalink.h"
#include "kaan/kaan.h"
#include "kaan/stereo.h"
#include "kaan/tv.h"
#include "kavl/kavl_phy.h"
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
        {TxKind::KaalFm, 3, "kaalfm", "KAAL-FM", "FM stereo with RDS and two hidden digital services."},
        {TxKind::Kaan, 4, "kaan", "KAAN", "Analog sound that sounds like noise on other radios."},
        {TxKind::KaanStereo, 5, "kaanstereo", "KAAN stereo", "KAAN in stereo, 38 kHz wide."},
        {TxKind::KaanTv, 6, "kaantv", "KAAN-TV", "Analog TV with sound, 470 kHz wide."},
        {TxKind::KaalHf, 7, "kaalhf", "KAAL-HF", "Messages and files over a weak short-wave signal."},
#ifdef KAAL_HAVE_KAHY
        {TxKind::Kahy, 15, "kahy", "KAHY-TV", "Digital TV with sound that keeps a picture on a weak signal, 350 kHz wide."},
#endif
        {TxKind::KaanVoice, 16, "kaanvoice", "KAAN-Voice", "Speech in a 2.7 kHz channel, clearer than SSB on bad short wave."},
        {TxKind::KaanAm, 17, "kaanam", "KAAN-AM stereo", "AM for short and medium wave: any AM radio plays it in mono, this app in stereo."},
    };
    return k;
}
const char* const kUsbNote = "USB is a plain voice signal and has no link mode.";

static std::atomic<double> gKaalmWidth{0};
static std::atomic<int> gKavlProfile{7};
static std::atomic<int> gKaanAmWidth{9};
void setLinkKaanAmWidth(int kHz) { gKaanAmWidth = kHz; }
void setLinkKavlProfile(int i) { gKavlProfile = i; }
void setLinkKaalmWidth(double hz) { gKaalmWidth = hz; }

double linkKindWidthHz(TxKind k) {   // the same numbers as linkWidthFor in kaalm_tx_ui.cpp
    switch (k) {
        case TxKind::KaalAm: return 2 * kKaalAmDigitalHighEdgeHz;
        case TxKind::Usb: return 2 * kKaalUsbHiHz;
        case TxKind::Kaan: return kaan::kChannelHz;
        case TxKind::KaanStereo: return kaan::kStereoChannelHz;
        case TxKind::KaanTv: return kaan::kTvChannelHz;
        case TxKind::KaalHf: return 2 * kKaalHfHiHz;
        case TxKind::Kahy: return 350000.0;   // KAHY-TV (kahy_tx.h)
        case TxKind::KaanVoice: return 2400.0;
        case TxKind::KaanAm: return 1000.0 * gKaanAmWidth;
        case TxKind::Kavl: return 1.02 * kavl::videoProfile(gKavlProfile).symRate;
        case TxKind::KaalFm: return 2 * kKaalFmEdgeHz;
        default: { const double w = gKaalmWidth; return w > 0 ? w : kaalmSignal(dect2::kaalm::ProfileId::Layered2x24, true, 0).widthHz(); }
    }
}
double linkKindRateHz(TxKind k) { return kaalmMatchRateHz(linkKindWidthHz(k)); }


bool LinkOutQueue::push(Class c, std::function<void()> job, size_t weight) {
    static const size_t limit[4] = {96000, 16, 3, 64};
    std::lock_guard<std::mutex> l(mu_);
    if (closed_ || (used_[c] > 0 && used_[c] + weight > limit[c])) { dropped_[c]++; return false; }
    used_[c] += weight;
    q_.push_back({c, weight, std::move(job)});
    cv_.notify_one();
    return true;
}
bool LinkOutQueue::pop(std::function<void()>& job, int waitMs) {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait_for(l, std::chrono::milliseconds(waitMs), [&] { return closed_ || !q_.empty(); });
    if (closed_ || q_.empty()) return false;
    Item it = std::move(q_.front());
    q_.pop_front();
    used_[it.c] -= it.w;
    job = std::move(it.job);
    return true;
}
void LinkOutQueue::close() { { std::lock_guard<std::mutex> l(mu_); closed_ = true; } cv_.notify_all(); }
uint64_t LinkOutQueue::dropped() const { std::lock_guard<std::mutex> l(mu_); return dropped_[0] + dropped_[1] + dropped_[2] + dropped_[3]; }
uint64_t LinkOutQueue::dropped(Class c) const { std::lock_guard<std::mutex> l(mu_); return dropped_[c]; }

bool parseVideoSize(const std::string& s, int& w, int& h) {
    int a = 0, b = 0;
    char x = 0, tail = 0;
    if (std::sscanf(s.c_str(), "%d%c%d%c", &a, &x, &b, &tail) != 3 || (x != 'x' && x != 'X')) return false;
    a &= ~1; b &= ~1;
    if (a < 16 || b < 16 || a > 4096 || b > 4096) return false;
    w = a; h = b;
    return true;
}
void scaleI420(const uint8_t* src, int sw, int sh, int dw, int dh, std::vector<uint8_t>& dst) {
    dst.resize((size_t)dw * dh * 3 / 2);
    auto plane = [](const uint8_t* s, int w, int h, uint8_t* d, int ow, int oh) {
        for (int y = 0; y < oh; y++) {
            const float fy = std::max(0.f, ((float)y + 0.5f) * h / oh - 0.5f);
            const int y0 = std::min(h - 1, (int)fy), y1 = std::min(h - 1, y0 + 1);
            const float ty = fy - y0;
            for (int x = 0; x < ow; x++) {
                const float fx = std::max(0.f, ((float)x + 0.5f) * w / ow - 0.5f);
                const int x0 = std::min(w - 1, (int)fx), x1 = std::min(w - 1, x0 + 1);
                const float tx = fx - x0;
                const float a = s[y0 * w + x0] * (1 - tx) + s[y0 * w + x1] * tx, b = s[y1 * w + x0] * (1 - tx) + s[y1 * w + x1] * tx;
                d[y * ow + x] = (uint8_t)(a * (1 - ty) + b * ty + 0.5f);
            }
        }
    };
    const size_t sy = (size_t)sw * sh, sc = sy / 4, dy = (size_t)dw * dh, dc = dy / 4;
    plane(src, sw, sh, dst.data(), dw, dh);
    plane(src + sy, sw / 2, sh / 2, dst.data() + dy, dw / 2, dh / 2);
    plane(src + sy + sc, sw / 2, sh / 2, dst.data() + dy + dc, dw / 2, dh / 2);
}

namespace {

// What OnAir may change per kind of signal: the station settings of the API (api_settings.h), by name. The kind itself is the mode.
const char* settingKeysFor(TxKind k) {
    switch (k) {
        case TxKind::KaalM: return "stationname bio country language website stations protection level imprint";
        case TxKind::KaalAm: return "stationname loudness amsidebands broadcastsound level";
        case TxKind::KaalFm: return "stationname broadcastsound level";
        case TxKind::Kaan: case TxKind::KaanStereo: return "stationname level";
        case TxKind::KaanTv: return "stationname tvfile tvcolour tvshape level";
        case TxKind::KaalHf: return "message hfspeed";
        case TxKind::Kahy: return "kahyfile";
        case TxKind::KaanVoice: return "voicemic";
        case TxKind::KaanAm: return "kaanamwidth level";
        default: return "";
    }
}
bool keyAllowed(TxKind k, const std::string& key) {
    const std::string list = std::string(" ") + settingKeysFor(k) + " ";
    return list.find(" " + key + " ") != std::string::npos;
}
kalink::Json settingsFor(TxKind k) {
    kalink::Json out = kalink::Json::array();
    const std::string list = std::string(" ") + settingKeysFor(k) + " ";
    for (const ApiSetting& t : apiSettings()) {
        if (t.scope != ApiScope::Station || list.find(std::string(" ") + t.name + " ") == std::string::npos) continue;
        kalink::Json s = kalink::Json::object();
        s.set("key", t.name); s.set("label", t.what); s.set("help", t.what);
        switch (t.type) {
            case ApiType::OnOff: s.set("kind", "bool"); s.set("value", false); break;
            case ApiType::Whole: s.set("kind", "int"); s.set("min", t.lo); s.set("max", t.hi); s.set("value", t.lo); break;
            case ApiType::Number: s.set("kind", "float"); s.set("min", t.lo); s.set("max", t.hi); s.set("value", t.lo); break;
            case ApiType::Choice: {
                s.set("kind", "choice");
                kalink::Json ch = kalink::Json::array();
                for (const std::string& name : apiChoiceList(t.choices)) ch.push(name);
                s.set("choices", ch); s.set("value", apiChoiceName(t.choices, 0));
                break;
            }
            case ApiType::File: s.set("kind", "file"); s.set("value", ""); break;
            default: s.set("kind", "text"); s.set("value", ""); break;
        }
        out.push(s);
    }
    return out;
}
std::string valueText(const kalink::Json& v) {
    if (v.is_bool()) return v.as_bool() ? "1" : "0";
    if (v.is_num()) { char b[40]; std::snprintf(b, sizeof b, "%.10g", v.as_num()); return b; }
    return v.as_str();
}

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
    std::atomic<uint64_t> iqDropped{0};
    LinkOutQueue out;
    std::thread sendTh;
    std::atomic<int> vw{0}, vh{0};   // the video size OnAir wants (landscape; 0: as it comes)
    std::string lastDropped;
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
    kalink::Channel* cp = &ch;
    LinkOutQueue& q = s.out;
    q.push(LinkOutQueue::Other, [cp, sig] { cp->send_signal(sig); });
    const std::string status = locked ? "Locked" : "Searching";
    const uint64_t lost = q.dropped() + s.iqDropped;
    const std::string lostText = std::to_string(lost);
    if (status != s.lastStatus || lostText != s.lastDropped) {
        s.lastStatus = status; s.lastDropped = lostText;
        kalink::Json items = kalink::Json::array();
        kalink::Json it = kalink::Json::object();
        it.set("key", "Lock"); it.set("text", status); it.set("lamp", locked ? "good" : "warn");
        items.push(it);
        kalink::Json dr = kalink::Json::object();
        dr.set("key", "Dropped"); dr.set("text", lostText); dr.set("lamp", lost ? "warn" : "good");
        items.push(dr);
        q.push(LinkOutQueue::Other, [cp, items] { cp->send_status(items); });
    }
    if (locked && (v.stationName != s.lastName || v.nowPlaying != s.lastNow)) {
        s.lastName = v.stationName; s.lastNow = v.nowPlaying;
        kalink::Json st = kalink::Json::object();
        st.set("name", v.stationName); st.set("now", v.nowPlaying); st.set("bio", v.bio);
        const std::string logText = "Station: " + v.stationName;
        q.push(LinkOutQueue::Other, [cp, st, logText] { cp->send_station(st); cp->send_log(logText); });
    }
    for (const KaalmPicture& p : v.pictures)
        if (!p.jpeg.empty() && !s.sentPics.count(p.id)) {
            auto jpeg = std::make_shared<std::vector<uint8_t>>(p.jpeg.begin(), p.jpeg.end());
            const uint16_t id = p.id;
            if (q.push(LinkOutQueue::Picture, [cp, id, jpeg] { cp->send_image(1, id, jpeg->data(), jpeg->size()); })) s.sentPics.insert(p.id);   // a dropped one is tried again
        }
    if (v.tv) {
        if (const std::shared_ptr<TvFrames> f = s.rx.tvFrames()) {
            std::vector<uint8_t> yuv;
            kaan::TvShape shape = kaan::TvShape::Landscape;
            if (f->current(yuv, shape, s.tvSeq)) {
                int w = kaan::tvWidth(shape, f->profile()), h = kaan::tvHeight(shape, f->profile());
                const int vw = s.vw, vh = s.vh;
                if (vw > 0 && vh > 0) {
                    const int dw = shape == kaan::TvShape::Landscape ? vw : vh, dh = shape == kaan::TvShape::Landscape ? vh : vw;
                    std::vector<uint8_t> scaled;
                    scaleI420(yuv.data(), w, h, dw, dh, scaled);
                    yuv.swap(scaled); w = dw; h = dh;
                }
                auto pic = std::make_shared<std::vector<uint8_t>>(std::move(yuv));
                q.push(LinkOutQueue::Video, [cp, w, h, pic] { cp->send_video(0, (uint16_t)w, (uint16_t)h, 0, pic->data(), pic->size()); });
            }
        }
    }
}

void sendWorker(RxState* s) {   // the only thread that waits for the connection
    std::function<void()> job;
    for (;;) {
        if (s->out.pop(job, 200)) job();
        else if (s->out.closed()) return;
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
LinkSetter bridgeSetter() {
    return [](bool app, const std::string& key, const std::string& value, std::string& err) {
        auto w = std::make_shared<LinkWork>();
        w->set = true; w->app = app; w->key = key; w->value = value;
        const bool ok = linkBridge().post(w, 3000);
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
    LinkSetter setter;
    std::function<void()> refresh;
};

std::shared_ptr<KaLink> startKaLink(LinkTxStarter start, LinkTxStopper stop, const std::string& manifestDir, std::string& err, LinkSetter set, bool fallback) {
    auto k = std::make_shared<KaLink>();
    k->setter = std::move(set);
    k->startTx = std::move(start);
    k->stopTx = std::move(stop);
    kalink::ServerConfig cfg;
    cfg.app_id = "kaal";
    cfg.name = "OnAir KAAL";
    cfg.version = KAAL_APP_VERSION;
    cfg.manifest_dir = manifestDir;
    if (fallback) { cfg.port = kalink::kFallbackPort; cfg.require_token = false; cfg.write_manifest = false; }   // section 9: port 7373, no token, only when started for it
    k->server = std::make_unique<kalink::Server>(cfg);
    KaLink* kp = k.get();
    k->server->on_set = [kp](const std::string& key, const kalink::Json& value) {   // channel 0: the app's own settings
        std::string e;
        if (kp->setter && key != "kalink" && key != "password" && key != "apiport") kp->setter(true, key, valueText(value), e);
    };
    auto addKinds = [kp] {
    // KAAN-TV has one entry per profile (0 to 4): the id, the rate and the width of each are fixed, so OnAir opens it with no setting to change first.
    std::vector<std::pair<const LinkKind*, int>> entries;
    for (const LinkKind& kind : linkKinds()) {
        entries.push_back({&kind, 0});
        if (kind.tx == TxKind::KaanTv) for (int p = 1; p < kaan::kTvProfiles; p++) entries.push_back({&kind, p});
    }
    for (const auto& en : entries) {
        const LinkKind& kind = *en.first;
        const LinkKind* kd = &kind;
        const int prof = en.second;
        const bool tvp = kind.tx == TxKind::KaanTv;
        const double width = tvp ? kaan::tvChannelHz(prof) : linkKindWidthHz(kind.tx);
        const double rate = tvp ? kaalmMatchRateHz(width) : linkKindRateHz(kind.tx);
        const std::string id = prof == 0 ? std::string(kind.id) : std::string(kind.id) + std::to_string(prof);
        char kHz[40];
        std::snprintf(kHz, sizeof kHz, "%g kHz", width / 1000);
        const std::string name = prof == 0 ? std::string(kind.name) : std::string(kind.name) + " " + kHz;
        kalink::Json m = kalink::Json::object();
        m.set("id", id); m.set("name", name); m.set("family", "KAAL"); m.set("group", "KA modes");
        m.set("rx", true); m.set("tx", true);
        m.set("rate", rate);
        m.set("rates", kalink::Json::array());
        m.set("width", width);
        kalink::Json out = kalink::Json::array();
        for (const char* o : {"audio", "status", "station", "signal", "image", "log"}) out.push(std::string(o));
        if (kind.tx == TxKind::KaanTv) out.push(std::string("video"));
        m.set("outputs", out);
        m.set("settings", settingsFor(kind.tx));
        m.set("help", kind.help);
        kalink::ModeHandler h;
        h.check_rate = [width](uint32_t r, std::string& why) {   // section 9 rule 2: a rate that cannot carry the signal is a "rate" error
            if (r < 8000 || r > 20000000u || !kaalmLinkFits(width, (double)r)) { why = "This mode needs a sample rate of at least the signal's width."; return false; }
            return true;
        };
        h.open = [kp, kd, rate, prof](kalink::Channel& ch, std::string& e) {
            if (ch.is_rx()) {
                auto s = std::make_shared<RxState>();
                s->ch = &ch;
                s->rx.setMode(kd->rxMode);
                s->rx.configure((double)ch.rate());
                RxState* sp = s.get();
                if (kd->tx == TxKind::KaanTv && !ch.client_has_cap("video_av1")) { s->vw = 640; s->vh = 360; }   // raw pictures only: a size that is small enough
                s->rx.setRatedTap([sp](const int16_t* p, size_t n, int r) {
                    auto pcm = std::make_shared<std::vector<float>>(n);
                    for (size_t i = 0; i < n; i++) (*pcm)[i] = p[i] / 32768.f;
                    kalink::Channel* cp = sp->ch;
                    sp->out.push(LinkOutQueue::Audio, [cp, pcm, r] { cp->send_audio(pcm->data(), pcm->size(), (uint32_t)r, 1); }, n);
                });
                s->th = std::thread(rxWorker, sp);
                s->sendTh = std::thread(sendWorker, sp);
                ch.user = s;
                return true;
            }
            if (kd->tx == TxKind::KaanTv && kp->setter && !kp->setter(false, "tvprofile", std::to_string(prof), e)) { if (e.empty()) e = "The app cannot change the TV profile now."; return false; }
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
                s->out.close();
                if (s->sendTh.joinable()) s->sendTh.join();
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
            if (s->queued > (size_t)ch.rate() * 2) { s->iqDropped++; return; }   // the receiver is behind: drop and count (OnAir never waits for us)
            s->q.emplace_back(iq, iq + n);
            s->queued += n;
            s->cv.notify_one();
        };
        h.pull = [](kalink::Channel& ch, kalink::cf* out, size_t n) -> size_t {
            auto t = std::static_pointer_cast<TxState>(ch.user);
            return t ? t->sink->pull(out, n) : 0;
        };
        h.set = [kp, kd](kalink::Channel* ch, const std::string& key, const kalink::Json& value) {
            if (ch && key == "video_size") {   // OnAir cannot take AV1: a smaller raw picture
                int w = 0, hh = 0;
                auto s = std::static_pointer_cast<RxState>(ch->user);
                if (kd->tx == TxKind::KaanTv && ch->is_rx() && s && parseVideoSize(value.as_str(), w, hh)) { s->vw = w; s->vh = hh; }
                else ch->send_error("setting", "video_size is a size like 640x360, for the TV signal's receive channel.");
                return;
            }
            const std::string v = valueText(value);
            std::string e;
            if (ch && !keyAllowed(kd->tx, key)) { ch->send_error("setting", "This mode has no setting " + key + "."); return; }
            if (!kp->setter) return;
            if (!kp->setter(ch == nullptr, key, v, e) && ch) ch->send_error("setting", e.empty() ? "The app did not take " + key + "." : e);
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
static bool gKaLinkFallback = false;
void setKaLinkFallback(bool on) { gKaLinkFallback = on; }
bool kaLinkFallback() { return gKaLinkFallback; }
int kaLinkPort(const KaLink& k) { return k.server->port(); }
void stopKaLink(std::shared_ptr<KaLink>& k) { if (k) { k->server->stop(); k.reset(); } }

}  // namespace kaalapp
