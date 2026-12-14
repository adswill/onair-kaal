# Five protection levels for the strong code family

Status: 16, 8 and 4 kbit/s, one station, have all five levels in the sender (`Generator::setProfile(id, level)`, `profileWithLevel`, `protectionLevels`) and in
`KaalmReceiver`. 32 kbit/s has four: all but ExtraWeak. 72 kbit/s: not yet.

## Pilots

Every signal of the strong family has a pilot on every 32nd carrier of a symbol, moved by 8 carriers from symbol to symbol (back after 4), amplitude 1.33, and on both
edge carriers of every symbol. Before it was every 16th carrier, and at 24, 2 and 1 kbit/s every 8th. Each signal has the fewest carriers that carry its payload. One station:

| kbit/s | Strong, carriers before, now | Width before, now | Weak, carriers before, now | Width before, now |
|---|---|---|---|---|
| 256 | 2903, 2796 | 68.04, 65.53 kHz | 5596, 5395 | 131.16, 126.45 kHz |
| 192 | 2188, 2108 | 51.28, 49.41 kHz | 4211, 4068 | 98.70, 95.34 kHz |
| 128 | 1471, 1421 | 34.48, 33.30 kHz | 2833, 2736 | 66.40, 64.12 kHz |
| 72 | 843, 817 | 19.76, 19.15 kHz | 2525, 2447 | 59.18, 57.35 kHz |
| 32 | 400, 386 | 9.38, 9.05 kHz | 769, 742 | 18.02, 17.39 kHz |
| 24 | 315, 283 | 7.38, 6.63 kHz | 603, 544 | 14.13, 12.75 kHz |
| 16 | 203, 197 | 4.76, 4.62 kHz | 455, 440 | 10.66, 10.31 kHz |
| 8 | 101, 98 | 2.37, 2.30 kHz | 193, 187 | 4.52, 4.38 kHz |
| 4 | 49, 47 | 1.15, 1.10 kHz | 92, 89 | 2.16, 2.09 kHz |
| 2 | 29, 26 | 0.68, 0.61 kHz | 53, 48 | 1.24, 1.12 kHz |
| 1 | 17, 16 | 0.40, 0.38 kHz | 31, 28 | 0.73, 0.66 kHz |

Several stations: `kSparse` in profile.cpp; a little under the same multiple, as they share the two edge carriers.

Gain against the older pilots at the same sender power, real lock (minus: less signal needed). Echo: a second path 2 ms later at 0.8 of the first. Fading: two equal paths 1 ms apart, 0.5 Hz.

| Signal | Noise | Fading | Echo |
|---|---|---|---|
| 16 kbit/s ExtraStrong | -0.22 dB | -0.25 | -0.13 |
| 16 kbit/s Strong, Medium, Weak | -0.23 dB | | |
| 16 kbit/s ExtraWeak | -0.22 dB | -0.03 | -0.18 |
| 72 kbit/s strong | -0.19 dB | | -0.36 |
| 24 kbit/s strong | -0.72 dB | -1.08 | -0.64 |
| 4 kbit/s Strong | -0.23 dB | -0.21 | -0.05 |
| 2 kbit/s strong | -0.68 dB | -0.28 | -0.50 |
| 1 kbit/s strong | -0.34 dB | +0.23 (+-0.26) | +0.02 |

In the signal's own, narrower width the C/N needed is 0.1 dB lower. The noise figures in the tables below are measured for 16 kbit/s and moved by 0.1 dB for the others. The
fading figures and lock times there are from before this change.

## 32 kbit/s

Superframe 1.36 s. 60 superframes for the C/N (fading: two equal paths 1 ms apart, 0.5 Hz). Lock: 50 trials each, from the start of the first whole superframe to the
first decoded one (1.46 s is the least), in noise at the median + 1 dB (audio and baseband the same), with echo and fading at the 90 % figure (audio).

| Level | Carriers | Width | Noise, median | Fading, 50 % / 90 % | Lock in noise, mean / worst | Lock in fading, mean / worst | Wrong picks, no decode |
|---|---|---|---|---|---|---|---|
| ExtraStrong | 348 | 8.16 kHz | 17.4 dB | 23.6 / 28.9 dB | 1.46 / 1.48 s | 1.54 / 2.82 s | 0, 0 |
| Strong | 386 | 9.05 kHz | 15.6 dB | 20.2 / 24.5 dB | 1.46 / 1.47 s | 1.54 / 2.82 s | 0, 0 |
| Medium | 578 | 13.55 kHz | 10.6 dB | 14.6 / 18.9 dB | 1.46 / 1.47 s | 1.54 / 2.82 s | 0, 0 |
| Weak (14/24) | 742 | 17.39 kHz | 7.9 dB | 10.8 / 15.2 dB | 1.46 / 1.48 s | 1.57 / 2.82 s | 0, 0 |

