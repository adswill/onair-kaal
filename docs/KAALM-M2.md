# KAAL-M2

Status: the signal layer is `core/include/dect2/kaalm/m2.h` (`M2Sender`, `M2Decoder`), tested in `tests/kaalm/test_kaalm_m2_phy.cpp`. `Generator` and `KaalmReceiver` send and receive it as
`ProtectionLevel::StrongBackup` of 16 kbit/s, tested in `tests/kaalm/test_kaalm_m2_chain.cpp` with a stand-in for the backup codec. The codec is KAVA's 2 kbit/s
backup sound (`core/include/dect2/kaalm/m2_kava.h`). The app sends it as the option "Backup sound" of 16 kbit/s strong, medium and weak and 32 kbit/s strong, offered only when the KAVA library it is built with has the
backup codec (`hasKavaBackup()`), and receives it: `tests/kaalapp/test_kaalapp_m2.cpp`, and by the automatic receiver `tests/kaalapp/test_kaalapp_m2_auto.cpp`.
One station. This page describes the signal of 16 kbit/s, strong; three more are built the same way with other numbers ("The other signals", at the end): 16 kbit/s medium and
weak, and 32 kbit/s strong. The app offers all four. The spread S is not final: 6 is the default, 4 works by changing
`M2Profile::spread` only.

The audio is sent twice. Piece p is what frame p brings in (1.36 s of audio, pictures, and the backup of the same time).

| Part | Cells | Points, code | Codewords | Bytes per frame | Sent in |
|---|---|---|---|---|---|
| Full | 5322 | shaped 64, strong 18/24 | 3, Z = 443 (n = 10632) | 2990, of which 2984 used, the rest zero | frames p .. p + S - 1 |
| Backup | 1704 | 16, strong 12/24 | 1, Z = 284 (n = 6816) | 426: control block 86, backup audio 340 | frame p + S - 1, whole |

The audio delay grows by S - 1 frames (6.8 s at S = 6, 4.08 s at S = 4).

## Frame

As the strong family's 16 kbit/s signals; `ofdmConfigFor` gives everything not said here (pilot values, boosts, clipping, symbol joins).

- 48 kHz, FFT 2048 (23.4375 Hz), prefix 128, 1 preamble + 29 data symbols = 65280 samples = 1.36 s.
- 252 carriers, carrier 0 on bin 13 (304.7 Hz): 5.91 kHz. Pilots every 32 carriers, moved by 8 from symbol to symbol (dy 4), and both edge carriers: 242 or 243 data cells in
  a symbol, 7026 in a frame.
- Seed of the pilots and the outer preamble carriers: 0x4b414d32.
- Preamble core: the 177 carriers and the core seed of the 16 kbit/s levels (KAALM-LEVELS.md), word 4. Words 1-3 are the levels, 5 and 6 the medium and weak signals with a backup; 0 and 7-15 stay reserved. A 1.9 receiver
  sees an unknown word and says that a newer version is needed.

## Which cells are backup cells

In data symbol s (0..28) take the D(s) data carriers in ascending order, i = 0 .. D(s) - 1. B(s) is the number of data cells of the symbols before s. All divisions round down.

    n = (B(s) + D(s)) * 1704 / 7026 - B(s) * 1704 / 7026
    carrier i is a backup cell when (i * n + (20 * s mod 29) * D(s) / 29) mod D(s) < n

That gives 58 or 59 in every symbol and 4 to 10 on every carrier that is not an edge.

## Frame bits

Cells go in code order (`OfdmLayout::cells()`, the interleaver of all signals): for r = 0..242, for s = 0..28, the cell in symbol s on its data carrier number
(r * a_s) mod D(s) (none for r >= D(s)), with a_s the first number from 150 + s mod 7 up that has no common divisor with D(s). A cell has 6 bits, a backup cell 4, one after the other without gaps:
38748 frame bits. First half of a cell's bits: I axis, most significant first; second half: Q axis. Levels: `qamMap`, shaped for 64 points, the square grid for 16.
Both kinds have mean power 1.

