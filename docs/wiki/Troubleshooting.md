# Troubleshooting

## Listening

**Connect does nothing, or fails.** Check that `rtl_tcp` is running and that the address and port match. Only one program can use it at a time.

**It keeps searching.** Check the frequency. Look at the **Signal** view: you should see a flat-topped block. If it is off centre, click it. If your radio is badly calibrated, set **ppm**.

**It finds the station but the sound has gaps.** The signal is too weak or fading. Raise the gain (but not so far that everything overloads), improve the antenna, or ask the station to send a weaker level (**Medium**, **Weak** or **Extra weak**).

**A station from an older version does not work.** 1.5 and older versions do not hear each other. Update both ends.

**"This signal needs OnAir KAAL x.y or newer"** or **"This station uses a newer KAAL signal".** The station was sent by a newer version with something yours cannot play. Update the app.

**Listeners with 1.9 or older cannot hear my station.** Tick **Works with KAAL 1.9 and older** on the **Signal** tab, or ask them to update.

**No cover, lyrics or file yet.** They arrive more slowly than audio. Wait a minute or two.

## Broadcasting

**"SimTX is not connected".** Start SimTX, then use **Test connection** on the **Signal** tab of **Broadcast**.

**The signal looks cut off.** SimTX's *Bandwidth* must match the link rate the app shows.

**"The link takes the signal slower than it is sent".** The network or computer cannot keep up. Use a wired connection or a lower bit rate.

**No lyrics are sent.** The `.lrc` file must be next to the song, with exactly the same name.

## The program

**macOS says it cannot be opened.** See [Installing](Installing#macos-apple-silicon-macos-11-or-later).

**Windows: "cannot open a window".** Update the graphics driver.

**Text is too small or large.** Change **Text size** in **Settings**.

Still stuck? [Open an issue](https://github.com/adswill/onair-kaal/issues) and say your system, the version, and what you saw. Attach `kaal.log` from the [settings folder](Installing#where-your-settings-are).
