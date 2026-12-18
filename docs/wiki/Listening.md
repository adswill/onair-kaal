# Tutorial: listen to your first station

## 1. Start the radio server

Plug in your RTL-SDR and run:

```
rtl_tcp -a 127.0.0.1
```

The radio can also be on another computer; use that computer's address instead.

## 2. Connect

1. Open the **Listen** tab.
2. Enter the address and port of the server (`127.0.0.1` and `1234` if it runs on this computer) and press **Connect**.
3. Set the frequency. Click the MHz number to type it, or use the digits.

## 3. Wait for the lock

You do not have to choose any signal settings: the receiver works out the width, bit rate and number of services by itself. You do not have to tune exactly either: it finds a station up to about 40 kHz off and moves onto it. While it searches you see the spectrum. When it finds the station, the services appear on the left.

The status line says what the receiver is doing: **Searching...**, **Found signal, syncing...**, then **Locked, buffering...** until the sound starts. If the station was sent by a newer OnAir KAAL that uses something your version cannot play, the status says so instead, for example *This signal needs OnAir KAAL 2.1 or newer (you have 2.0).* Update the app to hear it.

Under the song title, next to the bit rate, you see which version sent the station (*sent with KAAL 2.0*). Wide stations show it at once; narrow and many-station signals send it every 16 superframes (about 40 s). Stations from older versions do not send it, so nothing is shown.

## 4. Listen

Click a service to hear it. **Volume**, **Mute** and **Record** are at the bottom.

## What you see

- **Now playing:** album cover, song title, progress, the next song, and lyrics that follow the music. When the station sends a slideshow, its pictures take turns with the cover; dots under the picture show how many there are, and a click goes to the next one.
- **Station info:** the station's description, schedule, weather, links (with QR codes you can scan with a phone), the distance to the transmitter, and any file the station sends.
- **Signal:** spectrum, radio settings (gain, frequency correction, sample rate) and the constellation. Tight clusters mean a clean signal; a fuzzy cloud means noise.

## Alerts

When a station sends an alert (an emergency, traffic or weather warning, or another announcement), it shows across the top of the screen until the station ends it: red for an emergency, amber for traffic, blue for the others.

## KAAN stereo

The receiver also plays KAAN stereo, an analog signal 38 kHz wide with stereo sound to 15 kHz. You can see its music on the waterfall, every beat as one wave across the whole signal, but other radios do not turn it into music. Tune near it and it plays within a second; there is nothing to choose, and it goes on playing while you tune around it. From 2.5 it shows the station's name, the song and a small picture as they arrive (the name within about 12 seconds, the picture within about a minute), and the hiss between songs and in quiet parts is much lower.

## Things arrive at different speeds

Audio starts within seconds. The service names follow shortly after. Pictures take longer, and a file can take a minute or two.

## Skipping a song

If the station allows it, a **Skip** button shows under the song. It plays the next song from its start; **Back to live** returns to the station. The button needs some time after tuning in, until the next song has arrived.

## Christmas

A station can give a service a Christmas look: lights, snow and warm colours while you listen to it. Choose **On**, **Still** (no movement) or **Off** under **Service themes** in **Settings**.

## Saving a file from a station

Under **Station info**, press **Save** under *File from the station*. It goes into the `downloads` folder inside the [settings folder](Installing#where-your-settings-are). The program never opens it for you.
