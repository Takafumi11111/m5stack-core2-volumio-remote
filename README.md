# Encore

English | [日本語](README.ja.md)

An unofficial [Volumio](https://volumio.com/) remote for the M5Stack Core2. Cover art, up next, albums and favorites, right on the device.

![Encore demo](docs/demo_en.gif)

- **Tap** the cover to play / pause, **double‑tap** to like
- **Hold** the cover for Up next, **swipe** for Albums
- **Hold** the middle button for Settings (Wi‑Fi, Volumio, language, LED)

![Screens](docs/screens_en.png)

## Get started

You need an M5Stack Core2 and Volumio on the same Wi‑Fi. An M5GO Bottom2 adds status LEDs but is optional.

```sh
pio run -t upload
```

Pick your Wi‑Fi on the screen. Volumio is found automatically.

## Notes

- Not affiliated with Volumio or M5Stack.
- The Wi‑Fi password is stored only on the device (ESP32 NVS, which is not encrypted).
- The images above are rendered with sample data.
- MIT License. Third‑party licenses: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Built with the help of Claude.
