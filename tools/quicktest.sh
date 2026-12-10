#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#
# The everyday check: every test except the long signal simulations, in seconds. Build first.
# Run the whole suite (ctest --test-dir build-kaal) before a release.
SLOW='^(test_kaalm_(multislot|gen_speed|aided|narrow|rx_e2e)|kaalapp_(kaalm_tx_[a-z]+|widthswitch|txstall|offsets|autorx_wide|slowlink|rowsweep|rxchannel|kaalm_rx))$'
cd "$(dirname "$0")/.." && exec ctest --test-dir "${KAAL_BUILD:-build-kaal}" -E "$SLOW" -j "${JOBS:-6}" --timeout 120 --output-on-failure "$@"
