# KAAL-M: the strong signal with rings

`ProtectionLevel::StrongRings` ("strong, rings") is the strong signal (docs/KAALM-LEVELS.md) with its 64 points on four rings instead of the uneven square grid.
Same code (18/24), width, payload and frame. One station at 4, 8, 16 or 32 kbit/s. Strong itself is unchanged and stays the default.

## Signal format

- Points: `ringMap` in ofdm.h. Four rings of 16 points, radii 0.3960, 0.7395, 1.0700, 1.4667 (unit average power). Label bits 0 to 3 are the place on the ring, Gray coded all
  the way round; bits 4 and 5 the ring, Gray coded from the innermost. In the first quadrant ring r has points at a, b, 90 - b, 90 - a degrees (`kRingAngles`); the other
  quadrants are quarter turns of it. So the points are not quite evenly spaced on a ring.
- Order of the coded bits: as for the uneven levels, with the columns `kRingColumns` (multilevel.cpp). Predictable bits go to label bits 3 and 5, the two worst.
- Preamble word 7 on the bitrate's preamble core, seed `kLevelSeed` + 9. Word 6 is left free for a signal on the branch kaal-range.
- KAAL 2.0 and older cannot read it. 2.0 sees a reserved word and says that a newer version is needed.
- Peak reduction: points of the outer ring may move outward along their radius.

## Measured (16 kbit/s, rings against the uneven levels of Strong, same noise and fading for both, 120 superframes)

Full signal with pilots and channel estimation, timing known. Minus: rings need less signal. C/N at equal average power; standard error in brackets.

| Channel | 8 kbit/s | 16 kbit/s | 24 kbit/s (not offered) | 32 kbit/s |
|---|---|---|---|---|
| Noise | -0.14 (0.01) | -0.17 (0.01) | -0.15 (0.01) | -0.12 (0.01) dB |
| Two paths, 1 ms, 0.1 Hz | +0.03 (0.02) | +0.01 (0.02) | +0.04 (0.02) | +0.08 (0.02) dB |
| Two paths, 1 ms, 0.5 Hz | +0.04 (0.02) | +0.04 (0.02) | +0.03 (0.02) | +0.05 (0.02) dB |
| Two paths, 1 ms, 2 Hz | +0.07 (0.03) | +0.17 (0.12) | -0.19 (0.17) | -0.09 (0.12) dB |

- At equal peak power (16 kbit/s) the rings send 0.05 dB less on average, because fewer of their points can be moved outward. Through a transmitter limited by its
  peaks the gain in noise is therefore about 0.12 dB, and the loss in slow fading about 0.1 dB.
- 16 kbit/s at 15.25 dB in noise: 73 of 100 superframes decode, 43 with the uneven levels (`test_kaalm_rings`).
- Soft bits take 164 ns a cell instead of 70 ns.
- Not at 20/24 (extra strong): in theory the rings gain only 0.03 to 0.07 dB in noise there and lose 0.12 to 0.18 dB in fading.
- An earlier test (2026-12-13, before the receiver followed fast fading) had the rings clearly behind in echo and fading, with other points and another bit order.
