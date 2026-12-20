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

## Short frames and text packing (round 2)

A frame is one LDPC codeword of 24 Z bits; Z comes from a list per profile (`classes()`), and a message goes in one frame of the shortest class that holds it ([data][CRC-16], no index or terminator byte). The receiver tries the classes shortest first, so nothing is signalled. The full class still carries multi-frame messages. `textpack.h` packs typical ham text (common words as one symbol, order-2 and character-shape models trained on a built-in corpus, range coder, integers only): the 30 unseen test messages take 30 % of their raw size, 43 bits on average.

Measured (AWGN, SNR in 2.5 kHz, 1 % loss, 60 trials, Ultra, "CQ DE LY2ZZ K" packed to 5 bytes): -17 dB in 7.0 s (was -18 dB in 24.3 s for 13 raw bytes). Ultra preamble is now 64 symbols and a pilot every 8th symbol. A 128-symbol preamble gained 1 dB for 1.2 s. In fading (2 ms, 1 Hz) the short burst has less time diversity: 1 % loss at about -9 dB.

Not reached: -23 dB in 12.6 s or -21 dB in 6.5 s. The short LDPC codes need about 2.7 dB Eb/N0 for 1 % frame loss with perfect sync (n 288, k 96), which is already close to polar codes at that length; at -23 dB the energy in 12.6 s is too small by about 3 dB even for an ideal receiver.
