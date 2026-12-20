# KA-NARROW

The shared narrow-band modem of the KA family. KAMS is its first user. One modem, three speeds, 48 kHz complex air rate, signal centred on 0 Hz (the dial sits in the middle).

| Profile | Baud | Width | Modulation | Target (SNR in 2.5 kHz) |
|---|---|---|---|---|
| Ultra weak | 50 | 75 Hz | BPSK | about -20 dB |
| Balanced | 300 | 450 Hz | BPSK | about -10 dB |
| Fast | 2000 | 2.5 kHz | QPSK | about 0 dB |

Every speed: LDPC 1/3 (the long KAAL-M code), a CRC-16 on every frame, a PN preamble, a pilot symbol every few symbols for the channel estimate, root-raised-cosine pulses. A message is a burst: lead, preamble, one or more frames, tail. The receiver tells the three speeds apart by itself (it searches for all three preambles at once) and only hands out whole, CRC-checked messages.

Code: `core/include/dect2/narrow/narrow.h`, `core/src/narrow/narrow.cpp`. Tests: `tests/narrow/` (`test_narrow_modem`, `test_narrow_fading`; the slow loss sweeps are `ctest -L slow`). Tools: `kams_sweep` (1 % loss thresholds), `kams_demo` (the SDR++ demo wav).

The receiver follows a carrier offset up to the profile's search range (Ultra 40 Hz, Balanced 150 Hz, Fast 300 Hz) and a slow drift. There is no equaliser: a long delay spread (several symbols) is a floor for Fast.
