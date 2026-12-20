// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// What a transmission needs from the operating system so that the signal has no hole in it: a hold that stops App Nap and coalesced timers while
// the signal is being sent (macOS). Does nothing on the other systems.
#pragma once

namespace dect2 {

// Reference counted, safe from any thread: the first begin takes the hold, the last end gives it back.
void txActivityBegin();
void txActivityEnd();

}  // namespace dect2
