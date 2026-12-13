# Five protection levels for the strong code family

Status: the sender sends all five levels of 16 kbit/s, one station (`Generator::setProfile(id, level)`, `profileWithLevel`, `protectionLevels`).
`KaalmReceiver` does not look for the three new ones yet: only a demodulator that is told the level decodes them.

## 16 kbit/s

Same payload in every row (3070 bytes per 1.36 s superframe: control block, 1 picture record, audio), half pilots (dx 16).
C/N is in the channel width. Fading is two equal paths 1 ms apart, 0.5 Hz Doppler, 60 superframes.

| Level | Constellation, rate | Carriers | Width | Noise, median | Fading, 50 % / 90 % of superframes |
|---|---|---|---|---|---|
| ExtraStrong (new) | shaped 64, 20/24 | 183 | 4.29 kHz | 17.5 dB | 23.2 / 28.4 dB |
| Strong (exists) | shaped 64, 18/24 | 203 | 4.76 kHz | 15.6 dB | 20.3 / 24.6 dB |
| Medium (new) | 16, 18/24 | 304 | 7.12 kHz | 10.7 dB | 14.6 / 18.7 dB |
| Weak (exists) | 16, 12/24 | 455 | 10.66 kHz | 6.7 dB | 9.3 / 13.7 dB |
| ExtraWeak (new) | QPSK, 13/24 | 837 | 19.62 kHz | 1.8 dB | 4.5 / 8.7 dB |

- The steps are 1.9, 4.9, 4.0 and 4.9 dB. The first is small: ExtraStrong saves 10 % of the width for 1.9 dB.
- 64 points at 21/24 (4.10 kHz, 18.6 dB in noise) is out: at least 10 % of faded superframes did not decode at any level up to 42 dB.
- 256 points is out for now: the mapper, demapper and peak reduction know 2, 4 and 6 bits per cell only.
- QPSK 11/24 (989 carriers, 23.18 kHz) gains 0.9 dB more, but its upper edge passes 20 kHz, so variantSampleRate() moves it to 96 kHz.
  13/24 stays at 48 kHz like the other four levels.

## Other rates (widths computed, C/N assumed equal to the same code at 16 kbit/s, not measured)

| Rate | ExtraStrong | Medium | ExtraWeak |
|---|---|---|---|
| 4 | 44 carriers, 1.03 kHz | 72, 1.69 kHz | 196, 4.59 kHz |
| 8 | 91, 2.13 kHz | 151, 3.54 kHz | 413, 9.68 kHz |
| 32 | 359, 8.41 kHz | 597, 13.99 kHz | 1648, 38.62 kHz (96 kHz sampling) |
| 72 | 760, 17.81 kHz | 1265, 29.65 kHz (96 kHz sampling) | 3498, 81.98 kHz |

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
16 partial sums, then gives all 16 words for a few additions more. Words: 1 ExtraStrong, 2 Medium, 3 ExtraWeak, the others reserved for later
levels and format versions; a reserved word found surely is to mean "please update". Strong and Weak keep the seed they have.

Receiver (built for 16 kbit/s):
- One search looks for the old family, for the strong family's own seed at the width of Strong, and for the core with all 16 words.
- Each signal is searched +-5 kHz around its own place: the common lower edge in real audio, the common centre in baseband. Baseband is moved up to
  bin 432, so 837 carriers fit above DC (`OfdmConfig::rxShiftBins`).
- Strong and Weak have the same preamble signs from their lower edge up. Weak is taken only when its carriers 203 to 454 match by themselves.
- A known word is checked again outside the core. A reserved word, or a known one whose other carriers are sent but do not match, seen twice a whole
  number of frames apart, sets `KaalmStatus::newerFormat`.

Measured 1 dB above each level's threshold, 100 trials each in audio and in baseband, plain noise, offsets to +-4.5 kHz (baseband): every trial took the
right level first and decoded the first whole superframe, as the receiver before did for the old family, Strong and Weak. One search of a noise window
takes 4.1 ms in audio and 3.6 ms in baseband, 3.0 ms before (+36 %, +20 %). On white noise the prefix gate stops nearly all searches, so the receiver's
whole CPU there is up 0 to 5 %. Fading was not measured.

Old family against the receiver before the levels, same 60 input files (4, 8, 16, 32, 72 kbit/s, strong and weak id, audio and baseband; clean, noise
with an offset, echo with fading): the decoded audio is the same bit for bit in all 60. Status and data points too in 54; the other six are 16 kbit/s in
baseband, where only the last digits of the floats differ, because that baseband is now moved up to bin 432. With the old bin all 60 are identical.

Open: 4 kbit/s has room for a core of 33 carriers only, under the sure rank at ExtraWeak.
