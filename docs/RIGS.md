# Using a radio (rig) with OnAir KAAL

Status: the control and transmit code is in (rig_control, rig_tx); the window panel, saved settings, API and receive from the sound card are not wired yet.

## How it works
- The sound card carries the audio. Any signal that fits in a voice channel (KAAL-HF, USB) can go out this way.
- Rig control sets the frequency and mode and switches PTT. Four ways:
  - rigctld (Hamlib, 300+ radios): start it yourself, for example `rigctld -m 1035 -r /dev/cu.usbserial-1410 -s 19200`. This program talks to localhost:4532.
  - flrig: start flrig and turn on its XML-RPC server (localhost:12345).
  - RTS or DTR on a serial port: PTT only, no frequency control.
  - VOX: the radio keys itself from the audio, nothing to control.
- PTT is keyed just before the first sound, after a short lead of silence, and released after a short tail. It is also released on stop, on any error, when the program closes, and by a watchdog (default 10 minutes).
- Tune sends one steady tone (default 1500 Hz) at a low level for a set time (default 10 s) so you can tune an antenna tuner. SWR and power show if the radio reports them.
- Nothing is refused because of the band or a licence. You are responsible for transmitting legally.

## Levels
Set the radio's microphone or data input so the ALC does not move. Use the Tune level to start low.
