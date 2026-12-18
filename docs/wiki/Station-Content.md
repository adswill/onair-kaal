# Station content

Everything here is optional. All of it is under **Station** on the **Broadcast** tab unless noted.

## Your name on the waterfall

Type up to 10 characters under **Waterfall text**, and your signal spells them on anyone's waterfall. It starts as **KAAL**; leave it empty for none. Signals narrower than 9 kHz cannot show it. It costs a little range (about 0.4 dB) and no bit rate.

## Album covers

Sent by themselves. The program uses the picture inside the song file (MP3, FLAC, M4A). If there is none, it looks next to the song for an image with the same name, or `cover.jpg` / `folder.jpg`.

## Lyrics

Put a `.lrc` file next to the song with the same name:

```
My Song.mp3
My Song.lrc
```

The file has one line per lyric with its time:

```
[00:12.50]First line of the song
[00:17.00]Second line
```

Listeners see the line being sung, highlighted.

## About the station, and links

Type up to 200 characters under **About the station**. Web addresses become clickable links by themselves: `example.com`, `https://example.com/page` and `[link](<example.com>)` all show as a blue address.

The website, email and social fields appear to listeners with a **QR code** button. Only the text is transmitted; the receiver draws the code.

## Schedule, weather, location

- **Schedule:** one show per line, like `07:00 Morning Show`. Listeners see what is on now.
- **Weather:** any short text.
- **Transmitter position:** `latitude, longitude`. Listeners who enter their own position see the distance and direction.

## Pictures

Press **Add picture...** to send your own pictures, up to 16, for the whole station or for one service. Smaller pictures arrive faster; the app shows how long each takes.

- The **logo** shows small next to the station name.
- Every other picture is a **slide**. Listeners see the slides in turn in the large picture, after the cover of the song that is playing. A service shows its own slides first, then the station's.
- **Each slide shows for** sets how long each one stays, from 4 to 60 seconds. Listeners can also click the picture to go to the next one, or click its left third to go back.

## Sending a file

Under **Send a file**, choose a small document, for example the programme as a PDF.

- 48 KB at most.
- Documents and pictures only: PDF, text, Markdown, CSV, calendar, JPG, PNG, GIF, EPUB.
- It takes a minute or two to arrive.

## A Christmas look

On the **Music** tab, set **Theme** of a service to **Christmas**. Listeners with 2.0 see lights, snow and warm colours while they listen to that service. You can change it while on air.

## Letting listeners skip songs

Tick **Let listeners skip songs** below the songs of a service. The next songs are sent early as a second copy, so the signal gets wider.
