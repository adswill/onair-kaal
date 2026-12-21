# Tutorial: your first broadcast

The **Broadcast** page has four tabs, one job each: **Music** (what each service plays), **Station** (who you are), **Pictures and more**, and **Signal** (how it is sent). Start and Stop are always at the bottom.

## 1. Connect to SimTX

1. Open **Broadcast** and its **Signal** tab (it shows **(!)** until SimTX is connected).
2. Under *Connection to SimTX*, enter the host and port of your SimTX server and press **Test connection**.
3. Leave **Match to signal** ticked, and set SimTX's *Bandwidth* to the number the app shows.

No SimTX yet? On the **Signal** tab open **Advanced** and tick **Save to a WAV file instead of sending**.

## 2. Add your audio

1. Open the **Music** tab.
2. Give the service a name.
3. Press **Add songs...** or **Add folder...** (MP3, WAV, FLAC, Ogg, Opus, M4A and AAC work). **Import list...** reads a text file with one song file per line.

To send a microphone or another program's sound instead, pick **Live input** under **Plays** on its service.

## 3. Name your station

On the **Station** tab, type a station name. Everything else there is optional: see [Station content](Station-Content).

## 4. Go on air

Press **Start broadcasting** at the bottom. The same button stops it.

You can change names, songs and pictures while on air.

With **Reconnect by itself if the connection drops** ticked, the broadcast retries every few seconds after a lost connection and carries on where it was.

## More than one service

Use the **Services** counter on the **Music** tab to have up to 8 (up to 5 at 72 or 128 kbit/s, 4 at 192 or 256). Each has its own name, callsign, songs and [bit rate](Choosing-the-Quality). More services make the signal wider. Each service then gets its own small tab.

With 2 to 5 services at 72 kbit/s on the strong signal, **Share bytes between services** (on by default) makes the signal about 14 % narrower with the same sound: 3 services take 49.1 kHz instead of 57.4 kHz. Every 1.36 s the services share one pool of bytes, so a busy song gets more and a quiet one less. It works when every service plays music in stereo (no data service, no mono, no early copy for skipping). It takes about twice the processor time to make the sound. OnAir KAAL 2.4 and newer receive it.

## A web stream instead of songs

Pick **Web stream** under **Plays** on a service and type the address of an Icecast or SHOUTcast stream, or of a sound file on a web server (MP3, Ogg, FLAC or AAC, also HLS `.m3u8` streams). On Linux, `https://` addresses use the libcurl that comes with nearly every system, and AAC needs the fdk-aac or faad2 library from your distribution (`libfaad2` on Debian and Ubuntu).

## Sending data instead of sound

Pick **Data** under **Plays** and the service carries your own bytes. Send them to UDP or TCP port 5000 on the broadcasting computer (first service), 5001 for the second, and so on. The listener receives them on port 5100, 5101 and so on.

## Alerts

Under Station, Alert sends an emergency, traffic or weather warning, or another announcement, to every listener: it shows on their screen within seconds, in red for an emergency and amber for traffic, until you press End alert. KAAL, KAAL-AM and KAAL-FM (their digital part) and KAAN stereo carry it; listeners need OnAir KAAL 2.5 or newer. The remote control sets it too (`alert` and `alerttext`).

## Talking over the music

1. On the **Signal** tab, tick **Microphone** before you start.
2. While on air, hold **Hold to talk**. The music turns down while you speak.

Your voice goes out a few seconds after you speak, so use headphones.

## Making it sound even

**Broadcast sound** (on the **Signal** tab) evens out the volume between loud and quiet songs.

## Kinds of signal

On the **Signal** tab:

- **KAAL-M**: digital, the best sound, up to 8 services, names, pictures and song guide. This app receives it.
- **KAAL-AM**: AM that any AM radio plays, with sound to 7.3 kHz. Like HD AM, two digital sidebands, one on each side of the carrier, carry the same programme in stereo at 32 kbit/s, with the name, song, pictures and guide, for this app. If they are lost, the app carries on with the AM sound. About 27 kHz wide. Switch off **Digital sidebands** to send plain AM only, about 15 kHz wide. Apps older than 2.5 do not pick up the digital part of this KAAL-AM; any AM radio still plays it.
- **USB**: upper sideband, 45 Hz to 11.75 kHz, for any USB radio. In SDR++, listeners set the bandwidth to 12000 and the volume to half or less. With **Cleanest sound** on, they also set AGC Attack and AGC Decay to 1.
- **KAAL-FM**: an FM stereo station with RDS that any FM radio plays (service 1), with two more digital services (2 and 3) hidden inside the FM signal; only this app plays them. It occupies +-100 kHz like any FM station.
- **KAAN**: analog, 12 kHz wide, mono sound to 5 kHz. Other radios hear only noise; this app turns it back into clean sound, with quiet passages much cleaner than USB. No names or pictures.
- **KAAN stereo**: analog, 37.85 kHz wide, stereo sound to 15 kHz. Every beat shows as a wave across the signal on a waterfall, but other radios do not turn it into music; OnAir KAAL 2.3 and newer play it. The signal follows the sound by about 2 seconds. From 2.5 it also carries the station's name and call sign, the song playing and a small picture (the song's cover, else the station's first picture), in the same width: the name and song arrive within about 12 seconds, the picture within about a minute. OnAir KAAL 2.5 and newer show them.
- **KAAL-HF**: a message (up to 1000 characters) and a file (up to 48 KB) over short wave, again and again, in one voice channel (2.7 kHz). No sound. Four speeds, from *Very weak*, which gets through at -11 dB, to *Fast* for a strong signal. The app shows how long a listener needs.

KAAL-AM, USB, KAAN and KAAN stereo send the first service only.