- ExtraWeak is left out: QPSK 13/24 needs about 1600 carriers, 37.5 kHz, and a channel may be 30 kHz at most (`kMaxChannelHz`). Its word 3 stays reserved: a receiver that hears
  it says `newerFormat`.
- ExtraStrong in fading, 300 superframes: 23.5 / 29.9 dB, and the worst did not decode at 42 dB, the highest tried. The same at 16 kbit/s (23.3 / 29.6 dB).
- Noise only: no newer format and no lock in 10 minutes each of audio and baseband. Without the prefix gate, 10000 noise windows of 1.50 s: a reserved word was sure (4.5 or
  more) in 2, at most 4.54 (16 kbit/s: none, at most 4.45), and no level ever was. The test's 150 other windows hold one of 4.70. One such match changes nothing: the receiver
  wants a second one a whole number of frames later.
- 16 and 32 kbit/s receivers on each other's levels: no newer format, nothing decoded, the new levels never taken for a level; `locked` can be true on Strong and Weak, as
  between 4 and 8 kbit/s.

## 16 kbit/s

Same payload in every row (3070 bytes per 1.36 s superframe: control block, 1 picture record, audio).
C/N is in the channel width. Fading is two equal paths 1 ms apart, 0.5 Hz Doppler, 60 superframes.

| Level | Constellation, rate | Carriers | Width | Noise, median | Fading, 50 % / 90 % of superframes |
|---|---|---|---|---|---|
| ExtraStrong (new) | shaped 64, 20/24 | 177 | 4.15 kHz | 17.4 dB | 23.2 / 28.4 dB |
| Strong (exists) | shaped 64, 18/24 | 197 | 4.62 kHz | 15.5 dB | 20.3 / 24.6 dB |
| Medium (new) | 16, 18/24 | 294 | 6.89 kHz | 10.5 dB | 14.6 / 18.7 dB |
| Weak (exists) | 16, 12/24 | 440 | 10.31 kHz | 6.6 dB | 9.3 / 13.7 dB |
| ExtraWeak (new) | QPSK, 13/24 | 811 | 19.01 kHz | 1.7 dB | 4.5 / 8.7 dB |

- The steps are 1.9, 4.9, 4.0 and 4.9 dB. The first is small: ExtraStrong saves 10 % of the width for 1.9 dB.
- 64 points at 21/24 (4.10 kHz, 18.6 dB in noise) is out: at least 10 % of faded superframes did not decode at any level up to 42 dB.
- 256 points is out for now: the mapper, demapper and peak reduction know 2, 4 and 6 bits per cell only.
- QPSK 11/24 (989 carriers, 23.18 kHz) gains 0.9 dB more, but its upper edge passes 20 kHz, so variantSampleRate() moves it to 96 kHz.
  13/24 stays at 48 kHz like the other four levels.

## 8 kbit/s

The preamble core has 81 carriers (every chip of a word 5 times). Core and pilots have sequences of their own for each bitrate. 60 superframes for the C/N; lock:
50 trials each, from the start of the first whole superframe (2.72 s) to the first decoded one, in noise at the median + 1 dB (audio and baseband the same), with echo and fading at the 90 % figure.

| Level | Carriers | Width | Noise, median | Fading, 50 % / 90 % | Lock in noise, mean / worst | Lock in fading, mean / worst | Wrong picks, no decode |
|---|---|---|---|---|---|---|---|
| ExtraStrong | 88 | 2.06 kHz | 17.4 dB | 23.0 / 26.1 dB | 2.82 / 2.83 s | 3.31 / 5.55 s | 0, 0 |
| Strong | 98 | 2.30 kHz | 15.5 dB | 19.9 / 22.6 dB | 2.82 / 2.83 s | 3.31 / 5.55 s | 0, 0 |
| Medium | 146 | 3.42 kHz | 10.6 dB | 15.3 / 17.6 dB | 2.82 / 2.83 s | 3.37 / 5.55 s | 0, 0 |
| Weak (14/24) | 187 | 4.38 kHz | 7.8 dB | 10.4 / 13.2 dB | 2.82 / 2.83 s | 3.42 / 5.55 s | 0, 0 |
| ExtraWeak | 400 | 9.38 kHz | 1.7 dB | 4.4 / 7.9 dB | 2.82 / 2.83 s | 2.99 / 5.54 s | 0, 0 |

