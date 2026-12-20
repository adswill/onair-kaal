// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA-NARROW text packing: every message round-trips, typical ham text packs to well under half its size, and a 13-character call fits a short frame.
#include "narrow_test_channel.h"
#include "dect2/narrow/narrow.h"
#include "dect2/narrow/textpack.h"
#include <cstdio>
#include <random>
using namespace dect2::narrow;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
// messages that are NOT in the training corpus
static const char* const kTest[] = {
    "CQ DE LY1KA K",
    "CQ CQ DE LY1KA K",
    "LY1KA DE DL9XYZ 599",
    "CQ DE OH6ABC KP20",
    "DL1XYZ DE LY1KA R 73",
    "CQ TEST DE LY1KA KO24",
    "TNX FER QSO 73",
    "UR RST 589 QTH VILNIUS",
    "CQ DX DE JA3XYZ K",
    "QRZ DE W2ABC",
    "LY2XYZ JO62 R-08",
    "73 ES GL DE LY1KA",
    "CQ DE G8XYZ IO91 K",
    "HELLO FROM KAUNAS",
    "KAMS TEST 73",
    "MEET AT 1800Z ON 7.100",
    "SIGNAL 559 NAME ANNA",
    "CQ SOTA DE LY1KA LY-001",
    "SK DE LY1KA",
    "Test from my QTH",
    "TU 73 DE W9XYZ",
    "PSE QSL VIA BURO 73",
    "UR RST 599 IN KAUNAS",
    "CQ CQ CQ DE LY1KA LY1KA PSE K",
    "OK 73 AND TNX",
    "CALLING CQ ON 14.074",
    "SM5XYZ DE LY1KA 579 KO24",
    "WEATHER SUNNY 20C",
    "QTH IS KAUNAS NAME JONAS",
    "AGN PSE QRZ",
};
int main() {
    size_t raw = 0, bits = 0, n = 0;
    for (const char* s : kTest) {
        const std::string t = s;
        const auto p = packText(t);
        std::string back;
        CHECK(unpackText(p, back) && back == t, "round trip of '%s'", s);
        CHECK(p.empty() || p.back() != 0, "trailing zero in '%s'", s);
        raw += t.size() * 8; bits += p.size() * 8; n++;
        if (std::getenv("TEXTPACK_VERBOSE")) std::printf("%2zu chars -> %2zu bytes  %s\n", t.size(), p.size(), s);
    }
    std::printf("%zu test messages: %zu bits raw, %zu bits packed (%.0f %%), %.1f bits per message\n", n, raw, bits, 100.0 * bits / raw, (double)bits / n);
    CHECK(bits * 10 < raw * 5, "typical text should pack to under half");
    {   // anything at all comes back: binary, high bytes, empty, long, lower case, a word glued to other text
        std::mt19937 g(3);
        std::vector<std::string> odd = {"", " ", "CQ", "CQCQ DE", "K K", "cq de ly1ka", "Z\x7f~", "\xc3\xa9t\xc3\xa9", "TEST  TEST", "73"};
        for (int i = 0; i < 40; i++) { std::string r; const int L = 1 + (int)(g() % 40); for (int k = 0; k < L; k++) r.push_back((char)(1 + g() % 255)); odd.push_back(r); }
        odd.push_back(std::string(300, 'Q'));
        for (const auto& t : odd) {
            const auto p = packText(t);
            std::string back;
            CHECK(unpackText(p, back) && back == t, "round trip of an odd message (%zu bytes)", t.size());
            CHECK(p.empty() || p.back() != 0, "trailing zero in an odd message");
        }
    }
    {   // the 13-character call of the goal is under 8 bytes
        const auto p = packText("CQ DE LY1KA K");
        std::printf("'CQ DE LY1KA K' packs to %zu bytes\n", p.size());
        CHECK(p.size() <= 7, "13 characters should pack to at most 7 bytes, got %zu", p.size());
    }
    {   // over the air: the text is packed before it is modulated (shorter burst than the plain bytes) and unpacked after decoding
        const std::string t = "CQ DE LY1KA K";
        for (Profile pr : {Profile::Fast, Profile::Balanced}) {
            const auto packedSig = modulateText(pr, t);
            const auto plainSig = modulate(pr, std::vector<uint8_t>(t.begin(), t.end()));
            CHECK(packedSig.size() < plainSig.size(), "%s: packed burst %zu samples, plain %zu", params(pr).name, packedSig.size(), plainSig.size());
            std::mt19937 g(11);
            const auto y = nt::channel(packedSig, 12000, 12000, 5, 20, g);
            Receiver rx;
            for (size_t at = 0; at < y.size(); at += 4096) rx.push(&y[at], std::min<size_t>(4096, y.size() - at));
            const auto m = rx.take();
            std::string back;
            CHECK(m.size() == 1 && messageText(m[0].data, back) && back == t, "%s: text over the air", params(pr).name);
        }
        std::string plain;
        CHECK(!messageText(std::vector<uint8_t>{}, plain) || plain.empty(), "empty bytes");
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all good\n");
    return 0;
}
