# OnAir KAAL

OnAir KAAL is digital radio you can run yourself. It broadcasts audio, pictures, lyrics and station information in a signal a few kHz wide, and it receives it again with a cheap RTL-SDR stick.

**Download:** [latest release](https://github.com/adswill/onair-kaal/releases/latest)

## Start here

| I want to... | Read |
|---|---|
| Install the program | [Installing](Installing) |
| Hear a KAAL station | [Tutorial: listen to your first station](Listening) |
| Go on air | [Tutorial: your first broadcast](Broadcasting) |
| Add covers, lyrics, links, files | [Station content](Station-Content) |
| Pick a bit rate and signal type | [Choosing the quality](Choosing-the-Quality) |
| Control it from another device or a script | [Remote control and API](Remote-Control-and-API) |
| Fix a problem | [Troubleshooting](Troubleshooting) |

## What you need

- **To listen:** an RTL-SDR (or any receiver served by `rtl_tcp`).
- **To broadcast:** a SimTX server, which does the actual radio transmission. You can also save the signal to a WAV file to try things without a radio.

Check what you are allowed to transmit where you live. The program warns you about technical problems but never decides that for you.

## Words used here

- **Station:** your whole broadcast: one signal on one frequency.
- **Service:** one audio channel inside a station. A station can carry 1 to 8.
