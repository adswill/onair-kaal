# KAAL-M2: the signal layer (lab only)

Status: built in `core/include/dect2/kaalm/m2.h` (`M2Sender`, `M2Decoder`) and tested in `tests/kaalm/test_kaalm_m2_phy.cpp`. `Generator` and `KaalmReceiver` do not know it.
One station, 16 kbit/s, strong signal. The spread S is not final: 6 is the default, 4 works by changing `M2Profile::spread` only.

The audio is sent twice. Piece p is what frame p brings in (1.36 s of audio, pictures, and the backup of the same time).

| Part | Cells | Points, code | Codewords | Bytes per frame | Sent in |
|---|---|---|---|---|---|
| Full | 5343 | shaped 64, strong 18/24 | 3, Z = 445 (n = 10680) | 3003, of which 2984 used, the rest zero | frames p .. p + S - 1 |
| Backup | 1704 | 16, strong 12/24 | 1, Z = 284 (n = 6816) | 426: control block 86, backup audio 340 | frame p + S - 1, whole |

The audio delay grows by S - 1 frames (6.8 s at S = 6, 4.08 s at S = 4).

## Frame

As the strong family's 16 kbit/s signals; `ofdmConfigFor` gives everything not said here (pilot values, boosts, clipping, symbol joins).

- 48 kHz, FFT 2048 (23.4375 Hz), prefix 128, 1 preamble + 29 data symbols = 65280 samples = 1.36 s.
- 261 carriers, carrier 0 on bin 13 (304.7 Hz): 6.12 kHz. Pilots every 16 carriers, moved by 4 from symbol to symbol (dy 4), and both edge carriers: 243 data cells in
  every symbol, 7047 in a frame.
- Seed of the pilots and the outer preamble carriers: 0x4b414d32.
- Preamble core: the 177 carriers and the core seed of the 16 kbit/s levels (KAALM-LEVELS.md), word 4. Words 1-3 are the levels; 0 and 5-15 stay reserved. A 1.9 receiver
  sees an unknown word and says that a newer version is needed.

## Which cells are backup cells

In data symbol s (0..28) take the data carriers in ascending order, i = 0..242. Carrier i is a backup cell when

    (i * 1704 + (20 * s mod 29) * 243) mod (29 * 243) < 1704

That gives 58 or 59 in every symbol and 5 to 8 on every carrier that is not an edge.

## Frame bits

Cells go in code order (`OfdmLayout::cells()`, the interleaver of all signals): for r = 0..242, for s = 0..28, the cell in symbol s on its data carrier number
(r * a_s) mod 243, with a_s the first number from 150 + s mod 7 up that has no common divisor with 243. A cell has 6 bits, a backup cell 4, one after the other without gaps:
38874 frame bits. First half of a cell's bits: I axis, most significant first; second half: Q axis. Levels: `qamMap`, shaped for 64 points, the square grid for 16.
Both kinds have mean power 1.

## From bytes to frame bits

Both parts by `MultilevelMapper`, each over its own cells in code order:

1. Bytes, most significant bit first, cut into blocks of k = kb * Z bits; bits past the last whole byte are 0. Each block is coded with `LdpcLong::strong(kb, Z)`.
2. Order. Backup: code bit i on label bit i of its cells. Full: cell c (0 .. 4 Z - 1) of a codeword, label bit b, turn u = c / Z carries code bit

       column[b][(u + b) mod 4] * Z + (c mod Z + 37 b + 11 u) mod Z

   where column[b] are, ascending, the four k with C[k] = b, C = 0 1 3 4 4 0 5 3 2 3 4 1 5 4 0 3 0 1 1 5 2 2 5 2. The last 3 cells of the full part are filler (18 zero bits).
3. Whitening, by position: bit number j of the part's cells is XORed with bit 29 of the j-th value (from 1) of xorshift64 (13, 7, 17), start
   0x9E3779B97F4A7C15 XOR 0xBF58476D1CE4E5B9. Both parts start it anew. The filler is whitened too.

This gives the frame bits B_p of piece p.

## Spreading

Frame f sends at place x the bit B_(f - d(x))[x]. The place, the cell and the whitening of a bit do not change, only the frame.

- Backup: d = S - 1.
- Full: one xorshift64 stream, start 0x4B414D3253505244, for all columns, in the order codeword c = 0..2, code column k = 0..23. Shuffle o = 0..444: for i = 444 down to 1 advance the
  stream and swap o[i] with o[(x >> 20) mod (i + 1)]. Code bit 445 k + o[i] of codeword c gets d = (i + k + c) mod S.
- Filler: d = 0.

In every code column the numbers of bits per d differ by at most one, and in every codeword they are equal (S = 4 and 6). A column sits on one label bit position, so the
label bit positions are balanced too.
Pieces before the first one are all zeros (coded and whitened as any other). Their backups decode as 426 zero bytes: the layer above must not take that for a control block.

## Receiving

Frame f ends piece f - S + 1: its backup is in this frame, its full part is put together from the soft bits of the last S frames. Started at any frame, the first whole full piece
comes S frames later, the first backup after one. A missing frame counts with soft bits 0. With fewer than 3/4 of the S frames the full part is not tried: there are fewer bits than data.

## Measured (perfect lock, noise C/N in 6.12 kHz, 60 pieces each)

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

Not measured here: fading, lock and tracking. When a frame loses its preamble only, the rest of it is spoiled too, because the timing slope is taken from the preamble.
