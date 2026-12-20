# KACW: Morse with two bits a blip

KACW has three ways to send text with a tone. All use the same speed (WPM), measured the Morse way (PARIS = 50 units, one unit = 1.2 / WPM seconds).

## Morse
Plain on/off Morse. Here so every number can be compared.

## Ear
Two pitches, 600 Hz (low) and 800 Hz (high). Every blip is a dot or a dash on one of them, so it is one of four kinds. Letters get shorter codes in the order of how common they are in English, so E is one short blip. People can learn to copy it by ear.

Letters in the table: `d` = low dot, `D` = low dash, `t` = high dot, `T` = high dash. Blips run together as in Morse (one unit between blips, three between letters, seven between words).

| Char | Blips |
|---|---|
| E | d |
| T | t |
| A | D |
| O | T |
| I | dd |
| N | dt |
| S | td |
| H | tt |
| R | dD |
| D | dT |
| L | tD |
| C | tT |
| U | Dd |
| M | Dt |
| W | Td |
| F | Tt |
| G | ddd |
| Y | ddt |
| P | dtd |
| B | dtt |
| V | tdd |
| K | tdt |
| J | ttd |
| X | ttt |
| Q | DD |
| Z | DT |
| 0 | TD |
| 1 | TT |
| 2 | ddD |
| 3 | ddT |
| 4 | dtD |
| 5 | dtT |
| 6 | dDd |
| 7 | dDt |
| 8 | dTd |
| 9 | dTt |
| . | tdD |
| , | tdT |
| ? | ttD |
| / | ttT |
| = | tDd |
| - | tDt |

## Machine
For computers. Four tones, one burst for a whole message. Symbol time is one third of a Morse unit (20 ms at 20 WPM), tone spacing equals the symbol rate (50 Hz). A frame is 24 sync symbols (four different words, which also tell the message length: 16, 32, 64 or 128 characters), then callsign (6 characters) and text, CRC-16, a rate 1/2 convolutional code (K=7), and interleaving. Longer text is sent as several frames. The receiver shows a frame only when the CRC is right.

## Numbers (tests/kacw/bench_kacw.cpp, 20 WPM, "CQ CQ DE LY1KA")
SNR is the peak tone power against the noise in 2.5 kHz. "At 1 %" is the lowest SNR with 1 % or fewer wrong characters.

| Mode | White noise | Two-path fading | Width (99 %) | Time |
|---|---|---|---|---|
| Morse | -1 dB | never in 24 dB | 94 Hz | 9.1 s |
| Ear | +12 dB | never in 24 dB | 258 Hz | 5.8 s |
| Machine | -10 dB | -2 dB | 217 Hz | 3.6 s |

## Try it
`kacw_demo out.wav [wpm]` writes a 48 kHz 16-bit stereo IQ file with Morse at -8 kHz, Ear at 0 and Machine at +8 kHz, each sending the same text. Tune an upper-sideband receiver to each carrier.
