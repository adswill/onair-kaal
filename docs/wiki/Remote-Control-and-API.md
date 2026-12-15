# Remote control and API

## From a web browser

Turn on **Remote control** in **Settings**. The app shows an address and a password. Open the address on your phone or another computer to change names and songs, upload files, and start or stop the broadcast.

Use it only on your own network: the connection is not encrypted.

## From scripts: the API

Control a whole KAAL broadcast from a script, another program, a home-automation system or a browser: start and stop it, change songs,
names and station information, send what is playing, upload files, and send your own data over the air.

This guide describes the API of OnAir KAAL 2.0. It has been the same since 1.4; everything that worked then still works. 1.9 adds `protection`, `oldsignal` and `servicebio`, and `nowplaying` and `nowplayingfile` for each service.

- [Turning it on](#turning-it-on)
- [How a request looks](#how-a-request-looks)
- [Answers and errors](#answers-and-errors)
- [Commands](#commands)
- [Station settings: /api/set](#station-settings-apiset)
- [Reading the state: /api/state](#reading-the-state-apistate)
- [Uploading songs and pictures](#uploading-songs-and-pictures)
- [Now playing from a script](#now-playing-from-a-script)
- [Data services: your own data over the air](#data-services-your-own-data-over-the-air)
- [Examples](#examples)
- [The older form: /api/do](#the-older-form-apido)
- [Safety](#safety)

### Turning it on

In the app: **Settings** > **Remote control from a web browser**. The app then shows:

- the **address**, for example `http://192.168.1.20:8073`. The port is 8073 unless you change it (any port from 1024 to 65535);
- the **password**: ten letters and digits, made by the app the first time. You can change it there.

The same address opened in a browser is a remote-control page for phones and other computers. Everything that page does, the API does too.

To use the API on the computer that runs the app, use `http://localhost:8073`.

If the port is taken by another program, the app says so in **Settings** and the API stays off until you pick another port.

### How a request looks

    http://ADDRESS:PORT/api/COMMAND?name=value&name=value

For example:

    curl "http://localhost:8073/api/start?key=PASSWORD"
    curl "http://localhost:8073/api/next?key=PASSWORD&service=2"
    curl -G "http://localhost:8073/api/nowplaying" -d key=PASSWORD --data-urlencode "title=Daft Punk - One More Time"
    # the bio of service 2 (the station's is bio=), changes on air: curl -G "http://localhost:8073/api/set" -d key=PASSWORD -d service=2 --data-urlencode "servicebio=Late-night jazz, every night from 22:00"
    # fixed text for service 2, changes on air: curl -G "http://localhost:8073/api/set" -d key=PASSWORD -d service=2 --data-urlencode "nowplaying=Late show"

The rules:

- **GET or POST.** Both work. With POST, the values may also be sent in the body as a form (`name=value&name=value`, up to 16 KB);
  they are added to the ones in the address.
- **The password** goes in the `X-Key` header or as `key=` in the address or the body. The header is checked first.
- **Text values** must be URL-encoded: a space is `%20` or `+`, `&` is `%26`. `curl -G URL --data-urlencode "name=value"` does it for you.
- **`service=`** picks the service (station channel) a command works on: `service=1` is the first, up to `service=8`. Leave it out to mean
  the first. Commands for the whole station ignore it.
- **Song and picture numbers** start at 1: `song=1` is the first song in the list.
- **On or off** values take `1`, `on`, `true` or `yes`, and `0`, `off`, `false` or `no`.
- **Unknown names are refused**, so a typing mistake shows up as an error instead of doing nothing.
- `http://ADDRESS:PORT/api/help` lists every command. It needs no password.

#### When a command takes effect

An answer of `{"ok":true}` means the command was **accepted**. The app carries it out a moment later (within a fraction of a second,
the next time its window updates). Read [`/api/state`](#reading-the-state-apistate) afterwards to see the result.

Some changes **restart a running broadcast** (it stops and starts again by itself, a few seconds of silence on air): the signal settings, the
SimTX link, the now-playing file, and where a service takes its sound from (songs, web stream or data). They are marked below.
Everything else changes on air without a break.

### Answers and errors

Every command answers with JSON:

| HTTP status | Body | Meaning |
|---|---|---|
| 200 | `{"ok":true}` | Accepted |
| 400 | `{"ok":false,"error":"..."}` | Something in the request was wrong; the error says what |
| 401 | `{"ok":false,"error":"wrong password: send it as the X-Key header or key="}` | Wrong or missing password (the answer comes after half a second, to slow down guessing) |
| 404 | `not found` | No such address |
| 503 | `{"ok":false,"error":"busy, try again"}` | More than 100 commands are waiting; wait a moment |

The error texts are meant to be read by people, for example:

    service must be a number from 1 to 8
    /api/next does not take 'title'
    unknown setting 'colour' (see /api/help)
    song must be a number, 1 is the first
    repeat must be list, one or once
    there is no command 'skip' (see /api/help)

A command with several settings (`/api/set?weather=Sunny&website=...`) is checked whole first: if one value is wrong, nothing is changed.

### Commands

#### Broadcast

| Command | Parameters | What it does |
|---|---|---|
| `/api/start` | none | Starts broadcasting. Does nothing when already on air. |
| `/api/stop` | none | Stops broadcasting. |
| `/api/restart` | none | Stops and starts again; starts when stopped. |

If a start fails (no radio, a file missing, ...), `/api/state` shows why in `message`.

#### Songs

| Command | Parameters | What it does |
|---|---|---|
| `/api/next` | `service` | Skips to the next song (on air only). |
| `/api/previous` | `service` | Goes back a song (on air only). |
| `/api/add` | `service`, `file` | Adds a song from the music folder to the end of the list. `file` is a name as `/api/state` lists it in `folder`, for example `file=Blue Monday.mp3`. Files outside the music folder cannot be added. |
| `/api/remove` | `service`, `song` | Removes song number `song`. |
| `/api/move` | `service`, `song`, `to` | Moves song number `song` one place `up` or `down`. |
| `/api/clear` | `service` | Empties the song list. |

The music folder is the one chosen for remote control in **Settings**. Songs can be WAV, FLAC, MP3, Ogg/Opus, MKA, AIFF, and from 1.8 M4A and AAC.

#### One service

`/api/service` changes one service. Give `service=` and one or more of:

| Name | Value | Meaning |
|---|---|---|
| `name` | text, up to 16 characters | The service's name, as listeners see it |
| `callsign` | text, up to 12 characters | Its callsign |
| `mono` | on / off | Send it in mono |
| `follow` | on / off | The service's name follows the song: the song's file name is shown as the name |
| `shuffle` | on / off | Play the list in random order |
| `repeat` | `list`, `one` or `once` | Repeat the list, repeat one song, or play the list once and stop |

    curl "http://localhost:8073/api/service?key=PASSWORD&service=1&name=Rock&callsign=ROCK1&shuffle=on"

#### Where a service takes its sound from

| Command | Parameters | What it does | Restart |
|---|---|---|---|
| `/api/web` | `service`, `url` | Plays a web radio stream (an Icecast or Shoutcast address) on this service. An empty `url=` goes back to the song list. | yes |
| `/api/data` | `service`, `on`, `port` | `on=1` turns the service into a data service, `on=0` back to sound. `port` sets the local port it reads from (see [Data services](#data-services-your-own-data-over-the-air)). | yes |
| `/api/send` | `service`, `text` | Sends `text` (up to 8192 bytes) over a data service that is on air. | no |

    curl -G "http://localhost:8073/api/web" -d key=PASSWORD -d service=2 --data-urlencode "url=http://stream.example.com:8000/live"

#### Pictures

| Command | Parameters | What it does |
|---|---|---|
| `/api/picture?add=FILE` | `add` | Adds a picture from the music folder (JPEG, PNG, BMP, GIF) to the pictures the station sends. `FILE` is a name from `images` in `/api/state`. |
| `/api/picture?remove=N` | `remove` | Removes picture number `N` (1 is the first, in the order of `pictures` in `/api/state`). |

#### Now playing

`/api/nowplaying` tells listeners what is playing, for sound that comes from outside the app (a mixer, a microphone, an audio cable, another
player). See [Now playing from a script](#now-playing-from-a-script).

| Name | Value | Meaning |
|---|---|---|
| `title` | text, up to 120 characters | What is playing now, for example `Artist - Song`. Required; an empty `title=` clears it. |
| `duration` | seconds, 0 to 65535 | How long it lasts (0 or left out: not known) |
| `elapsed` | seconds, 0 to 65535 | How far into it you are now |
| `next` | text | A song coming up. Repeat it for several, in play order, up to 8. |

### Station settings: /api/set

`/api/set` changes settings of the whole station. Several at once are fine:

    curl -G "http://localhost:8073/api/set" -d key=PASSWORD --data-urlencode "stationname=Radio Nova" --data-urlencode "weather=Sunny, 24 °C"

#### Station information

These change on air, without a restart. Longer text is cut to the limit.

| Name | Value | Limit |
|---|---|---|
| `stationname` | The station's name | 32 characters |
| `website` | Web address | 100 |
| `email` | Email address | 100 |
| `social` | Social media name or address | 100 |
| `weather` | Free text, for example `Sunny, 24 °C` | 200 |
| `position` | Transmitter position as `latitude, longitude`, for example `54.687, 25.280` | 40 |
| `country` | Two letters, for example `LT` | 2 |
| `language` | Two letters, for example `en` | 2 |
| `schedule` | Programme schedule: one show per line, `HH:MM name` (lines separated by `%0A` in an address) | 1500 |
| `bio` | About the station (all of it goes on air, up to 500 characters; a longer text takes longer to arrive, and receivers older than this show the first 255). Always the station's, whatever `service=` says | 500 |
| `servicebio` | About one service (all of it goes on air, up to 500 characters; a longer text takes longer to arrive, and receivers older than this show the first 255). Add `service=2` (1 to 8) for that service; without it, service 1. Empty sends none, and listeners then see no text for that service. Wide signals only (not the narrow single-service ones) | 500 |
| `nowplaying` | A fixed now-playing text, when no song information is sent. Add `service=2` (1 to 8) for that service; without it, service 1 | 64 |
| `titles` | on / off: use the song titles as now-playing text | |
| `guide` | on / off: send the song guide (what is playing and what comes next) | |

#### Signal and broadcast

These **restart** a running broadcast.

| Name | Value | Meaning |
|---|---|---|
| `stations` | 1 to 8 | Number of services on the signal |
| `bitrate` | kbit/s, for example `32` | Sound quality of each service. Only rates the current number of services allows are taken: `rates` in `/api/state` lists them. |
| `profile` | a number from `rates` in `/api/state` | Picks one row of that list exactly (rate and signal kind) |
| `strong` | on / off | `on`: the narrower signal for good reception. `off`: the wider one that copes with weak reception. The bitrate stays. The same as `protection=strong` and `protection=weak`. |
| `protection` | `extra strong`, `strong`, `medium`, `weak` or `extra weak`, or 1 to 5 in that order; `strong rings` or 9 | How strong the signal is where people listen. A weaker one gets through better and is wider. The bitrate stays. `protections` in `/api/state` lists what the current bitrate has; where a level is missing, 1 and 2 send strong, 3 to 5 send weak. |
| `oldsignal` | on / off | `on`: KAAL 1.9 and older can receive the station too, with only strong and weak to choose from. `off`: listeners need a newer version. |
| `level` | 0.05 to 1 | Output level |
| `imprint` | text, up to 10 characters | Text written into the signal so it shows on a waterfall; empty for none |
| `nowplayingfile` | a file name in the music folder | Read the now-playing text from this text file; empty to stop. Also takes `service=N`. |

#### SimTX link

These **restart** a running broadcast.

| Name | Value | Meaning |
|---|---|---|
| `host` | address | Where the SimTX link sends the signal |
| `port` | 1 to 65535 | Its port |
| `linkrate` | samples per second | The link's sample rate (switches `match` off) |
| `match` | on / off | The link rate follows the signal |

Every signal also carries the version of the app that sends it (wide signals in every control block, narrow and many-station signals every 16 superframes as a metadata chunk that older receivers skip). Receivers show it as *sent with KAAL 1.9*, and when they cannot play a signal from a newer version they say *This signal needs OnAir KAAL x.y or newer (you have a.b).* instead of *Locked, buffering...*. There is nothing to set.

### Reading the state: /api/state

`/api/state` answers with everything the remote page shows, as JSON. The app refreshes it twice a second.

```json
{
  "onAir": true,
  "message": "",
  "stations": [
    {
      "name": "Rock", "callsign": "ROCK1",
      "mono": false, "follow": false, "shuffle": true, "repeat": 0,
      "source": "songs", "url": "", "dataPort": 0, "status": "",
      "playing": 2,
      "next": "Next: Daft Punk - One More Time, in 12 s",
      "songs": ["Song One", "Song Two", "Song Three"]
    }
  ],
  "folder": ["Song One.flac", "Song Two.mp3", "Song Three.wav"],
  "images": ["cover.jpg", "logo.png"],
  "pictures": ["cover.jpg"],
  "rates": [[16, "24 kbit/s x 1 service - 7.4 kHz - 17 dB SNR - old KAVA"], [18, "16 kbit/s x 1 service - 4.8 kHz - 16 dB SNR - new KAVA"]],
  "protections": [[1, "Extra strong: 4.3 kHz, 18 dB SNR"], [2, "Strong: 4.8 kHz, 16 dB SNR"], [3, "Medium: 7.1 kHz, 11 dB SNR"]],
  "values": {
    "stations": "1", "profile": "17", "strong": "1", "protection": "2", "oldsignal": "0", "level": "0.80", "guide": "1", "imprint": "",
    "titles": "1", "stationname": "Radio Nova", "website": "", "email": "", "social": "", "weather": "Sunny",
    "position": "", "schedule": "", "nowplaying": "", "bio": "", "servicebio": "", "country": "", "language": "",
    "nowplayingfile": "", "host": "127.0.0.1", "port": "1234", "match": "1", "linkrate": "250000"
  }
}
```

Each entry of `rates` is the number for `profile` and the text of the list. The text ends with the sound that is sent at that bit rate: `new KAVA` (4, 8, 16 and 32 kbit/s in the new signal, always stereo, heard about 2 seconds later than the old one) or `old KAVA`. A service set to mono always has the old sound.

(The numbers in `rates` above are made up; read them from your own app.)

| Field | Meaning |
|---|---|
| `onAir` | `true` while broadcasting, or while a restart is under way |
| `message` | Why the last start did not work, when stopped; otherwise empty |
| `stations` | One entry per service, in order (`service=1` is the first) |
| `stations[].repeat` | `0` repeat the list, `1` repeat one song, `2` play once |
| `stations[].source` | `songs`, `web` or `data` |
| `stations[].url` | The web stream's address |
| `stations[].dataPort` | For a data service, the local port it reads from; else `0` |
| `stations[].status` | On air: a web stream's state, or how many bytes a data service has sent |
| `stations[].playing` | The song playing now, **counted from 0** (`0` is the first song; `-1` when stopped). Add 1 for `song=` |
| `stations[].songs` | The song list, without file extensions |
| `folder` | Songs in the music folder, as `/api/add?file=` takes them |
| `images` | Pictures in the music folder, as `/api/picture?add=` takes them |
| `pictures` | The pictures the station sends now, in order |
| `rates` | The bitrates possible for the current number of services and signal kind: `[profile, text]` pairs, for `/api/set?profile=` |
| `protections` | What the current bitrate can be sent as: `[number, text]` pairs, for `/api/set?protection=` |
| `values` | The current value of every `/api/set` setting, as text |

### Uploading songs and pictures

Send the file as the body of a POST to `/api/upload`, its name in the address and the password in the `X-Key` header (here only the
header is accepted):

    curl -H "X-Key: PASSWORD" --data-binary @"Blue Monday.flac" "http://localhost:8073/api/upload?name=Blue%20Monday.flac"

- The file lands in the music folder. Choose one in **Settings** first; without it the answer is `409`.
- Allowed: WAV, FLAC, MP3, Ogg, Opus, MKA, AIFF, M4A, AAC (1.8), and JPEG, PNG, BMP, GIF pictures. Up to 500 MB.
- An existing file is never overwritten: a second `song.mp3` becomes `song (2).mp3`.
- The answer is `ok` (200), or a sentence saying what was wrong (400, 409, 413, 500). An interrupted upload leaves nothing behind.
- Uploading does not add the song to a list. Follow it with `/api/add?file=...` or `/api/picture?add=...`.

### Now playing from a script

When the sound comes from outside the app, the app cannot know the songs. `/api/nowplaying` tells it, and receivers then show the title,
a progress bar when you give `duration` and `elapsed`, and the songs coming up in the song guide when you give `next`.

    curl -G "http://localhost:8073/api/nowplaying" -d key=PASSWORD -d service=1 \
         --data-urlencode "title=Massive Attack - Teardrop" -d duration=330 -d elapsed=0 \
         --data-urlencode "next=Portishead - Roads" --data-urlencode "next=Air - La Femme d'Argent"

- Send it again when the song changes. Sending the same title again only updates the time; a new title counts as a new song.
- `elapsed` lets you send it late: the app counts from `now - elapsed`.
- `title=` empty clears it: the service goes back to its own song list, or to no song information.
- It is kept per service and lasts until the app is closed.

### Data services: your own data over the air

Any service can carry data instead of sound: text, sensor readings, files, messages. The receiving OnAir KAAL app hands whatever arrives
to programs on its own computer.

**Turning it on.** In the app, or with `/api/data?service=2&on=1`. This restarts the broadcast.

**Sending.** While on air, service N reads from `127.0.0.1`, port **5000 + N - 1** (service 1: 5000, service 2: 5001, ...), or the port
you gave with `port=`. Only programs on the same computer can send to it.

- **UDP:** each datagram is one message, up to 8192 bytes.
- **TCP:** up to 4 connections at once; what arrives is sent as messages of up to 1024 bytes in the order it came. When the signal is
  full, the app stops reading until there is room, so TCP never loses data on the sending side.
- Or from the API: `/api/send?service=2&text=hello` (one message, up to 8192 bytes).

**Receiving.** The receiving app sends every complete message of service N to `127.0.0.1`, port **5100 + N - 1** (service 1: 5100,
service 2: 5101, ...): as a UDP datagram to that port, and to every program connected to it over TCP (up to 8). The port opens when the
first data of that service arrives; the Receive page shows it.

- Messages arrive whole and in order, or not at all: a message damaged on the way is dropped, not repeated.
- How much fits depends on the service's bitrate: a 32 kbit/s service carries about 4 KB a second.

    # sender (on the transmitting computer)
    echo "temperature 21.5" | nc -u -w1 127.0.0.1 5001

    # receiver (on the receiving computer)
    nc 127.0.0.1 5101

### Examples

#### Python: start, set information, follow the state

```python
import json, urllib.parse, urllib.request

BASE, KEY = "http://localhost:8073", "PASSWORD"

def api(command, **values):
    q = urllib.parse.urlencode(values, doseq=True)   # doseq: next=[...] becomes next=...&next=...
    req = urllib.request.Request(f"{BASE}/api/{command}?{q}", headers={"X-Key": KEY})
    with urllib.request.urlopen(req) as r:
        return json.load(r)

api("set", stationname="Radio Nova", weather="Sunny", guide="on")
api("start")
state = api("state")
for n, s in enumerate(state["stations"], 1):
    now = s["songs"][s["playing"]] if 0 <= s["playing"] < len(s["songs"]) else "-"
    print(f"service {n}: {s['name']}, playing {now}")
api("nowplaying", service=1, title="Artist - Song", duration=200, next=["Next One", "And Then"])
```

An error comes back as an HTTP error; its body holds `{"ok":false,"error":"..."}`.

#### Follow a player (macOS Music)

    #!/bin/sh
    last=""
    while sleep 3; do
      t=$(osascript -e 'tell application "Music" to if player state is playing then get artist of current track & " - " & name of current track')
      [ "$t" = "$last" ] && continue
      last="$t"
      curl -s -G "http://localhost:8073/api/nowplaying" -d key=PASSWORD --data-urlencode "title=$t"
    done

#### Weather every 10 minutes (Linux, cron)

    */10 * * * * curl -s -G "http://localhost:8073/api/set" -d key=PASSWORD --data-urlencode "weather=$(curl -s 'wttr.in/Vilnius?format=%C,+%t')"

#### Upload a song and play it next

    curl -H "X-Key: PASSWORD" --data-binary @new.mp3 "http://localhost:8073/api/upload?name=new.mp3"
    curl "http://localhost:8073/api/add?key=PASSWORD&service=1&file=new.mp3"

### The older form: /api/do

Before 1.4 the API was `POST /api/do` with the password in the `X-Key` header and a form body:

    curl -H "X-Key: PASSWORD" -d "action=next&station=0" http://localhost:8073/api/do

`action` is one of `start stop next previous name callsign mono follow shuffle repeat add remove up down set picadd picremove nowplaying`,
`station` counts from **0**, `value` carries the value, `song` counts from 0, and `set` takes `key=NAME&value=VALUE`. It still works, so
older scripts need no change. It answers `ok` or `unknown command` as plain text. New scripts should use the commands above.

### Safety

- The API listens on every network card of the computer, so anyone on the same network who has the password can control the broadcast.
- The connection is **not encrypted**: the password and everything else cross the network as plain text. Use it only on a network you
  trust, or reach it through a VPN or an SSH tunnel (`ssh -L 8073:localhost:8073 user@broadcast-computer`).
- Do not forward the port to the internet.
- Data services only accept and deliver data on `127.0.0.1`, never from the network.
