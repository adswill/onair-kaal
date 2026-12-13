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

Plan for the receiver (not built, not measured):
- Centres: every level starts at the same lower edge (305 Hz) in real audio, so a narrow signal stays low in a sound card or SSB path.
  The receiver searches +-5 kHz around each level's own nominal place: in real audio the common lower edge, in baseband the common centre.
  Only the table of places differs between the two inputs.
- Baseband: the shift up must leave room for 837 carriers (centre at bin 432, not that of the narrow first family row), or the
  widest level's lower edge falls below DC.
- Strong and Weak have the same preamble signs from their lower edge up, so the first 203 carriers of Weak look like Strong, and on a Strong
  signal both give nearly the same rank. Weak may win only when its carriers 203 to 454 match by themselves too.
- A core match of a known word is to be checked again on the level's full width, at the place and offset found.

To settle while building:
- Levels of a rate must share one centre. In baseband (the app) they do. As real 48 kHz audio the centre of 837 carriers is at least
  10.1 kHz and that of Strong 2.9 kHz, further apart than the 5 kHz offset search.
- acquire() wants the second signal inside the band of the first, so the widest level has to be the host grid.
- 4 kbit/s has room for a core of 33 carriers only: under the sure rank at ExtraWeak. Check the found level again on its full width.
- The bench measures the core at the band edge with the present sequence. Walsh words, 16 tries at once, lock time and CPU are not measured.
