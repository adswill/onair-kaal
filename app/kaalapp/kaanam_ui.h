// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// The KAAN-AM stereo width choice, the same on the Broadcast and the Listen tab.
#pragma once
#include "imgui.h"
#include "kaanam_lane.h"
#include <cstdio>

namespace kaalapp {
inline bool drawKaanAmWidth(int& kHz) {
    bool changed = false;
    char now[16];
    snprintf(now, sizeof now, "%d kHz", kHz);
    ImGui::SetNextItemWidth(120);
    if (ImGui::BeginCombo("Width##kaanam", now)) {
        for (const int w : kKaanAmWidths) {
            char t[16];
            snprintf(t, sizeof t, "%d kHz", w);
            if (ImGui::Selectable(t, w == kHz) && w != kHz) { kHz = w; changed = true; }
        }
        ImGui::EndCombo();
    }
    return changed;
}
}  // namespace kaalapp
