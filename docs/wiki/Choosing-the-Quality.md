# Choosing the quality

## Bit rate

Higher sounds better and needs a wider signal.

| Bit rate | Sound | Good for | Stereo |
|---|---|---|---|
| 256, 192 kbit/s | old KAVA | the best quality (up to four services) | yes |
| 128, 72 kbit/s | old KAVA | high quality (up to five services) | yes |
| 32 kbit/s | new KAVA | good music | yes |
| 24 kbit/s | old KAVA | good music | yes |
| 16 kbit/s | new KAVA | music in a narrow signal | yes |
| 8 kbit/s | new KAVA | music, some loss of detail | yes |
| 4 kbit/s | new KAVA | rough music, very narrow | yes |
| 2, 1 kbit/s | old KAVA | speech only, very narrow | no |

The new KAVA came with 1.9, so listeners need 1.9 too. It is heard about 2 seconds later than the old one. The list in the app says *new KAVA* or *old KAVA* on every line.

Pick it on the **Signal** tab of **Broadcast**. The list shows how wide each choice is.

## How strong the signal is

A weaker level gets through better and makes the signal wider. One service needs:

| Level | 32 kbit/s | 16 kbit/s | 8 kbit/s | 4 kbit/s |
|---|---|---|---|---|
| Extra strong | 8.4 kHz, 17.5 dB | 4.3 kHz, 17.5 dB | 2.1 kHz, 17.5 dB | 1.0 kHz, 17.6 dB |
| Strong | 9.4 kHz, 15.7 dB | 4.8 kHz, 15.6 dB | 2.4 kHz, 15.6 dB | 1.1 kHz, 15.8 dB |
| Medium | 14.0 kHz, 10.7 dB | 7.1 kHz, 10.7 dB | 3.5 kHz, 10.7 dB | 1.7 kHz, 10.7 dB |
| Weak | 18.0 kHz, 8.0 dB | 10.7 kHz, 6.7 dB | 4.5 kHz, 7.9 dB | 2.2 kHz, 8.0 dB |
| Extra weak | - | 19.6 kHz, 1.8 dB | 9.7 kHz, 1.8 dB | 4.6 kHz, 1.8 dB |

Other bit rates have strong and weak only. Listeners do not set anything: the receiver finds the level by itself.

These numbers are for a clean link. **If the signal fades** (moving receiver, reflections, long distance), it needs more: about 7 to 11 dB more on the strong levels, 3 to 7 dB more on the weak ones.

## Listeners with an older version

Tick **Works with KAAL 1.8 and older** on the **Signal** tab. Every version can then play the station, with the old KAVA and only strong and weak to choose from. Stations set up before 1.9 have it ticked: untick it to send the new sound.

## A different bit rate for each service

With two or more services, each has its own **Bit rate** picker under **Services**. They share the channel, so one can go up if another goes down. With two services set to 24, for example, you can run 32 + 16 in the same width.

The app shows how much of the channel is used. If the mix does not fit, it warns you, sends every service at the normal rate and offers **Use a wider signal**.

Both ends need version 1.5.

## Mono

**Mono** sends the service with the old KAVA. At low bit rates with the old KAVA it often sounds clearer than stereo.
