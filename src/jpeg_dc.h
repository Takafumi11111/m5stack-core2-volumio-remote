// プログレッシブ JPEG の最初の DC の走査だけを読んで、1/8 の大きさの絵にする（JPEGDEC で広げられないときの代わり）。
// 8×8 のかたまりごとの平均の色が 1 点になる。DC の走査が成分ごとに分かれているもの、リスタートのあるものも読む。
// 返す絵は RGB888（幅 *ow・高さ *oh）。使い終わったら free_fn で消す。読めなければ nullptr（why に理由）
#pragma once
#include <stddef.h>
#include <stdint.h>

uint8_t* jpegDcDecode(const uint8_t* data, size_t len, int* ow, int* oh, const char** why,
                      void* (*alloc_fn)(size_t), void (*free_fn)(void*));
