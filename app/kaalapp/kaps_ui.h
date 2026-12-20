// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAPS on the Listen page: the stations heard as a list, and a plain latitude / longitude map (grid, labels, tracks; no map tiles). English only.
#pragma once
#include "kaps_lane.h"

namespace kaalapp {
void drawKaps(const KapsView& v, bool listening);   // list on the left, map on the right (one column in a narrow window)
}
