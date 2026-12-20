# KAAL-Lite (spec, draft)

Voice, a station name and a short text in ONE single-sideband channel (audio 300 to 2700 Hz). Sent and received inside the KAAL app as a
new kind of signal, "KAAL-Lite". Goal: decodes around 2 to 3 dB SNR in 2.5 kHz, also with HF fading. Status: design only, nothing built yet.

## Decisions (owner, 2026-12-20)

- Clearer voice at about 2.4 kbit/s (about 2 to 3 dB less range than the 1.2 kbit/s plan).
- It lives in the KAAL app, under one roof. No separate app.
- No neural or trained decoders (plain codebooks are fine).

## Voice: KAVA profile K2_4 (private lib; only the built lib and kava.h go into the app)

- Base: the K1_2 parametric core (~/kava, branch voice-v5). New branch voice-lite, worktree ~/kava-lite.
- 96 bits per 40 ms frame (2.4 kbit/s), 12 bytes. Deviation from the first idea (20 ms frames): the core, its 10 ms envelope columns and
  its tables are built for 40 ms; 48 bits per 20 ms is the same rate.
- Layout (K1_2 has 48): envelope 4 VQ stages 37 bits (as K1_2), a fifth stage always on 6 bits, a sixth pass 6 bits (same codebook),
  a fine level step for each of the 4 columns 4 x 3 bits (1 dB steps), end-of-frame pitch 7 bits, mid-frame pitch 7 bits (K1_2 glides
  from the end only), voicing 5 bands x 2 positions x 2 bits = 20 bits (K1_2: a 4-bit pattern), 1 spare (in-band type bit).
- Importance classes A/B/C as K1_2 (first envelope stage, voicing, end pitch are class A).
- Checks: bits add up, round trip, lost frames, bit-identity of K1_2 unchanged, LSD/BLD/STOI against K1_2 on the synthetic voices (kv_eval).

## Modem (single carrier or OFDM, 2.5 kHz wide)

- Payload per second: 2400 bit/s voice + about 100 bit/s side data (station name, callsign, 1 text line) = 2.5 kbit/s.
- Code: rate 1/2 LDPC or convolutional code, interleaved over about 1 s (needed for HF fading), so 5 kbit/s on air plus pilots and
  sync: BPSK/QPSK OFDM with 8 to 16 carriers or QPSK single carrier at 1.5 kBd. Pilots for fading and offsets of +-100 Hz.
- Sync: a beacon every 4 s (callsign + station name) lets the receiver find it before the first voice superframe.
- Output: 48 kHz real audio for an SSB rig and complex IQ, through the app's existing outputs (SimTX link and the sound card).

## App

- TxKind::KaalLite = 8 (after KaanTv = 7), receiver mode 8 in AutoReceiver::setMode (after 7 = KAAL-HF), a LiteLane next to HfLane in
  app/kaalapp/auto_rx.*, UI words: "KAAL-Lite (voice and text in one SSB channel)".
- API: kind name "kaallite" in kApiKinds and kApiRxModes (app/kaalapp/api_run.cpp, docs/API.md).
- Tests: fast round trip at a fixed SNR (under 1 s), threshold sweep at AWGN and HF fading (labelled slow), API round trip.


## Push to talk (owner, 2026-12-20)

KAAL-Lite transmits in push-to-talk mode by default.

- **While idle:** the app stays connected to SimTX (or the other output) and keeps "transmitting", but it sends silence: zero samples, no carrier, no beacon. The link and timing stay up, so the first word goes out at once.
- **Holding PTT:** a big "Hold to talk" button, the space bar while the window is focused, and the API (`/api/talk?on=1` / `on=0`, which already exists for KAAL-M talk-over) all turn the microphone on. The signal starts with its sync and the station name, then voice and text, for as long as PTT is held.
- **Releasing PTT:** the voice frames already queued are finished, a short end-of-over marker goes out, and the output returns to zero.
- **Text:** a message typed while idle is sent as its own short burst (one press of Send), without the microphone.
- **Microphone choice:** the existing input device chooser. A level meter shows the mic only while PTT is held.
- **Receiver:** it treats each over as a separate transmission: it syncs on the start, plays the voice, shows the name and text, and stops on the end marker or a lost signal.
- **Tests:**
  - no PTT → output samples are all zero while the link is running;
  - PTT down → the signal appears and decodes;
  - PTT up → zeros again after the end marker;
  - API talk on/off does the same.
