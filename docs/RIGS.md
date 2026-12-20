# Using a radio (rig) with OnAir KAAL

Status: control, transmit and saved settings are in, and Broadcast can send through the radio (output=rig). The Radio panel, the /api/rig routes and receiving from the sound card are not in yet.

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
