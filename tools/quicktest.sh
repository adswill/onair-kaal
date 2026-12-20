#!/bin/sh
# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis
# Kept for old habits: tools/kaal_test.sh is the local check now.
exec "$(dirname "$0")/kaal_test.sh" "$@"
