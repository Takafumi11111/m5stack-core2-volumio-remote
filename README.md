# M5Stack Core2 Volumio Remote

English | [日本語](README.ja.md)

An unofficial touch remote for [Volumio](https://volumio.com/) that runs on the M5Stack Core2 (ESP32).

![Demo](docs/demo_en.webp)

- **Tap** the left / right edge of the cover for previous / next, the middle to play / pause; **double‑tap** the middle to like. The ‹ › marks show beside the cover for 4 seconds after a touch
- When no song is selected, or nothing is queued next, two buttons appear: **Shuffle** and **Albums**
- **Swipe** left / right to skip, **swipe down** (or tap the title) for Up next; swipe left there for Albums, ← to close
- **Swipe up** for lyrics: the current line is highlighted and follows the song (only with a companion service, see [Extras](#extras))
- **→ ■ Stop** at the top of Up next stops after the current song, and a **speaker** button for your DAC's volume (both also need the companion service)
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

## Extras

Volumio alone can't provide lyrics, “stop after this song” or DAC volume, so these need a separate service on the same machine as Volumio that answers the two addresses below (not included here). Without one, the button and row don't appear, swiping up does nothing, and everything else works the same.

**Lyrics:** `GET http://<volumio>:4780/api/lyrics`

```json
{"title": "Song", "uri": "same uri as Volumio's getState", "kind": "time", "list": [{"t": 1.2, "s": "First line"}, {"t": 4, "s": ""}]}
```

`kind` is `time` (synced, `t` in seconds), `text` (not synced), `inst` (instrumental), `none` (not found), `wait` (still searching) or `fail` (couldn't fetch). An empty `s` is an interlude.

**Stop after this song, volume:** `GET http://<volumio>:4780/api/remote`

```json
{"uri": "same uri", "until": false, "canUntil": true, "dac": {"name": "My DAC", "on": "", "done": {"key": "Volume up", "ok": false, "n": 12}}}
```

`dac` is `null` when the volume can't be controlled. `done` is the last button that failed, with `n` going up each time (`ok` is `false` if refused, `"none"` if there is no such button, `null` if unknown). Requests are JSON POSTs to the same address and return the same form:

- `{"a": "until", "v": true, "uri": "…"}`: stop after this song (`false` cancels)
- `{"a": "key", "v": "up"}`: one volume step (`up` or `down`)
- `{"a": "hold", "v": "up"}`: button held. Sent again every 0.4 s, then with an empty `v` on release. Stop if nothing arrives for 1.5 s

## Notes

- Not affiliated with Volumio or M5Stack.
- The Wi‑Fi password is stored only on the Core2 (ESP32 NVS, not encrypted).
- The demo shows this firmware running on a PC with sample songs.
- MIT License. Third‑party licenses: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Built with the help of Claude.
