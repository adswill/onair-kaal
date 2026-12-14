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

The status line says what the receiver is doing: **Searching...**, **Found signal, syncing...**, then **Locked, buffering...** until the sound starts. If the station was sent by a newer OnAir KAAL that uses something your version cannot play, the status says so instead, for example *This signal needs OnAir KAAL 2.0 or newer (you have 1.9).* Update the app to hear it.

Under the song title, next to the bit rate, you see which version sent the station (*sent with KAAL 1.9*). Wide stations show it at once; narrow and many-station signals send it every 16 superframes (about 40 s). Stations from older versions do not send it, so nothing is shown.

## 4. Listen

Click a service to hear it. **Volume**, **Mute** and **Record** are at the bottom.

## What you see

- **Now playing:** album cover, song title, progress, the next song, and lyrics that follow the music.
- **Station info:** the station's description, schedule, weather, links (with QR codes you can scan with a phone), the distance to the transmitter, and any file the station sends.
- **Signal:** spectrum, radio settings (gain, frequency correction, sample rate) and the constellation. Tight clusters mean a clean signal; a fuzzy cloud means noise.

## Things arrive at different speeds

Audio starts within seconds. The service names follow shortly after. Pictures take longer, and a file can take a minute or two.

## Saving a file from a station

Under **Station info**, press **Save** under *File from the station*. It goes into the `downloads` folder inside the [settings folder](Installing#where-your-settings-are). The program never opens it for you.
