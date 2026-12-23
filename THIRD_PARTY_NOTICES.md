# Third-party notices

This project's own code is MIT licensed (see `LICENSE`). It builds on the following projects.

## Included in this repository

| Component | Where | License |
|---|---|---|
| stb_image (Sean Barrett) | `src/third_party/stb_image.h` (unmodified) | MIT or public domain (Unlicense), your choice — see the end of the file |

## Downloaded at build time (not included here)

These are fetched by PlatformIO from `platformio.ini`. They become part of a compiled binary.

| Component | License |
|---|---|
| [M5GFX](https://github.com/m5stack/M5GFX) (includes LovyanGFX) | MIT, with some bundled code under BSD-style licenses — see its repository |
| Fonts bundled in M5GFX: lgfxJapanGothicP (converted from IPA fonts) | IPA Font License Agreement v1.0 |
| Fonts bundled in M5GFX: efont (efontJA) | BSD-style license of the /efont/ project — see M5GFX |
| [M5Unified](https://github.com/m5stack/M5Unified) | MIT |
| [ArduinoJson](https://github.com/bblanchon/ArduinoJson) | MIT |
| [JPEGDEC](https://github.com/bitbank2/JPEGDEC) | Apache License 2.0 |
| [Adafruit NeoPixel](https://github.com/adafruit/Adafruit_NeoPixel) | LGPL-3.0 |
| [Arduino core for ESP32](https://github.com/espressif/arduino-esp32) and ESP-IDF | LGPL-2.1 / Apache 2.0 and others |
| [intelhex](https://pypi.org/project/intelhex/) (build helper only, installed by `tools/ensure_intelhex.py`) | BSD-3-Clause |

If you distribute a compiled binary, include the license texts of these components (in particular the IPA Font License, and the LGPL notices together with a way to relink, e.g. by pointing to this source repository).
