#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
# Kept for old habits: tools/kaal_test.sh is the local check now.
exec "$(dirname "$0")/kaal_test.sh" "$@"
