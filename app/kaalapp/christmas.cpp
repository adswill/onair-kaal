// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "christmas.h"
#include <algorithm>
#include <cmath>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace kaalapp::christmas {

namespace {

constexpr float kFadeSec = 1.f, kPi = 3.14159265f;
constexpr int kPushed = 9;

struct State {
    float amount = 0;
    double clock = 0;        // runs only while the snow moves
    double settled = 0;      // seconds of snowfall on the bank
    int frame = -2;          // the last frame it was asked for
    Motion motion = Motion::Moving;
} g;

float smooth(float lo, float hi, float x) { const float t = std::clamp((x - lo) / (hi - lo), 0.f, 1.f); return t * t * (3 - 2 * t); }
float mix(float a, float b, float t) { return a + (b - a) * t; }
ImVec4 mix(ImVec4 a, ImVec4 b, float t) { return ImVec4(mix(a.x, b.x, t), mix(a.y, b.y, t), mix(a.z, b.z, t), mix(a.w, b.w, t)); }
float eased() { return smooth(0, 1, g.amount); }
float unit() { return ImGui::GetFontSize() / 16.f; }   // everything grows with the text size

// a fixed random number 0..1 for thing i, property k
float rnd(int i, int k) {
    unsigned h = (unsigned)i * 374761393u + (unsigned)k * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xFFFFFF) / 16777216.f;
}

ImU32 rgba(int r, int gr, int b, float a) { return IM_COL32(r, gr, b, (int)(std::clamp(a, 0.f, 1.f) * 255.f + 0.5f)); }

// A round spot whose edge fades to nothing: full up to `core` (a share of r), then out to r. Glow (core 0) and soft snow in one shape.
void spot(ImDrawList* dl, ImVec2 c, float r, float core, ImU32 col, int seg) {
    const ImU32 none = col & ~IM_COL32_A_MASK;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    const bool ring = core > 0;
    dl->PrimReserve(seg * (ring ? 9 : 3), 1 + seg * (ring ? 2 : 1));
    const ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
    auto idx = [&](int k) { dl->PrimWriteIdx((ImDrawIdx)(base + k)); };
    dl->PrimWriteVtx(c, uv, col);
    for (int i = 0; i < seg; i++) {
        const float a = 2 * kPi * (float)i / (float)seg, x = std::cos(a), y = std::sin(a);
        if (ring) dl->PrimWriteVtx(ImVec2(c.x + x * r * core, c.y + y * r * core), uv, col);
        dl->PrimWriteVtx(ImVec2(c.x + x * r, c.y + y * r), uv, none);
    }
    for (int i = 0; i < seg; i++) {
        const int n = (i + 1) % seg;
        if (!ring) { idx(0); idx(1 + i); idx(1 + n); continue; }
        idx(0); idx(1 + 2 * i); idx(1 + 2 * n);
        idx(1 + 2 * i); idx(2 + 2 * i); idx(2 + 2 * n);
        idx(1 + 2 * i); idx(2 + 2 * n); idx(1 + 2 * n);
    }
}

// The surface of the snow bank above its foot, 0..1 of bankHeight(): higher at the sides.
float bankAt(float x, float w, float u) {
    const float side = 1 - smooth(0.f, 0.3f, std::min(x, w - x) / w);
    const float waves = 0.5f + 0.22f * std::sin(x / (93 * u) + 0.8f) + 0.14f * std::sin(x / (37 * u) + 2.f) + 0.08f * std::sin(x / (17 * u));
    const float deep = 0.62f + 0.38f * (float)std::min(1.0, g.settled / 240.0);
    return std::clamp(waves * mix(0.62f, 1.f, side) * deep, 0.12f, 0.95f);
}

void bank(ImDrawList* dl, ImVec2 a, ImVec2 b, float u, float al) {
    const float w = b.x - a.x, h = bankHeight(), step = 6 * u;
    const int n = std::max(2, (int)std::ceil(w / step) + 1);
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    dl->PrimReserve((n - 1) * 18, n * 4);
    const ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
    for (int i = 0; i < n; i++) {
        const float x = std::min(w, (float)i * step), top = b.y - bankAt(x, w, u) * h;
        dl->PrimWriteVtx(ImVec2(a.x + x, top - 1.2f), uv, rgba(236, 242, 252, 0));
        dl->PrimWriteVtx(ImVec2(a.x + x, top), uv, rgba(236, 242, 252, 0.95f * al));
        dl->PrimWriteVtx(ImVec2(a.x + x, std::min(b.y, top + 5 * u)), uv, rgba(196, 211, 232, 0.92f * al));
        dl->PrimWriteVtx(ImVec2(a.x + x, b.y), uv, rgba(120, 142, 172, 0.85f * al));
    }
    for (int i = 0; i + 1 < n; i++)
        for (int r = 0; r < 3; r++) {
            const int p = i * 4 + r, q = p + 4;
            for (const int k : {p, q, q + 1, p, q + 1, p + 1}) dl->PrimWriteIdx((ImDrawIdx)(base + k));
        }
}