## From bytes to frame bits

Both parts by `MultilevelMapper`, each over its own cells in code order:

1. Bytes, most significant bit first, cut into blocks of k = kb * Z bits; bits past the last whole byte are 0. Each block is coded with `LdpcLong::strong(kb, Z)`.
2. Order. Backup: code bit i on label bit i of its cells. Full: cell c (0 .. 4 Z - 1) of a codeword, label bit b, turn u = c / Z carries code bit

       column[b][(u + b) mod 4] * Z + (c mod Z + 37 b + 11 u) mod Z

   where column[b] are, ascending, the four k with C[k] = b, C = 0 1 3 4 4 0 5 3 2 3 4 1 5 4 0 3 0 1 1 5 2 2 5 2. The last 6 cells of the full part are filler (36 zero bits).
3. Whitening, by position: bit number j of the part's cells is XORed with bit 29 of the j-th value (from 1) of xorshift64 (13, 7, 17), start
   0x9E3779B97F4A7C15 XOR 0xBF58476D1CE4E5B9. Both parts start it anew. The filler is whitened too.

This gives the frame bits B_p of piece p.

## Spreading

Frame f sends at place x the bit B_(f - d(x))[x]. The place, the cell and the whitening of a bit do not change, only the frame.

- Backup: d = S - 1.
- Full: one xorshift64 stream, start 0x4B414D3253505244, for all columns, in the order codeword c = 0..2, code column k = 0..23. Shuffle o = 0..442: for i = 442 down to 1 advance the
  stream and swap o[i] with o[(x >> 20) mod (i + 1)]. Code bit 443 k + o[i] of codeword c gets d = (i + k + c) mod S.
- Filler: d = 0.

In every code column the numbers of bits per d differ by at most one, and in every codeword they are equal (S = 4 and 6). A column sits on one label bit position, so the
label bit positions are balanced too.
Pieces before the first one are all zeros (coded and whitened as any other). Their backups decode as 426 zero bytes: the layer above must not take that for a control block.

## Receiving

Frame f ends piece f - S + 1: its backup is in this frame, its full part is put together from the soft bits of the last S frames. Started at any frame, the first whole full piece
comes S frames later, the first backup after one. A missing frame counts with soft bits 0. With fewer than 3/4 of the S frames the full part is not tried: there are fewer bits than data.

## Measured (perfect lock, noise C/N in 5.91 kHz, 60 pieces each)

| | all lost | all decoded | between |
|---|---|---|---|
| Full, S = 6 | 15.0 dB | 15.5 dB | |
| Backup | | 7.0 dB | 6.0 dB: 22 of 60, 6.5 dB: 58 of 60 |

At 24 dB, frame 8 lost (only the noise left), pieces whose full part was partly in it:

| | lost |
|---|---|
| S = 6, whole frame | 0 of 24, and the one backup of every run |
| S = 4, whole frame | 40 of 40 |
| S = 4, its last 20 of 30 symbols | 0 of 40 |

## Sending and receiving a programme

- Full part, 2984 bytes: one packet of KAVA music version 4 (2720), one picture record (264). Backup: the control block (86), one packet of the backup codec (340; all zeros: none).
- The control block is the piece's own: its superframe number is the number of the piece p, its names and guide belong to that sound. Its UTC time is that of frame p + S - 1, which brings it.
- A broadcast begins with S - 1 frames whose backup is all zeros (the pieces before the first) and ends with S - 1 frames that bring in zeros (`Generator::flush()`). A receiver takes
  a piece of nothing but zeros as the start or end of a programme: the sound before it is played to its end, and the next control block may start at any number.
- A sender that makes its signal in segments hands the last S pieces on (`m2State()`, `setM2State()`, beside `setCarouselPosition()`). The real signal is then bit for bit that of one
  render. The baseband has no phase step, as the centre is bin 144 and a frame 31.875 FFT lengths, but the filter that makes it complex starts anew: up to 4 % of the RMS level next to
  a join, -61 dB over the frame.
