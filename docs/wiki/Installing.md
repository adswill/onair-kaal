# Installing

Download the file for your computer from the [Releases page](https://github.com/adswill/onair-kaal/releases/latest).

## macOS (Apple silicon, macOS 11 or later)

1. Unzip `onair-kaal-<version>-macos-arm64.zip`.
2. Drag **OnAir KAAL** to Applications.
3. The first time, right-click it, choose **Open**, then **Open** again. If there is no Open button, try once, then go to System Settings > Privacy & Security and press **Open Anyway**.

## Windows (10 or later, 64-bit)

1. Unzip `onair-kaal-<version>-windows-x86_64.zip`.
2. Run `onair-kaal.exe`. If SmartScreen warns you, choose **More info**, then **Run anyway**.

## Linux (x86_64)

```
tar xzf onair-kaal-<version>-linux-x86_64.tar.gz
./onair-kaal-*/onair-kaal
```

The file choosing buttons need `zenity` or `kdialog`. Without them you can type paths.

## Checking the download

`SHA256SUMS` on the release page has the checksum of each file.

## Updating

The program tells you when a new version is out (you can turn this off in **Settings**). **Update both ends to 1.4.** The signal became narrower, so 1.4 and 1.3 do not hear each other at 32 kbit/s and above. Version 1.1 cannot receive any later version.

## Where your settings are

| System | Folder |
|---|---|
| macOS | `~/Library/Application Support/onair-kaal` |
| Windows | `%APPDATA%\onair-kaal` |
| Linux | `~/.config/onair-kaal` |