// Small firs behind the bank at both sides, dark enough for text to stand in front of them.
void firs(ImDrawList* dl, ImVec2 a, ImVec2 b, float u, float al) {
    const float w = b.x - a.x, foot = b.y - 3 * u, reach = std::min(w * 0.2f, 230 * u);
    const int n = std::max(2, (int)(reach / (30 * u)));
    for (int side = 0; side < 2; side++)
        for (int i = 0; i < n; i++) {
            const int id = side * 50 + i;
            const float away = ((float)i + 0.2f + 0.6f * rnd(id, 1)) / (float)n;
            const float h = (30 + 46 * (1 - away) * (0.45f + 0.55f * rnd(id, 2))) * u, hw = h * 0.27f;
            const float x = side ? b.x - away * reach : a.x + away * reach;
            for (int k = 0; k < 3; k++) {   // three skirts, the lowest first
                const float y0 = foot - h * 0.26f * (float)k, y1 = y0 - h * 0.46f, s = hw * (1 - 0.25f * (float)k);
                dl->AddTriangleFilled(ImVec2(x, y1), ImVec2(x + s, y0), ImVec2(x - s, y0), rgba(22 + 5 * k, 56 + 9 * k, 44 + 5 * k, 0.9f * al));
                dl->AddTriangleFilled(ImVec2(x, y1), ImVec2(x + s * 0.34f, y1 + (y0 - y1) * 0.34f), ImVec2(x - s * 0.34f, y1 + (y0 - y1) * 0.34f), rgba(176, 196, 214, 0.3f * al));
            }
        }
}

void crystal(ImDrawList* dl, ImVec2 c, float r, float turn, ImU32 col, float u) {
    for (int k = 0; k < 6; k++) {
        const float an = turn + kPi / 3 * (float)k, x = std::cos(an), y = std::sin(an);
        dl->AddLine(c, ImVec2(c.x + x * r, c.y + y * r), col, 1.1f * u);
        const ImVec2 m(c.x + x * r * 0.58f, c.y + y * r * 0.58f);
        for (const float d : {-0.9f, 0.9f}) dl->AddLine(m, ImVec2(m.x + std::cos(an + d) * r * 0.34f, m.y + std::sin(an + d) * r * 0.34f), col, 1.f * u);
    }
}

// Three depths: far ones small and slow, near ones large, quick and only at the sides. The middle, where the song and the words are, stays thin.
void snow(ImDrawList* dl, ImVec2 a, ImVec2 b, float u, float al) {
    struct Depth { int n; float rLo, rHi, vLo, vHi, sway, alpha; };
    static const Depth depths[3] = {{84, 1.2f, 1.8f, 13, 20, 7, 0.50f}, {46, 2.0f, 2.9f, 24, 34, 13, 0.52f}, {16, 4.0f, 6.0f, 38, 52, 20, 0.46f}};
    const float w = b.x - a.x, h = b.y - a.y;
    const float many = std::clamp(w * h / (u * u) / (1150.f * 480.f), 0.35f, 2.2f);
    const double t = g.clock;
    for (int d = 0; d < 3; d++) {
        const Depth& q = depths[d];
        const int n = (int)((float)q.n * many);
        for (int i = 0; i < n; i++) {
            const int id = d * 1000 + i;
            const float v = mix(q.vLo, q.vHi, rnd(id, 1)) * u, r = mix(q.rLo, q.rHi, rnd(id, 2)) * u;
            const double fallen = rnd(id, 3) * h + t * v;
            const double round = std::floor(fallen / h);
            const float y = (float)(fallen - round * h);
            float f = rnd(id, 4 + (int)std::fmod(round, 64.0));   // another column every time it comes round
            if (d == 2 || i % 2) f = f < 0.5f ? 0.5f * (d == 2 ? 0.34f : 0.6f) * (2 * f) : 1 - 0.5f * (d == 2 ? 0.34f : 0.6f) * (2 - 2 * f);
            const float ph = 2 * kPi * rnd(id, 80);
            float x = f * w + q.sway * u * (std::sin((float)std::fmod(t * (0.35 + 0.4 * rnd(id, 81)), 2 * kPi) + ph) + 0.35f * std::sin((float)std::fmod(t * 1.3, 2 * kPi) + 2 * ph));
            x = std::clamp(x, 0.f, w);
            if (y > h - bankAt(x, w, u) * bankHeight()) continue;   // landed
            const float thin = mix(1.f, 0.42f, smooth(0.05f, 0.27f, std::min(x, w - x) / w));
            const float seen = al * q.alpha * thin * smooth(0, 34 * u, y);
            const ImVec2 c(a.x + x, a.y + y);
            if (d == 2 && i % 2) crystal(dl, c, r * 1.25f, ph + (float)std::fmod(t * 0.35, 2 * kPi), rgba(226, 238, 255, seen), u);
            else spot(dl, c, r, 0.45f, rgba(238, 244, 255, d == 2 ? seen * 0.7f : seen), d == 0 ? 6 : d == 1 ? 8 : 12);
        }
    }
}