- Receiver: the piece number comes from the control block, between two of them from the distance of the frames. Up to 10 missing frames are filled in, after more it starts anew.
- Sound: full packet, else backup, else the decoder that played last covers the gap. Both decoders run on the sample clock of the song, one piece late, so a change needs no jump: a fade
  of 40 ms, inside the piece that has the full sound and 40 ms away from its edge, where the full decoder is not right yet after a gap.

Measured through the whole chain (14 pieces; the noise is white, C/N in 5.91 kHz):

| | |
|---|---|
| Tuned in within a frame | backup sound 2.1 frames after the first whole frame began, full sound from the piece that began in the frame tuned into |
| 12 dB, 3 runs | 42 of 42 pieces as backup, none lost |
| 20 dB, 3 runs | 42 of 42 pieces full |
| 3 frames gone | 2 pieces lost, 4 as backup, then full; the length is right. With the frame timing moved as well: 5 lost, 4 as backup |
| Receiver, one Apple core, without the backup codec | 2.2 % of real time at 25 dB, 0.7 % at 12 dB (16 kbit/s strong without backup: 2.7 %, 0.8 %) |

Where the full part does not decode (under about 15 dB) the end of a programme is not seen: up to 3 lost pieces follow the last one until the lock is gone.

## In the app

The automatic receiver needs no setting: the receiver of 16 or 32 kbit/s strong finds these signals as more widths of its rate (the width detector and the channel filter know
`backupLevels()`). The window says "Strong with backup: 5.9 kHz, 16 dB SNR", and as quality "Waiting for the sound" (locked, the first backup is still to come), "Backup sound", "Full
quality", or, with less than the backup needs, "Needs about 7 dB, you have 6 dB".

Measured with `test_kaalapp_m2_auto` (250 kHz of IQ, C/N in 5.91 kHz, one run each, seconds after the signal appears or the sender changes):

| | With backup | 16 kbit/s strong without |
|---|---|---|
| Tuned into, 37 Hz off, 25 dB | first sound 4.2 s (backup), full 9.6 s | first sound 4.2 s |
| Tuned into, 2 kHz off, 25 dB | first sound 5.6 s, full 11.0 s | first sound 4.2 s; at 2.2 kHz 5.6 s |
| Tuned into, 37 Hz off, 12 dB | first sound 4.2 s, all of it backup | not measured |
| The sender changes to it, 25 dB | full 12.5 s | full 5.6 s |

The frame lost about 2 kHz off is the automatic centring, which moves the signal just as it locks; it is the same for every signal. Next to a 16 kbit/s strong station with 1 kHz
between their edges, at the same level, each plays its own programme when tuned to.

The other three, 37 Hz off: first sound 4.2 s, full 9.6 s (16 medium, 32 strong) and 8.3 s (16 weak) at 25 dB; all of it backup at 7, 12 and 4 dB.

Not measured here: fading and tracking. When a frame loses its preamble only, the rest of it is spoiled too, because the timing slope is taken from the preamble.

## The other signals

`m2Profiles()`, tested in `tests/kaalm/test_kaalm_m2_levels.cpp` from the `Generator` to the sound of a `KaalmReceiver` that is told the bitrate only. Frame, spreading, backup bytes
(86 + 340) and the way a receiver works are those above. Carrier 0 is on bin 13, pilots every 32 carriers, 48 kHz.