## 4 kbit/s

Superframe, trials and columns as at 8 kbit/s; the lock times in fading are for audio. Fading C/N and lock at the 90 % figure.

| Level | Carriers | Width | Noise, median | Fading, 50 % / 90 % | Lock in noise, mean / worst | Lock in fading, mean / worst | Wrong picks, no decode |
|---|---|---|---|---|---|---|---|
| ExtraStrong | 43 | 1.01 kHz | 17.5 dB | 22.6 / 26.1 dB | 2.82 / 2.83 s | 3.10 / 5.55 s | 0, 0 |
| Strong | 47 | 1.10 kHz | 15.7 dB | 19.5 / 22.4 dB | 2.82 / 2.83 s | 3.53 / 8.25 s | 0, 0 |
| Medium | 70 | 1.64 kHz | 10.6 dB | 14.7 / 17.3 dB | 2.82 / 2.83 s | 3.42 / 5.55 s | 0, 0 |
| Weak (14/24) | 89 | 2.09 kHz | 7.9 dB | 10.4 / 13.1 dB | 2.82 / 2.83 s | 3.37 / 5.55 s | 0, 0 |
| ExtraWeak | 189 | 4.43 kHz | 1.7 dB | 4.0 / 6.7 dB | 2.82 / 2.83 s | 3.26 / 8.25 s | 0, 0 |

The preamble core has 33 carriers, too few to find a faint signal by, so each level is searched over all its carriers; the core only tells reserved words.
With the core used for the levels too, 25 of 40 searches find ExtraWeak 1 dB under its median, and all 40 do over the full width.

- Noise only: no newer format and no lock in 10 minutes each of audio and baseband. The prefix gate let 4 searches through in each, so the search was also run without the gate
  on 15000 noise windows of 2.86 s: the highest rank of a reserved word was 3.91 (4.5 is sure), and no level was ever sure.
- No trial above reported a newer format. Windows of other bitrates' signals (400 each of nine signals, 1 to 72 kbit/s): highest rank of a reserved word 3.98; one false sure level
  (rank 4.71, an 8 kbit/s ExtraWeak signal at 3 dB).
- A 33-carrier core gives rank 5.7 at most, so a reserved word is only told on a good signal (tested at 12 dB C/N).
- 4 and 8 kbit/s receivers on each other's five levels: no newer format, nothing decoded, the new levels never taken for a level. `locked` can still be true there: Strong and
  Weak have one seed for all bitrates, so their preambles match, and the first signal (old family) is followed unsurely, as before the levels.
- In baseband the offset of Strong and Weak is counted from the old family's centre, as before. At 4 kbit/s Weak that is one carrier from the centre the sender uses, so an exactly
  tuned signal shows +23 Hz. Decoding does not depend on it.

## 72 kbit/s (widths computed, C/N assumed equal to the same code at 16 kbit/s, not measured)

| Rate | ExtraStrong | Medium | ExtraWeak |
|---|---|---|---|
| 72 (with the older, denser pilots) | 760, 17.81 kHz | 1265, 29.65 kHz (96 kHz sampling) | 3498, 81.98 kHz |

## How the receiver knows the level

Today KaalmReceiver is told the profile id and looks for two preamble seeds, one per code family; the family gives width and pilots.
The control block names the id, but only after the code was decoded. Every id value is taken, so a level is a field beside the id, as the family is.

The control block shares the one code of its level with the audio, so it lasts exactly as long as the audio. The preamble lasts longer:
at ExtraWeak, 100 superframes each, rank 4.5 or more counts as a sure match:

| Preamble carriers used | 2 dB noise: right place, sure | 0 dB noise | 6 dB fading |
|---|---|---|---|
| 64 | 100, 99 | 100, 61 | 94, 84 |
| 96 | 100, 100 | 100, 100 | 96, 90 |
| 175 | 100, 100 | 100, 100 | 96, 96 |
| 837 | 100, 100 | 100, 100 | 98, 100 |

