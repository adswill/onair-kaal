#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
# Copyright (C) 2026 Kristijonas Adomaitis
#
# Windows test machines have no graphics card: puts the software graphics beside the built program, as the package has them (tools/package.sh).
#   tools/ci_software_gl.sh <build folder>
set -euo pipefail
S="$1/software-graphics"; mkdir -p "$S"
cp "$1/onair-kaal.exe" /ucrt64/bin/opengl32.dll "$S/"
[ ! -f /ucrt64/bin/libgallium_wgl.dll ] || cp /ucrt64/bin/libgallium_wgl.dll "$S/"
