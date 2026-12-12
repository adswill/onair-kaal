// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "data_link.h"
#include "net/netcompat.h"
#include "net/tcp_client.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

namespace kaalapp {
namespace {

sockaddr_in loopback(int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    return a;
}

// A TCP listener on 127.0.0.1; `port` 0 is replaced by the one given.
dect2::sock_t listenOn(int& port) {
    const dect2::sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == dect2::kBadSock) return s;
#ifndef _WIN32
    const int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
#endif
    sockaddr_in a = loopback(port);
    socklen_t n = sizeof a;
    if (dect2::netgate::bind(s, (const sockaddr*)&a, sizeof a) != 0 || listen(s, 4) != 0 || getsockname(s, (sockaddr*)&a, &n) != 0) {
        dect2::sockClose(s);
        return dect2::kBadSock;
    }
    port = ntohs(a.sin_port);
    return s;
}

std::string busy(int port) { return "Port " + std::to_string(port) + " is already used by another program."; }

}  // namespace

struct DataInput::Impl {
    std::shared_ptr<dect2::kaalm::DataPacker> packer = std::make_shared<dect2::kaalm::DataPacker>();
    dect2::sock_t tcp = dect2::kBadSock, udp = dect2::kBadSock;
    int port = 0;
    std::atomic<bool> quit{false};
    std::thread th;

    void run() {
        std::vector<dect2::sock_t> clients;
        std::vector<uint8_t> buf(dect2::kaalm::kDataMaxMessage + 1);
        while (!quit) {
            bool did = false;
            if (dect2::sockWait(udp, false, 0) > 0) {
                const long long n = dect2::sockRecv(udp, buf.data(), buf.size());
                if (n > 0) packer->push(buf.data(), (size_t)n);   // too long or the link is full: counted by the packer
                did = true;
            }
            if (dect2::sockWait(tcp, false, 0) > 0) {
                const dect2::sock_t c = accept(tcp, nullptr, nullptr);
                if (c != dect2::kBadSock) { if (clients.size() < 4) clients.push_back(c); else dect2::sockClose(c); }
                did = true;
            }
            for (size_t i = 0; i < clients.size();) {
                // a TCP sender is not read while the queue is nearly full, so it waits instead of losing data
                if (packer->queuedBytes() > 48000 || dect2::sockWait(clients[i], false, 0) <= 0) { i++; continue; }
                const long long n = dect2::sockRecv(clients[i], buf.data(), 1024);
                did = true;
                if (n <= 0) { dect2::sockClose(clients[i]); clients.erase(clients.begin() + (long)i); continue; }
                packer->push(buf.data(), (size_t)n);
                i++;
            }
            if (!did) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        for (dect2::sock_t c : clients) dect2::sockClose(c);
    }
};

DataInput::DataInput() : p_(new Impl) {}
DataInput::~DataInput() { stop(); }
std::shared_ptr<dect2::kaalm::DataPacker> DataInput::packer() const { return p_->packer; }
int DataInput::port() const { return p_->port; }

bool DataInput::start(int port, std::string& err) {
    stop();
    if (dect2::kBrowserNoNet) { err = "No network here."; return false; }
    dect2::netInit();
    int got = port;
    p_->tcp = listenOn(got);
    p_->udp = socket(AF_INET, SOCK_DGRAM, 0);
    const sockaddr_in a = loopback(got);
    if (p_->tcp == dect2::kBadSock || p_->udp == dect2::kBadSock || dect2::netgate::bind(p_->udp, (const sockaddr*)&a, sizeof a) != 0) {
        stop();
        err = busy(port);
        return false;
    }
    p_->port = got;
    p_->quit = false;
    p_->th = std::thread([this] { p_->run(); });
    return true;
}

void DataInput::stop() {
    p_->quit = true;
    if (p_->th.joinable()) p_->th.join();
    for (dect2::sock_t* s : {&p_->tcp, &p_->udp}) {
        if (*s != dect2::kBadSock) dect2::sockClose(*s);
        *s = dect2::kBadSock;
    }
}

struct DataOutput::Impl {
    dect2::sock_t tcp = dect2::kBadSock, udp = dect2::kBadSock;
    int port = 0;
    std::mutex mu;
    std::vector<dect2::sock_t> clients;

