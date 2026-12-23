// 画面に出す言葉の言語（日本語・英語）。設定の「言語」で切り替え、本体の記憶（Preferences の lang）に残す。
// 記録（シリアル）の言葉は日本語のまま
#pragma once

namespace i18n {
extern bool en;   // true なら英語
inline const char* t(const char* ja, const char* english) { return en ? english : ja; }
}  // namespace i18n

#define TR(ja, en) i18n::t(ja, en)