As sent: the new levels share one preamble core of 177 carriers around the channel centre. The signs of its 176 adjacent-carrier
products are a fixed sequence times one of 16 Walsh words; every chip of a word comes 11 times, spread over the core. One correlation, kept as
16 partial sums, then gives all 16 words for a few additions more. Words: 1 ExtraStrong, 2 Medium, 3 ExtraWeak; with a backup of the sound
(KAALM-M2.md) 4 strong, 5 medium, 6 weak at 16 kbit/s and 4 strong at 32 kbit/s; the others reserved for later
levels and format versions; a reserved word found surely is to mean "please update". Strong and Weak keep the seed they have.

Receiver (built for 16 kbit/s):
- One search looks for the old family, for the strong family's own seed at the width of Strong, and for the core with all 16 words.
- Each signal is searched +-5 kHz around its own place: the common lower edge in real audio, the common centre in baseband. Baseband is moved up to
  bin 432, so 837 carriers fit above DC (`OfdmConfig::rxShiftBins`).
- Strong and Weak have the same preamble signs from their lower edge up. Weak is taken only when its carriers 197 to 439 match by themselves.
- A known word is checked again outside the core. A reserved word, or a known one whose other carriers are sent but do not match, seen twice a whole
  number of frames apart, sets `KaalmStatus::newerFormat`.

Measured 1 dB above each level's threshold, 100 trials each in audio and in baseband, plain noise, offsets to +-4.5 kHz (baseband): every trial took the
right level first and decoded the first whole superframe, as the receiver before did for the old family, Strong and Weak. One search of a noise window
takes 4.1 ms in audio and 3.6 ms in baseband, 3.0 ms before (+36 %, +20 %). On white noise the prefix gate stops nearly all searches, so the receiver's
whole CPU there is up 0 to 5 %.

### Fading, and another signal right beside it

`build-lv/meas.cpp` (not in git), real audio, 50 trials each, up to 6 superframes (8.2 s) per trial. Times are from the start of the first whole superframe to the first decoded
one; 1.46 s is the least. "Before" is the receiver before the levels, which was told the signal's id. The old family has the C/N of the same constellation and width.

Echo with fading (two equal paths 1 ms apart, 0.5 Hz, offsets -250 to +1500 Hz), at the 90 % figures:

| Signal | C/N | Mean / worst | Wrong first pick | No decode | Before: mean / worst, no decode |
|---|---|---|---|---|---|
| ExtraStrong | 28.4 dB | 1.57 / 2.82 s | 0 | 0 | - |
| Strong | 24.6 dB | 1.54 / 2.83 s | 0 | 0 | 1.54 / 2.83 s, 0 |
| Medium | 18.7 dB | 1.52 / 2.82 s | 0 | 0 | - |
| Weak | 13.7 dB | 1.49 / 2.81 s | 0 | 0 | 1.49 / 2.81 s, 0 |
| ExtraWeak | 8.7 dB | 1.49 / 2.81 s | 0 | 0 | - |
| old strong | 24.6 dB | 1.57 / 2.82 s | 0 | 0 | 1.57 / 2.82 s, 0 |
| old weak | 13.7 dB | 1.52 / 2.83 s | 0 | 0 | 1.52 / 2.83 s, 0 |

A neighbour above it, edges 200 Hz apart, noise at the median C/N + 3 dB. No filter in front of the receiver. Each cell: mean / worst time; wrong first picks, locks on the
neighbour, no decode (of 50). "First version" is the level search before the rule below. ExtraWeak does not fit beside another signal (24.9 and 30.8 kHz).