    void takeClients() {   // under mu
        while (tcp != dect2::kBadSock && dect2::sockWait(tcp, false, 0) > 0) {
            const dect2::sock_t c = accept(tcp, nullptr, nullptr);
            if (c == dect2::kBadSock) break;
#ifdef SO_NOSIGPIPE
            const int one = 1;
            setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
            dect2::sockSetNonBlocking(c, true);   // a send never waits: a program that stopped reading held the receiver (and the window) on a blocking send
            if (clients.size() < 8) clients.push_back(c); else dect2::sockClose(c);
        }
    }
};

DataOutput::DataOutput() : p_(new Impl) {}
DataOutput::~DataOutput() { stop(); }
int DataOutput::port() const { return p_->port; }

bool DataOutput::start(int port, std::string& err) {
    stop();
    if (dect2::kBrowserNoNet) { err = "No network here."; return false; }
    dect2::netInit();
    std::lock_guard<std::mutex> lk(p_->mu);
    int got = port;
    p_->tcp = listenOn(got);
    p_->udp = socket(AF_INET, SOCK_DGRAM, 0);
    if (p_->tcp == dect2::kBadSock || p_->udp == dect2::kBadSock) { err = busy(port); return false; }
    p_->port = got;
    return true;
}

void DataOutput::stop() {
    std::lock_guard<std::mutex> lk(p_->mu);
    for (dect2::sock_t c : p_->clients) dect2::sockClose(c);
    p_->clients.clear();
    for (dect2::sock_t* s : {&p_->tcp, &p_->udp}) {
        if (*s != dect2::kBadSock) dect2::sockClose(*s);
        *s = dect2::kBadSock;
    }
}

void DataOutput::send(const uint8_t* d, size_t n) {
    std::lock_guard<std::mutex> lk(p_->mu);
    if (p_->udp == dect2::kBadSock) return;
    dect2::sockSendTo(p_->udp, d, n, loopback(p_->port));
    p_->takeClients();
    for (size_t i = 0; i < p_->clients.size();) {
        // a program that stopped reading is dropped rather than holding up the receiver
        // its socket buffer (hundreds of KB) is full or the send is short: it is far behind, and a cut message would garble the rest
        if (dect2::sockWait(p_->clients[i], true, 0) > 0 && dect2::sockSend(p_->clients[i], d, n) == (long long)n) { i++; continue; }
        dect2::sockClose(p_->clients[i]);
        p_->clients.erase(p_->clients.begin() + (long)i);
    }
}

void DataOutputs::deliver(int service, const std::vector<uint8_t>& d) {
    if (service < 0 || service >= 8) return;
    std::lock_guard<std::mutex> lk(mu_);
    One& o = one_[service];
    if (!o.out) {
        o.out = std::make_unique<DataOutput>();
        if (!o.out->start(kDataOutPort + service, o.err)) o.out->stop();
    }
    o.bytes += d.size();
    o.out->send(d.data(), d.size());
}

std::vector<std::string> DataOutputs::lines() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::string> v;
    for (int i = 0; i < 8; i++) {
        const One& o = one_[i];
        if (!o.out) continue;
        const std::string size = o.bytes < 10000 ? std::to_string(o.bytes) + " bytes" : std::to_string(o.bytes / 1000) + " KB";
        v.push_back("Data from service " + std::to_string(i + 1) + ": " + size + (o.err.empty() ? ", on port " + std::to_string(kDataOutPort + i) + " (UDP and TCP)" : ". " + o.err));
    }
    return v;
}

void DataOutputs::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    for (One& o : one_) o = One();
}

}  // namespace kaalapp
