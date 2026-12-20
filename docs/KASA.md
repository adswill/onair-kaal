# KASA: satellite telemetry and picture

KASA sends small telemetry packets and a progressive picture from a satellite (or any fast-moving station) over the KA-NARROW modem. A tone about 6 kHz above the middle of the signal lets the receiver follow the Doppler shift and its drift, so no manual tuning is needed.

## Speeds
| Speed | Works down to (2500 Hz noise bandwidth) | Use |
|---|---|---|
| Balanced | -6 dB (1% loss) | weak passes |
| Fast | 4 dB (1% loss) | strong passes, more data |

(From `kasa_sweep`, 30 trials per step.)

## What is sent
- Callsign and telemetry (battery, solar, current, temperatures, altitude, uptime, reboots).
- A picture in layers: the first chunks give a blurry picture, each later chunk sharpens it. A 160x120 picture is 33 chunks (2296 bytes); one Fast pass takes about 77 s.

## Doppler
The receiver tracks the tone, so it follows an offset of at least +-8 kHz and a slope of about 200 Hz/s. If the signal drops out, the tracker lets go and finds the tone again on a later burst, also when it sits 15 kHz away.

## Tools and tests
- `kasa_demo out.wav [sent.ppm received.ppm]`: makes a 128 s 48 kHz IQ file with a Doppler curve, then decodes it. Result: 68 good packets, picture 33 of 33 chunks, RMS error 8.7 of 255. Decoding takes about 3.6 s of CPU for 128 s of signal.
- `kasa_sweep [trials]`: loss against noise.
- `test_kasa_packets`, `test_kasa_doppler`, `test_kasa_relock`.
