# Relicensing OnAir KAAL

Draft for the owner's decision. Not legal advice: have a lawyer read it before it is published.

## What changes

From version 2.7, OnAir KAAL is under the KAAL Source Licence 1.0 ([LICENSE-DRAFT.md](LICENSE-DRAFT.md); it becomes LICENSE when the owner says so). It is source-available, not open source: you may read it, build it and run it for yourself, and send pull requests. You may not redistribute it, copy it into other projects, port or translate it (also with AI tools), or train models on it.

## What stays the same

- **Versions up to 2.6 stay GPL-3.0-or-later** for everyone who has them. A licence already given cannot be taken back: whoever has 2.6 or older may keep using, copying and passing it on under the GPL, with the additional terms those versions came with.
- **Third-party parts keep their own licences** (Dear ImGui, RNNoise, miniaudio, stb, Inter, JetBrains Mono, FFmpeg and the others in THIRD_PARTY.md). Their notices stay, and the licence does not cover them.
- **The KA Link specification and library stay CC0.**
- **The KAVA and KAAN libraries keep their own licences** (LICENSE-KAVA, LICENSE-KAAN). They were never GPL.

## Who can relicense what

The owner can relicense his own lines. Lines written by other people and merged under the GPL need their writers' yes, or a rewrite. The local audit lists the few files affected (a test helper, a small header, a few lines of the audio cleanup). They have to be rewritten or cleared before 2.7 is published.

## What has to change in the repository (not done on this branch)

- LICENSE, the SPDX line of every source file, the copyright line ("and OnAir contributors"), README, THIRD_PARTY.md, CONTRIBUTING.md (contributions now go under section 3 of the new licence), the About screen text, tools/check-release.sh, tools/package.sh.
- ADDITIONAL-TERMS.md and KAAL-EXCEPTION.md are GPL section 7 documents. Under a non-GPL licence the first is no longer needed and the second is replaced by the library licences. They stay in force for versions up to 2.6.
- A NOTICE file (the draft refers to one).
- Describe it as "source-available", never "open source".
