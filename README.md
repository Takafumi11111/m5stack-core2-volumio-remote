# Encore — a Volumio remote for M5Stack Core2

English | [日本語](README.ja.md)

A small handheld remote for [Volumio](https://volumio.com/) that runs on an M5Stack Core2. It talks to Volumio directly over your Wi‑Fi (Volumio's REST API and socket.io, plus Volumio's built-in MPD for cover art), so no PC or extra server is needed. Stack an M5GO Bottom2 underneath and its side LEDs show status too.

> **This is an unofficial project.** It is not affiliated with, endorsed by, or supported by Volumio or M5Stack. Volumio and M5Stack are trademarks of their respective owners.

## What you need

- An M5Stack Core2
- Volumio running on the same Wi‑Fi / LAN (tested with the author's Volumio setup)
- A PC with PlatformIO to flash it
- Optional: an M5GO Bottom2 for the LEDs. Without it, set **LED** to **Off** in Settings and everything else works the same. The battery is inside the Core2, so no charging base is required.

## Features

| Action | What it does |
|---|---|
| Bottom touch buttons (left / middle / right) | Previous / play‑pause / next. Hold the middle one for Settings. Skipping while paused stays paused |
| Shuffle button | Picks 25 random songs (one per random album from your library) and replaces the queue. For 6 seconds afterwards it turns into **Undo** |
| Heart button | Adds / removes the current song from Volumio favorites |
| Tap the cover or titles | Play / pause |
| Double‑tap the cover or titles | Like (favorite) |
| Drag the progress bar | Seek |
| Hold the cover or titles | Opens **Up next** (the next 50 songs, tap to play). Tap **Albums** or swipe left to see your albums as a grid of covers; tap one to play it. Drag the right edge to jump by initial letter |
| Hold the heart | Shuffle 25 of your liked songs |
| Side power button (short press) | Screen off / on |

- Long titles scroll like a loop. Covers are cached on the device (up to 220) so they appear instantly next time.
- Covers come from MPD first (folder art or art embedded in the music file, including m4a), then from Volumio.
- The screen dims after 2 minutes and turns off after 10 minutes on battery. On USB it stays on while music is playing.
- To reduce burn‑in, the whole picture shifts by one pixel every 2 minutes.
- M5GO Bottom2 LEDs: slow white glow = liked, white sweep = shuffle started, orange blink = Volumio unreachable, red blink = low battery.

## First run

1. Flash the firmware (see below).
2. If the Core2 doesn't know a Wi‑Fi network, it shows **Choose Wi‑Fi** after about 10 seconds. Tap the left button on the bottom strip to switch between English and Japanese.
3. Tap your network, type the password on the on‑screen keyboard and tap ✓ in the middle. No phone app needed.
4. Volumio is found automatically on the same network (by name `volumio`, then by its `_Volumio._tcp` service).

## Settings

Hold the middle bottom button (or hold it while powering on).

- **Wi‑Fi:** scan and join a network
- **Volumio:** pick which Volumio to use if you have more than one
- **Language:** Japanese / English (on‑screen text only; serial logs stay in Japanese)
- **LED:** On / Off. Choose Off if you have no M5GO Bottom2 or use GPIO 25 for something else (nothing is sent to GPIO 25 when Off)

Wi‑Fi and Volumio settings are stored only on the device, never in this repository.

## Flashing

Install PlatformIO (the VS Code extension "PlatformIO IDE", or the `pio` command), then in this folder:

```sh
pio run -t upload -t monitor
```

- The first build downloads the toolchain and libraries and takes a few minutes.
- Library versions are pinned in `platformio.ini`.
- If the Core2 doesn't show up as a serial port, try another (data) USB cable and install the USB driver from M5Stack's documentation.
- `partitions.csv` enlarges the file system for the cover cache. The first boot after flashing takes a few seconds to format it.

## Security and privacy

- The Wi‑Fi password is typed on the Core2 and stored only by the ESP32 Wi‑Fi stack (NVS). It is never logged or written to files. ESP32 NVS is **not encrypted**, so anyone with USB access to the device can read it out. Use ESP32 flash encryption if that matters, and erase the device (`pio run -t erase`) before giving it away.
- Traffic to Volumio stays on your LAN and is unencrypted (HTTP and MPD), as Volumio itself is. Cover art fetched over `https` (e.g. web radio) is downloaded without certificate verification, since it is only used as a picture.
- Serial logs include the Wi‑Fi name, IP addresses, song titles and cover URLs. Be careful when sharing logs.
- Data from the network is size‑ and bounds‑checked before use. The custom progressive‑JPEG reader (`src/jpeg_dc.cpp`) has been tested against thousands of corrupted images.

## Known limitations

- Code comments and serial logs are in Japanese.
- If shuffle (random play) is turned on in Volumio, "Up next" won't match the actual play order.
- Large progressive JPEGs are shown from their 1/8‑scale DC data, so they can look slightly soft.
- A first‑time cover of several megabytes can take seconds to tens of seconds to load over Wi‑Fi; after that it comes from the cache.
- M5Stack notes that the Core2's vibration motor can interfere with some bases.

## License

MIT — see [LICENSE](LICENSE). Third‑party libraries and fonts are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). If you distribute a compiled binary, include those notices with it.

This firmware was written with the help of Anthropic's Claude and tested by the author on real hardware.
