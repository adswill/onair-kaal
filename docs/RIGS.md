# Using a radio (rig) with OnAir KAAL

Status: control, transmit, saved settings, the Radio tab, the /api/rig routes and receiving KAAL-HF from the sound card are in.

## How it works
- The sound card carries the audio. Any signal that fits in a voice channel (KAAL-HF, USB) can go out this way.
- Rig control sets the frequency and mode and switches PTT. Four ways:
  - rigctld (Hamlib, 300+ radios): start it yourself, for example `rigctld -m 1035 -r /dev/cu.usbserial-1410 -s 19200`. This program talks to localhost:4532.
  - flrig: start flrig and turn on its XML-RPC server (localhost:12345).
  - RTS or DTR on a serial port: PTT only, no frequency control.
  - VOX: the radio keys itself from the audio, nothing to control.
- PTT is keyed just before the first sound, after a short lead of silence, and released after a short tail. It is also released on stop, on any error, when the program closes, and by a watchdog (default 10 minutes).
- Tune sends one steady tone (default 1500 Hz) at a low level for a set time (default 10 s) so you can tune an antenna tuner. SWR and power show if the radio reports them.
- A signal centred on 0 Hz (KAAL-M and the like) is moved up in the audio band by half its width before it goes to the sound card, so it does not fold over. USB and KAAL-HF are already in the audio band and go as made. A signal wider than about 3 kHz shows a warning, because a radio's voice filter cuts it; it is never refused.
- Nothing is refused because of the band or a licence. You are responsible for transmitting legally.

## Levels
Set the radio's microphone or data input so the ALC does not move. Use the Tune level to start low.

## The Radio tab
Connection (rigctld, flrig, serial RTS/DTR or VOX), the live dial and mode, a typed frequency, steps and band presets, Tune and Stop (tone, level, time), SWR and power when the radio says them, a level meter of what goes to the sound card, and the PTT state. "Show the signal's centre" shows dial + the signal's offset (about 1600 Hz for USB and KAAL-HF, half the width plus a margin for a centred signal) and a typed frequency is turned back into the dial. Broadcast, Advanced has "Output to the radio": the SimTX link is hidden then, and a signal wider than 3 kHz shows a warning (never a refusal).

## Receiving from the sound card
Listen has a box "Radio sound card (KAAL-HF)". Wire the radio's audio output to a sound card input (Radio tab, Input sound card), tune the radio so the KAAL-HF channel starts at the dial, and press Start listening. The real audio becomes a complex signal on the positive side (a Hilbert transform) and goes to the KAAL-HF receiver, which shows the messages and files as it does from an rtl_tcp radio. The rig's frequency is shown in the same box. Only audio-band signals (KAAL-HF) are received this way. A WAV file of a KAAL-HF broadcast can stand in for the sound card (device `file:PATH`, used by the test).

## Try it without a radio
`python3 tools/fake_rigctld.py 4532` answers like rigctld, so the Radio tab can be tried (or photographed with `--hidden --mute --shot x.png --tab 4`).
