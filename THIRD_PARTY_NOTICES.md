# Third-party notices

This project's own code is MIT licensed (see `LICENSE`). It builds on the following projects.

## Included in this repository

| Component | Where | License |
|---|---|---|
| stb_image (Sean Barrett) | `src/third_party/stb_image.h` (unmodified) | MIT or public domain (Unlicense), your choice — see the end of the file |
| efont, a subset of 199 Traditional Chinese characters (extracted from M5GFX by `tools/make_efont_tw.py`) | `src/efont_tw.h` | BSD-style license of the /efont/ project, reproduced below |

## Downloaded at build time (not included here)

These are fetched by PlatformIO from `platformio.ini`. They become part of a compiled binary.

| Component | License |
|---|---|
| [M5GFX](https://github.com/m5stack/M5GFX) (includes LovyanGFX) | MIT, with some bundled code under BSD-style licenses — see its repository |
| Fonts bundled in M5GFX: lgfxJapanGothicP (converted from IPA fonts) | IPA Font License Agreement v1.0 |
| Fonts bundled in M5GFX: efont (efontJA, efontCN, efontKR) | BSD-style license of the /efont/ project — see M5GFX |
| [M5Unified](https://github.com/m5stack/M5Unified) | MIT |
| [ArduinoJson](https://github.com/bblanchon/ArduinoJson) | MIT |
| [JPEGDEC](https://github.com/bitbank2/JPEGDEC) | Apache License 2.0 |
| [Adafruit NeoPixel](https://github.com/adafruit/Adafruit_NeoPixel) | LGPL-3.0 |
| [Arduino core for ESP32](https://github.com/espressif/arduino-esp32) and ESP-IDF | LGPL-2.1 / Apache 2.0 and others |
| [intelhex](https://pypi.org/project/intelhex/) (build helper only, installed by `tools/ensure_intelhex.py`) | BSD-3-Clause |

If you distribute a compiled binary, include the license texts of these components (in particular the IPA Font License, and the LGPL notices together with a way to relink, e.g. by pointing to this source repository).

## License of the efont subset

```
(c) Copyright 2000-2001 /efont/ The Electronic Font Open Laboratory.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.
3. Neither the name of the team nor the names of its contributors
   may be used to endorse or promote products derived from this font
   without specific prior written permission.

THIS FONT IS PROVIDED BY THE TEAM AND CONTRIBUTORS ``AS IS'' AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE TEAM OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS FONT, EVEN
IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```
