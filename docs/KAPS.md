# KAPS (KA Position)

A position beacon on the KA-NARROW modem (docs/KA-NARROW.md). A station sends its callsign and position, and optionally motion, telemetry and a short status text. No relaying: a beacon is heard directly or not at all. Code: `core/include/dect2/narrow/kaps.h`, `core/src/narrow/kaps.cpp`.

## Speeds and channels

Two speeds of the narrow modem: Ultra (50 baud, 75 Hz wide, about -20 dB in 2.5 kHz) and Balanced (300 baud, 450 Hz wide, about -10 dB). Channels sit 4 kHz apart around the dial: channel -5 .. +5 (-20 .. +20 kHz at the 48 kHz air rate), 0 is the dial. The receiver bank listens on all channels and both speeds at once (one narrow receiver per channel, about one third of a core on a laptop).

## Beacon format

Bits are sent first-bit-first (MSB first), then padded with zeros to whole bytes. The modem adds frames, a CRC-16 on each frame and the error correction, so the beacon carries no check of its own.

| Part | Bits | Content |
|---|---|---|
| version | 3 | 1 |
| flags | 3 | bit 0 motion, bit 1 telemetry, bit 2 status |
| callsign | 43 | 8 characters of " A-Z0-9-/", base 39 (shorter: padded with spaces) |
| latitude | 22 | -90 .. 90, steps of 180 / 2^22 (about 5 m) |
| longitude | 23 | -180 .. 180, steps of 360 / 2^23 (about 5 m) |
| icon | 6 | 0 .. 63 |

That is **100 bits (13 bytes)**: position and callsign. A frame carries 29 bytes (Balanced) or 33 bytes (Ultra), so it is one frame.

Then, in this order, when the flag is set:

| Part | Bits | Content |
|---|---|---|
| motion | 31 | altitude 13 (-400 m .. 65 km, steps of 8 m), speed 9 (0 .. 511 km/h), heading 9 (0 .. 359 degrees) |
| telemetry | 39 | battery 7 (0 .. 100 %), temperature 8 (-60 .. +67.5 degrees, steps of 0.5), three user values of 8 bits |
| status | 6 + 7 n | length n (1 .. 60), then n printable ASCII characters of 7 bits |

Position and motion: 131 bits (17 bytes, one frame). With telemetry: 22 bytes (one frame). The longest beacon (status of 60 characters) is 596 bits, 75 bytes: three frames. Ultra frames are slow (one frame about 25 s on air), so Ultra beacons should be short; Balanced takes about 3 s per frame.

## Receiving

`dect2::kaps::Bank` takes 48 kHz complex samples and gives back whole, CRC-checked, well-formed beacons with their channel, speed, SNR and carrier offset. `dect2::kaps::Book` keeps the newest beacon per callsign (the list of stations heard). A beacon the format does not accept (wrong version, bad callsign, out-of-range field, cut off) is dropped.

## Tests and tools

- `test_kaps_format`: pack / unpack round trip at the corners and in the middle of every range, 100 bits for position and callsign, damaged input refused.
- `test_kaps_modem`: three callsigns on channels -2, 0, +2 in one stream (Balanced, Ultra, Balanced) at a fixed SNR with fixed seeds, kept apart by the bank; noise alone gives nothing.
- `kaps_sweep [trials]` (ctest -L slow): the SNR where full beacons are lost 1 % of the time, per speed, random channel and carrier offset.
- `kaps_demo out.wav`: three stations at -8, 0 and +8 kHz in a 48 kHz stereo 16-bit IQ wav for SDR++ (`demo/kaps-48k.wav`), decoded back through the bank.

## Not built yet

In the app: Broadcast has a Position page for the beacon (API kind `kaps`). Listen has the mode KAPS (API `mode=kaps`): a list of the stations heard (callsign, time since heard, position, motion, telemetry, text) and a plain latitude / longitude map with a grid, labels and the track of each station that moves. Automatic mode does not listen for KAPS, so the other receivers keep their processor time; choose KAPS to hear beacons.
