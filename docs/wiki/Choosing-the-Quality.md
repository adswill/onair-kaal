# Choosing the quality

## Bit rate

Higher sounds better and needs a wider signal.

| Bit rate | Sound | Good for | Stereo |
|---|---|---|---|
| 256, 192 kbit/s | old KAVA | high quality, very wide (up to four services) | yes |
| 128, 72 kbit/s | new KAVA | the best quality (up to five services) | yes |
| 32 kbit/s | new KAVA | good music | yes |
| 24 kbit/s | old KAVA | good music | yes |
| 16 kbit/s | new KAVA | music in a narrow signal | yes |
| 8 kbit/s | new KAVA | music, some loss of detail | yes |
| 4 kbit/s | new KAVA | rough music, very narrow | yes |
| 2, 1 kbit/s | old KAVA | speech only, very narrow | no |

It is heard about 2 seconds later than the old one. The list in the app says *new KAVA* or *old KAVA* on every line.

Pick it on the **Signal** tab of **Broadcast**. The list shows how wide each choice is.

## How strong the signal is

A weaker level gets through better and makes the signal wider. One service needs:

| Level | 32 kbit/s | 16 kbit/s | 8 kbit/s | 4 kbit/s |
|---|---|---|---|---|
| Extra strong | 8.2 kHz, 17.4 dB | 4.2 kHz, 17.4 dB | 2.1 kHz, 17.4 dB | 1.0 kHz, 17.5 dB |
| Strong | 9.1 kHz, 15.6 dB | 4.6 kHz, 15.5 dB | 2.3 kHz, 15.5 dB | 1.1 kHz, 15.7 dB |
| Medium | 13.6 kHz, 10.6 dB | 6.9 kHz, 10.5 dB | 3.4 kHz, 10.6 dB | 1.6 kHz, 10.6 dB |
| Weak | 17.4 kHz, 7.9 dB | 10.3 kHz, 6.5 dB | 4.4 kHz, 7.8 dB | 2.1 kHz, 7.9 dB |
| Extra weak | - | 19.0 kHz, 1.7 dB | 9.4 kHz, 1.7 dB | 4.4 kHz, 1.7 dB |

Other bit rates have strong and weak only. Listeners do not set anything: the receiver finds the level by itself.

These numbers are for a clean link. **If the signal fades** (moving receiver, reflections, long distance), it needs more: about 7 to 11 dB more on the strong levels, 3 to 7 dB more on the weak ones.

## Backup sound

On the **Signal** tab, **Backup sound** sends the music spread over several seconds, together with a simpler copy. When the signal fades, listeners hear the simpler copy instead of silence. It works with one service, at 16 kbit/s strong, medium and weak and at 32 kbit/s strong. The signal gets 15 to 35 % wider and is heard about 7 seconds later. It does not work together with **Let listeners skip songs**.

## Listeners with an older version

KAAL 2.0 sends a new signal. 1.9 and older cannot play it, and 2.0 cannot play the new signal of 1.9. To reach everyone, tick **Works with KAAL 1.9 and older** on the **Signal** tab. Every version from 1.5 can then play the station, with the old KAVA and only strong and weak to choose from. Untick it to send the new sound.

## A different bit rate for each service

With two or more services, each has its own **Bit rate** picker under **Services**. They share the channel, so one can go up if another goes down. With two services set to 24, for example, you can run 32 + 16 in the same width.

The app shows how much of the channel is used. If the mix does not fit, it warns you, sends every service at the normal rate and offers **Use a wider signal**.

Both ends need version 1.5.

## Mono

**Mono** sends the service with the old KAVA. At low bit rates with the old KAVA it often sounds clearer than stereo.
