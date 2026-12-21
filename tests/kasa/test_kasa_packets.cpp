// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KASA: packets pack and unpack; a progressive picture still shows with 30 % of the chunks lost; more chunks make it sharper.
#include "dect2/kasa/kasa.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
using namespace dect2::kasa;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
static double psnr(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    double e = 0; for (size_t i = 0; i < a.size(); i++) { const double d = (double)a[i] - b[i]; e += d * d; }
    return 10 * std::log10(255.0 * 255.0 / std::max(e / (double)a.size(), 1e-9));
}
int main() {
    { Packet p; p.callsign = "ly1ka-11"; p.seq = 5; p.tm = {{0, 3.7f}, {3, -12.5f}, {5, 31000.f}, {16, 1.25f}};
      p.labels.push_back({16, "ROT RATE"});
      const auto b = pack(p); Packet q;
      CHECK(unpack(b.data(), b.size(), q) && q.callsign == "LY1KA-11" && q.seq == 5 && q.tm.size() == 4 && std::fabs(q.tm[0].value - 3.7f) < 0.001f && std::fabs(q.tm[1].value + 12.5f) < 0.01f &&
            std::fabs(q.tm[2].value - 31000.f) < 2 && std::fabs(q.tm[3].value - 1.25f) < 0.01f && q.labels.size() == 1 && q.labels[0].name == "ROT RATE" && !q.hasChunk, "packet round trip");
      std::vector<uint8_t> junk(20, 0); CHECK(!unpack(junk.data(), junk.size(), q), "junk is not a packet"); }
    // a test picture: gradients and a disc, 96 x 72
    PictureParams pp; std::vector<uint8_t> img((size_t)pp.width() * pp.height() * 3);
    for (int y = 0; y < pp.height(); y++) for (int x = 0; x < pp.width(); x++) {
        const bool disc = (x - 60) * (x - 60) + (y - 30) * (y - 30) < 400;
        uint8_t* o = &img[(size_t)(y * pp.width() + x) * 3];
        o[0] = disc ? 230 : (uint8_t)(x * 2); o[1] = disc ? 60 : (uint8_t)(y * 3); o[2] = disc ? 40 : (uint8_t)(120 + 40 * std::sin(x / 6.0));
    }
    for (Profile pr : {Profile::Balanced, Profile::Fast}) {
        Sender tx(pr); tx.setCallsign("LY1KA"); tx.setChannel(0, 3.9f); tx.setChannel(3, 21.5f);
        CHECK(tx.setPicture(img.data(), pp), "picture encodes");
        const EncodedPicture& ep = tx.picture();
        std::printf("%s: %zu chunks of %d bytes, %zu bytes, one pass %.0f s\n", pr == Profile::Fast ? "Fast" : "Balanced", ep.chunks.size(), tx.chunkBytes(), ep.bytes(), tx.picturePassSeconds());
        // send packets; 30 % of the bursts are lost; a lost one is simply not heard
        std::mt19937 g(3); PictureAssembler as, full; int sent = 0, heard = 0; bool gotTm = false;
        std::vector<uint8_t> first;
        for (int i = 0; i < (int)(ep.chunks.size() * 1.3) + 4; i++) {
            const auto b = tx.nextPacket(); sent++;
            CHECK((int)b.size() <= packetBytes(pr, tx.frames()), "packet fits the frames: %zu", b.size());
            Packet p; CHECK(unpack(b.data(), b.size(), p) && p.callsign == "LY1KA", "unpack");
            full.add(p.chunk);
            if (!p.tm.empty()) gotTm = true;
            if (g() % 100 < 30) continue;
            heard++;
            if (p.hasChunk) { as.add(p.chunk); if (first.empty() && as.have() >= 6) first = as.render(); }
        }
        CHECK(gotTm, "telemetry goes out");
        const auto a = as.render(), f = full.render();
        const double pa = psnr(img, a), pf = psnr(img, f);
        std::printf("  heard %d of %d, %d of %d chunks, PSNR %.1f dB (all chunks %.1f dB)\n", heard, sent, as.have(), as.total(), pa, pf);
        CHECK(pf > 22, "the whole picture is good: %.1f dB", pf);
        CHECK(as.have() < as.total() && pa > 15, "30 percent lost still shows a picture: %.1f dB", pa);
        CHECK(!first.empty() && psnr(img, first) < pf, "a few chunks give a coarser picture than all");
    }
    // any order, and a repeat changes nothing
    { Sender tx(Profile::Fast); tx.setPicture(img.data(), pp); PictureAssembler a, b; auto ch = tx.picture().chunks;
      for (const auto& c : ch) a.add(c);
      std::mt19937 g(9); std::shuffle(ch.begin(), ch.end(), g);
      for (const auto& c : ch) { b.add(c); CHECK(!b.add(c), "a repeat is not new"); }
      CHECK(a.render() == b.render(), "the order does not matter"); }
    std::printf(fails ? "kasa packets: FAILED\n" : "kasa packets: ok\n");
    return fails ? 1 : 0;
}