// The string hangs in even curves from gold hooks; the bulbs follow it and stand square to the wire.
void lights(ImDrawList* dl, ImVec2 a, float w, float u, float al) {
    static const int kBulb[4][3] = {{240, 62, 58}, {255, 196, 74}, {64, 200, 112}, {255, 236, 200}};
    const int spans = std::max(2, (int)std::lround(w / (168 * u)));
    const float sw = w / (float)spans, top = a.y + 3 * u, sag = 11 * u;
    auto wire = [&](float p) { const float q = 2 * p - 1; return top + sag * (1 - q * q); };   // p: 0..1 along one span
    const int per = std::max(4, (int)std::lround(sw / (29 * u)));
    for (int pass = 0; pass < 2; pass++)   // all the glow first, so no bulb is veiled by its neighbour's
        for (int s = 0; s < spans; s++) {
            const float x0 = a.x + sw * (float)s;
            if (pass) {
                ImVec2 pts[17];
                for (int k = 0; k <= 16; k++) pts[k] = ImVec2(x0 + sw * (float)k / 16, wire((float)k / 16));
                dl->AddPolyline(pts, 17, rgba(44, 104, 70, al), 0, 1.8f * u);
            }
            for (int k = 0; k < per; k++) {
                const int id = s * per + k;
                const float p = ((float)k + 0.5f) / (float)per, slope = -4 * sag * (2 * p - 1) / sw;
                const float len = std::sqrt(1 + slope * slope);
                const ImVec2 down(-slope / len, 1 / len), along(1 / len, slope / len), at(x0 + sw * p, wire(p));
                const double rate = 0.55 + 0.5 * rnd(id, 60);   // each bulb breathes at its own slow pace, never quite out
                const float lit = g.motion == Motion::Moving ? 0.72f + 0.28f * std::sin((float)std::fmod(g.clock * rate, 2 * kPi) + 2 * kPi * rnd(id, 61)) : 0.9f;
                const int* c = kBulb[id % 4];
                auto pt = [&](float ac, float dn) { return ImVec2(at.x + (along.x * ac + down.x * dn) * u, at.y + (along.y * ac + down.y * dn) * u); };
                if (!pass) { spot(dl, pt(0, 9), 24 * u, 0, rgba(c[0], c[1], c[2], 0.42f * lit * al), 18); continue; }
                ImVec2 body[12];   // a small flame shape: round at the top, pointed at the foot
                for (int j = 0; j < 12; j++) {
                    const float an = 2 * kPi * (float)j / 12, dn = -std::cos(an);
                    body[j] = pt(3.5f * std::sin(an) * (dn > 0 ? 1 - 0.28f * dn : 1), 8.6f + (dn > 0 ? 6.2f : 4.f) * dn);
                }
                const float m = 0.5f + 0.5f * lit;
                dl->AddConvexPolyFilled(body, 12, rgba((int)(c[0] * m), (int)(c[1] * m), (int)(c[2] * m), al));
                spot(dl, pt(-0.8f, 8), 3.2f * u, 0.2f, rgba(255, 255, 255, 0.75f * lit * al), 8);
                const ImVec2 cap[4] = {pt(-2.1f, 0), pt(2.1f, 0), pt(2.1f, 4.4f), pt(-2.1f, 4.4f)};
                dl->AddConvexPolyFilled(cap, 4, rgba(36, 84, 58, al));
            }
        }
    for (int s = 1; s < spans; s++) {
        const ImVec2 c(a.x + sw * (float)s, top);
        spot(dl, c, 3.6f * u, 0.75f, rgba(222, 172, 74, al), 12);
        spot(dl, ImVec2(c.x - u, c.y - u), 1.6f * u, 0.2f, rgba(255, 244, 206, al), 6);
    }
}

}  // namespace

