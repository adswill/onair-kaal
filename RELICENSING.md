# Relicensing OnAir KAAL

Prepared for 2.7, decided by the owner on 2026-12-20. Not legal advice: have a lawyer read it before it is published.

## What changes

From version 2.7, OnAir KAAL is under the KAAL Source Licence 1.0 ([LICENSE](LICENSE)). It is source-available, not open source: you may read it, build it and run it for yourself, and send pull requests. You may not redistribute it, copy it into other projects, port or translate it (also with AI tools), or train models on it.

## What stays the same

- **Versions up to 2.6 stay GPL-3.0-or-later** for everyone who has them. A licence already given cannot be taken back: whoever has 2.6 or older may keep using, copying and passing it on under the GPL, with the additional terms those versions came with.
- **Third-party parts keep their own licences** (Dear ImGui, RNNoise, miniaudio, stb, Inter, JetBrains Mono, FFmpeg and the others in THIRD_PARTY.md). Their notices stay, and the licence does not cover them.
- **The KA Link specification and library stay CC0.**
- **The KAVA and KAAN libraries keep their own licences** (LICENSE-KAVA, LICENSE-KAAN). They were never GPL.

## Who can relicense what

The owner can relicense his own lines. Lines written by other people and merged under the GPL need their writers' yes, or a rewrite. The few files affected (two receive tests, a small header, a few lines of the audio cleanup) were rewritten from scratch on this branch. The copyright line no longer says "and OnAir contributors".

## What changed in the repository

- LICENSE is the KAAL Source Licence 1.0 text. Every source file says `SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0` and "Copyright (C) 2026 Kristijonas Adomaitis".
- ADDITIONAL-TERMS.md (a GPL section 7 attribution term) and KAAL-EXCEPTION.md (permission to link KAVA and KAAN, only needed under the GPL) are removed: they do nothing under a non-GPL licence. They stay in force for versions up to 2.6. The KAVA and KAAN libraries keep LICENSE-KAVA and LICENSE-KAAN.
- LICENSES/GPL-3.0-or-later.txt is removed (no GPL parts remain). A NOTICE file is added (the licence refers to it).
- README, RELEASE-NOTES, THIRD_PARTY.md, CONTRIBUTING.md (pull requests go under section 3 of the licence), the About screen and `--version` text, tools/check-release.sh, tools/package.sh and the package check in the platform workflow follow the new licence.
- The About screen no longer shows the "OnAir contributors" line (it came from ADDITIONAL-TERMS.md). The line "Based on OnAir by Kristijonas Adomaitis" stays.
- Describe it as "source-available", never "open source".

## Open points for the owner

- LGPL-2.1 section 6 (FFmpeg): a program that links an LGPL library may be distributed under other terms only if they let users modify the program for their own use and reverse-engineer it to debug such changes. The licence allows own-use changes (1b) and keeps the right to replace FFmpeg (6b); it does not say anything about reverse engineering for debugging. Consider adding one sentence to LICENSE section 6(b).
- The licence text is in LICENSE (not legal advice; a lawyer should read it before 2.7 is published).
