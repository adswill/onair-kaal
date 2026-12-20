// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the Radio tab and the Listen tab's sound-card box. Window thread only.
#pragma once
#include "app_state.h"

namespace kaalapp {
void drawRigTab(AppState& a);       // tab 4
void drawCardListen(AppState& a);   // a box at the top of the Listen tab
}  // namespace kaalapp