bool systemReducedMotion() {
    static const bool less = [] {
#ifdef _WIN32
        BOOL moves = TRUE;
        return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &moves, 0) && !moves;
#elif defined(__APPLE__)
        const Class ws = objc_getClass("NSWorkspace");
        if (!ws) return false;
        const id shared = ((id (*)(Class, SEL))objc_msgSend)(ws, sel_registerName("sharedWorkspace"));
        return shared && ((BOOL (*)(id, SEL))objc_msgSend)(shared, sel_registerName("accessibilityDisplayShouldReduceMotion"));
#else
        return false;
#endif
    }();
    return less;
}

Motion motionOf(int setting) {
    if (setting == 1) return Motion::Moving;
    if (setting == 2) return Motion::Still;
    if (setting == 3) return Motion::Off;
    return systemReducedMotion() ? Motion::Still : Motion::Moving;
}

void begin(bool asked, Motion m) {
    const bool want = asked && m != Motion::Off;
    const int now = ImGui::GetFrameCount();
    const float dt = std::min(ImGui::GetIO().DeltaTime, 0.25f);
    if (want) g.motion = m;
    if (now - g.frame > 1) g.amount = want ? g.amount : 0.f;   // the page was not shown: nothing to fade out of
    g.frame = now;
    g.amount = std::clamp(g.amount + (want ? dt : -dt) / kFadeSec, 0.f, 1.f);
    if (g.amount <= 0) g.settled = 0;
    if (g.amount > 0 && g.motion == Motion::Moving) { g.clock += dt; g.settled += dt; }
    const float t = eased();
    auto push = [&](ImGuiCol c, ImVec4 to) { ImGui::PushStyleColor(c, mix(ImGui::GetStyleColorVec4(c), to, t)); };
    push(ImGuiCol_PlotHistogram, ImVec4(0.20f, 0.62f, 0.36f, 1));   // green: what is selected, the signal
    push(ImGuiCol_SliderGrab, ImVec4(0.87f, 0.68f, 0.30f, 1));      // gold: what you set
    push(ImGuiCol_CheckMark, ImVec4(0.87f, 0.68f, 0.30f, 1));
    push(ImGuiCol_ButtonHovered, ImVec4(0.50f, 0.15f, 0.16f, 1));   // red: what you press
    push(ImGuiCol_ButtonActive, ImVec4(0.66f, 0.17f, 0.18f, 1));
    push(ImGuiCol_HeaderHovered, ImVec4(0.50f, 0.15f, 0.16f, 0.7f));
    push(ImGuiCol_HeaderActive, ImVec4(0.66f, 0.17f, 0.18f, 1));
    push(ImGuiCol_Border, ImVec4(0.62f, 0.47f, 0.24f, 0.55f));
    push(ImGuiCol_Separator, ImVec4(0.62f, 0.47f, 0.24f, 0.55f));
}

void end() { ImGui::PopStyleColor(kPushed); }

float amount() { return g.amount; }
float lightsHeight() { return 34 * unit() * eased(); }
float bankHeight() { return 18 * unit() * eased(); }
ImVec4 songBar(ImVec4 v) { return mix(v, ImVec4(0.74f, 0.17f, 0.19f, 1), eased()); }
ImVec4 title(ImVec4 v) { return mix(v, ImVec4(1.f, 0.90f, 0.70f, 1), eased()); }

void scene(ImVec2 a, ImVec2 b) {
    if (g.amount <= 0 || b.x - a.x < 40 || b.y - a.y < 40) return;
    const float al = eased(), u = unit(), w = b.x - a.x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(ImVec2(a.x, a.y - 6 * u), b, true);
    const float mid = a.y + (b.y - a.y) * 0.55f;   // warm light from the string, a breath of pine green over the snow
    const float bulbs = a.y + 20 * u;   // brightest at the bulbs, so it has no edge on top
    dl->AddRectFilledMultiColor(a, ImVec2(b.x, bulbs), rgba(150, 34, 30, 0), rgba(150, 34, 30, 0), rgba(150, 34, 30, 0.28f * al), rgba(150, 34, 30, 0.28f * al));
    dl->AddRectFilledMultiColor(ImVec2(a.x, bulbs), ImVec2(b.x, mid), rgba(150, 34, 30, 0.28f * al), rgba(150, 34, 30, 0.28f * al), rgba(90, 24, 26, 0), rgba(90, 24, 26, 0));
    dl->AddRectFilledMultiColor(ImVec2(a.x, mid), b, rgba(20, 70, 52, 0), rgba(20, 70, 52, 0), rgba(20, 70, 52, 0.34f * al), rgba(20, 70, 52, 0.34f * al));
    firs(dl, a, b, u, al);
    if (g.motion == Motion::Moving) snow(dl, ImVec2(a.x, a.y + 12 * u), b, u, al);
    bank(dl, a, b, u, al);
    lights(dl, a, w, u, al);
    dl->PopClipRect();
}

}  // namespace kaalapp::christmas
