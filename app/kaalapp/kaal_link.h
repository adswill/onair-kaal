// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: KA Link (third_party/kalink, docs in ~/ka-link EXTERNAL-MODES.md). The app runs a KA Link server so OnAir can receive and transmit every kind of
// signal of this app without knowing them: the modes are made from one table (linkKinds()), so a new kind appears in OnAir by itself.
#pragma once
#include "kaalm_tx.h"
#include "dect2/source/source.h"
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

// One kind of signal the app sends and receives. Every TxKind has exactly one entry (test kaalapp_link_ka checks it).
struct LinkKind {
    TxKind tx;
    int rxMode;            // AutoReceiver::setMode number
    const char* id;        // the mode id OnAir sees
    const char* name;
    const char* help;
};
const std::vector<LinkKind>& linkKinds();
double linkKindWidthHz(TxKind k);   // the occupied width of the kind, as the Broadcast page's link rate is worked out (kaalm_tx_ui.cpp linkWidthFor)
double linkKindRateHz(TxKind k);    // the SimTX rate the kind needs: what 'SimTX sample rate for this signal' says

// What starts a transmission for a kind: the app's own transmitter with the user's station settings, its IQ going to the sink instead of SimTX. Returns false
// with plain words in err. The window side wires it up (linkTxStarterFor); tests give their own.
using LinkTxStarter = std::function<bool(TxKind kind, double rateHz, std::function<std::unique_ptr<dect2::TxSink>()> sink, std::string& err)>;
using LinkTxStopper = std::function<void()>;
// A setting OnAir changed. false and plain words in err when it was not taken.
using LinkSetter = std::function<bool(bool app, const std::string& key, const std::string& value, std::string& err)>;

// What the receive side sends to OnAir waits here, per kind, with a limit: when the connection is slower than the receiver, what does not fit is dropped and
// counted, the receiver never waits.
class LinkOutQueue {
public:
    enum Class { Audio = 0, Picture = 1, Video = 2, Other = 3 };
    // weight: audio frames (limit 2 s at 48 kHz); the others count 1 each (limits 16 pictures, 3 pictures of video, 64 small messages)
    bool push(Class c, std::function<void()> job, size_t weight = 1);   // false: dropped (counted); never blocks
    bool pop(std::function<void()>& job, int waitMs);                    // false: nothing came in time, or it is closed and empty
    void close();
    bool closed() const { std::lock_guard<std::mutex> l(mu_); return closed_; }
    uint64_t dropped() const;
    uint64_t dropped(Class c) const;
private:
    struct Item { Class c; size_t w; std::function<void()> job; };
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Item> q_;
    size_t used_[4] = {0, 0, 0, 0};
    uint64_t dropped_[4] = {0, 0, 0, 0};
    bool closed_ = false;
};
// An I420 picture (sw x sh, even sizes) scaled to dw x dh (even), bilinear; dst has dw*dh*3/2 bytes.
void scaleI420(const uint8_t* src, int sw, int sh, int dw, int dh, std::vector<uint8_t>& dst);
// "640x360" -> w, h (even, 16 .. 4096); false when it is no size
bool parseVideoSize(const std::string& s, int& w, int& h);

// The link's threads cannot touch the window's state (Panel is window-thread only): they post work here and wait; the window takes it in remoteTick.
struct LinkWork {
    bool start = true;          // false: stop
    bool set = false;           // a setting of OnAir's: key and value (app: app-wide, else the station's settings of the mode)
    bool app = false;
    std::string key, value;
    TxKind kind = TxKind::KaalM;
    double rate = 0;
    std::function<std::unique_ptr<dect2::TxSink>()> sink;
    bool ok = false, done = false;
    std::string err;
};
class LinkBridge {
public:
    bool post(const std::shared_ptr<LinkWork>& w, int waitMs);   // false when it was not done in time (the window is not there, or the app is closing)
    void take(std::vector<std::shared_ptr<LinkWork>>& out);
    void finish(const std::shared_ptr<LinkWork>& w, bool ok, const std::string& err);
    void shutdown();            // everything waiting ends at once
    void wake(std::function<void()> f) { wake_ = std::move(f); }
private:
    struct Impl;
    std::shared_ptr<Impl> impl();
    std::function<void()> wake_;
};
LinkBridge& linkBridge();
LinkTxStarter bridgeStarter();
LinkTxStopper bridgeStopper();
LinkSetter bridgeSetter();
void setLinkKaanAmWidth(int kHz);     // the KAAN-AM stereo width chosen, for linkKindWidthHz
void setLinkKavlProfile(int index);   // the KAVL picture size chosen (kavl::videoProfile), for linkKindWidthHz
void setLinkKaalmWidth(double hz);   // the width of the signal the user chose for KAAL-M (0: the default)

struct KaLink;
// Starts the server (writes the manifest); nullptr and err when it cannot. manifestDir empty: the system's folder.
std::shared_ptr<KaLink> startKaLink(LinkTxStarter start, LinkTxStopper stop, const std::string& manifestDir, std::string& err, LinkSetter set = nullptr, bool fallback = false);   // fallback: port 7373, no token, no manifest (only when the app was started with --kalink-fallback)
int kaLinkPort(const KaLink&);
void setKaLinkFallback(bool on);   // --kalink-fallback (main.cpp); read by linkSync (link_ui.cpp)
bool kaLinkFallback();
void stopKaLink(std::shared_ptr<KaLink>& k);
void kaLinkRefreshModes(KaLink& k);   // the list again (the KAAL-M width changed)

}  // namespace kaalapp