| | 16 strong | 16 medium | 16 weak | 32 strong |
|---|---|---|---|---|
| Carriers, width | 252, 5.91 kHz | 390, 9.14 kHz | 549, 12.87 kHz | 441, 10.34 kHz |
| Width of the plain level | 4.62 kHz | 6.89 kHz (+33 %) | 10.31 kHz (+25 %) | 9.05 kHz (+14 %) |
| Word, seed of the preamble core | 4, 0x4b414143 | 5, 0x4b414143 | 6, 0x4b414143 | 4, 0x4b416143 |
| Seed of pilots and outer preamble | 0x4b414d32 | 0x4b414d33 | 0x4b414d34 | 0x4b416d32 |
| Data cells in a frame, in a symbol | 7026, 242-243 | 10904, 376 | 15370, 530 | 12340, 425-426 |
| Full: points, code, codewords x Z | shaped 64, 18/24, 3 x 443 | 16, 18/24, 3 x 443 | 16, 12/24, 4 x 498 | shaped 64, 18/24, 6 x 443 |
| Full: bytes used of | 2984 of 2990 | 2984 of 2990 | 2984 of 2988 | 5968 of 5980 |
| Backup: cells, points, code, Z | 1704, 16, 12/24, 284 | 2928, QPSK, 14/24, 244 | 3408, QPSK, 12/24, 284 | 1704, 16, 12/24, 284 |
| Bits of a frame | 38748 | 37760 | 54664 | 70632 |
| `fullNeedDb`, `backupNeedDb` | 15.5, 7.0 | 11.0, 2.5 | 7.0, 1.5 | 16.0, 7.0 |

The full part of 32 kbit/s carries 5440 bytes of sound and two picture records. The code of the medium backup holds 427 bytes: the last is zero on the air and not under the checksum.
The needs are C/N in the signal's own width at which no piece of 113 was lost by a receiver that knows no bits beforehand (16 strong: as measured above; the medium backup lost 1).

### Against the plain levels, at equal sender power

`tests/kaalm/kaalm_known_rx_bench.cpp`, whole receiver with known bits. C/N is in 10 kHz for every signal, so at one figure both senders have the same power and meet the same
noise; in brackets in the signal's own width. Noise: the C/N for 10 % lost, 2 x 113 to 119 pieces a step, steps of 0.2 to 0.4 dB.

| | Plain | With backup, full | Cost | Backup | Below the plain level |
|---|---|---|---|---|---|
| 16 medium | 8.6 dB (10.2) | 10.0 dB (10.4) | 1.4 dB | 1.3 dB (1.6) | 7.4 dB |
| 16 weak | 6.4 dB (6.3) | 7.4 dB (6.3) | 1.0 dB | 1.8 dB (0.7) | 4.6 dB |
| 32 strong | 14.6 dB (15.1) | 15.2 dB (15.1) | 0.6 dB | 5.8 dB (5.7) | 8.8 dB |

Fading: two equal paths 1 ms apart, 0.5 Hz, 8 seeds of 160 s each. Part of the time in %:

| | C/N in 10 kHz | Plain: silent, full | With backup: silent, backup, full | Receiver, plain and with backup |
|---|---|---|---|---|
| 16 medium | 17 dB | 3.6, 96.4 | 0.0, 0.6, 99.5 | 2.3 %, 2.9 % |
| | 11 dB | 60.4, 39.6 | 0.3, 96.6, 3.1 | 2.7 %, 3.0 % |
| 16 weak | 14.5 dB | 1.2, 98.8 | 0.0, 0.0, 100.0 | 3.3 %, 4.2 % |
| | 8.5 dB | 51.6, 48.4 | 3.7, 78.3, 18.1 | 3.2 %, 3.6 % |
| 32 strong | 23 dB | 4.2, 95.8 | 0.0, 0.1, 99.9 | 3.3 %, 3.6 % |
| | 17 dB | 62.7, 37.3 | 0.0, 91.9, 8.1 | 3.9 %, 4.2 % |

The last column is the receiver's time, % of one Apple core on a busy machine, without the backup codec. In noise it is 1.6 to 2.4 %.

At a poor C/N the plain level gives more full sound, in pieces between the silences: the spread makes of a mean that is too low a piece that fails, where the plain one lives on the
good moments. With the backup there is next to no silence instead.
