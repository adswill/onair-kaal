# OnAir KAAL API (version 2.4)

Control the whole of OnAir KAAL from a script, another program, a home-automation system or a browser: the broadcast, its services, songs,
pictures and data, the receiver, and the program itself. Every command answers when it is done and says what happened, or why it did not.

This guide describes the API of OnAir KAAL 2.4. Everything that worked since 1.4 still works.

New in 2.5: `amsidebands`, `alert` and `alerttext` in `/api/set`, and `alert` and `alertText` in `/api/listen`. New in 2.4: `sharepool` and `slideseconds` in `/api/set`, and `slide` for each picture in `/api/listen`. New in 2.3: `usbclean` in `/api/set`, and `soundGaps` in `/api/listen`. New in 2.2:

- answers that confirm: `/api/start` answers once the signal goes out, or with the reason why not; every change is answered with the new values;
- the whole receiver (`/api/listen`), live inputs, the microphone, pictures, Spotify, the SimTX test, updates and the program's own settings;
- `/api/settings`, `/api/songs` and `/api/devices` to read, and much more in `/api/state`;
- `/api/play`, adding a whole folder or at a chosen place, moving a song or picture to a number;
- JSON as the body of a POST.

- [Quick start](#quick-start)
- [Turning it on](#turning-it-on)
- [How a request looks](#how-a-request-looks)
- [Answers and errors](#answers-and-errors)
- [Commands](#commands)
- [Station settings: /api/set](#station-settings-apiset)
- [Listening: /api/listen](#listening-apilisten)
- [The program: /api/app](#the-program-apiapp)
- [Every setting with its value: /api/settings](#every-setting-with-its-value-apisettings)
- [Reading the state: /api/state](#reading-the-state-apistate)
- [Uploading songs and pictures](#uploading-songs-and-pictures)
- [Now playing from a script](#now-playing-from-a-script)
- [Data services: your own data over the air](#data-services-your-own-data-over-the-air)
- [Examples](#examples)
- [The older form: /api/do](#the-older-form-apido)
- [When it does not work](#when-it-does-not-work)
- [Safety](#safety)

## Quick start

1. In the app, open **Settings** and turn on **Remote control from a web browser**. Copy the password it shows.
2. Choose a music folder there too, if you want to add songs or pictures over the API.
3. In a terminal on the same computer, ask for the state (put your password in place of `PASSWORD`):

       curl "http://localhost:8073/api/state?key=PASSWORD"

4. Put every song of the folder on service 1, name the station, and start:

       curl "http://localhost:8073/api/add?key=PASSWORD&service=1&all=1"
       {"ok": true, "done": "Added 4 songs to service 1", "songs": 4}

       curl "http://localhost:8073/api/set?key=PASSWORD&stationname=Radio+Nova&weather=Sunny"
       {"ok": true, "done": "Set stationname, weather", "values": {"stationname": "Radio Nova", "weather": "Sunny"}}

       curl "http://localhost:8073/api/start?key=PASSWORD"
       {"ok": true, "done": "On air", "state": "on"}

5. Jump to song 3, then stop:

       curl "http://localhost:8073/api/play?key=PASSWORD&service=1&song=3"
       {"ok": true, "done": "Next on service 1: Delta", "service": 1, "song": {"number": 3, "title": "Delta"}, "inSeconds": 13.2}

       curl "http://localhost:8073/api/stop?key=PASSWORD"
       {"ok": true, "done": "Stopped", "state": "off"}

### I want to...

| | Command |
|---|---|
| see everything at a glance | `/api/state` |
| start, stop, start again | `/api/start`, `/api/stop`, `/api/restart` |
| change the station's name, website, weather, schedule | `/api/set` |
| change the bit rate, protection or number of services | `/api/set` |
| change one service: name, shuffle, repeat, web stream | `/api/service` |
| skip, go back, play a certain song | `/api/next`, `/api/previous`, `/api/play` |
| add, remove or order songs | `/api/add`, `/api/remove`, `/api/move`, `/api/clear` |
| put a file into the music folder | `/api/upload` |
| say what is playing, from another player | `/api/nowplaying` |
| broadcast a live input, or talk over the music | `/api/live`, `/api/talk` |
| send pictures | `/api/picture` |
| send my own data | `/api/data`, `/api/send` |
| receive a station | `/api/listen/start`, `/api/listen` |
| look up what a setting takes | `/api/settings`, `/api/help` |

## Turning it on

In the app: **Settings** > **Remote control from a web browser**. The app then shows:

- the **address**, for example `http://192.168.1.20:8073`. The port is 8073 unless you change it (any port from 1024 to 65535);
- the **password**: ten letters and digits, made by the app the first time. You can change it there.

The same address opened in a browser is a remote-control page for phones and other computers. Everything that page does, the API does too.

To use the API on the computer that runs the app, use `http://localhost:8073`.

If the port is taken by another program, the app says so in **Settings** and the API stays off until you pick another port.

## How a request looks

    http://ADDRESS:PORT/api/COMMAND?name=value&name=value

For example:

    curl "http://localhost:8073/api/start?key=PASSWORD"
    curl "http://localhost:8073/api/next?key=PASSWORD&service=2"
    curl -G "http://localhost:8073/api/nowplaying" -d key=PASSWORD --data-urlencode "title=Daft Punk - One More Time"

    # the bio of service 2 (the station's own is bio=)
    curl -G "http://localhost:8073/api/set" -d key=PASSWORD -d service=2 --data-urlencode "servicebio=Late-night jazz, every night from 22:00"

    # a fixed now-playing text for service 2
    curl -G "http://localhost:8073/api/set" -d key=PASSWORD -d service=2 --data-urlencode "nowplaying=Late show"

The rules:

- **GET or POST.** Both work. With POST, the values may also be sent in the body, up to 64 KB, as a form (`name=value&name=value`) or as a
  JSON object with `Content-Type: application/json` (`{"service":1,"name":"Rock","shuffle":true}`; a list repeats the name). They are added to the ones in the address.
- **The password** goes in the `X-Key` header or as `key=` in the address or the body. The header is checked first.
- **Text values** must be URL-encoded: a space is `%20` or `+`, `&` is `%26`. `curl -G URL --data-urlencode "name=value"` does it for you.
- **`service=`** picks the service (station channel) a command works on: `service=1` is the first, up to `service=8`. Leave it out to mean
  the first. Commands for the whole station ignore it.
- **Song and picture numbers** start at 1: `song=1` is the first song in the list.
- **On or off** values take `1`, `on`, `true` or `yes`, and `0`, `off`, `false` or `no`.
- **Unknown names are refused**, so a typing mistake shows up as an error instead of doing nothing.
- **Several callers at once** are fine: one that waits for a start, or uploads a file, holds up nobody else.
- `http://ADDRESS:PORT/api/help` lists every command and every setting. It needs no password.

### When a command takes effect

The answer comes **when the command is done**, usually within a hundredth of a second. A `/api/state` read right after it shows the change.

Starting and stopping take longer, so those commands wait: `/api/start`, `/api/restart`, `/api/stop`, `/api/testlink`, `/api/listen/start` and
`/api/listen/stop` answer once the signal goes out, the broadcast has ended, or the server was reached. They wait up to 15 seconds; `wait=` changes
that (0 to 60). When the time is up and it is still under way, the answer is `202` and `"state"` says how far it is.

Some changes **restart a running broadcast** (it stops and starts again by itself, a moment of silence on air): the signal settings, the
SimTX link, the now-playing file, and where a service takes its sound from. They are marked below. Their answer has `"restart":true` and comes
at once; add `wait=20` to get it when the broadcast is back on air. Everything else changes on air without a break.

## Answers and errors

Every command answers with JSON. When it worked:

```json
{"ok": true, "done": "Set bitrate. The broadcast starts again with it", "values": {"bitrate": "32"}, "restart": true}
```

| Field | Meaning |
|---|---|
| `ok` | `true`: it is done |
| `done` | What was done, to read |
| `values` | After a change: the settings as they are now. On and off are `1` and `0`. A text that was too long is here as it was cut |
| `restart` | `true` when the broadcast starts again because of it |
| `state` | After a start or stop: `on`, `off`, `starting`, `stopping`, `restarting` or `reconnecting` |

Some commands add their own, such as `song` and `inSeconds` for `/api/next`.

When it did not work, nothing was changed:

```json
{"ok": false, "error": "Not on air: no song is playing.", "code": "not_on_air"}
```

`error` is for people, `code` for programs:

| HTTP status | `code` | Meaning |
|---|---|---|
| 400 | `bad_request` | Something in the request was wrong; the error says what |
| 401 | `wrong_password` | Wrong or missing password (the answer comes after half a second, to slow down guessing) |
| 404 | `not_found` | No such song, picture, file or service |
| 409 | `not_possible` | It cannot be done now, or not with this signal |
| 409 | `not_on_air` | It needs a running broadcast |
| 409 | `start_failed` | The broadcast did not start, or ended before it was on air |
| 409 | `not_reached` | SimTX or the radio's server does not answer |
| 409 | `not_connected` | It needs a connected receiver |
| 409 | `no_folder` | No music folder is chosen in **Settings** |
| 413 | `too_large` | The request is larger than 64 KB, or the file larger than 500 MB |
| 500 | `upload_failed`, `not_saved` | The file could not be written |
| 503 | `busy`, `closing` | Too many requests at once, or the program is closing |
| 504 | `no_answer` | The program's window did not react, for example because a file window is open on that computer |

A request with several settings (`/api/set?weather=Sunny&website=...`) is done whole or not at all: if one value is wrong, nothing is changed.

## Commands

### Broadcast

| Command | Parameters | What it does |
|---|---|---|
| `/api/start` | `wait` | Starts broadcasting and answers when the signal goes out, or why it does not. When already on air it says so. |
| `/api/stop` | `wait` | Stops broadcasting. |
| `/api/restart` | `wait` | Stops and starts again; starts when stopped. |
| `/api/testlink` | `wait` | Checks that SimTX can be reached, while not on air. |
| `/api/widen` | none | Picks the narrowest signal that holds the bit rates the services ask for (restarts). |
| `/api/kams/send` | `text`, `speed` | KAMS (kind `kams`, from 2.7): queue a text message, up to 400 bytes. `speed` (`ultra`, `balanced`, `fast`) must match the running speed; change it with `/api/set?kamsprofile=`. |
| `/api/kams/messages` | none | KAMS: the messages the receiver has heard (mode `kams`): `call`, `text`, `speed`, `snr`, `offset`, `heard`. |
| `/api/talk` | `on`, `for` | `on=1` lets the microphone be heard over the music until `on=0`, or for `for=` seconds. Needs `/api/set?microphone=on` first. With `kind=kaallite` it is the push-to-talk button: the voice goes out in one SSB channel (from 2.7). With `kind=kaanvoice` and `voicemic=on` it is Hold to talk for KAAN-Voice (from 2.8). |

### Songs

| Command | Parameters | What it does |
|---|---|---|
| `/api/songs` | `service` | The list: `number`, `title`, `file`, whether the file is `found`, and which one is `playing` and `next`. |
| `/api/next` | `service` | Skips to the next song (on air only). |
| `/api/previous` | `service` | Goes back a song (on air only). |
| `/api/play` | `service`, `song` | Goes on with song number `song` (on air only). |
| `/api/add` | `service`, `file`, `all`, `at` | Adds a song from the music folder. `file` is a name as `/api/state` lists it in `folder`, for example `file=Blue Monday.mp3`, and may repeat; `all=1` adds every song of the folder. `at=2` puts it in as number 2, else it goes to the end. Files outside the music folder cannot be added. |
| `/api/remove` | `service`, `song` | Removes song number `song`. |
| `/api/move` | `service`, `song`, `to` | Moves song number `song` one place `up` or `down`, or to a number (`to=1`). |
| `/api/clear` | `service` | Empties the song list. |

The signal is made some seconds ahead, so a skip is heard a little later. The answers of `next`, `previous` and `play` say what comes and when:
`{"ok":true,"done":"Next on service 1: Blue Monday","service":1,"song":{"number":3,"title":"Blue Monday"},"inSeconds":6.2}`.

The music folder is the one chosen for remote control in **Settings**. Songs can be WAV, FLAC, MP3, Ogg/Opus, MKA, AIFF, and from 1.8 M4A and AAC.

### One service

`/api/service` changes one service. Give `service=` and one or more of:

| Name | Value | Meaning |
|---|---|---|
| `name` | text, up to 16 characters | The service's name, as listeners see it |
| `callsign` | text, up to 12 characters | Its callsign |
| `mono` | on / off | Send it in mono |
| `follow` | on / off | The service's name follows the song: the song's file name is shown as the name |
| `shuffle` | on / off | Play the list in random order |
| `repeat` | `list`, `one` or `once` | Repeat the list, repeat one song, or play the list once and stop |
| `bio` | text, up to 500 characters | About this service (the same as `servicebio` of `/api/set`) |
| `nowplaying` | text, up to 64 characters | A fixed now-playing text |
| `theme` | `none` or `christmas` | The look listeners see |
| `bitrate` | 256 192 128 72 32 24 16 8 4 2 1, or `0` | Its own bit rate in kbit/s; 0 is the station's. Signals with several services only. Restarts |
| `skip` | `off`, `same`, or 4 8 16 32 72 128 | Let listeners skip songs: the next song goes out early as well, in the same quality or at that bit rate. Restarts |
| `source` | `songs`, `live`, `web` or `data` | Where its sound comes from. Restarts |
| `url` | web address | The web stream for `source=web`. Restarts |
| `dataport` | port, or `0` | The port a data service reads from; 0 is the usual one. Restarts |
| `nowplayingfile` | a file name in the music folder | Read the now-playing text from this text file; empty to stop. Restarts |

    curl "http://localhost:8073/api/service?key=PASSWORD&service=1&name=Rock&callsign=ROCK1&shuffle=on"

### Where a service takes its sound from

| Command | Parameters | What it does | Restart |
|---|---|---|---|
| `/api/web` | `service`, `url` | Plays a web radio stream (an Icecast or Shoutcast address) on this service. An empty `url=` goes back to the song list. | yes |
| `/api/live` | `service`, `on`, and the settings below | `on=1` takes the sound from a live input, `on=0` goes back to songs. | `on` only |
| `/api/devices` | none | Lists the sound inputs of the computer: `id` and `name`. | no |
| `/api/data` | `service`, `on`, `port` | `on=1` turns the service into a data service, `on=0` back to sound. `port` sets the local port it reads from (see [Data services](#data-services-your-own-data-over-the-air)). | yes |
| `/api/send` | `service`, `text` | Sends `text` (up to 8192 bytes) over a data service that is on air. | no |

    curl -G "http://localhost:8073/api/web" -d key=PASSWORD -d service=2 --data-urlencode "url=http://stream.example.com:8000/live"
    curl "http://localhost:8073/api/live?key=PASSWORD&service=1&on=1&gain=3"

Settings of a live input, with `/api/live`:

| Name | Value | Meaning |
|---|---|---|
| `device` | an `id` or `name` from `/api/devices`, or empty | The input; empty is the computer's default one |
| `gain` | -20 to 20 | Gain in dB |
| `stereo` | on / off | Stereo |
| `monitor` | on / off | Hear the input on this computer |
| `gate`, `gatelevel` | on / off, -80 to -10 | A noise gate, and its threshold in dBFS |

### Pictures

| Command | Parameters | What it does |
|---|---|---|
| `/api/picture?add=FILE` | `add`, `for`, `logo` | Adds a picture from the music folder (JPEG, PNG, BMP, GIF) to the pictures the station sends. `FILE` is a name from `images` in `/api/state`. `for=2` shows it for service 2 only, `logo=1` makes it the logo. |
| `/api/picture?remove=N` | `remove` | Removes picture number `N` (1 is the first, in the order of `pictures` in `/api/state`). |
| `/api/picture?picture=N` | `to`, `for`, `logo` | Changes picture number `N`: `to=up`, `to=down` or `to=1` moves it, `for=2` or `for=station` says who it is for, `logo=on` or `off` makes it the logo or not. |

### Spotify

`/api/spotify?connect=1` opens Spotify's page in the browser **of the computer that runs the app**; agree there. `spotify` in `/api/state` says
when it is connected. Then `/api/set?songinfo=spotify` takes the song information of service 1 from it. It needs the client ID of your own
Spotify app (`/api/set?spotifyclientid=...`). `connect=0` disconnects.

### Now playing

`/api/nowplaying` tells listeners what is playing, for sound that comes from outside the app (a mixer, a microphone, an audio cable, another
player). See [Now playing from a script](#now-playing-from-a-script).

| Name | Value | Meaning |
|---|---|---|
| `title` | text, up to 120 characters | What is playing now, for example `Artist - Song`. Required; an empty `title=` clears it. |
| `duration` | seconds, 0 to 65535 | How long it lasts (0 or left out: not known) |
| `elapsed` | seconds, 0 to 65535 | How far into it you are now |
| `next` | text | A song coming up. Repeat it for several, in play order, up to 8. |

## Station settings: /api/set

`/api/set` changes settings of the whole station. Several at once are fine:

    curl -G "http://localhost:8073/api/set" -d key=PASSWORD --data-urlencode "stationname=Radio Nova" --data-urlencode "weather=Sunny, 24 °C"

### Station information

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
| `sendfile` | A document or picture in the music folder that listeners can save (48 KB at most); empty for none | |
| `message` | KAAL-HF: the message to send | 1000 |
| `message` | KAAL-HF: the message to send; KAAL-Lite: the text that goes with the voice (200 bytes) | 1000 |
| `litespeed` | `far`, `clear` or `hf` | KAAL-Lite: `far` for weak signals (default) and `clear` for good ones, both with almost no delay; `hf` for long-distance HF with fading (about 3 s delay, the long-interleaved mode). Receivers hear all three on their own (from 2.7) |
| `kasacall` | KASA: the callsign sent | 8 |
| `kasapicture` | KASA: the picture file to send (a picture in the music folder) | 300 |
| `kasavalues` | KASA: named values, one `NAME=value` per line (`%0A` in an address), up to 6, each from -327 to 327 | 200 |
| `broadcastsound` | on / off: even out the volume | |
| `loudness` | KAAL-AM and USB: 0 natural to 100 loud | |
| `amsidebands` | on / off: KAAL-AM with its two digital sidebands (on), or plain AM only (off) (from 2.5) | |
| `alert` | none, emergency, traffic, weather or announcement: the station's alert, on every listener's screen within seconds, until set to none. Set `alerttext` first (from 2.5) | |
| `alerttext` | The alert's text, up to 200 bytes; while an alert is on air, changing it sends the new text (from 2.5) | |
| `usbclean` | on / off: USB with the cleanest sound, for listeners who set AGC Attack and AGC Decay in SDR++ to 1 (from 2.3) | |
| `picturesize` | 3 to 15: target size of the station's pictures in kB | |
| `picturefit` | `crop` pictures to fill, or show them `whole` with bars | |
| `slideseconds` | 4 to 60: how long listeners see each slide, in steps of 4 seconds (from 2.4) | |
| `spotifyclientid` | Client ID of your own Spotify app | 64 |

### Signal and broadcast

These **restart** a running broadcast.

| Name | Value | Meaning |
|---|---|---|
| `kind` | `kaalm`, `kaalam`, `usb`, `kaalfm`, `kaan`, `kaalhf`, `kaanstereo`, `kaantv`, `kams`, `kaps`, `kasa`, `kaallite`, `kacw`, `kasi`, `kavl`, `kahy`, `kaanvoice` or `kaanam` | The kind of signal (`kaanam`, KAAN-AM stereo, AM that ordinary radios play in mono and this app in stereo, from 2.8; `kaantv` from 2.6; `kams`, text chat, `kaps`, position beacons, and `kasa`, satellite pictures and telemetry, from 2.7; `kaallite`, push-to-talk voice, from 2.7; `kacw`, Morse, Ear and Machine text, from 2.7; `kasi`, a picture in one voice channel, from 2.7; `kavl`, video in a narrow channel, from 2.7; `kaanvoice`, KAAN-Voice, speech in a 2.7 kHz channel, from 2.8) |
| `tvfile` | a video file in the music folder (MP4, MOV, M4V) | KAAN-TV: the video to send, with its sound (from 2.6) |
| `tvcolour` | on / off | KAAN-TV: colour (on) or black and white (off) (from 2.6) |
| `tvprofile` | 0 to 5 | KAAN-TV: how wide the signal is and the picture size: 0 is 470 kHz, 768 x 432; 1 is 235 kHz, 576 x 324; 2 is 117.5 kHz, 384 x 216 (mono sound); 3 is 58 kHz, 288 x 162 (mono sound); 4 is 30 kHz, 192 x 108, 20 pictures a second (mono sound to 2.5 kHz); 5 is 440 kHz, 576 x 324, stereo sound, the picture quality of 2.7 in a little less width. Listeners find the profile by themselves (from 2.8). Over KA Link (OnAir) each profile is its own mode: `kaantv` is profile 0, `kaantv1` to `kaantv5` the others, each with its own rate and width; the app sets this setting itself when OnAir opens one to transmit |
| `tvshape` | `video`, `landscape` or `portrait` | KAAN-TV: the picture's shape; `video` follows the video (from 2.6) |
| `stations` | 1 to 8 | Number of services on the signal (KAAL-M) |
| `bitrate` | kbit/s, for example `32` | Sound quality of each service. Only rates the current number of services allows are taken: `rates` in `/api/state` lists them. |
| `profile` | a number from `rates` in `/api/state` | Picks one row of that list exactly (rate and signal kind) |
| `strong` | on / off | `on`: the narrower signal for good reception. `off`: the wider one that copes with weak reception. The bitrate stays. The same as `protection=strong` and `protection=weak`. |
| `protection` | `extra strong`, `strong`, `medium`, `weak` or `extra weak`, or 1 to 5 in that order; `strong rings` or 9 | How strong the signal is where people listen. A weaker one gets through better and is wider. The bitrate stays. `protections` in `/api/state` lists what the current bitrate has; where a level is missing, 1 and 2 send strong, 3 to 5 send weak. |
| `oldsignal` | on / off | `on`: KAAL 1.9 and older can receive the station too, with only strong and weak to choose from. `off`: listeners need a newer version. |
| `backupsound` | on / off | Send the backup sound, where the signal offers it |
| `titles` | on / off | Use the song titles as now-playing text |
| `guide` | on / off | Send the song guide (what is playing and what comes next) |
| `songinfo` | `songs`, `computer` or `spotify` | Where service 1 gets its song information: its own songs, the player of this computer, or Spotify |
| `microphone` | on / off | Open the presenter's microphone, for `/api/talk` |
| `voicemic` | `on` or `off` | KAAN-Voice (`kind` `kaanvoice`): send the microphone with Hold to talk (`/api/talk?on=1`) instead of the songs of service 1, which are sent in a loop (from 2.8) |
| `kaanamwidth` | `9`, `10`, `12`, `16` or `20` | KAAN-AM stereo (`kind` `kaanam`): how wide the signal is in kHz, 9 unless you change it (from 2.8) |
| `kamsprofile` | `ultra`, `balanced` or `fast` | KAMS: speed, ultra gets through the weakest signals, fast needs a strong one |
| `kamsoffset` | a number from -20000 to 20000 | KAMS: where in the 48 kHz band the message goes, Hz from the middle |
| `kamscall` | text, up to 12 characters | KAMS: your callsign, put in front of every message |
| `kacwmode` | `morse`, `ear` or `machine` | KACW (`kind` `kacw`): how the message is sent; the text is `message` (from 2.7) |
| `kacwwpm` | 5 to 40 | KACW: words a minute |
| `kacwpitch` | 300 to 2400 | KACW: the (lower) tone in Hz above the dial |
| `kacwrepeat` | `on` or `off` | KACW: again and again, or once |
| `kapscall` | text | KAPS: the callsign, letters, digits, - and / |
| `kapslat` | a number from -90 to 90 | KAPS: latitude in degrees, north positive |
| `kapslon` | a number from -180 to 180 | KAPS: longitude in degrees, east positive |
| `kapsicon` | a number from 0 to 63 | KAPS: the symbol on the map, 0 to 63 |
| `kapsprofile` | `ultra` or `balanced` | KAPS: ultra gets through the weakest signals, balanced is faster |
| `kapschannel` | a number from -5 to 5 | KAPS: channel, 4 kHz apart around the frequency |
| `kapsinterval` | a number from 5 to 3600 | KAPS: seconds between beacons |
| `kapsmotion` | `on` or `off` | KAPS: send altitude, speed and heading |
| `kapstelemetry` | `on` or `off` | KAPS: send battery, temperature and three values |
| `kapsalt` | a number from -400 to 65000 | KAPS: altitude in metres |
| `kapsspeed` | a number from 0 to 511 | KAPS: speed in km/h |
| `kapsheading` | a number from 0 to 359 | KAPS: heading in degrees, 0 north |
| `kapsbattery` | a number from 0 to 100 | KAPS: battery in percent |
| `kapstemp` | a number from -60 to 67.5 | KAPS: temperature in degrees Celsius |
| `kapsuser1` | a number from 0 to 255 | KAPS: your own value 1 |
| `kapsuser2` | a number from 0 to 255 | KAPS: your own value 2 |
| `kapsuser3` | a number from 0 to 255 | KAPS: your own value 3 |
| `kapsstatus` | text | KAPS: a short text, 60 characters |
| `kasipicture` | a file path | KASI (`kind` `kasi`): the picture to send (from 2.7) |
| `kasisize` | `2k`, `4k`, `8k`, `16k`, `32k` or `48k` | KASI: `2k` fits one voice channel and takes 8 s; `4k` and `8k` use a wider sound band (about 4 and 8 kHz) and send a bigger picture in 5 and 4 s; `16k`, `32k` and `48k` are 16, 32 and 48 kHz wide (4 s, bigger pictures) for an SDR or SimTX only (from 2.8) |
| `kasiquality` | `normal`, `high` or `best` | KASI: the same picture with more detail (PSNR about 29.5, 32.2 and 34.2 dB at 2k); `high` takes 2 times and `best` 4 times as long on air (from 2.8) |
| `kasireach` | `normal`, `far` or `veryfar` | KASI: for weaker signals; `far` (2 times as long) works with about 3 dB less signal, `veryfar` (4 times as long) with about 6 dB less. The receiver finds the choice by itself (from 2.8) |
| `kasirepeat` | `on` or `off` | KASI: again and again, or once |
| `kavlprofile` | 0 to 17 | KAVL (`kind` `kavl`): the video profile (size, frame rate and how wide the signal is); the default 7 is 720p30, 38 kHz wide |
| `kavlfile` | a file name in the music folder | KAVL: the video |
| `kavlsource` | `file` or `camera` | KAVL: send the video file (encoded as it is sent, the signal starts within a second or two) or the camera (macOS only; the camera and microphone are chosen in the program) |
| `kavlcamera` | a number, -1 to 99 | KAVL: the camera's number in the program's list (0 is the first; -1 sends a test picture) |
| `kavlmic` | a number, -1 to 99 | KAVL: the microphone's number in the program's list (-1 none) |
| `kahyfile` | a file name in the music folder | KAHY-TV (`kind` `kahy`; needs ffmpeg and SvtAv1EncApp installed): the video to send (its first two minutes; it goes on air within a second and is encoded as it is sent); empty sends a test picture with a tone |
| `kahyloop` | `on` or `off` | KAHY-TV: the video again and again, or once |
| `kahyprep` | `on` or `off` | KAHY-TV: prepare the whole video first for the best picture (`off`, the default, goes on air at once and encodes as it sends) |
| `kavlloop` | `on` or `off` | KAVL: the video again and again, or once |
| `hfspeed` | `veryweak`, `weak`, `normal` or `fast` | KAAL-HF: how fast, from very weak signals to strong ones |
| `kasaspeed` | `balanced` or `fast` | KASA: balanced works down to about -10 dB |
| `kasasize` | `small`, `medium` or `large` | KASA: picture size, 96 x 72, 128 x 96 or 160 x 120 |
| `level` | 0.05 to 1 | Output level |
| `imprint` | text, up to 10 characters | Text written into the signal so it shows on a waterfall; empty for none |
| `nowplayingfile` | a file name in the music folder | Read the now-playing text from this text file; empty to stop. Also takes `service=N`. |

### SimTX link

These **restart** a running broadcast.

| Name | Value | Meaning |
|---|---|---|
| `host` | address | Where the SimTX link sends the signal |
| `port` | 1 to 65535 | Its port |
| `linkrate` | samples per second | The link's sample rate (switches `match` off) |
| `match` | on / off | The link rate follows the signal |
| `reconnect` | on / off | Connect again by itself when the link drops |
| `output` | `simtx` or `wav` | Send to SimTX, or write the signal into a WAV file in the music folder |
| `wavfile` | a name ending in .wav | The file for `output=wav`. A file of yours with that name is never written over |
| `wavseconds` | 1 to 3600 | Its length |

Every signal also carries the version of the app that sends it (wide signals in every control block, narrow and many-station signals every 16 superframes as a metadata chunk that older receivers skip). Receivers show it as *sent with KAAL 1.9*, and when they cannot play a signal from a newer version they say *This signal needs OnAir KAAL x.y or newer (you have a.b).* instead of *Locked, buffering...*. There is nothing to set.

## Listening: /api/listen

| Command | Parameters | What it does |
|---|---|---|
| `/api/listen` | none | Everything about the receiver, see below |
| `/api/listen/start` | `wait` and every setting below | Connects to the radio and answers when it is connected, or why not |
| `/api/listen/stop` | `wait` | Disconnects |
| `/api/listen/set` | settings below | Changes settings, several at once |
| `/api/listen/step` | `by` | Tunes by that many steps, for example `by=-1` |
| `/api/listen/skip` | none | Skips the song, on a service that lets you. The songs to come arrive about 4 minutes early, so this works after listening that long |
| `/api/listen/live` | none | Back to what is on air now |
| `/api/listen/picture` | `number` | A received picture, as a JPEG |
| `/api/listen/file` | `save` | The file the station sends; `save=1` saves it on the computer that runs the app instead |

    curl "http://localhost:8073/api/listen/start?key=PASSWORD&host=127.0.0.1&port=1234&frequency=144.8&volume=60"
    curl "http://localhost:8073/api/listen/picture?key=PASSWORD&number=1" -o cover.jpg

| Setting | Value | Meaning |
|---|---|---|
| `host`, `port` | address, 1 to 65535 | The rtl_tcp server (connects again) |
| `frequency` | 0.001 to 2000 | In MHz |
| `step` | 0.001 to 1000 | The tuning step in kHz |
| `gain` | 0 to 50 | Gain of the radio in dB |
| `ppm` | -1000 to 1000 | Frequency error of the radio |
| `samplerate` | 48000 to 20000000 | Sample rate of the radio (connects again) |
| `directsampling` | `off`, `i` or `q` | Direct sampling for short wave |
| `kaanamlisten` | `9`, `10`, `12`, `16` or `20` | KAAN-AM stereo (`mode` `kaanam`): the width to listen for in kHz, the same as the sender's (from 2.8) |
| `kamslisten` | a number from -20000 to 20000 | KAMS: where the receiver looks, Hz from the middle of the band |
| `mode` | `auto`, `kaalm`, `kaalam`, `kaalfm`, `kaan`, `kaanstereo`, `kaantv`, `kaalhf`, `kams`, `kasa`, `kaallite`, `kacw`, `kasi`, `kavl`, `kahy`, `kaanvoice` or `kaanam` | The kind of signal to listen for; `kaanam` from 2.8; `auto` finds it by itself (from 2.7; `kavl` from 2.7, `kahy` and `kaanvoice` from 2.8; `kahy` is listed only where KAHY-TV is built) |
| `converter` | 0 to 1700 | Offset of an upconverter in MHz |
| `volume` | 0 to 100 | Volume |
| `mute` | on / off | Mute |
| `record` | on / off | Record what is heard to a WAV file |
| `service` | 1 to 8 | The service to listen to |
| `myposition` | `latitude, longitude` | Where you are, for the distance to the transmitter |

`/api/listen` answers with, among others: `state` (`off`, `connecting`, `searching`, `receiving`, `disconnecting`), `message`, `station`, `bio`,
`info` (website, weather, schedule, ...), `nowPlaying`, `alert` and `alertText` (the station's alert: none, emergency, traffic, weather or announcement), `guide` (the song, how far it is, what comes next), `lyric` and `lyrics`, `services`,
`snrDb` and `needDb` (the signal-to-noise there is and that it needs), `soundGaps` (how often the sound broke since it locked, from 2.3), `skip` (`possible` says whether `/api/listen/skip` works now), `pictures` (each with `for`, `bytes` and, from 2.4, `slide`), `file`,
`hf` (messages received over KAAL-HF), `lite` (KAAL-Lite: `on`, `voice`, `speed`, `callsign`, `messages`), `data`, `recording`, `recordFile` and `settings`.

## The program: /api/app

| Command | Parameters | What it does |
|---|---|---|
| `/api/app` | none | Version, updates, where the settings, the log and the music folder are |
| `/api/app/set` | settings below | Changes settings of the program |
| `/api/app/update` | `do` | `check` looks for a new version, `download` gets it, `install` closes the program, installs it and starts it again. `/api/app` shows how far it is |
| `/api/app/quit` | none | Stops everything and closes the program. It cannot be started again over the API |

| Setting | Value | Meaning |
|---|---|---|
| `textsize` | 75 to 200 | Text size in percent |
| `themes` | `on`, `still` or `off` | Whether the look a service asks for is shown, moving or still |
| `updatecheck` | on / off | Tell when a new version is out |
| `kalink` | on / off | Let OnAir use this app's modes (KA Link, on this computer only) |
| `apiport` | 1024 to 65535 | Port of this API. The answer still comes at the old one; a port in use is refused |
| `password` | 8 to 64 letters and digits | Password of this API. From the next request on the new one counts |

Two things can only be changed at the computer itself: whether remote control is on, and which folder is the music folder.

## Every setting with its value: /api/settings

`/api/settings?service=1` lists every setting there is, in the groups `station` (`/api/set`), `service` (`/api/service`), `live` (`/api/live`), `listen`
(`/api/listen/set`) and `app` (`/api/app/set`). `service=` says whose values to show. A program can build its own control page from it:

```json
{"name": "stations", "type": "whole number", "value": "2", "min": 1, "max": 8, "restarts": true, "about": "Number of services (KAAL-M)"}
```

`type` is `text` (with `limit`), `on/off`, `whole number`, `number` (with `min` and `max`), `choice` (with `choices`) or `file` (a name in the music folder).

## The radio: /api/rig

Controls a transceiver next to the computer (docs/RIGS.md). The sound goes through a sound card; this carries the frequency, mode and PTT. Send the sound with `output=rig` in `/api/set`.

| Command | Takes | What it does |
| --- | --- | --- |
| `/api/rig` | nothing | The radio: `connected`, `kind`, `error`, `frequency` (MHz), `mode`, `ptt`, `swr`, `power`, `sMeterDb` (when the radio says), `level` (peak 0 to 1 of what goes to it), `tuning`, `tuneResult` |
| `/api/rig/set` | `frequency` (MHz), `mode`, and the settings below | Tunes the radio and changes the radio settings, several at once. Only `rigctld` and `flrig` can tune; the others answer 409 |
| `/api/rig/tune` | `on` (1 starts, 0 stops) | Sends the tune tone for an antenna tuner. 409 while the broadcast is on air |

Settings (also in `/api/settings` under `app`, and in `/api/app/set`): `rigkind` (vox, rigctld, flrig, rts, dtr), `righost`, `rigport` (0: the usual one), `rigserial`, `rigaudio`, `rigin` (the sound card the radio's audio comes in on), `riglead`, `rigtail`, `rigwatchdog`, `riglevel`, `rigtonehz`, `rigtonelevel`, `rigtoneseconds`, `rigpresets` (`name,hertz;name,hertz`) and `rigcentre` (show the signal's centre instead of the dial).

## Reading the state: /api/state

`/api/state` answers with everything the remote page shows, as JSON. The app refreshes it twice a second and after every command.

This is a real answer of 2.2, with the long lists cut short (`...`):

```text
{
  "onAir": true,
  "message": "",
  "version": "2.2",
  "broadcast": {
    "state": "on", "status": "sending at 48000 Hz", "kind": "kaalm", "seconds": 13.7,
    "widthHz": 25429.6875, "linkRateHz": 48000, "neededRateHz": 48000, "peak": 0.42, "clipping": false, "gaps": 0,
    "load": 0.021, "slowLink": false, "talking": false, "warnings": []
  },
  "stations": [
    {
      "number": 1, "name": "Rock", "callsign": "", "sent": true, "bitrate": 24,
      "mono": false, "follow": false, "shuffle": false, "repeat": 0, "skip": "off", "theme": "none",
      "source": "songs", "url": "", "dataPort": 0, "status": "",
      "now": {"title": "Alpha", "song": 1, "elapsed": 13.7, "duration": 20},
      "nextSong": {"number": 2, "title": "Bravo", "duration": 20}, "nextIn": 6.3,
      "playing": 0, "next": "Next: Bravo, in 7 s", "finished": false,
      "songs": ["Alpha", "Bravo", "Delta", "Čarlie"]
    },
    ...
  ],
  "folder": ["Alpha.wav", "Bravo.wav", "Delta.wav", "Čarlie.wav"],
  "images": ["one.png", "two.png"],
  "documents": ["info.txt", "np.txt"],
  "pictures": ["one.png"],
  "pictureList": [{"number": 1, "file": "one.png", "for": 0, "logo": true, "bytes": 4975, "quality": 89}],
  "rates": [[29, "32 kbit/s x 2 services - 35 kHz - 10 dB SNR - new KAVA"], [31, "24 kbit/s x 2 services - 25 kHz - 10 dB SNR - old KAVA"], ...],
  "protections": [[2, "Strong: 13.2 kHz, 18 dB SNR"], [4, "Weak: 25.4 kHz, 10 dB SNR"]],
  "values": {"stationname": "Radio Nova", "weather": "Sunny", "kind": "kaalm", "stations": "2", "bitrate": "24", "protection": "4", ...},
  "spotify": {"connected": false, "waiting": false, "message": ""},
  "listen": {"state": "off", "message": "", "frequency": 144.8, "station": "", "callsign": "", "nowPlaying": "", "snrDb": 0, "alert": "none", "alertText": ""}
}
```

Each entry of `rates` is the number for `profile` and the text of the list. The text ends with the sound that is sent at that bit rate: `new KAVA` (4, 8, 16, 32, 72 and 128 kbit/s in the new signal, always stereo, heard about 2 seconds later than the old one) or `old KAVA`. A service set to mono always has the old sound.

The numbers in `rates` depend on the number of services and may change between versions: read them from your own app.

| Field | Meaning |
|---|---|
| `onAir` | `true` while broadcasting, or while a restart is under way |
| `message` | Why the last start did not work, when stopped; otherwise empty |
| `version` | Of the program (from 2.2) |
| `folder` | Songs in the music folder, as `/api/add?file=` takes them |
| `images` | Pictures in the music folder, as `/api/picture?add=` takes them |
| `documents` | Files in the music folder for `/api/set?sendfile=` (from 2.2) |
| `pictures` | The pictures the station sends now, in order |
| `pictureList` | The same with more: `number`, `file`, `for` (0 the station, else the service), `logo`, `bytes` (from 2.2) |
| `rates` | The bitrates possible for the current number of services and signal kind: `[profile, text]` pairs, for `/api/set?profile=` |
| `protections` | What the current bitrate can be sent as: `[number, text]` pairs, for `/api/set?protection=` |
| `values` | The current value of every `/api/set` setting, as text. On and off are `1` and `0`. `nowplaying`, `nowplayingfile` and `servicebio` are those of service 1; `nowplaying2` to `nowplaying8` and so on are the other services' |
| `spotify`, `songInfo` | Whether Spotify is connected, and what the chosen source of song information says (from 2.2) |
| `listen` | The receiver in short; all of it is in `/api/listen` (from 2.2) |

`broadcast` (from 2.2) is how the transmission is doing:

| Field | Meaning |
|---|---|
| `state` | `off`, `starting`, `on`, `reconnecting`, `restarting` or `stopping` |
| `status` | The same in words |
| `kind`, `seconds` | The kind of signal, and how long it has been on air |
| `widthHz`, `linkRateHz` | Width of the signal, and the sample rate of the link |
| `neededRateHz` | The sample rate to set SimTX to for the chosen kind of signal (KAAN-TV: 768000; KAHY-TV: 512000); from 2.7 |
| `peak`, `clipping` | The highest level (1 is full), and whether it goes over |
| `load` | How busy the computer is with the signal: 1 is all the time there is |
| `gaps`, `slowLink` | Interruptions so far, and whether the link is too slow |
| `talking` | The microphone is being heard |
| `timesSent` | KAAL-HF: how often the message went out |
| `warnings` | A list of sentences, empty when all is well |

`stations` has one entry per service, in order. The fields from `number` to `data` are from 2.2:

| Field | Meaning |
|---|---|
| `number` | Its number for `service=` |
| `sent`, `bitrate` | Whether the signal carries it, and its kbit/s |
| `skip`, `theme` | Two of its settings |
| `now` | What is playing: `title`, and for songs `song` (the number, **counted from 1**), `elapsed` and `duration` in seconds. Not there when nothing plays |
| `nextSong`, `nextIn` | The song that comes next, and in how many seconds |
| `finished` | On air, with nothing left to play |
| `live` | A live input: `open`, `device`, `peakDb`, `rmsDb`, `clipped`, `gaps` |
| `data` | A data service on air: `sentBytes`, `waitingBytes`, `droppedMessages` |
| `name`, `callsign`, `mono`, `follow`, `shuffle` | Its settings |
| `repeat` | `0` repeat the list, `1` repeat one song, `2` play once |
| `source` | `songs`, `live`, `web` or `data` |
| `url` | The web stream's address |
| `dataPort` | For a data service, the local port it reads from; else `0` |
| `status` | On air: a web stream's state, or how many bytes a data service has sent |
| `songs` | The song list, without file extensions. `/api/songs` has the file names |
| `playing`, `next` | Older forms of `now` and `nextSong`. `playing` is **counted from 0** (`-1` when nothing plays): add 1 for `song=` |

## Uploading songs and pictures

Send the file as the body of a POST to `/api/upload`, its name in the address and the password in the `X-Key` header (or as `key=` in the address):

    curl -H "X-Key: PASSWORD" --data-binary @"Blue Monday.flac" "http://localhost:8073/api/upload?name=Blue%20Monday.flac"

- The file lands in the music folder. Choose one in **Settings** first; without it the answer is `409`.
- Allowed: WAV, FLAC, MP3, Ogg, Opus, MKA, AIFF, M4A, AAC (1.8), JPEG, PNG, BMP, GIF pictures, LRC lyrics, and TXT, PDF, MD, CSV, ICS, EPUB documents. Up to 500 MB.
- An existing file is never overwritten: a second `song.mp3` becomes `song (2).mp3`.
- The answer is `ok` (200), or a sentence saying what was wrong (400, 409, 413, 500). An interrupted upload leaves nothing behind.
- With `Accept: application/json` the answer is JSON like everywhere else, and `file` is the name it got in the folder.
- Uploading does not add the song to a list, unless you add `add=1&service=1`: then it goes to the end of that list and the answer is the one of
  `/api/add`. A picture is added with `/api/picture?add=...`.

## Now playing from a script

When the sound comes from outside the app, the app cannot know the songs. `/api/nowplaying` tells it, and receivers then show the title,
a progress bar when you give `duration` and `elapsed`, and the songs coming up in the song guide when you give `next`.

    curl -G "http://localhost:8073/api/nowplaying" -d key=PASSWORD -d service=1 \
         --data-urlencode "title=Massive Attack - Teardrop" -d duration=330 -d elapsed=0 \
         --data-urlencode "next=Portishead - Roads" --data-urlencode "next=Air - La Femme d'Argent"

- Send it again when the song changes. Sending the same title again only updates the time; a new title counts as a new song.
- `elapsed` lets you send it late: the app counts from `now - elapsed`.
- `title=` empty clears it: the service goes back to its own song list, or to no song information.
- It is kept per service and lasts until the app is closed.

## Data services: your own data over the air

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

## Examples

### Python: start, set information, follow the state

```python
import json, urllib.error, urllib.parse, urllib.request

BASE, KEY = "http://localhost:8073", "PASSWORD"

def api(command, **values):
    q = urllib.parse.urlencode(values, doseq=True)   # doseq: next=[...] becomes next=...&next=...
    req = urllib.request.Request(f"{BASE}/api/{command}?{q}", headers={"X-Key": KEY})
    try:
        with urllib.request.urlopen(req) as r:
            return json.load(r)
    except urllib.error.HTTPError as e:   # the app said no: its answer says why
        raise SystemExit(f"{command}: {json.load(e)['error']}")

api("set", stationname="Radio Nova", weather="Sunny", guide="on")
print(api("start")["done"])
for s in api("state")["stations"]:
    print(f"service {s['number']}: {s['name']}, playing {s['now']['title'] if 'now' in s else '-'}")
api("nowplaying", service=1, title="Artist - Song", duration=200, next=["Next One", "And Then"])
```

It prints `On air` and what each service plays. When the app refuses something, it stops with the app's own reason, such as `next: Not on air: no song is playing.`

### Follow a player (macOS Music)

    #!/bin/sh
    last=""
    while sleep 3; do
      t=$(osascript -e 'tell application "Music" to if player state is playing then get artist of current track & " - " & name of current track')
      [ "$t" = "$last" ] && continue
      last="$t"
      curl -s -G "http://localhost:8073/api/nowplaying" -d key=PASSWORD --data-urlencode "title=$t"
    done

### Weather every 10 minutes (Linux, cron)

    */10 * * * * curl -s -G "http://localhost:8073/api/set" -d key=PASSWORD --data-urlencode "weather=$(curl -s 'wttr.in/Vilnius?format=%C,+%t')"

### Upload a song and play it next

    curl -H "X-Key: PASSWORD" --data-binary @new.mp3 "http://localhost:8073/api/upload?name=new.mp3&add=1&service=1"
    # {"ok":true,"done":"Added new as song 12 of service 1","songs":12}
    curl "http://localhost:8073/api/play?key=PASSWORD&service=1&song=12"

## The older form: /api/do

Before 1.4 the API was `POST /api/do` with the password in the `X-Key` header and a form body:

    curl -H "X-Key: PASSWORD" -d "action=next&station=0" http://localhost:8073/api/do

`action` is one of `start stop next previous name callsign mono follow shuffle repeat add remove up down set picadd picremove nowplaying`,
`station` counts from **0**, `value` carries the value, `song` counts from 0, and `set` takes `key=NAME&value=VALUE`. It still works, so
older scripts need no change. It answers in plain text: `ok`, or what was wrong. New scripts should use the commands above.

## When it does not work

| You see | Do this |
|---|---|
| `Connection refused` | The app is not running, remote control is off in **Settings**, or the port is another one |
| `401`, wrong password | Copy the password from **Settings** again. In a shell, keep the address in quotes: `&` cuts it off otherwise |
| `409`, no folder | Choose a music folder in **Settings** |
| `409`, the start failed | Read `error`. Most often SimTX is not running at the address in `host` and `port`: try `/api/testlink` |
| `400`, an unknown name | A typing mistake, or a setting of another command: `/api/help` lists them all |
| `504` | A window on that computer, such as a file window, waits for an answer |
| It works on that computer but not from another | Use the address the app shows, not `localhost`, and let the port through that computer's firewall |

## Safety

- The API listens on every network card of the computer, so anyone on the same network who has the password can control the whole program.
- The connection is **not encrypted**: the password and everything else cross the network as plain text. Use it only on a network you
  trust, or reach it through a VPN or an SSH tunnel (`ssh -L 8073:localhost:8073 user@broadcast-computer`).
- Do not forward the port to the internet.
- Data services only accept and deliver data on `127.0.0.1`, never from the network.
