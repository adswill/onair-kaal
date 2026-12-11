# Tutorial: your first broadcast

## 1. Connect to SimTX

1. Open the **Broadcast** tab and find **Radio**.
2. Under *Connection to SimTX*, enter the host and port of your SimTX server and press **Test connection**.
3. Leave **Match to signal** ticked, and set SimTX's *Bandwidth* to the number the app shows.

No SimTX yet? Open **Advanced** and tick **Save to a WAV file instead of sending**.

## 2. Add your audio

1. Find **Services** on the same page.
2. Give the service a name.
3. Press **Add songs...** or **Add folder...** (MP3, WAV, FLAC, Ogg and Opus work). **Import list...** reads a text file with one song file per line.

To send a microphone or another program's sound instead, tick **Live input instead of songs**.

## 3. Name your station

Under **Station**, type a station name. Everything else there is optional: see [Station content](Station-Content).

## 4. Go on air

Press **Start broadcasting** at the bottom. The same button stops it.

You can change names, songs and pictures while on air.

With **Reconnect by itself if the connection drops** ticked, the broadcast retries every few seconds after a lost connection and carries on where it was.

## More than one service

Use the **Services** counter to have up to 8 (up to 5 at 72 or 128 kbit/s, 4 at 192 or 256). Each has its own name, callsign, songs and [bit rate](Choosing-the-Quality). More services make the signal wider.

## A web stream instead of songs

Tick **Web stream instead of songs** on a service and type the address of an Icecast or SHOUTcast stream, or of a sound file on a web server (MP3, Ogg or FLAC; not AAC). On Linux only `http://` addresses work.

## Sending data instead of sound

Tick **Data stream instead of sound** and the service carries your own bytes. Send them to UDP or TCP port 5000 on the broadcasting computer (first service), 5001 for the second, and so on. The listener receives them on port 5100, 5101 and so on.

## Talking over the music

1. Under **Radio**, tick **Microphone** before you start.
2. While on air, hold **Hold to talk**. The music turns down while you speak.

Your voice goes out a few seconds after you speak, so use headphones.

## Making it sound even

**Broadcast sound** (under **Radio**) evens out the volume between loud and quiet songs.
