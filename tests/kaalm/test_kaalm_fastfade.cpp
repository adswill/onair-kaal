// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Two equal paths 1 ms apart that fade at 2 Hz, 28 dB: the channel turns by a good part of a circle between two reference tones of a carrier and moves within
// a symbol. Real lock and tracking (OfdmStream). With straight lines between the reference tones 16 kbit/s strong lost nearly every piece here and medium half.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/ofdm_stream.h"
#include "hf_channel.h"
#include <cstdio>
using namespace dect2::kaalm;
using namespace kaalmtest;

static int failures = 0;

static void run(ProtectionLevel level, const char* name, double needPart) {
    const BroadcastProfile p = profileWithLevel(widthProfileId(1, 3, SignalVariant::Strong), level);
    const OfdmConfig c = ofdmConfigFor(p);
    const MultilevelMapper m(p, 0);
    const OfdmModulator mod(c);
    const int F = 16, first = 4, pad = 20000, fs = mod.layout().frameSamples();
    int good = 0, all = 0;
    for (int r = 0; r < 4; r++) {
        Rng g(300 + (uint64_t)r);
        std::vector<float> x((size_t)pad, 0.f);
        std::vector<std::vector<uint8_t>> sent;
        for (int f = 0; f < F; f++) {
            std::vector<uint8_t> a(m.levels()[0].infoBytes), bits(mod.layout().bitsPerFrame(), 0);
            for (auto& v : a) v = (uint8_t)(g.next() >> 20);
            m.encode({a}, bits);
            const auto y = mod.modulateFrame(bits);
            x.insert(x.end(), y.begin(), y.end());
            sent.push_back(std::move(a));
        }
        x.insert(x.end(), (size_t)pad, 0.f);
        Watterson w;
        w.fs = c.fs; w.fading = true; w.delayMs = 1; w.dopplerHz = 2; w.cfoHz = 37;
        const auto y = applyChannel(x, w, 28, p.channelHz(), g);
        OfdmStream st(c);
        OfdmStreamFrame sf;
        for (size_t i = 0; i < y.size(); i += 4800) {
            st.feed(&y[i], std::min<size_t>(4800, y.size() - i));
            while (st.pop(sf)) {
                const int f = (int)std::lround(((double)sf.startSample - pad) / fs);
                if (!sf.good || f < 0 || f >= F) continue;
                const auto d = m.decodeLevel(0, m.levelLlrFromFrame(0, sf.frame.llr));
                if (d.allOk()) st.confirm();
                good += f >= first && d.allOk() && d.infoBytes == sent[(size_t)f];
            }
        }
        all += F - first;
    }
    const bool ok = good >= needPart * all;
    printf("%s: %d of %d pieces, need %.0f %%: %s\n", name, good, all, 100 * needPart, ok ? "ok" : "FAIL");
    failures += !ok;
}

int main() {
    run(ProtectionLevel::Strong, "16 strong", 0.85);
    run(ProtectionLevel::Medium, "16 medium", 0.85);
    return failures ? 1 : 0;
}
