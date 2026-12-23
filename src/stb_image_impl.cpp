// stb_image（public domain / MIT、v2.34、nothings/stb 21866938）を JPEG だけで使う。
// M5GFX の drawJpg と JPEGDEC はプログレッシブ JPEG をちゃんと描けないので、小さめのプログレッシブ JPEG だけをこれで広げる。
// 作業の領域は PSRAM に置く（内蔵のメモリは Wi-Fi が使うため）。
#include <esp_heap_caps.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS 4096
#define STBI_MALLOC(sz) heap_caps_malloc(sz, MALLOC_CAP_SPIRAM)
#define STBI_REALLOC(p, sz) heap_caps_realloc(p, sz, MALLOC_CAP_SPIRAM)
#define STBI_FREE(p) heap_caps_free(p)
#include "third_party/stb_image.h"
