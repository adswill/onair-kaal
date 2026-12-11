# Remote control and API

## From a web browser

Turn on **Remote control** in **Settings**. The app shows an address and a password. Open the address on your phone or another computer to change names and songs, upload files, and start or stop the broadcast.

Use it only on your own network: the connection is not encrypted.

## From scripts

Control the whole broadcast from a script or another program. This is the API from version 1.4 on.

## Quick start

    curl "http://localhost:8073/api/start?key=PASSWORD"
    curl "http://localhost:8073/api/set?key=PASSWORD&weather=Sunny"
    curl "http://localhost:8073/api/state?key=PASSWORD"

- The password goes in the address (`key=`) or in the `X-Key` header.
- `service=1` is the first service. Leave it out to mean the first.
- The answer is `{"ok":true}`, or `{"ok":false,"error":"..."}` saying what was wrong.
- GET and POST both work. For text with spaces or symbols, let curl encode it: `curl -G URL --data-urlencode "title=Blue Monday"`.
- `http://localhost:8073/api/help` lists every command.

## Commands

| Address | What it does |
|---|---|
| `/api/state` | Everything as JSON: on air, services, songs, settings, files in the music folder |
| `/api/start`, `/api/stop`, `/api/restart` | The broadcast |
| `/api/next`, `/api/previous` | Change song (`service=`) |
| `/api/nowplaying?title=...` | Show what is playing; also `duration=`, `elapsed=` (seconds) and `next=` (repeat it, up to 8) |
| `/api/set?name=value&...` | Settings of the whole station, see below |
| `/api/service?service=1&name=Rock` | One service: `name`, `callsign`, `mono`, `follow`, `shuffle`, `repeat` (`list`, `one`, `once`) |
| `/api/web?service=1&url=...` | Take the sound from a web stream; empty `url=` goes back to songs |
| `/api/data?service=2&on=1&port=5001` | Make a service a data stream; `on=0` turns it back |
| `/api/send?service=2&text=...` | Send text over a data service that is on air |
| `/api/add?file=song.mp3` | Add a song from the music folder |
| `/api/remove?song=3` | Remove the third song |
| `/api/move?song=3&to=up` | Move a song `up` or `down` |
| `/api/clear` | Empty the song list |
| `/api/picture?add=cover.jpg` | Add a picture from the music folder; `remove=1` removes the first |

## Settings for /api/set

| Name | Meaning |
|---|---|
| `stationname`, `website`, `email`, `social`, `weather`, `bio` | Station information |
| `position` | `latitude, longitude` |
| `country`, `language` | Two letters |
| `schedule` | Lines of `HH:MM name` |
| `nowplaying` | Fixed now-playing text |
| `nowplayingfile` | Name of a text file in the music folder to read it from |
| `guide`, `titles` | `on` / `off`: send the song guide; use song titles as now-playing text |
| `stations` | Number of services |
| `bitrate` | kbit/s per service, for example `32` |
| `strong` | `on` for the narrower signal, `off` for the one that copes with weak reception |
| `level` | Output level, 0.05 to 1 |
| `imprint` | Text shown on the waterfall, up to 10 characters; empty for none |
| `host`, `port`, `linkrate`, `match` | The SimTX link |

Changing the signal, the link or where a service gets its sound restarts a running broadcast.

## Example: follow a player (macOS Music)

    #!/bin/sh
    last=""
    while sleep 3; do
      t=$(osascript -e 'tell application "Music" to if player state is playing then get artist of current track & " - " & name of current track')
      [ "$t" = "$last" ] && continue
      last="$t"
      curl -s -G "http://localhost:8073/api/nowplaying" -d key=PASSWORD --data-urlencode "title=$t"
    done

## The older form

`POST /api/do` with `action=` and the password in `X-Key` still works, so existing scripts need no change.
