// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The data stream end to end: bytes go into the sender's port, over the signal, through the app's receiver and out of the listener's port.
#include "data_link.h"
#include "kaalm_rx.h"
#include "dect2/kaalm/generator.h"
#include "net/netcompat.h"
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static sockaddr_in at(int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    return a;
}
static dect2::sock_t tcpTo(int port) {
    const dect2::sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    const sockaddr_in a = at(port);
    if (::connect(s, (const sockaddr*)&a, sizeof a) != 0) { dect2::sockClose(s); return dect2::kBadSock; }
    return s;
}
static bool waitFor(const std::function<bool()>& f) {
    for (int i = 0; i < 300; i++) { if (f()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    return false;
}

int main() {
    dect2::netInit();
    kaalapp::DataInput in;
    std::string err;
    CHECK(in.start(0, err), "input: %s", err.c_str());
    const auto packer = in.packer();
    // filler first: what goes out while the receiver is still locking on is lost
    const std::vector<uint8_t> filler(1000, 0xAA);
    for (int i = 0; i < 32; i++) packer->push(filler.data(), filler.size());
    const size_t before = packer->queuedBytes();
    const std::string viaUdp = "hello over udp", viaTcp = "and hello over tcp";
    const dect2::sock_t u = socket(AF_INET, SOCK_DGRAM, 0);
    const sockaddr_in to = at(in.port());
    dect2::sockSendTo(u, viaUdp.data(), viaUdp.size(), to);
    CHECK(waitFor([&] { return packer->queuedBytes() == before + viaUdp.size(); }), "the udp packet did not arrive");
    const dect2::sock_t t = tcpTo(in.port());
    CHECK(t != dect2::kBadSock && dect2::sockSend(t, viaTcp.data(), viaTcp.size()) == (long long)viaTcp.size(), "tcp send");
    CHECK(waitFor([&] { return packer->queuedBytes() == before + viaUdp.size() + viaTcp.size(); }), "the tcp bytes did not arrive");

    Generator g;
    g.setProfile(widthProfileId(2, 1, SignalVariant::Strong));
    const BroadcastProfile& p = g.profile();
    for (int s = 0; s < 2; s++) {
        SlotInput si;
        si.channels = 2;
        si.pcm.assign((size_t)(18 * 48000) * 2, 0.f);
        if (s == 1) si.data = packer;
        g.setSlot(s, si);
    }
    const auto bb = g.renderBaseband();

    kaalapp::DataOutput out;
    CHECK(out.start(0, err), "output: %s", err.c_str());
    const dect2::sock_t reader = tcpTo(out.port());
    CHECK(reader != dect2::kBadSock, "no connection to the output");
    kaalapp::KaalmRx rx(p.id);
    rx.setSilent(true);
    rx.configure(p.sampleRate);
    std::string got;
    int service = -1;
    rx.setDataSink([&](int s, const std::vector<uint8_t>& d) {
        if (d == filler) return;
        service = s;
        got.append(d.begin(), d.end());
        out.send(d.data(), d.size());
    });
    for (size_t o = 0; o + 4096 <= bb.size(); o += 4096) rx.feed(bb.data() + o, 4096);
    CHECK(got == viaUdp + viaTcp && service == 1, "service %d gave \"%s\"", service, got.c_str());
    std::string read;
    while (read.size() < got.size() && dect2::sockWait(reader, false, 1000) > 0) {
        char b[256];
        const long long n = dect2::sockRecv(reader, b, sizeof b);
        if (n <= 0) break;
        read.append(b, (size_t)n);
    }
    CHECK(read == got, "the listener's program read \"%s\"", read.c_str());
    dect2::sockClose(u); dect2::sockClose(t); dect2::sockClose(reader);
    if (g_fail) { printf("kaalapp_datalink: %d FAILED\n", g_fail); return 1; }
    printf("kaalapp_datalink: all passed (sent \"%s\", received \"%s\")\n", (viaUdp + viaTcp).c_str(), read.c_str());
}
