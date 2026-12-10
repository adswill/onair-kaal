# OnAir KAAL API

Control the broadcast from your own scripts, for example to show what is playing when the music comes in through an audio cable.

Switch it on in the app: **Transmit** page, **Remote control from a web browser**. The app shows the address and the password. Every request
sends the password in the `X-Key` header. Use it on your own network; the connection is not encrypted.

## Now playing

    curl -H "X-Key: PASSWORD" http://localhost:8073/api/do \
         -d action=nowplaying -d station=0 \
         --data-urlencode "title=New Order - Blue Monday" \
         -d duration=449 -d elapsed=0 \
         --data-urlencode "next=Depeche Mode - Enjoy the Silence" \
         --data-urlencode "next=The Cure - Just Like Heaven"

| Field | Meaning |
|---|---|
| `station` | 0 is the first station |
| `title` | the song playing now; send it empty to clear |
| `duration` | length in seconds (optional) |
| `elapsed` | seconds already played (optional) |
| `next` | an upcoming title; repeat it, up to 8 (optional) |

Listeners see a new title within a few seconds; the list of upcoming songs can take up to a minute to arrive.

## Other commands

Same address, `action=` one of: `start`, `stop`, `next`, `previous`, `name` (with `value=`), `callsign`, `mono` (`value=1` or `0`).

## Names

`action=set` with `key=stationname` changes the name of the whole station; `action=name` (with `station=0`, the first service) changes a service name.
In the API the field `station` is the service number.

    curl -H "X-Key: PASSWORD" http://localhost:8073/api/do -d action=set -d key=stationname --data-urlencode "value=Radio Kris"

## Weather, links, schedule, location

`action=set` with `key=` one of `weather`, `website`, `email`, `social`, `position` (`latitude, longitude`) or `schedule` (lines of `HH:MM name`).

    curl -H "X-Key: PASSWORD" http://localhost:8073/api/do -d action=set -d key=weather --data-urlencode "value=Sunny, 31 C"

## State

    curl -H "X-Key: PASSWORD" http://localhost:8073/api/state

Returns JSON: whether it is on air, the stations with their song lists, and the settings.

## Example: follow a player (macOS Music)

    #!/bin/sh
    last=""
    while sleep 3; do
      t=$(osascript -e 'tell application "Music" to if player state is playing then get artist of current track & " - " & name of current track')
      [ "$t" = "$last" ] && continue
      last="$t"
      curl -s -H "X-Key: PASSWORD" http://localhost:8073/api/do -d action=nowplaying -d station=0 --data-urlencode "title=$t"
    done