| Signal, neighbour | Neighbour | Now | First version | Before the levels |
|---|---|---|---|---|
| ExtraStrong, Strong | equal | 1.46 / 1.47 s; 0, 0, 1 | 1.46 / 1.47 s; 29, 29, 1 | - |
| ExtraStrong, Strong | +10 dB | 4.36 / 6.91 s; 12, 11, 16 | 1.46 / 1.46 s; 49, 49, 0 | - |
| ExtraStrong, Weak | equal | 1.46 / 1.47 s; 0, 0, 1 | 1.46 / 1.47 s; 29, 28, 1 | - |
| ExtraStrong, Weak | +10 dB | 2.11 / 6.90 s; 6, 6, 4 | 1.46 / 1.47 s; 42, 42, 0 | - |
| Strong, Weak | equal | 1.46 / 1.47 s; 0, 0, 1 | 1.46 / 1.47 s; 21, 21, 1 | 1.52 / 2.84 s; 0, 0, 1 |
| Strong, Weak | +10 dB | 1.52 / 2.83 s; 28, 28, 0 | 1.46 / 1.47 s; 42, 42, 0 | 3.64 / 6.90 s; 0, 0, 15 |
| Medium, Strong | equal | 1.46 / 1.48 s; 0, 0, 1 | same | - |
| Medium, Strong | +10 dB | 4.29 / 6.91 s; 0, 0, 26 | same | - |
| Medium, Weak | equal | 1.46 / 1.47 s; 0, 0, 1 | same | - |
| Medium, Weak | +10 dB | 2.32 / 6.90 s; 0, 0, 9 | same | - |
| Weak, Strong | equal | 1.46 / 1.47 s; 0, 0, 1 | same | 1.46 / 1.47 s; 0, 0, 1 |
| Weak, Strong | +10 dB | 4.45 / 6.91 s; 1, 0, 25 | same | 4.47 / 6.91 s; 0, 0, 26 |
| old strong, Strong | equal | 1.46 / 1.48 s; 0, 0, 1 | same | 1.46 / 1.48 s; 0, 0, 1 |
| old strong, Strong | +10 dB | 4.11 / 6.91 s; 0, 0, 31 | same | 4.11 / 6.91 s; 0, 0, 31 |
| old strong, Weak | equal | 1.46 / 1.47 s; 0, 0, 1 | 1.46 / 1.47 s; 29, 28, 1 | 1.46 / 1.47 s; 0, 0, 1 |
| old strong, Weak | +10 dB | 2.09 / 6.91 s; 2, 3, 8 | 1.61 / 2.83 s; 41, 41, 0 | 2.16 / 6.91 s; 0, 0, 9 |
| old weak, Strong | equal | 1.46 / 1.47 s; 0, 0, 1 | same | 1.46 / 1.47 s; 0, 0, 1 |
| old weak, Strong | +10 dB | 4.04 / 6.91 s; 0, 0, 31 | same | 4.04 / 6.91 s; 0, 0, 31 |
| old weak, Weak | equal | 1.46 / 1.47 s; 0, 0, 1 | same | 1.46 / 1.47 s; 0, 0, 1 |
| old weak, Weak | +10 dB | 2.38 / 6.91 s; 0, 0, 7 | same | 2.38 / 6.91 s; 0, 0, 7 |

- Locks on the neighbour: up to 5 kHz of offset is searched, so a neighbour less than that away is a valid station too, and the stronger or earlier preamble won. New with the
  levels, because before only the told width was looked for. Now, of two sure matches the one nearer to the tuned place wins (by more than 1 kHz), and a match more than 2.5 kHz
  off stays open to a nearer one until its first superframe decodes. A lone station that far off locks as fast as before.
- No decode beside a 10 dB stronger neighbour, as before the levels: symbol timing and the fine offset come from the cyclic prefix over the whole input, where the
  neighbour dominates. With the input filtered to the signal's own band (+100 Hz) all seven runs tried (ExtraStrong, Medium, Weak and both old ones beside Strong, Medium beside Weak) gave 50 of 50, at most 1.48 s, no wrong pick.
  So what a listener gets depends on the filter in front.
- The one failure in every equal pair is the same trial: both signals' symbols start within 2 samples of each other and the distance is a whole number of carriers and a half,
  so the two prefix correlations cancel and the search is never started. Also as before the levels.

Old family against the receiver before the levels, same 60 input files (4, 8, 16, 32, 72 kbit/s, strong and weak id, audio and baseband; clean, noise
with an offset, echo with fading): the decoded audio is the same bit for bit in all 60. Before the rule for neighbours status and data points were the same too in 54; the other six are 16 kbit/s in
baseband, where only the last digits of the floats differ, because that baseband is now moved up to bin 432. With the old bin all 60 are identical.
With the rule, the files 2.6 kHz off differ in status as well: the search runs on until the first superframe decodes (12 to 18 searches instead of 5 to 8).
Checked again with the five levels of 8 kbit/s: the audio is still the same in all 60. With the rule switched off 48 are the same throughout; the other twelve are 16 and
8 kbit/s in baseband, whose baseband is now moved up as well (C/N, offset, searches and lock time are the same to every printed digit). With the rule 42 are the same: the
six files 2.6 kHz off at 4, 32 and 72 kbit/s differ in status and data points too.
With the levels of 4 kbit/s: the audio is still the same in all 60.
With the levels of 32 kbit/s: the audio is still the same in all 60; status and data points differ from the 4 kbit/s version in the three strong 32 kbit/s files in baseband only, which is now moved up as well.
