# M5Stack Core2 Volumio Remote

English | [日本語](README.ja.md)

An unofficial touch remote for [Volumio](https://volumio.com/) that runs on the M5Stack Core2 (ESP32).

![Demo](docs/demo_en.webp)

- **Tap** the left / right edge of the cover for previous / next, the middle to play / pause; **double‑tap** the middle to like. The ‹ › marks show beside the cover for 4 seconds after a touch
- When no song is selected, or nothing is queued next, two buttons appear: **Play a mix** and **Pick an album**
- **Swipe** left / right to skip, **swipe down** (or tap the title) for Up next; swipe left there for Albums, ← to close
- **Hold** ◀◀ / ▶▶ to rewind / fast‑forward
- **Hold** the middle button to open or close Settings (Wi‑Fi, Volumio, language, LED)

![Screens](docs/screens_en.png)

## What you need

- **M5Stack Core2.** Other M5Stack models aren't supported (it needs the Core2's touch screen and 8 MB PSRAM). Core2 for AWS has the same hardware but is untested.
- **Volumio on the same Wi‑Fi as the Core2.** The Core2 can only join 2.4 GHz Wi‑Fi.
- **A PC with [PlatformIO](https://platformio.org/)** to install it.
- Optional: **M5GO Bottom2** for status LEDs. Without it, turn LED off in Settings.

## Install

```sh
pio run -t upload
```

Then choose your Wi‑Fi on the Core2's screen. Volumio is found automatically.

## Notes

- Not affiliated with Volumio or M5Stack.
- The Wi‑Fi password is stored only on the Core2 (ESP32 NVS, not encrypted).
- The demo shows this firmware running on a PC with sample songs.
- MIT License. Third‑party licenses: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Built with the help of Claude.
