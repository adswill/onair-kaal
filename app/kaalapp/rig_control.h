// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: control of a transceiver next to the computer, for the audio-band signals (KAAL-HF, USB, ...): the sound card carries the audio,
// this carries the radio's frequency, mode and PTT. No Hamlib is linked (licence): rigctld is spoken to over TCP (its documented text protocol),
// flrig over XML-RPC, a serial port is used for PTT on RTS or DTR only, and VOX needs no control at all.
// Every call to the radio runs on the RigService's own thread or the caller's (PTT), with a timeout; the window thread only reads status().
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kaalapp {

enum class RigKind { Vox = 0, Rigctld = 1, Flrig = 2, SerialRts = 3, SerialDtr = 4 };
constexpr const char* kRigKinds = "vox|rigctld|flrig|rts|dtr";   // the order of RigKind, also the API's words

struct RigConfig {
    RigKind kind = RigKind::Vox;
    std::string host = "127.0.0.1";
    int port = 4532;             // rigctld 4532, flrig 12345
    std::string serialPort;      // "/dev/cu.usbserial-1410", "COM3"
    int timeoutMs = 1000;        // every single call
    int pollMs = 250;
};
int rigDefaultPort(RigKind k);

// What a backend can do; a call it cannot do returns false with err set. All calls are blocking, so they are never made on the window thread.
class RigBackend {
public:
    virtual ~RigBackend() = default;
    virtual bool connect(std::string& err) = 0;
    virtual void disconnect() = 0;
    virtual bool canTune() const { return false; }     // frequency and mode can be read and set
    virtual bool getFreq(double&, std::string& err) { err = "this control cannot read the frequency"; return false; }
    virtual bool setFreq(double, std::string& err) { err = "this control cannot set the frequency"; return false; }
    virtual bool getMode(std::string&, std::string& err) { err = "this control cannot read the mode"; return false; }
    virtual bool setMode(const std::string&, std::string& err) { err = "this control cannot set the mode"; return false; }
    virtual bool setPtt(bool on, std::string& err) = 0;
    virtual bool getSwr(double&) { return false; }       // 1.0 and up; false: the radio does not say
    virtual bool getPower(double&) { return false; }     // 0 .. 1 of full power
    virtual bool setPower(double, std::string&) { return false; }
    virtual bool getSMeter(double&) { return false; }    // dB relative to S9
};
std::unique_ptr<RigBackend> makeRigBackend(const RigConfig& c);

struct RigStatus {
    bool connected = false;
    double freqHz = 0;           // the dial
    std::string mode;            // "USB", "LSB", "PKTUSB" ...
    bool ptt = false;            // what this program asked for last
    bool haveSwr = false, havePower = false, haveSMeter = false;
    double swr = 0, power = 0, sMeterDb = 0;
    std::string error;           // why it is not connected, plain words; "" when fine
    bool canTune = false;
};

class RigService {
public:
    ~RigService() { stop(); }
    void start(const RigConfig& c);          // connects in the background and keeps trying; polls the radio
    void startIfChanged(const RigConfig& c);  // start(), unless it already runs with these settings
    void stop();                             // releases PTT, then ends the thread
    RigStatus status() const;
    // asked from any thread, done on the service's thread; never wait
    void setFreqAsync(double hz);
    void setModeAsync(const std::string& m);
    void setPowerAsync(double fraction);
    // blocks for at most about 2 timeouts; false: the radio did not do it (err says why)
    bool setPtt(bool on, std::string& err);
    bool ptt() const { return ptt_.load(); }
private:
    void run();
    bool ensure(std::string& err);           // call with bm_ held
    RigConfig cfg_;
    std::thread th_;
    std::atomic<bool> quit_{false}, ptt_{false};
    mutable std::mutex sm_;                  // status_ and the queue
    std::mutex bm_;                          // the backend: one call at a time
    std::condition_variable cv_;
    std::unique_ptr<RigBackend> be_;
    bool up_ = false;
    RigStatus status_;
    std::vector<std::function<void(RigBackend&)>> todo_;
};

}  // namespace kaalapp
