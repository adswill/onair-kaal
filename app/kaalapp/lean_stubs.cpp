// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The few symbols of the full TX session (core/src/tx/tx.cpp, tx_params.cpp) that the shared TX code refers to, so onair-kaal does not link the
// whole OnAir core. Not compiled into the main app. Same behaviour for KAAL: it has no tuning offset (txModeTuneOffsetHz is 0 for "kaal").
#include "dect2/tx/tx.h"

namespace dect2 {

thread_local std::vector<std::string>* TxRequest::txKeyTrace = nullptr;

const TxModeSpec* txModeById(const std::string&) { return nullptr; }   // tx_netsink: no mode, so no tuning offset
double txModeTuneOffsetHz(const TxModeSpec&) { return 0; }

}  // namespace dect2
