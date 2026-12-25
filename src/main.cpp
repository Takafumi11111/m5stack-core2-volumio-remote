// Encore：M5Stack Core2（＋ M5GO Bottom2）で作る Volumio のリモコン
//
//   画面の下の3つの赤い点（触って押すボタン）＝前の曲・再生／一時停止・次の曲
//   画面のボタン：おまかせ再生（25 曲。直後の6秒だけ「元に戻す」に変わる）・いいね（Volumio のお気に入り）
//   ジャケットの左の端をたたく＝前の曲、右の端＝次の曲、真ん中＝再生／一時停止（2回たたく＝いいね）
//   曲名の所をたたく＝次に流れる曲
//   左になぞる＝次の曲、右になぞる＝前の曲、下になぞる＝次に流れる曲とアルバムの一覧が上から降りてくる
//   上になぞる＝歌詞（Glimpse が同じ家にあるとき。下になぞるか「戻る」で閉じる）
//   （一覧の中では、左右になぞって「次の曲」「アルバム」を切り替え、左の赤い点か、その上の「戻る」の絵で閉じる）
//   画面の下の細い帯の絵をさわっても、赤い点と同じく動く
//   再生位置のバーを左右になぞる＝曲の途中へ（指を離した所から流す）
//   ジャケットや文字の所を長押し＝これも一覧（たたいた曲から流す。左の赤い点で戻る）
//   ハートのボタンを長押し＝いいねした曲からおまかせ（押している間、ボタンのまわりに輪が満ちていく）
//   横の電源ボタンを短く押す＝画面を消す・つける（6秒押し続けると電源が切れるのは本体の決まり）
//   左の赤い点を押したまま電源を入れる＝Wi-Fi と Volumio の名前を設定し直す
//
// 画面は 320×240 の点。余白は 12 にそろえる（寸法は README の「画面の寸法」）。
#include <Adafruit_NeoPixel.h>
#include <ESPmDNS.h>
#include <M5Unified.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <new>
#include <vector>

#include "efont_tw.h"
#include "volumio.h"
#include "i18n.h"

namespace i18n {
bool en = false;   // 画面の言葉を英語にするか（設定の「言語」、本体の記憶の lang）
}

namespace {

// ---------- 寸法（点） ----------
constexpr int W = 320, H = 240, M = 12;
constexpr int HEAD_Y = 6;                                          // 上の帯（字 12）は上 6〜18、ジャケットまでも 6
constexpr int ART = 140, ART_X = M, ART_Y = 24;
constexpr int TEXT_X = ART_X + ART + M, TEXT_W = W - M - TEXT_X;   // 164〜308
// 画面のボタン（おまかせ・いいね）。文字の列（164〜308）に、左・間・右の空きを同じ 24 にして並べる。下はジャケットの下にそろえる
constexpr int BTN = 36, BTN_Y = ART_Y + ART - BTN, BTN_GAP = (TEXT_W - 2 * BTN) / 3;
constexpr int BTN_X[2] = {TEXT_X + BTN_GAP, TEXT_X + 2 * BTN_GAP + BTN};   // 188・248
// DAC の音量も動かせるときは、3つ目（スピーカー）を足して、空きを同じ 9 にする：173・218・263
constexpr int BTN3_GAP = (TEXT_W - 3 * BTN) / 4;
bool volumeBtn = false;
int btnCount() { return volumeBtn ? 3 : 2; }
int btnX(int i) { return volumeBtn ? TEXT_X + BTN3_GAP + i * (BTN + BTN3_GAP) : BTN_X[i]; }
constexpr int BAR_Y = 176, TIME_Y = 186, RULE_Y = 210, ICON_Y = 225;
constexpr int ICON_X[3] = {53, 160, 267};                          // 赤い点の真上（画面の3等分の中央）

// ---------- 色 ----------
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
constexpr uint16_t C_WHITE = rgb(255, 255, 255);
constexpr uint16_t C_ARTIST = rgb(205, 205, 212);
constexpr uint16_t C_ALBUM = rgb(140, 140, 150);
constexpr uint16_t C_SMALL = rgb(195, 195, 200);
constexpr uint16_t C_TRACK = rgb(80, 80, 92);
constexpr uint16_t C_BG = rgb(20, 20, 22);       // 探している・設定の画面の背景

// ---------- 明るさと時間 ----------
constexpr uint8_t BRIGHT = 120, DIM = 30;
constexpr uint32_t DIM_MS = 120000, OFF_MS = 600000;               // 電池のとき：2分で暗く、10分で消す
constexpr uint32_t DIM_MS_USB = 300000;                            // USB につないでいるとき：5分で暗く、流れている間は消さない
constexpr uint32_t OFF_MS_USB_PAUSED = 600000;                     // USB でも、止まったまま 10 分たったら消す（焼き付き対策）
constexpr uint32_t SHIFT_MS = 120000;                              // 2分ごとに画面全体を 1 点ずらす（焼き付き対策）

M5Canvas canvas(&M5.Display);   // 画面全体を1枚の絵に描いてから写す（ちらつかないように）
M5Canvas art(&M5.Display);
M5Canvas spare(&M5.Display);    // 画面全体をもう1枚。一覧が降りてくる・切り替わる間、動かす前の画面を置いておく
uint32_t artVersion = 0;
uint16_t bg[H];                 // 背景のグラデーション（行ごとの色）

Adafruit_NeoPixel leds(10, 25, NEO_GRB + NEO_KHZ800);   // M5GO Bottom2 の左右5つずつの LED（G25）
// LED を使うか（設定の「LED」、本体の記憶の led）。M5GO Bottom2 が無い人や、G25 を別のものに使う人は切れる。
// 切っているときは G25 に何も送らない
bool ledsOn = true;
bool ledsBegun = false;
Preferences prefs;
String apName;

// 画面の様子
enum class Screen { Off, Dim, On };
Screen screen = Screen::On;
uint32_t lastInput = 0;

// 知らせ
volumio::Toast toast;
uint32_t toastUntil = 0;

// 流れる文字
String shownTitle;
uint32_t marqueeStart = 0;
bool marqueeActive = false;

// 振動
uint32_t vibeUntil = 0;

// LED と電池
uint32_t sweepUntil = 0;
// 画面のどこをさわったか
enum Hit { H_NONE, H_SHUFFLE, H_LIKE, H_TAP, H_EDGE_PREV, H_EDGE_NEXT, H_TEXT, H_ALBUMS, H_VOLUME, H_SEEK, H_PREV, H_TOGGLE, H_NEXT };
int seekPreview = -1;    // 再生位置をなぞっている間の秒（-1 はなぞっていない）
// 前の曲・次の曲の長押しで、再生位置を戻す・進める（押している間は seekPreview を動かし、離したらそこへ飛ぶ）
int scrubDir = 0;        // -1 戻す・1 進める・0 していない
bool scrubTouch = false; // 画面の帯の絵を押している（false なら下の赤い点）
uint32_t scrubStart = 0, scrubStepAt = 0;
Hit pressed = H_NONE;    // 押している所（光らせる）
uint32_t tapAt = 0;      // 1回たたいて離した時刻（2回目を待っている間）
// 最後にジャケットをたたいた所。続けてたたく指が少しずれて境目をまたいでも、同じ所をたたいたことにする
Hit coverTap = H_NONE;
int coverTapX = 0;
uint32_t coverTapAt = 0;

// 短いタップの取りこぼし対策。画面を描いて送っている間（1 こま 30〜40 ms）は M5.update() が呼ばれないので、
// その間に触れて離した短いタップは、M5Unified からは見えない。描く途中で触れているかを直接のぞいておき、
// 次の M5.update() で押されたことになっていなければ、そこを短くたたいたとみなす
struct QuickTouch {
  bool seen = false;
  int x = 0, y = 0;      // 触れた所
  int lx = 0, ly = 0;    // 最後に触れていた所（描いている間に素早くなぞったのを、たたいたと間違えない）
};
QuickTouch quick;
// 今の1回の触れ方が始まった所。描いている間に触れ始めたときは、M5Unified より先にのぞいた所を使う
// （M5Unified の base は、描き終わったときの指の所なので、素早くなぞると 20 点ほどずれる）
int originX = 0, originY = 0;
uint32_t touchSeenAt = 0;   // M5Unified が最後に触れていると見た時刻（離した直後の名残を、新しいタップと間違えない）
void peekTouch() {
  lgfx::touch_point_t tp;
  if (!M5.Display.getTouch(&tp, 1)) return;
  if (!quick.seen) {
    quick.seen = true;
    quick.x = tp.x;
    quick.y = tp.y;
  }
  quick.lx = tp.x;
  quick.ly = tp.y;
}
// 押したのは見えたのに、動いた所を見る前に離されたか（描いている間に素早くなぞった）。たたいたと間違えないため
bool sweptUnseen(int far) {
  return quick.seen && max(abs(quick.lx - originX), abs(quick.ly - originY)) >= far;
}
// 描いている間に触れて、もう離している（M5Unified は触れたことを知らない）
bool quickOnly(const m5::Touch_Class::touch_detail_t& t) {
  return quick.seen && millis() - touchSeenAt > 150 && !t.isPressed() && !t.wasReleased() && !M5.BtnA.isPressed() &&
         !M5.BtnB.isPressed() && !M5.BtnC.isPressed();
}
constexpr uint32_t DOUBLE_MS = 300;   // 離してからこの間に次を押したら2回たたき
// 赤い点を押したか。赤い点から画面へ指を滑らせると、点から離れた所で「押した」になってしまうので、それは数えない
bool dotClicked(const m5::Button_Class& b) {
  const auto& t = M5.Touch.getDetail();
  return b.wasClicked() && !t.isPressed() && t.base_y - t.y < 20;
}
uint32_t pressAt = 0;    // 押し始めた時刻（長押しを見分ける）
constexpr uint32_t LONG_MS = 550;     // これより長く押し続けたら長押し

// なぞる操作。CM4Stack の画面（Glimpse）と同じ決まり：10 点動いた所で縦か横かを決め、離すまで変えない。
// 辺の 1/3 を超えるか、素早く（0.35 点／ミリ秒 以上で）離したら動かし、足りなければ元に戻す。
// Core2 も CM4Stack も 2.0 インチの 240×320 なので、同じ点の数が同じ長さになる
constexpr int DRAG_PX = 10, COVER_GO = ART / 3;
constexpr float FLICK_V = 0.35f;
bool gestureOk = false;               // 今の1回の触れ方を、なぞる操作に使ってよいか（画面を戻すだけの1回目や、バーの上では使わない）

// 指の速さ（点／ミリ秒）。止めてから離すと 0 に近づく
struct Speed {
  float v = 0, last = 0;
  uint32_t at = 0;
  // 触れてからここまでの平均で始める。次の画面を描いている間（80 ms ほど）に離しても、素早くなぞったと分かる
  void start(float pos, float moved = 0, uint32_t since = 0) {
    at = millis();
    v = since ? moved / max<uint32_t>(at - since, 10) : 0;
    last = pos;
  }
  void feed(float pos) {
    uint32_t now = millis();
    if (now - at < 15) return;
    v = 0.7f * (pos - last) / (now - at) + 0.3f * v;
    last = pos;
    at = now;
  }
};
// 離したとき、動かすか（moved は動かす向きの距離、v はその向きの速さ）
bool goes(float moved, float v, int far) { return v >= FLICK_V || (moved >= far && v > -FLICK_V); }

// 左右になぞる曲送り：ジャケットが指についてきて、離すと外へ抜け、曲が替わったら反対側から入ってくる
struct Cover {
  enum Phase { Still, Drag, Out, Wait, In, Back } phase = Still;
  float x = 0;                        // ジャケットのずれ（点）
  int dir = 1;                        // 1 次の曲（左へ）・-1 前の曲（右へ）
  uint32_t at = 0;
  String uri, title;                  // 送る前の曲（替わったかを見る）
  int position = 0;
  uint32_t art = 0;
  String nextArt;                     // 次の曲のジャケット（分かるときだけ。なぞる間、となりに見せる）
  bool peek = false;                  // となりのジャケットを見せている
  Speed speed;
} cover;
constexpr int COVER_GAP = 12;         // となりのジャケットとの間
// ジャケットをたたく所：左から 56・52・56 点（約 7 mm ずつ）で、前の曲・再生／一時停止・次の曲。
// 指で押すには小さめなので、端はジャケットの外の余白（12）まで押せるようにする
bool noSong = false;                   // 曲が選ばれていない（文字の所に、流し始めるボタンを出している）
constexpr int PICK_H = 44, PICK_Y[2] = {ART_Y + ART - 2 * PICK_H - 8, ART_Y + ART - PICK_H};   // そのボタン（下はジャケットの下にそろえる）
constexpr int EDGE = 44;              // ジャケットの中での端の幅
constexpr uint32_t MARK_MS = 4000;    // 触ってから、端の印を出しておく時間

bool lDirty = true;                    // 歌詞の画面を描き直す

// 一覧が上から降りてくる・上へ戻る（Sheet）、「次の曲」と「アルバム」が左右に入れ替わる（Tabs）。
// 毎こま描き直すと遅いので、動かす前と後の画面を1枚ずつ描いておき、ずらして送るだけにする
struct Slide {
  enum Kind { None, Sheet, Tabs, Lyrics } kind = None;
  bool drag = false;                  // 指についている（false なら離したあとの動き）
  float pos = 0, to = 0;              // Sheet は一覧の下の端の高さ、Tabs は動いた幅、Lyrics は歌詞が下から出ている高さ
  int shown = 0;                      // 画面に出ている pos
  int dir = 1;                        // Tabs：1 アルバムへ（左へ動く）・-1 次の曲へ
  uint32_t at = 0;
  M5Canvas *over = nullptr, *under = nullptr;
  Speed speed;
} slide;
float slideScroll = 0;                // Tabs：やめたときに戻す、元の一覧の送った量

// 見えない操作の知らせ（「↓ 次の曲・アルバム」）。使うまでの最初の 4 回だけ、画面がついたときに 4.5 秒出す
constexpr uint8_t HINT_TIMES = 4, HINT_KNOWN = 9;
uint8_t hintCount = 0;                // 本体の記憶の hint
uint32_t hintUntil = 0;
bool hintDue = true;                  // 次に再生の画面が出たら知らせる
uint8_t lyricHints = 0;               // 「▲ 歌詞」を出した回数（本体の記憶の hintL）
bool hintLyrics = false;              // 今出しているのは「▲ 歌詞」

// 次に流れる曲の一覧
enum class View { Player, Queue, Lyrics, Volume, Settings };
View view = View::Player;
uint32_t queueTouchedAt = 0;          // 一覧を最後にさわった時刻
int queuePressed = -1;                // 一覧で押している行（0〜）、帯の絵は Q_STRIP〜
constexpr int Q_Y = 36, Q_ROW = 43, Q_ROWS = 4;   // 一覧の行：上 36 から 43 ずつ、見えるのは 4 行（208 まで）。見出しは 0〜36
constexpr int Q_BOTTOM = Q_Y + Q_ROW * Q_ROWS;
// さわった所の番号：行とアルバムは 0〜。ほかは、アルバムが何百枚あっても重ならない大きな番号にする
constexpr int Q_PICK = 9000;           // 次の曲が無いときのボタン（9000 おまかせで流す・9001 アルバムを選ぶ）
constexpr int Q_PICK_Y = 112, Q_PICK_W = (W - 3 * M) / 2;
constexpr int Q_STOP = 9010;           // 「この曲で止める」の行（次の曲のいちばん上）
bool qStop = false;                    // その行を出している
constexpr int Q_STRIP = 9100;          // 一覧の下の帯の絵（9100〜9102）
volumio::QItem* qItems = nullptr;     // 画面の側の写し（一覧が新しくなったときだけ写し直す）
int qCount = 0;
bool qReady = false, qFailed = false;
uint32_t qVersion = 0;
int qListPos = -1;                    // 一覧を取ったときの今の曲の位置
bool qShowing = false;                // 今の曲に合った一覧を出している（行をたたける）
float qScroll = 0;                    // なぞって送った量（点）
float qScrollStart = 0;
bool qDragging = false;
bool qPulled = false;                 // 端を越えて引っぱった（離すと戻る）
uint32_t qPullAt = 0;
float qVel = 0;                       // なぞって離したあとの勢い（点／ミリ秒）。少しずつ弱まりながら送り続ける
uint32_t qVelAt = 0;
float qLastScroll = 0;                // 勢いを測るための、少し前の送った量と時刻
uint32_t qLastAt = 0;
int flashIcon = 0;       // ジャケットの上に一瞬出す絵（1 再生・2 一時停止・3 いいね・4 いいねを外す）
uint32_t flashUntil = 0;
bool lowBattery = false;
bool onUsb = false;      // USB から電気が来ているか（10秒ごとに見る）
int batteryLevel = -1;

// ---------- 小さな道具 ----------
void buzz(uint32_t ms = 60) {
  M5.Power.setVibration(140);
  vibeUntil = millis() + ms;
}

void setScreen(Screen s) {
  if (s == screen) return;
  if (s == Screen::Off) {
    M5.Display.setBrightness(0);
    M5.Display.sleep();
  } else {
    if (screen == Screen::Off) M5.Display.wakeup();
    M5.Display.setBrightness(s == Screen::Dim ? DIM : BRIGHT);
  }
  screen = s;
  volumio::setSlow(s == Screen::Off);
  // 画面が出ている間は Wi-Fi の省電力を切る（ジャケットの読み込みが数倍速くなる）。消えたら省電力に戻す
  WiFi.setSleep(s == Screen::Off);
  if (s == Screen::On) {
    volumio::pollSoon();
    hintDue = true;
  }
}

// 操作があったとき。消えている・暗いときは、最初の1回は画面を戻すだけにする
bool wake() {
  lastInput = millis();
  if (screen != Screen::On) {
    setScreen(Screen::On);
    return false;
  }
  return true;
}

void showToast(const String& text, const String& sub = "", uint32_t ms = 1600) {
  toast.text = text;
  toast.sub = sub;
  toastUntil = millis() + (sub.length() ? 3000 : ms);
}

void rgbOf(uint16_t p, uint8_t& r, uint8_t& g, uint8_t& b) {
  r = ((p >> 11) & 31) * 255 / 31;
  g = ((p >> 5) & 63) * 255 / 63;
  b = (p & 31) * 255 / 31;
}

void recolor() {   // ジャケットの平均の色を暗くして、上下のグラデーションにする
  uint32_t r = 0, g = 0, b = 0, n = 0;
  for (int y = 4; y < ART; y += 8)
    for (int x = 4; x < ART; x += 8) {
      uint8_t pr, pg, pb;
      rgbOf(art.readPixel(x, y), pr, pg, pb);
      r += pr, g += pg, b += pb, n++;
    }
  r /= n, g /= n, b /= n;
  for (int y = 0; y < H; y++) {
    float k = 0.5f - 0.3f * y / (H - 1);   // 上は 5 割、下は 2 割の明るさ
    bg[y] = rgb(r * k, g * k, b * k);
  }
}

uint16_t lighten(uint16_t c, float k) {   // 背景の色を少し明るくする（区切りの線）
  uint8_t r, g, b;
  rgbOf(c, r, g, b);
  return rgb(r + (255 - r) * k, g + (255 - g) * k, b + (255 - b) * k);
}

String clockText(uint32_t s) {
  char buf[12];
  snprintf(buf, sizeof(buf), "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
  return buf;
}

// ---------- 字 ----------
// 本体の日本語の字（lgfxJapanGothicP。IPA フォントを変換したもの）は第1水準の漢字までで、「琲」などの第2水準の漢字や、
// 中国語・韓国語の字が無い（無い字は四角になる）。無い字は efont の同じくらいの大きさの字で描く。
// 日本語・中国語（簡体字）・中国語（繁体字）・韓国語の順に探す
// 繁体字は、ほかの efont に無いよく使う字だけ（丸ごと入れると、ESP32 が読めるデータの上限 4MB を超える）
const lgfx::U8g2font efontTwMore_12(efont_tw_12), efontTwMore_16(efont_tw_16);
constexpr int FACES = 5;
struct Faces {
  const lgfx::IFont* f[FACES];             // 先のものから探す。f[0] はふつう本体の字
  int dy[FACES];
  int n;
  float size;                              // f[0] のほかの字を何倍で描くか（24 の字のときだけ、16 の字を 1.5 倍）
};


// 字があるかは、毎こま何百回も調べるので、最近調べた結果を覚えておく
bool hasGlyph(const lgfx::IFont* f, uint32_t cp) {
  if (cp > 0xFFFF) return false;
  struct Seen {
    const lgfx::IFont* f;
    uint16_t cp;
    bool has;
  };
  static Seen seen[512] = {};
  Seen& e = seen[(cp ^ ((uintptr_t)f >> 4)) & 511];
  if (e.f == f && e.cp == cp) return e.has;
  lgfx::FontMetrics m;
  f->getDefaultMetric(&m);
  e = {f, (uint16_t)cp, f->updateFontMetric(&m, (uint16_t)cp)};
  return e.has;
}

// UTF-8 の1字を読んで、p を次の字へ進める
uint32_t nextChar(const char*& p) {
  uint8_t c = *p;
  int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
  uint32_t cp = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
  int k = 1;
  for (; k < n && (p[k] & 0xC0) == 0x80; k++) cp = (cp << 6) | (p[k] & 0x3F);
  p += k;
  return cp;
}

bool isHan(uint32_t cp) {
  return cp >= 0x3400 && cp <= 0x9FFF;
}

// s を描くときに、字を探す順。かなが無く、日本語の字に無い漢字がある文字（「我的锅」など）は中国語とみて、
// 1字だけ形が変わらないよう、efont を先頭にする（簡体字の efont に全部あればそれ、無ければ日本語の efont から）
Faces facesFor(const lgfx::IFont* main, const String& s) {
  Faces r = {{main}, {0}, 1, 1};
  bool small = main == &fonts::lgfxJapanGothicP_12, big = main == &fonts::lgfxJapanGothicP_20;
  if (main == &fonts::lgfxJapanGothicP_24) r.size = 1.5f;
  if (!small && !big && r.size == 1 && main != &fonts::lgfxJapanGothicP_16) return r;
  const lgfx::IFont* more[FACES - 1] = {
      small ? &fonts::efontJA_12 : &fonts::efontJA_16, small ? &fonts::efontCN_12 : &fonts::efontCN_16,
      small ? &efontTwMore_12 : &efontTwMore_16, small ? &fonts::efontKR_12 : &fonts::efontKR_16};
  for (const lgfx::IFont* f : more) {
    r.f[r.n] = f;
    r.dy[r.n++] = big ? 2 : 0;             // 20 の字の行に 16 の字を置くので、上下の真ん中にそろえる
  }
  bool foreign = false, simplified = true;
  for (const char* p = s.c_str(); *p;) {
    uint32_t cp = nextChar(p);
    if (cp >= 0x3041 && cp <= 0x30FA) return r;   // かながあれば日本語
    if (!isHan(cp)) continue;
    if (!hasGlyph(r.f[0], cp) && !hasGlyph(r.f[1], cp)) foreign = true;
    if (!hasGlyph(r.f[2], cp)) simplified = false;
  }
  if (foreign) {
    int first = simplified ? 2 : 1;
    std::swap(r.f[0], r.f[first]);
    std::swap(r.dy[0], r.dy[first]);
  }
  return r;
}

// 今の字と、その倍率を替える（main でない字は、main が 24 のときだけ大きくする）
void useFace(const lgfx::IFont* f, const lgfx::IFont* main, float size) {
  canvas.setFont(f);
  canvas.setTextSize(f == main ? 1 : size);
}

// 文字を、同じ字の種類で描ける所ごとに分けて、順に渡す（each(切れ端, 上下のずれ)。渡すときには、その字に替えてある）。
// 英数字は本体の字。どの字にも無いものも本体の字に任せる
template <typename F>
void eachRun(const String& s, const lgfx::IFont* main, F each) {
  Faces fs = facesFor(main, s);
  String run;
  const lgfx::IFont* cur = main;
  int curDy = 0;
  auto flush = [&]() {
    if (!run.length()) return;
    useFace(cur, main, fs.size);
    each(run, curDy);
    run = "";
  };
  for (const char* p = s.c_str(); *p;) {
    const char* from = p;
    uint32_t cp = nextChar(p);
    const lgfx::IFont* f = main;
    int dy = 0;
    for (int i = 0; cp >= 0x80 && i < fs.n; i++) {
      if (!hasGlyph(fs.f[i], cp)) continue;
      f = fs.f[i];
      dy = fs.dy[i];
      break;
    }
    if (f != cur) flush();
    cur = f;
    curDy = dy;
    for (; from < p; from++) run += *from;
  }
  flush();
  useFace(main, main, 1);
}

// 今の字（setFont で決めたもの）での幅。無い字は、代わりに描く字の幅で数える
int textW(const String& s) {
  int w = 0;
  eachRun(s, canvas.getFont(), [&](const String& r, int) { w += canvas.textWidth(r); });
  return w;
}

// 左上を (x, y) にして描く。無い字は、ある字の種類で描く
void drawText(const String& s, int x, int y) {
  canvas.setTextDatum(top_left);
  eachRun(s, canvas.getFont(), [&](const String& r, int dy) {
    canvas.drawString(r, x, y + dy);
    x += canvas.textWidth(r);
  });
}

// 入りきらない文字は、輪のように流す。1.8秒止まってから左へ流し、後ろに 40 空けて続けた頭が元の位置に来たら、また止まる
constexpr int MQ_GAP = 40;
int marqueeOffset(int textW, int boxW) {
  if (textW <= boxW) return 0;
  marqueeActive = true;
  uint32_t cycle = textW + MQ_GAP, run = cycle * 28, total = 1800 + run;   // 1 秒に約 36 点
  uint32_t ph = (millis() - marqueeStart) % total;
  return ph < 1800 ? 0 : cycle * (ph - 1800) / run;
}

// 箱（左 x・幅 boxW）の中に1行を描く。入りきる文字は center なら真ん中、でなければ左に。入りきらない文字は輪のように流す。
// 字の大きさ・色・上下の位置は呼ぶ側で決めておく（setFont・setTextColor）
void drawMarquee(const String& s, int x, int y, int boxW, bool center, int clipY, int clipH) {
  int w = textW(s);
  canvas.setClipRect(x, clipY, boxW, clipH);
  if (w <= boxW) {
    drawText(s, center ? x + (boxW - w) / 2 : x, y);
  } else {
    int dx = x - marqueeOffset(w, boxW);
    drawText(s, dx, y);
    drawText(s, dx + w + MQ_GAP, y);   // 後ろに続けた2つ目が、流れ終わると頭の位置に来る
  }
  canvas.clearClipRect();
}

void drawLine(const String& s, const lgfx::IFont* font, uint16_t color, int boxY, int boxH, int fontPx) {
  canvas.setFont(font);
  canvas.setTextColor(color);
  // 入りきる文字は列の真ん中に（下のボタンと同じく左右の空きをそろえる）。入りきらない文字は左から流す
  drawMarquee(s, TEXT_X, boxY + (boxH - fontPx) / 2, TEXT_W, true, boxY, boxH);
}

// ---------- 絵（白い線と面だけで描く） ----------
void iconShuffle(int cx, int cy, uint16_t c) {   // 左右とも cx から 9 まで（丸の中で両側の空きが同じになる）
  for (int k = -1; k <= 1; k += 2) {
    canvas.drawWideLine(cx - 8, cy - 5 * k, cx - 4, cy - 5 * k, 1, c);
    canvas.drawWideLine(cx - 4, cy - 5 * k, cx + 3, cy + 5 * k, 1, c);
    canvas.drawWideLine(cx + 3, cy + 5 * k, cx + 6, cy + 5 * k, 1, c);
    canvas.fillTriangle(cx + 5, cy + 5 * k - 4, cx + 5, cy + 5 * k + 4, cx + 9, cy + 5 * k, c);
  }
}

void iconUndo(int cx, int cy, uint16_t c) {
  cy -= 1;
  canvas.fillArc(cx + 1, cy + 3, 8, 6, 180, 360, c);
  canvas.fillArc(cx + 1, cy + 3, 8, 6, 0, 40, c);
  canvas.fillTriangle(cx - 11, cy + 1, cx - 3, cy + 1, cx - 7, cy + 7, c);
}

void iconBusy(int cx, int cy, uint16_t c) {
  int a = (millis() / 3) % 360;
  canvas.fillArc(cx, cy, 8, 6, a, a + 270, c);
}

void iconPause(int cx, int cy, uint16_t c) {
  canvas.fillRect(cx - 6, cy - 7, 4, 15, c);
  canvas.fillRect(cx + 3, cy - 7, 4, 15, c);
}

// 三角は、幅の真ん中ではなく、重さの真ん中を cx に合わせる（幅で合わせると、丸の中で太いほうへ寄って見える）
void iconPlay(int cx, int cy, uint16_t c) { canvas.fillTriangle(cx - 4, cy - 8, cx - 4, cy + 8, cx + 9, cy, c); }

void iconHeart(int cx, int cy, bool filled, uint16_t c, uint16_t back) {
  cy += 1;                                  // 上のふくらみが重いので、下へ寄せて真ん中に見せる
  canvas.fillCircle(cx - 4, cy - 3, 5, c);
  canvas.fillCircle(cx + 4, cy - 3, 5, c);
  canvas.fillTriangle(cx - 9, cy - 1, cx + 9, cy - 1, cx, cy + 8, c);
  if (filled) return;
  canvas.fillCircle(cx - 4, cy - 3, 3, back);
  canvas.fillCircle(cx + 4, cy - 3, 3, back);
  canvas.fillTriangle(cx - 6, cy - 1, cx + 6, cy - 1, cx, cy + 5, back);
}

void iconWifi(int x, int y, uint16_t c) { canvas.fillArc(x, y, 0, 9, 225, 315, c); }   // 扇の要が (x, y)

void iconBattery(int x, int y, int level, bool low, uint16_t c) {
  canvas.drawRoundRect(x, y, 21, 11, 2, c);
  canvas.fillRect(x + 21, y + 3, 2, 5, c);
  int w = level < 0 ? 0 : max(2, 17 * level / 100);
  canvas.fillRect(x + 2, y + 2, w, 7, low ? rgb(255, 90, 95) : c);
}

void iconSpeaker(int cx, int cy, uint16_t c) {   // 左右とも cx から 9 まで
  canvas.fillRect(cx - 9, cy - 3, 5, 7, c);
  canvas.fillTriangle(cx - 8, cy, cx, cy - 8, cx, cy + 8, c);
  canvas.fillArc(cx, cy, 5, 4, 315, 45, c);
  canvas.fillArc(cx, cy, 9, 8, 315, 45, c);
}

void iconPrev(int cx, int cy, uint16_t c) {
  canvas.fillTriangle(cx - 1, cy - 7, cx - 1, cy + 7, cx - 9, cy, c);
  canvas.fillTriangle(cx + 7, cy - 7, cx + 7, cy + 7, cx - 1, cy, c);
}

void iconBack(int cx, int cy, uint16_t c) {   // 戻る（左向きの矢印）
  cx += 1;
  canvas.fillTriangle(cx - 9, cy, cx - 2, cy - 7, cx - 2, cy + 7, c);
  canvas.fillRect(cx - 3, cy - 1, 12, 3, c);
}

void iconNext(int cx, int cy, uint16_t c) {
  canvas.fillTriangle(cx + 1, cy - 7, cx + 1, cy + 7, cx + 9, cy, c);
  canvas.fillTriangle(cx - 7, cy - 7, cx - 7, cy + 7, cx + 1, cy, c);
}

// ---------- 画面 ----------
// 幅 maxW に入りきらない文字は、後ろを「…」にして縮める（今の字で数える）
// 「…」で囲まれた名前があるとき（「アルバム名」を流します など）は、囲みの中だけを縮めて、後ろの言葉は残す
String fitText(const String& s, int maxW) {
  if (textW(s) <= maxW) return s;
  String head, t = s, tail;
  int open = s.indexOf("「"), close = s.lastIndexOf("」");
  if (open < 0) {                           // 英語のとき（Playing “アルバム名” など）
    open = s.indexOf("“");
    close = s.lastIndexOf("”");
  }
  if (open >= 0 && close > open) {
    head = s.substring(0, open + 3);        // 「 も “ も 3 バイト
    t = s.substring(open + 3, close);
    tail = s.substring(close);
  }
  while (t.length()) {
    int i = t.length() - 1;                 // 最後の1字（UTF-8 の続きのバイトは飛ばす）を消す
    while (i > 0 && (t[i] & 0xC0) == 0x80) i--;
    t.remove(i);
    String cand = head + t + "…" + tail;
    if (textW(cand) <= maxW) return cand;
  }
  return head + "…" + tail;
}

void drawToast() {
  if (millis() >= toastUntil) return;
  constexpr uint16_t back = rgb(245, 245, 247), ink = rgb(23, 23, 26);
  // 枠は画面の左右 12 より内側に収める（中の余白は左右 16）。長いアルバム名などは後ろを「…」にする
  constexpr int maxText = W - 2 * M - 32;
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  String text = fitText(toast.text, maxText);
  int w1 = textW(text), w2 = 0;
  String sub;
  if (toast.sub.length()) {
    canvas.setFont(&fonts::lgfxJapanGothicP_12);
    sub = fitText(toast.sub, maxText);
    w2 = textW(sub);
  }
  int w = max(w1, w2);
  w += 32;
  int h = 12 + 20 + (toast.sub.length() ? 6 + 12 : 0) + 12;
  // 画面の上のほう（ジャケットと曲名の上）に出す。真ん中だと、画面のおまかせ・いいねのボタン（上 128〜164）を隠して、
  // 「6秒以内に元に戻せます」と出ている間に元に戻すボタンが見えなくなるため。知らせの上からでも、下のボタンは押せる
  int x = (W - w) / 2, y = ART_Y + 6;
  canvas.fillRoundRect(x, y, w, h, 6, back);
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  canvas.setTextColor(ink);
  drawText(text, (W - w1) / 2, y + 12 + 2);
  if (toast.sub.length()) {
    canvas.setFont(&fonts::lgfxJapanGothicP_12);
    canvas.setTextColor(rgb(85, 85, 92));
    drawText(sub, (W - w2) / 2, y + 12 + 20 + 6);
  }
}

// 全面の知らせ（Volumio を探している・Wi-Fi の設定）。全体を上下の真ん中に置く
void drawFull(bool wifiIcon, const String& title, const String& l1, const String& l2) {
  canvas.fillScreen(C_BG);
  int top = (H - (32 + 16 + 24 + 8 + 22 + 22)) / 2;
  if (wifiIcon) {
    canvas.fillArc(W / 2, top + 32, 0, 24, 225, 315, C_WHITE);
  } else {
    int a = (millis() / 3) % 360;
    canvas.fillArc(W / 2, top + 16, 16, 13, 0, 360, rgb(70, 70, 74));
    canvas.fillArc(W / 2, top + 16, 16, 13, a, a + 90, C_WHITE);
  }
  canvas.setTextDatum(top_center);
  canvas.setFont(&fonts::lgfxJapanGothicP_20);
  canvas.setTextColor(C_WHITE);
  canvas.drawString(title, W / 2, top + 32 + 16 + 2);
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  canvas.setTextColor(rgb(190, 190, 194));
  canvas.drawString(l1, W / 2, top + 32 + 16 + 24 + 8 + 3);
  canvas.drawString(l2, W / 2, top + 32 + 16 + 24 + 8 + 22 + 3);
}

// ジャケットの外の印。dir は向き（-1 左・1 右）。押している間は白く
void drawEdgeMark(int cx, int cy, int dir, bool on) {
  uint16_t c = on ? C_WHITE : C_SMALL;
  canvas.drawWideLine(cx - 2 * dir, cy - 9, cx + 2 * dir, cy, 1, c);
  canvas.drawWideLine(cx + 2 * dir, cy, cx - 2 * dir, cy + 9, 1, c);
}

// 流す曲が無いときの、字の入ったボタン。main は白い地（おすすめのほう）
void drawChoice(int x, int y, int w, int h, const char* text, bool main, bool on) {
  uint16_t back = main ? (on ? rgb(190, 190, 196) : rgb(245, 245, 247)) : lighten(bg[y + h / 2], on ? 0.32f : 0.14f);
  canvas.fillRoundRect(x, y, w, h, 8, back);
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  canvas.setTextColor(main ? rgb(23, 23, 26) : C_WHITE);
  canvas.setTextDatum(middle_center);
  canvas.drawString(text, x + w / 2, y + h / 2);
}

// ジャケットの枠（角の丸み 6。角の外は背景の色で塗る）。なぞっている間は中のジャケットがずれて、空いた所に曲送りの絵が見える
void drawCover() {
  if (cover.phase != Cover::Still) {
    canvas.setClipRect(ART_X, ART_Y, ART, ART);
    for (int y = ART_Y; y < ART_Y + ART; y++) canvas.drawFastHLine(ART_X, y, ART, lighten(bg[y], 0.08f));
    // 次の曲が分かるときは、となりにそのジャケット。分からないときは曲送りの絵（離せば送る所まで来たら明るくなる）
    int side = cover.phase == Cover::Wait ? 0 : (int)cover.x + ART + COVER_GAP;
    cover.peek = cover.dir > 0 && cover.phase != Cover::In && cover.nextArt.length() &&
                 volumio::drawThumb(cover.nextArt, canvas, ART_X + side, ART_Y, ART);
    if (!cover.peek) {
      uint16_t c = fabsf(cover.x) >= COVER_GO ? C_WHITE : C_ALBUM;
      if (cover.dir > 0) iconNext(ART_X + ART - 24, ART_Y + ART / 2, c);
      else iconPrev(ART_X + 24, ART_Y + ART / 2, c);
    }
    if (cover.phase != Cover::Wait) art.pushSprite(&canvas, ART_X + (int)cover.x, ART_Y);
    canvas.clearClipRect();
  } else {
    art.pushSprite(&canvas, ART_X, ART_Y);
  }
  // 端をたたける印（触ってから 4 秒だけ）：ジャケットを隠さないよう、左右の外の空き（幅 12）の真ん中に細い山形で出す
  if (!noSong && cover.phase != Cover::Drag && millis() - lastInput < MARK_MS) {
    int y = ART_Y + ART / 2;
    drawEdgeMark(ART_X / 2, y, -1, pressed == H_EDGE_PREV);
    drawEdgeMark(ART_X + ART + M / 2, y, 1, pressed == H_EDGE_NEXT);
  }
  for (int dy = 0; dy < 6; dy++)
    for (int dx = 0; dx < 6; dx++) {
      int ox = 6 - dx, oy = 6 - dy;
      if (ox * ox + oy * oy <= 36) continue;
      canvas.drawPixel(ART_X + dx, ART_Y + dy, bg[ART_Y + dy]);
      canvas.drawPixel(ART_X + ART - 1 - dx, ART_Y + dy, bg[ART_Y + dy]);
      canvas.drawPixel(ART_X + dx, ART_Y + ART - 1 - dy, bg[ART_Y + ART - 1 - dy]);
      canvas.drawPixel(ART_X + ART - 1 - dx, ART_Y + ART - 1 - dy, bg[ART_Y + ART - 1 - dy]);
    }
}

// 見えない操作の知らせ：上の帯の真ん中（「Volumio」と電池の間）
void drawHint() {
  if (hintDue) {
    hintDue = false;
    hintLyrics = false;
    int cnt;
    uint32_t ver;
    volumio::Words k = volumio::lyrics(cnt, ver);
    if (hintCount < HINT_TIMES) {
      hintUntil = millis() + 4500;
      prefs.putUChar("hint", ++hintCount);
    } else if (lyricHints < HINT_TIMES && (k == volumio::Words::Time || k == volumio::Words::Text)) {
      hintLyrics = true;                     // 一覧を覚えたあとで、歌詞のある曲のときに
      hintUntil = millis() + 4500;
      prefs.putUChar("hintL", ++lyricHints);
    } else if (lyricHints < HINT_TIMES && k == volumio::Words::Wait) {
      hintDue = true;                        // 歌詞があるか分かってから決める
    }
  }
  if (millis() >= hintUntil) return;
  const char* s = hintLyrics ? TR("歌詞", "Lyrics") : TR("次の曲・アルバム", "Up next, Albums");
  canvas.setFont(&fonts::lgfxJapanGothicP_12);
  canvas.setTextColor(C_WHITE);
  canvas.setTextDatum(top_left);
  int x = (W - (canvas.textWidth(s) + 14)) / 2;
  if (hintLyrics) canvas.fillTriangle(x, HEAD_Y + 9, x + 8, HEAD_Y + 9, x + 4, HEAD_Y + 3, C_WHITE);
  else canvas.fillTriangle(x, HEAD_Y + 3, x + 8, HEAD_Y + 3, x + 4, HEAD_Y + 9, C_WHITE);
  canvas.drawString(s, x + 14, HEAD_Y);
}
void knowHint() {                     // なぞって（曲名をたたいて）開けたら、もう知らせない
  hintUntil = 0;
  if (hintCount == HINT_KNOWN) return;
  hintCount = HINT_KNOWN;
  prefs.putUChar("hint", hintCount);
}
void knowLyricHint() {                // 上になぞって歌詞を開けたら、もう知らせない
  hintUntil = 0;
  if (lyricHints == HINT_KNOWN) return;
  lyricHints = HINT_KNOWN;
  prefs.putUChar("hintL", lyricHints);
}

Hit btnHit(int i) { return i == 0 ? H_SHUFFLE : i == 1 ? H_LIKE : H_VOLUME; }

void drawPlayer(const volumio::Now& n) {
  marqueeActive = false;
  for (int y = 0; y < H; y++) canvas.drawFastHLine(0, y, W, bg[y]);

  // 上の帯（上 6〜18）
  canvas.setFont(&fonts::lgfxJapanGothicP_12);
  canvas.setTextColor(C_SMALL);
  canvas.setTextDatum(top_left);
  canvas.drawString("Volumio", M, HEAD_Y);
  iconBattery(W - M - 23, HEAD_Y + 1, batteryLevel, lowBattery, C_SMALL);
  iconWifi(W - M - 23 - 6 - 7, HEAD_Y + 11, C_SMALL);

  noSong = !n.title.length();
  drawCover();
  drawHint();
  peekTouch();

  // 曲名・アーティスト・アルバム（3行 72 点を、ジャケットの上からボタンの上 4 までの真ん中に）
  if (n.title != shownTitle) {
    shownTitle = n.title;
    marqueeStart = millis();
  }
  if (noSong) {
    // 曲が無いとき：ここからすぐ流し始められるように、ボタンを2つ
    canvas.setFont(&fonts::lgfxJapanGothicP_12);
    canvas.setTextColor(C_SMALL);
    canvas.setTextDatum(middle_center);
    canvas.drawString(TR("曲が選ばれていません", "No song selected"), TEXT_X + TEXT_W / 2, (ART_Y + PICK_Y[0]) / 2);
    const char* mix = volumio::busy() ? TR("選んでいます", "Picking songs")
                      : millis() < volumio::undoUntil() ? TR("元に戻す", "Undo") : TR("おまかせで流す", "Play a mix");
    drawChoice(TEXT_X, PICK_Y[0], TEXT_W, PICK_H, mix, true, pressed == H_SHUFFLE);
    drawChoice(TEXT_X, PICK_Y[1], TEXT_W, PICK_H, TR("アルバムを選ぶ", "Pick an album"), false, pressed == H_ALBUMS);
  } else {
    int y = ART_Y + (BTN_Y - 4 - ART_Y - 72) / 2;
    drawLine(n.title, &fonts::lgfxJapanGothicP_20, C_WHITE, y, 24, 20);
    bool until = volumio::remote().until;   // 「この曲で止める」の間は、アーティストの所に出す（Glimpse と同じ）
    drawLine(until ? String(TR("この曲で停止", "Stops after this")) : n.artist, &fonts::lgfxJapanGothicP_16, until ? C_WHITE : C_ARTIST,
             y + 30, 20, 16);
    drawLine(n.album, &fonts::lgfxJapanGothicP_16, C_ALBUM, y + 52, 20, 16);

    // 画面のボタン：おまかせ（直後の6秒は「元に戻す」）・いいね・音量（動かせるときだけ）
    for (int i = 0; i < btnCount(); i++) {
      int cx = btnX(i) + BTN / 2, cy = BTN_Y + BTN / 2;
      canvas.fillCircle(cx, cy, BTN / 2, lighten(bg[cy], pressed == btnHit(i) ? 0.32f : 0.14f));
    }
    int sx = btnX(0) + BTN / 2, hx = btnX(1) + BTN / 2, by = BTN_Y + BTN / 2;
    if (volumeBtn) iconSpeaker(btnX(2) + BTN / 2, by, C_WHITE);
    if (volumio::busy()) iconBusy(sx, by, C_WHITE);
    else if (millis() < volumio::undoUntil()) iconUndo(sx, by, C_WHITE);
    else iconShuffle(sx, by, C_WHITE);
    iconHeart(hx, by, n.liked, C_WHITE, lighten(bg[by], pressed == H_LIKE ? 0.32f : 0.14f));
    // ハートを押し続けている間、まわりに輪が満ちていく（満ちたら、いいねした曲からおまかせ）
    uint32_t held = millis() - pressAt;
    if (pressed == H_LIKE && held > 150) {
      float k = min(1.0f, (held - 150) / float(LONG_MS - 150));
      canvas.fillArc(hx, by, BTN / 2 + 4, BTN / 2 + 2, 270, 270 + 360 * k, C_WHITE);
    }
  }

  // 再生位置（取ったあとは手元で進めて見せる）
  uint32_t pos = n.seekMs / 1000;
  if (n.playing) pos = (n.seekMs + (millis() - n.fetchedAt)) / 1000;
  if (n.durationS) pos = min(pos, n.durationS);
  if (seekPreview >= 0) pos = seekPreview;   // なぞっている間は、指の所を出す
  canvas.fillRoundRect(M, BAR_Y, W - 2 * M, 4, 2, C_TRACK);
  if (n.durationS) canvas.fillRoundRect(M, BAR_Y, (W - 2 * M) * pos / n.durationS, 4, 2, C_WHITE);
  if (seekPreview >= 0 && n.durationS) canvas.fillCircle(M + (W - 2 * M) * pos / n.durationS, BAR_Y + 2, 6, C_WHITE);
  canvas.setFont(&fonts::lgfxJapanGothicP_12);
  canvas.setTextColor(C_SMALL);
  canvas.setTextDatum(top_left);
  canvas.drawString(clockText(pos), M, TIME_Y);
  canvas.setTextDatum(top_right);
  canvas.drawString(n.durationS ? clockText(n.durationS) : String("--:--"), W - M, TIME_Y);

  // 下の細い帯（赤い点の真上に絵だけ）
  canvas.drawFastHLine(0, RULE_Y, W, lighten(bg[RULE_Y], 0.12f));
  if (pressed >= H_PREV) canvas.fillCircle(ICON_X[pressed - H_PREV], ICON_Y, 14, lighten(bg[ICON_Y], 0.24f));
  iconPrev(ICON_X[0], ICON_Y, C_WHITE);
  if (n.playing) iconPause(ICON_X[1], ICON_Y, C_WHITE);
  else iconPlay(ICON_X[1], ICON_Y, C_WHITE);
  iconNext(ICON_X[2], ICON_Y, C_WHITE);

  // たたいたときの合図：ジャケットの真ん中に一瞬、大きな絵を出す
  if (millis() < flashUntil) {
    int cx = ART_X + ART / 2, cy = ART_Y + ART / 2;
    canvas.fillCircle(cx, cy, 28, rgb(24, 24, 28));
    if (flashIcon == 1) canvas.fillTriangle(cx - 7, cy - 13, cx - 7, cy + 13, cx + 14, cy, C_WHITE);
    if (flashIcon == 2) {
      canvas.fillRect(cx - 10, cy - 12, 7, 25, C_WHITE);
      canvas.fillRect(cx + 4, cy - 12, 7, 25, C_WHITE);
    }
    if (flashIcon >= 3) {
      cy += 2;                              // iconHeart と同じ理由
      canvas.fillCircle(cx - 7, cy - 5, 8, C_WHITE);
      canvas.fillCircle(cx + 7, cy - 5, 8, C_WHITE);
      canvas.fillTriangle(cx - 15, cy - 2, cx + 15, cy - 2, cx, cy + 14, C_WHITE);
      if (flashIcon == 4) {   // 外したときは中を抜く
        uint16_t d = rgb(24, 24, 28);
        canvas.fillCircle(cx - 7, cy - 5, 5, d);
        canvas.fillCircle(cx + 7, cy - 5, 5, d);
        canvas.fillTriangle(cx - 11, cy - 2, cx + 11, cy - 2, cx, cy + 10, d);
      }
    }
  }

  drawToast();
}

// ---------- 長押しの一覧（次に流れる曲・アルバム） ----------
// 上の 0〜32 は「次の曲」「アルバム」の切り替え。画面の左半分・右半分がそれぞれの押せる所（字 16 と数 12、今のほうに下線）。
// 次の曲は、上 32 から 44 ずつ 4 行。下の細い帯は 戻る・再生／一時停止・次の曲。
// 行は、左 12 に 36 角の小さなジャケット（上下 4 空ける）、その右 10 から名前 16 とアーティスト 12。
// アルバムは、88 角のジャケットを 3 列（左右 12・間 16）に並べ、その下 4 にアルバム名 12（入りきらなければ輪のように流す）。
// 1 段は 116（ジャケット 88・名前の箱 16・下の空き 12）で、上下になぞって送る。
// ジャケットは見えている所から、読めたものから出る（読むのは別のタスク。まだのときは無地の四角）
constexpr int Q_THUMB = 36, Q_TEXT_X = M + Q_THUMB + 10;
constexpr int A_COLS = 3, A_COVER = 88, A_GAP = 16, A_ROW = 116, A_PAD = 8;   // A_PAD は一番上の段の上の空き
constexpr int A_NAME_Y = A_COVER + 4, A_NAME_H = 16;
enum class QTab { Next, Albums };
QTab qTab = QTab::Next;
int aCount = 0;                        // アルバムの数（まだなら 0）
bool aFailed = false, aRequested = false;
uint32_t aVersion = 0;

// 一覧の写しを新しくする（変わったときだけ）
void refreshQueue() {
  uint32_t v = volumio::queueVersion();
  if (v != qVersion) {
    qVersion = v;
    qReady = volumio::queueSnapshot(qItems, qCount, qFailed, qListPos);
  }
  uint32_t av = volumio::albumsVersion();
  if (av != aVersion) {
    aVersion = av;
    aCount = volumio::albumCount(aFailed);
  }
}

int rowCount() { return qTab == QTab::Next ? (qShowing ? qCount : 0) : aCount; }

bool rowAt(int i, String& title, String& artist, String& art) {
  if (qTab == QTab::Albums) return volumio::albumAt(i, title, artist, art);
  if (!qShowing || i >= qCount) return false;
  title = qItems[i].title;
  artist = qItems[i].artist;
  art = qItems[i].art;
  return true;
}

int headRows() { return qTab == QTab::Next && qStop && rowCount() ? 1 : 0; }   // 曲の上に置く行（「この曲で止める」）

int contentHeight() {
  int n = rowCount();
  if (qTab == QTab::Next) return (n + headRows()) * Q_ROW;
  return n ? A_PAD + (n + A_COLS - 1) / A_COLS * A_ROW : 0;
}
float maxScroll() { return max(0, contentHeight() - (Q_BOTTOM - Q_Y)); }

int tileX(int i) { return M + (i % A_COLS) * (A_COVER + A_GAP); }
int tileY(int i) { return Q_Y + A_PAD + (i / A_COLS) * A_ROW - (int)qScroll; }

// 正方形の角を半径 r で丸く見せる（角の外を背景の色で塗る）。上下の見えない所は塗らない
void roundCorners(int x, int y, int size, int r) {
  for (int dy = 0; dy < r; dy++)
    for (int dx = 0; dx < r; dx++) {
      int ox = r - dx, oy = r - dy;
      if (ox * ox + oy * oy <= r * r) continue;
      int ys[2] = {y + dy, y + size - 1 - dy};
      for (int yy : ys) {
        if (yy < Q_Y || yy >= Q_BOTTOM) continue;
        canvas.drawPixel(x + dx, yy, bg[yy]);
        canvas.drawPixel(x + size - 1 - dx, yy, bg[yy]);
      }
    }
}

// アルバムを開いたら、今流れているアルバムの所まで送って枠で囲む。
// 今のアルバムは、名前（と、あればアーティスト）が今の曲と同じものを探す。一覧か今の曲が変わったときだけ探し直す
bool aWantCenter = false;              // 次に描くときに、今のアルバムの所へ送る
int aCurrent = -1;                     // 今流れているアルバムの番号（無ければ -1）
String aCurrentKey;                    // 探したときの「一覧の版・アルバム名・アーティスト」

void findCurrentAlbum(const volumio::Now& n) {
  String key = String(aVersion) + "\n" + n.album + "\n" + n.artist;
  if (key == aCurrentKey) return;
  aCurrentKey = key;
  aCurrent = -1;
  if (!n.album.length()) return;
  int nameOnly = -1;
  for (int i = 0; i < aCount; i++) {
    String title, artist, art;
    if (!volumio::albumAt(i, title, artist, art) || title != n.album) continue;
    if (artist == n.artist) {
      aCurrent = i;
      return;
    }
    if (nameOnly < 0) nameOnly = i;      // アーティストの書き方が違うときのために、名前だけ合うものも覚えておく
  }
  aCurrent = nameOnly;
}

// ---------- 頭文字で飛ぶ（アルバム） ----------
// 右の端（幅 16）を上下になぞると、頭文字の区切りへ飛ぶ。真ん中に大きく頭文字を出す。
// 頭文字は英字は大文字、数字と記号は「#」、かなは あ・か・さ… の行、ほかは「他」。並びは Volumio の一覧のまま
// （続けて同じ頭文字のアルバムを1つの区切りにする）
constexpr int A_INDEX_W = 16;
struct Section {
  int start;
  String label;
};
std::vector<Section> aSections;
uint32_t aSectionsVersion = 0;
bool aScrubbing = false;
String aScrubLabel;

String initialOf(const String& s) {
  const char* p = s.c_str();
  while (*p == ' ' || *p == '\t') p++;
  uint8_t c = *p;
  if (!c) return "#";
  if (c < 0x80) {
    if (isalpha(c)) return String((char)toupper(c));
    return "#";
  }
  int n = c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
  uint32_t cp = n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
  for (int k = 1; k < n && p[k]; k++) cp = (cp << 6) | (p[k] & 0x3F);
  if (cp >= 0xFF21 && cp <= 0xFF3A) return String((char)('A' + cp - 0xFF21));   // 全角の英字
  if (cp >= 0xFF41 && cp <= 0xFF5A) return String((char)('A' + cp - 0xFF41));
  if (cp >= 0xFF10 && cp <= 0xFF19) return "#";
  if (cp >= 0x30A1 && cp <= 0x30F6) cp -= 0x60;                                   // カタカナはひらがなに
  if (cp >= 0x3041 && cp <= 0x3096) {
    static const char* rows[][2] = {{"ぁあぃいぅうぇえぉおゔ", "あ"}, {"かがきぎくぐけげこごゕゖ", "か"}, {"さざしじすずせぜそぞ", "さ"},
                                    {"ただちぢっつづてでとど", "た"}, {"なにぬねの", "な"}, {"はばぱひびぴふぶぷへべぺほぼぽ", "は"},
                                    {"まみむめも", "ま"}, {"ゃやゅゆょよ", "や"}, {"らりるれろ", "ら"}, {"ゎわゐゑをん", "わ"}};
    char u[4] = {(char)(0xE0 | (cp >> 12)), (char)(0x80 | ((cp >> 6) & 0x3F)), (char)(0x80 | (cp & 0x3F)), 0};
    for (auto& r : rows)
      if (strstr(r[0], u)) return r[1];
  }
  return TR("他", "…");
}

void buildSections() {
  if (aSectionsVersion == aVersion) return;
  aSectionsVersion = aVersion;
  aSections.clear();
  for (int i = 0; i < aCount; i++) {
    String title, artist, art;
    if (!volumio::albumAt(i, title, artist, art)) continue;
    String l = initialOf(title);
    if (aSections.empty() || aSections.back().label != l) aSections.push_back({i, l});
  }
}

// 右の端の高さ（上 Q_Y〜Q_BOTTOM）から区切りを選んで、その最初のアルバムの段まで送る
void scrubTo(int y) {
  buildSections();
  if (aSections.empty()) return;
  int k = constrain((y - Q_Y) * (int)aSections.size() / (Q_BOTTOM - Q_Y), 0, (int)aSections.size() - 1);
  const Section& sec = aSections[k];
  if (sec.label != aScrubLabel) buzz(15);
  aScrubLabel = sec.label;
  qScroll = constrain((float)((sec.start / A_COLS) * A_ROW), 0.0f, maxScroll());
  qVel = 0;
}

void setTab(QTab t) {
  if (t == qTab) return;
  qTab = t;
  qScroll = 0;
  aWantCenter = t == QTab::Albums;
  marqueeStart = millis();                 // アルバム名は止まったところから流し始める
  if (t == QTab::Albums && !aRequested) {   // 初めて見るときに取ってもらう（10 分覚える）
    aRequested = true;
    volumio::requestAlbums();
  }
}

// 行き先へなめらかに寄せる（残りの距離が 55 ミリ秒ごとに約 1/3 になる。全部で 0.25 秒ほど）
float approach(float pos, float to, uint32_t& at) {
  uint32_t now = millis();
  pos += (to - pos) * (1 - expf(-(float)(now - at) / 55));
  at = now;
  return fabsf(to - pos) < 1.5f ? to : pos;
}

// 一覧と歌詞の、下の細い帯（戻る・再生／一時停止・次の曲）
void drawStrip(const volumio::Now& n) {
  canvas.drawFastHLine(0, RULE_Y, W, lighten(bg[RULE_Y], 0.12f));
  if (queuePressed >= Q_STRIP) canvas.fillCircle(ICON_X[queuePressed - Q_STRIP], ICON_Y, 14, lighten(bg[ICON_Y], 0.24f));
  iconBack(ICON_X[0], ICON_Y, C_WHITE);
  if (n.playing) iconPause(ICON_X[1], ICON_Y, C_WHITE);
  else iconPlay(ICON_X[1], ICON_Y, C_WHITE);
  iconNext(ICON_X[2], ICON_Y, C_WHITE);
}

void drawQueue(const volumio::Now& n) {
  marqueeActive = false;
  refreshQueue();
  // 曲が替わると作業の側が取り直すので、それまでは「読み込んでいます」
  bool showing = qReady && !qFailed && qListPos == n.position;
  if (showing != qShowing && qTab == QTab::Next) qScroll = 0;
  qShowing = showing;
  volumio::Remote rem = volumio::remote();
  qStop = rem.canUntil;
  // 離したあとの勢いで送り続ける（弱まって止まるか、端に着いたら止める）
  if (qVel != 0 && !qDragging) {
    uint32_t now = millis();
    uint32_t dt = min<uint32_t>(now - qVelAt, 100);
    qVelAt = now;
    qScroll += qVel * dt;
    qVel *= powf(0.998f, dt);           // スマホの一覧と同じ減り方
    if (fabsf(qVel) < 0.03f || qScroll <= 0 || qScroll >= maxScroll()) qVel = 0;
  }
  if (qTab == QTab::Albums && aCount) {
    findCurrentAlbum(n);
    if (aWantCenter) {                      // 今のアルバムの段が、見える所の真ん中あたりに来るように
      aWantCenter = false;
      if (aCurrent >= 0) qScroll = A_PAD + (aCurrent / A_COLS) * A_ROW - ((Q_BOTTOM - Q_Y) - A_ROW) / 2;
    }
  }
  // 端を越えて引っぱった分は、離したら戻る
  float edge = constrain(qScroll, 0.0f, maxScroll());
  if (qDragging) qPullAt = millis();
  else if (qVel == 0 && !aWantCenter && qPulled) {
    qScroll = approach(qScroll, edge, qPullAt);
    qPulled = qScroll != edge;
  } else qScroll = edge;
  for (int y = 0; y < H; y++) canvas.drawFastHLine(0, y, W, bg[y]);

  // 見出し：左半分「次の曲」、右半分「アルバム」。名前 16 のあとに数 12。今のほうは白で、下に細い線（左右 12 空ける）
  int count = rowCount();
  const char* names[2] = {n.random ? TR("残りの曲", "Remaining") : TR("次の曲", "Up next"), TR("アルバム", "Albums")};
  int counts[2] = {qShowing ? qCount : 0, aCount};
  for (int k = 0; k < 2; k++) {
    bool on = (int)qTab == k;
    String num = counts[k] ? String(counts[k]) + (k == 0 && counts[k] >= volumio::kQueueMax ? "〜" : "") : String("");
    canvas.setFont(&fonts::lgfxJapanGothicP_16);
    int w1 = canvas.textWidth(names[k]);
    canvas.setFont(&fonts::lgfxJapanGothicP_12);
    int w2 = num.length() ? canvas.textWidth(num) + 6 : 0;
    int x0 = k * (W / 2) + (W / 2 - w1 - w2) / 2;
    canvas.setTextDatum(top_left);
    canvas.setFont(&fonts::lgfxJapanGothicP_16);
    canvas.setTextColor(on ? C_WHITE : C_ALBUM);
    canvas.drawString(names[k], x0, 10);
    if (w2) {
      canvas.setFont(&fonts::lgfxJapanGothicP_12);
      canvas.setTextColor(on ? C_SMALL : C_ALBUM);
      canvas.drawString(num, x0 + w1 + 6, 14);
    }
    if (on) canvas.fillRect(k * (W / 2) + M, 32, W / 2 - 2 * M, 2, C_WHITE);
  }

  // 中身が無いときの言葉
  canvas.setTextDatum(middle_center);
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  canvas.setTextColor(C_WHITE);
  bool failed = qTab == QTab::Next ? (qReady && qFailed) : aFailed;
  bool loading = qTab == QTab::Next ? !qShowing : aCount == 0 && !aFailed;
  if (failed) {
    canvas.drawString(qTab == QTab::Next ? TR("一覧をもらえませんでした", "Couldn't load the queue")
                                         : TR("アルバムをもらえませんでした", "Couldn't load albums"),
                      W / 2, 104);
    canvas.setFont(&fonts::lgfxJapanGothicP_12);
    canvas.setTextColor(C_SMALL);
    canvas.drawString(TR("開き直すと、もう一度もらいに行きます", "Close and open again to retry"), W / 2, 128);
  } else if (loading) {
    int a = (millis() / 3) % 360;
    canvas.fillArc(W / 2, 100, 10, 8, a, a + 270, C_SMALL);
    canvas.drawString(TR("読み込んでいます", "Loading"), W / 2, 132);
  } else if (!count) {
    if (qTab == QTab::Next) {
      canvas.drawString(n.title.length() ? TR("次の曲は決まっていません", "Nothing queued after this")
                                         : TR("曲が選ばれていません", "No song selected"), W / 2, 84);
      drawChoice(M, Q_PICK_Y, Q_PICK_W, PICK_H, TR("おまかせで流す", "Play a mix"), true, queuePressed == Q_PICK);
      drawChoice(W - M - Q_PICK_W, Q_PICK_Y, Q_PICK_W, PICK_H, TR("アルバムを選ぶ", "Pick an album"), false,
                 queuePressed == Q_PICK + 1);
    } else {
      canvas.drawString(TR("アルバムがありません", "No albums"), W / 2, 114);
    }
  }

  peekTouch();
  // 中身（見えている所だけ描く）。上 32〜208 の外ははみ出さない
  constexpr int kWant = 12;
  String arts[kWant];
  int nArts = 0;
  canvas.setClipRect(0, Q_Y, W, Q_BOTTOM - Q_Y);
  if (qTab == QTab::Next) {
    int head = headRows(), first = max(0, (int)qScroll / Q_ROW - head);
    if (head) {                               // この曲で止める：選ぶと白くなり、鳴らない曲を薄くする（Glimpse と同じ）
      int y = Q_Y - (int)qScroll, cx = M + Q_THUMB / 2, cy = y + (Q_ROW - 1) / 2;
      bool down = queuePressed == Q_STOP && !qDragging;
      uint16_t ink = rem.until ? rgb(23, 23, 26) : C_WHITE;
      if (rem.until) canvas.fillRect(0, y, W, Q_ROW - 1, down ? rgb(190, 190, 196) : rgb(245, 245, 247));
      else if (down) canvas.fillRect(0, y, W, Q_ROW, lighten(bg[constrain(y + Q_ROW / 2, 0, H - 1)], 0.16f));
      if (!rem.until) canvas.drawFastHLine(M, y + Q_ROW - 1, W - 2 * M, C_TRACK);
      if (rem.until) {
        canvas.drawWideLine(cx - 7, cy, cx - 2, cy + 5, 1, ink);
        canvas.drawWideLine(cx - 2, cy + 5, cx + 7, cy - 5, 1, ink);
      } else {
        canvas.fillRoundRect(cx - 6, cy - 6, 13, 13, 2, ink);
      }
      canvas.setTextDatum(top_left);
      canvas.setFont(&fonts::lgfxJapanGothicP_16);
      canvas.setTextColor(ink);
      canvas.drawString(rem.until ? TR("この曲で停止", "Stops after this song") : TR("この曲で止める", "Stop after this song"), Q_TEXT_X, y + (rem.until ? 5 : 13));
      if (rem.until) {
        canvas.setFont(&fonts::lgfxJapanGothicP_12);
        canvas.setTextColor(rgb(85, 85, 92));
        canvas.drawString(TR("押すと取り消す", "Tap to cancel"), Q_TEXT_X, y + 25);
      }
    }
    for (int i = first; i < count && i <= first + Q_ROWS + 1; i++) {
      String title, artist, art;
      if (!rowAt(i, title, artist, art)) continue;
      if (nArts < kWant) arts[nArts++] = art;
      int y = Q_Y + (i + head) * Q_ROW - (int)qScroll;
      if (y >= Q_BOTTOM) continue;            // その先の行は、ジャケットを先に読んでもらうだけ
      if (queuePressed == i && !qDragging) canvas.fillRect(0, y, W, Q_ROW, lighten(bg[constrain(y + Q_ROW / 2, 0, H - 1)], 0.16f));
      canvas.drawFastHLine(M, y + Q_ROW - 1, W - 2 * M, C_TRACK);
      int ty = y + (Q_ROW - Q_THUMB) / 2;
      if (!volumio::drawThumb(art, canvas, M, ty, Q_THUMB)) canvas.fillRect(M, ty, Q_THUMB, Q_THUMB, C_TRACK);
      canvas.setTextDatum(top_left);
      canvas.setFont(&fonts::lgfxJapanGothicP_16);
      canvas.setTextColor(rem.until ? C_ALBUM : C_WHITE);
      int top = max(Q_Y, y), bottom = min(Q_BOTTOM, y + Q_ROW), tw = W - M - Q_TEXT_X - 4;
      // 曲名は入りきらなければ輪のように流す（アーティストは切る）
      drawMarquee(title.length() ? title : String(TR("（名前なし）", "(untitled)")), Q_TEXT_X, y + 5, tw, false, top, bottom - top);
      canvas.setClipRect(Q_TEXT_X, top, tw, bottom - top);
      canvas.setFont(&fonts::lgfxJapanGothicP_12);
      canvas.setTextColor(C_ALBUM);
      drawText(artist, Q_TEXT_X, y + 25);
      canvas.setClipRect(0, Q_Y, W, Q_BOTTOM - Q_Y);
    }
  } else {
    int firstRow = max(0, ((int)qScroll - A_PAD) / A_ROW);
    for (int i = firstRow * A_COLS; i < count && i < (firstRow + 4) * A_COLS; i++) {   // 見えている段と、その先の1段
      String title, artist, art;
      if (!rowAt(i, title, artist, art)) continue;
      if (nArts < kWant) arts[nArts++] = art;
      int x = tileX(i), y = tileY(i);
      if (y >= Q_BOTTOM) continue;            // その先の段は、ジャケットを先に読んでもらうだけ
      if (queuePressed == i && !qDragging)
        canvas.fillRoundRect(x - 6, y - 6, A_COVER + 12, A_NAME_Y + A_NAME_H + 10, 8, lighten(bg[constrain(y + A_COVER / 2, 0, H - 1)], 0.16f));
      if (!volumio::drawThumb(art, canvas, x, y, A_COVER)) canvas.fillRect(x, y, A_COVER, A_COVER, C_TRACK);
      if (!(queuePressed == i && !qDragging)) roundCorners(x, y, A_COVER, 6);
      if (i == aCurrent) {                  // 今流れているアルバム：ジャケットのまわり 3 に白い枠（太さ 2）
        canvas.drawRoundRect(x - 3, y - 3, A_COVER + 6, A_COVER + 6, 8, C_WHITE);
        canvas.drawRoundRect(x - 4, y - 4, A_COVER + 8, A_COVER + 8, 9, C_WHITE);
      }
      canvas.setFont(&fonts::lgfxJapanGothicP_12);
      canvas.setTextColor(C_WHITE);
      int ny = y + A_NAME_Y, top = max(Q_Y, ny), bottom = min(Q_BOTTOM, ny + A_NAME_H);
      if (bottom > top) drawMarquee(title.length() ? title : String(TR("（名前なし）", "(untitled)")), x, ny + 2, A_COVER, true, top, bottom - top);
      canvas.setClipRect(0, Q_Y, W, Q_BOTTOM - Q_Y);
    }
  }
  // 送れるときは、右の端に今どのあたりかを細い棒で出す
  if (maxScroll() > 0) {
    int vis = Q_BOTTOM - Q_Y, track = vis - 8, bar = max(16, track * vis / contentHeight());
    int top = Q_Y + 4 + (int)((track - bar) * edge / maxScroll());
    canvas.fillRoundRect(W - 5, top, 3, bar, 1, (aScrubbing && qTab == QTab::Albums) ? C_WHITE : C_SMALL);
  }
  // 頭文字で飛んでいる間は、真ん中に大きく頭文字を出す（56 角、角の丸み 8）
  if (aScrubbing && qTab == QTab::Albums && aScrubLabel.length()) {
    int bx = (W - 56) / 2, by = Q_Y + (Q_BOTTOM - Q_Y - 56) / 2;
    canvas.fillRoundRect(bx, by, 56, 56, 8, rgb(245, 245, 247));
    canvas.setFont(&fonts::lgfxJapanGothicP_32);
    canvas.setTextColor(rgb(23, 23, 26));
    canvas.setTextDatum(middle_center);
    canvas.drawString(aScrubLabel, W / 2, by + 28 + 1);
  }
  canvas.clearClipRect();
  if (nArts) volumio::wantThumbs(arts, nArts);

  drawStrip(n);
  drawToast();
}

void openQueue(const volumio::Now& n) {
  view = View::Queue;
  queueTouchedAt = millis();
  queuePressed = -1;
  qScroll = 0;
  qDragging = false;
  qTab = QTab::Next;                       // 開くときは、いつも「次の曲」から
  if (aFailed) aRequested = false;         // アルバムをもらえなかったあとなら、次に見るときにもう一度
  refreshQueue();
  // 曲が替わったときに先に取ってあれば、すぐ出る。無い・古い・もらえなかったときだけ取りに行く
  if (!(qReady && !qFailed && qListPos == n.position)) volumio::requestQueue();
  Serial.printf("[encore] 次に流れる曲の一覧を開いた（今の曲は %d 番目）\n", n.position);
}

void closeQueue() {
  view = View::Player;
  queuePressed = -1;
}

// ---------- 一覧の動き ----------
// 今の画面（canvas）を spare に移して、行き先の画面を canvas に描く。spare が取れなかったときは動かさずに替える
bool keepFrame() {
  if (!spare.getBuffer()) return false;
  memcpy(spare.getBuffer(), canvas.getBuffer(), canvas.bufferLength());
  return true;
}

void startSlide(Slide::Kind kind, float from, float to, bool drag) {
  slide.kind = kind;
  slide.pos = from;
  slide.to = to;
  slide.shown = (int)from;
  slide.drag = drag;
  slide.at = millis();
}

// 一覧を上から降ろす。drag なら指についてくる
void slideOpen(const volumio::Now& n, bool drag) {
  const auto& t = M5.Touch.getDetail();
  uint32_t since = drag ? pressAt : 0;
  bool kept = keepFrame();
  slide.speed.start(drag ? t.y - originY : 0, t.y - originY, since);
  openQueue(n);
  if (!n.title.length()) setTab(QTab::Albums);   // 曲が選ばれていないときは、選べるようにアルバムから
  if (!kept) return;
  drawQueue(n);
  slide.over = &canvas;
  slide.under = &spare;
  startSlide(Slide::Sheet, 0, H, drag);
}

// 一覧を上へ戻す
void slideClose(const volumio::Now& n) {
  queuePressed = -1;
  if (!keepFrame()) {
    closeQueue();
    return;
  }
  drawPlayer(n);
  slide.over = &spare;
  slide.under = &canvas;
  startSlide(Slide::Sheet, H, 0, false);
}

void slideTab(QTab t, const volumio::Now& n, bool drag) {
  if (t == qTab) return;
  const auto& touch = M5.Touch.getDetail();
  int moved = drag ? abs(touch.x - originX) : 0;
  slide.speed.start(moved, moved, drag ? pressAt : 0);
  slideScroll = qScroll;
  qVel = 0;
  bool kept = keepFrame();
  setTab(t);
  if (!kept) return;
  drawQueue(n);
  slide.over = &canvas;
  slide.under = &spare;
  slide.dir = t == QTab::Albums ? 1 : -1;
  startSlide(Slide::Tabs, 0, W, drag);
}

// 動き終わった（途中で触られたときは、その場で終わらせる）
void endSlide() {
  if (slide.kind == Slide::Sheet && slide.to == 0) closeQueue();
  if (slide.kind == Slide::Lyrics) {
    if (slide.to == 0) closeQueue();
    lDirty = true;
  }
  if (slide.kind == Slide::Tabs && slide.to == 0) {   // やめた：元の一覧に戻す
    setTab(slide.dir > 0 ? QTab::Next : QTab::Albums);
    qScroll = slideScroll;
    aWantCenter = false;
  }
  slide.kind = Slide::None;
}

// 指についてくる間と、離したところ
void readSlideInput() {
  const auto& t = M5.Touch.getDetail();
  float d = slide.kind == Slide::Tabs ? -slide.dir * (t.x - originX) : t.y - originY;
  bool closing = slide.kind == Slide::Lyrics && slide.over == &spare;   // 歌詞を下へ戻している
  if (slide.kind == Slide::Lyrics) d = closing ? H - d : -d;
  if (t.isPressed()) {
    slide.pos = constrain(d, 0.0f, float(slide.kind == Slide::Tabs ? W : H));
    slide.speed.feed(slide.pos);
    return;
  }
  slide.drag = false;
  slide.at = millis();
  float v = slide.speed.v;
  int full = slide.kind == Slide::Tabs ? W : H;
  if (closing) slide.to = goes(H - slide.pos, -v, full / 3) ? 0 : H;
  else slide.to = goes(slide.pos, v, full / 3) ? full : 0;
  if (closing ? !slide.to : slide.to) {
    buzz(30);
    if (slide.kind == Slide::Sheet) knowHint();
    if (slide.kind == Slide::Lyrics && view == View::Lyrics) knowLyricHint();
  }
}

// 1 こま送る。sx・sy は焼き付き対策のずれ。変わった所だけを送る
void drawSlide(int sx, int sy) {
  if (!slide.drag) slide.pos = approach(slide.pos, slide.to, slide.at);
  int p = (int)slide.pos;
  if (slide.kind == Slide::Sheet) {
    if (p > 0) {
      M5.Display.setClipRect(0, 0, W, p);
      slide.over->pushSprite(sx, sy + p - H);
      if (p < H) M5.Display.drawFastHLine(0, p - 1, W, lighten(bg[RULE_Y], 0.3f));   // 下の画面と見分ける端の線
    }
    if (p < slide.shown) {
      M5.Display.setClipRect(0, p, W, slide.shown - p);
      slide.under->pushSprite(sx, sy);
    }
  } else if (slide.kind == Slide::Lyrics) {
    if (p > 0) {
      M5.Display.setClipRect(0, H - p, W, p);
      slide.over->pushSprite(sx, sy + H - p);
      if (p < H) M5.Display.drawFastHLine(0, H - p, W, lighten(bg[RULE_Y], 0.3f));
    }
    if (p < slide.shown) {
      M5.Display.setClipRect(0, H - slide.shown, W, slide.shown - p);
      slide.under->pushSprite(sx, sy);
    }
  } else {
    int x = -slide.dir * p;                       // 前の一覧のずれ
    int seam = slide.dir > 0 ? W - p : p;         // 2枚の境目
    M5Canvas* left = slide.dir > 0 ? slide.under : slide.over;
    M5Canvas* right = slide.dir > 0 ? slide.over : slide.under;
    int lx = slide.dir > 0 ? x : x - W, rx = lx + W;
    if (seam > 0) {
      M5.Display.setClipRect(0, Q_Y, seam, Q_BOTTOM - Q_Y);
      left->pushSprite(sx + lx, sy);
    }
    if (seam < W) {
      M5.Display.setClipRect(seam, Q_Y, W - seam, Q_BOTTOM - Q_Y);
      right->pushSprite(sx + rx, sy);
    }
  }
  M5.Display.clearClipRect();
  slide.shown = p;
  if (!slide.drag && slide.pos == slide.to) endSlide();
}

// ---------- 歌詞 ----------
// 再生の画面を上になぞると、下から上がってくる（CM4Stack の画面と同じ）。戻るのは「戻る」か、下になぞる。
// 時間つきの歌詞は、今の行を 24 の字で真ん中に、前後の行を 16 の字で薄く。行が替わるときだけ描き直す（0.3 秒ほど動く）。
// 時間の無い歌詞は 16 の字で並べ、触るまでは曲の進みに合わせて少しずつ送る。触ったら、その曲の間は自分で送る
constexpr int L_BOTTOM = RULE_Y - 2, L_MID = L_BOTTOM / 2, L_W = W - 2 * M;
constexpr int L_BIG = 24, L_BIG_ROW = 32, L_SMALL_ROW = 22, L_GAP = 14;
constexpr uint32_t L_MOVE_MS = 280;
constexpr int L_ROWS = L_BOTTOM / L_SMALL_ROW, L_TOP = (L_BOTTOM - L_ROWS * L_SMALL_ROW) / 2;   // 時間の無い歌詞は 9 行ずつ見える
std::vector<float> lTimes;            // 時間つきの行の始まり（秒）
struct LRow {                         // 時間の無い歌詞の、画面での1行
  uint16_t line;
  uint16_t from, to;                  // その行の中の何バイト目から何バイト目まで（同じなら空の行）
};
std::vector<LRow> lRows;
volumio::Words lKind = volumio::Words::Off;
int lCount = 0, lNow = -1, lShown = -1;   // lNow は今の行、lShown は最後に描いた行
uint32_t lVersion = 0, lMovedAt = 0;
int lFrom = 0;                        // 動き始めのずれ（点）
float lScroll = 0, lGoal = 0, lScrollStart = 0,   // lGoal は止まる所（いつも行の頭）
      lVel = 0, lLast = 0;
uint32_t lVelAt = 0, lLastAt = 0, lGoalAt = 0;
bool lTouched = false, lDragging = false;

// 幅 maxW に収まる所で切り分ける（each(始まり, 終わり) はバイト）。空白と句読点の後ろを先に選び、1行目と2行目の長さをそろえる。
// 英語などは単語の途中で切らず、「、」「っ」などは行の頭に置かない
template <typename F>
void wrapText(const String& s, int maxW, F each) {
  struct Cut {
    uint16_t at;
    int w;
    int16_t good;                      // 切りやすさ（点。大きいほど、長さがそろわなくてもここで切る）
  };
  std::vector<Cut> cuts;
  const lgfx::IFont* main = canvas.getFont();
  Faces fs = facesFor(main, s);
  static const char* kNoHead = "、。，．,.!?！？）)」』】〕》〉]}…‥ー〜～・:;：；ぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮ々ゝゞ";
  int w = 0;
  uint32_t prev = 0;
  bool noTail = false;                 // すぐ前が「（」などで、ここでは切れない
  for (const char* p = s.c_str(); *p;) {
    const char* from = p;
    uint32_t cp = nextChar(p);
    char one[5] = {0};
    memcpy(one, from, min<int>(p - from, 4));
    bool word = cp > 0x20 && cp < 0x2E80, wordPrev = prev > 0x20 && prev < 0x2E80;
    bool space = prev == 0x20 || prev == 0x3000;
    if (prev && !noTail && cp != 0x20 && cp != 0x3000 && (space || (!strstr(kNoHead, one) && !(word && wordPrev)))) {
      bool stop = prev == 0x3001 || prev == 0x3002 || prev == 0xFF0C || prev == 0xFF01 || prev == 0xFF1F;
      bool open = strstr("（(「『", one) != nullptr;
      bool phrase = prev >= 0x3041 && prev <= 0x309F && (isHan(cp) || (cp >= 0x30A1 && cp <= 0x30FA));   // 「を」の後ろの漢字など、言葉の頭
      cuts.push_back({(uint16_t)(from - s.c_str()), w, (int16_t)(space ? 140 : stop || open ? 100 : phrase ? 50 : 0)});
    }
    const lgfx::IFont* f = main;
    for (int i = 0; cp >= 0x80 && i < fs.n; i++)
      if (hasGlyph(fs.f[i], cp)) {
        f = fs.f[i];
        break;
      }
    useFace(f, main, fs.size);
    w += canvas.textWidth(one);
    noTail = strstr("（(「『【〔《〈[{", one) != nullptr;
    prev = cp;
  }
  useFace(main, main, 1);
  int start = 0, startW = 0, len = s.length();
  size_t k = 0;
  while (w - startW > maxW) {
    int rest = w - startW, rows = (rest + maxW - 1) / maxW, best = -1, bestCost = 1 << 30;
    for (size_t i = k; i < cuts.size() && cuts[i].w - startW <= maxW; i++) {
      if (cuts[i].at <= start) continue;
      int cost = abs(cuts[i].w - startW - rest / rows) - cuts[i].good;
      if (w - cuts[i].w > (rows - 1) * maxW) cost += 1000;   // 行が1つ増えてしまう切り方は、ほかに無いときだけ
      if (cost < bestCost) bestCost = cost, best = i;
    }
    if (best < 0) break;                 // 切れる所が無い（とても長い単語など）。はみ出た分は見えない
    each(start, (int)cuts[best].at);
    start = cuts[best].at;
    startW = cuts[best].w;
    k = best + 1;
  }
  each(start, len);
}

uint16_t blend(uint16_t a, uint16_t b, float k) {   // a から b へ k（0〜1）
  uint8_t ar, ag, ab, br, bgr, bb;
  rgbOf(a, ar, ag, ab);
  rgbOf(b, br, bgr, bb);
  return rgb(ar + (br - ar) * k, ag + (bgr - ag) * k, ab + (bb - ab) * k);
}

// 1つの行（切り分けたものを、それぞれ左右の真ん中に）を top から描く。draw が false なら高さだけ返す
int lyricBlock(const String& text, const lgfx::IFont* font, int rowH, int top, uint16_t color, bool draw) {
  int y = top;
  canvas.setFont(font);
  wrapText(text, L_W, [&](int a, int b) {
    if (draw && y > -rowH && y < L_BOTTOM) {
      String part = text.substring(a, b);
      part.trim();
      canvas.setTextColor(color);
      drawText(part, (W - textW(part)) / 2, y + (rowH - canvas.fontHeight()) / 2);
    }
    y += rowH;
  });
  return y - top;
}

// 作業の側の歌詞が替わっていたら、写しを作り直す
void refreshLyrics() {
  int n;
  uint32_t v;
  volumio::Words k = volumio::lyrics(n, v);
  if (v == lVersion) return;
  lVersion = v;
  lKind = k;
  lCount = n;
  lNow = lShown = -1;
  lScroll = lGoal = lVel = 0;
  lTouched = lDragging = false;
  lFrom = 0;
  lDirty = true;
  lTimes.clear();
  lRows.clear();
  if (k != volumio::Words::Time && k != volumio::Words::Text) return;
  float at;
  String s;
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  for (int i = 0; i < n && volumio::lyricAt(i, at, s); i++) {
    if (k == volumio::Words::Time) lTimes.push_back(at);
    else wrapText(s, L_W, [&](int a, int b) { lRows.push_back({(uint16_t)i, (uint16_t)a, (uint16_t)b}); });
  }
}

float secondsNow(const volumio::Now& n) {
  float pos = n.seekMs / 1000.0f;
  if (n.playing) pos += (millis() - n.fetchedAt) / 1000.0f;
  return n.durationS ? min(pos, (float)n.durationS) : pos;
}

float lyricMax() { return max(0, ((int)lRows.size() - L_ROWS) * L_SMALL_ROW); }

// 今の行を進める。描き直しが要るなら true
bool stepLyricView(const volumio::Now& n) {
  refreshLyrics();
  if (lKind == volumio::Words::Time && lTimes.size()) {
    int k = std::upper_bound(lTimes.begin(), lTimes.end(), secondsNow(n)) - lTimes.begin() - 1;
    lNow = max(0, k);                      // 歌い出しの前は、最初の行を出しておく
    if (lNow != lShown) lDirty = true;
  } else if (lKind == volumio::Words::Text && !lDragging && lVel == 0) {
    if (!lTouched && n.durationS) {          // 触るまでは、曲の進みに合わせて1行ずつ送る
      float want = constrain(((int)(secondsNow(n) / n.durationS * lRows.size()) - L_ROWS / 2) * L_SMALL_ROW, 0.0f, lyricMax());
      if (want != lGoal) {
        lGoal = want;
        lGoalAt = millis();
      }
    }
    if (lScroll != lGoal) {
      lScroll = approach(lScroll, lGoal, lGoalAt);
      lDirty = true;
    }
  }
  return lDirty || lDragging || lVel != 0 || millis() - lMovedAt < L_MOVE_MS + 60;
}

void drawLyrics(const volumio::Now& n) {
  marqueeActive = false;
  uint32_t t0 = millis();
  static uint32_t timed = 0;
  stepLyricView(n);
  lDirty = false;
  for (int y = 0; y < H; y++) canvas.drawFastHLine(0, y, W, bg[y]);
  canvas.setClipRect(0, 0, W, L_BOTTOM);
  if (lKind == volumio::Words::Time && lTimes.size()) {
    float at;
    String s;
    auto line = [&](int i, const lgfx::IFont* f, int rowH, int top, uint16_t c, bool draw) {
      if (!volumio::lyricAt(i, at, s)) return 0;
      s.trim();
      return lyricBlock(s.length() ? s : String("♪"), f, rowH, top, c, draw);
    };
    const lgfx::IFont *big = &fonts::lgfxJapanGothicP_24, *small = &fonts::lgfxJapanGothicP_16;
    int h = line(lNow, big, L_BIG_ROW, 0, 0, false);
    if (h > L_BIG_ROW * 4) big = &fonts::lgfxJapanGothicP_20, h = line(lNow, big, L_BIG_ROW, 0, 0, false);   // とても長い行だけ小さく
    if (lNow != lShown) {                    // 次の行へ進んだときだけ、下から上がってくる（再生位置を飛ばしたときは動かさない）
      bool next = lShown >= 0 && lNow == lShown + 1;
      lFrom = next ? h / 2 + L_GAP + L_SMALL_ROW / 2 : 0;
      lMovedAt = next ? millis() : 0;
      lShown = lNow;
    }
    float k = lMovedAt ? min(1.0f, (millis() - lMovedAt) / (float)L_MOVE_MS) : 1;
    float ease = 1 - (1 - k) * (1 - k) * (1 - k);
    if (k >= 1) lMovedAt = 0;
    int off = lFrom * (1 - ease), top = L_MID - h / 2 + off;
    // 前後の行は、動き終わったときに丸ごと入るものだけを出す（途中で切れた行は出さない）
    auto dim = [&](int y, float a) { return blend(bg[constrain(y, 0, H - 1)], C_WHITE, a); };
    line(lNow, big, L_BIG_ROW, top, dim(L_MID, 0.5f + 0.5f * ease), true);
    int y = top + h + L_GAP;
    for (int i = lNow + 1, d = 0; i < lCount; i++, d++) {
      int hh = line(i, small, L_SMALL_ROW, 0, 0, false);
      if (y - off + hh > L_BOTTOM) break;
      line(i, small, L_SMALL_ROW, y, dim(y, d ? 0.32f : 0.5f), true);
      y += hh + L_GAP;
    }
    y = top - L_GAP;
    for (int i = lNow - 1, d = 0; i >= 0; i--, d++) {
      int hh = line(i, small, L_SMALL_ROW, 0, 0, false);
      if (y - off - hh < 0) break;
      line(i, small, L_SMALL_ROW, y - hh, dim(y - hh / 2, d ? 0.32f : 1.0f - 0.5f * ease), true);
      y -= hh + L_GAP;
    }
  } else if (lKind == volumio::Words::Text && lRows.size()) {
    canvas.setFont(&fonts::lgfxJapanGothicP_16);
    canvas.setClipRect(0, L_TOP, W, L_ROWS * L_SMALL_ROW);   // 止まっているときに、下の行が半分だけ見えないように
    int first = (int)lScroll / L_SMALL_ROW, had = -1;
    float at;
    String s;
    for (int i = first; i < (int)lRows.size(); i++) {
      int y = L_TOP + i * L_SMALL_ROW - (int)lScroll;
      if (y >= L_BOTTOM) break;
      const LRow& r = lRows[i];
      if (r.line != had && !volumio::lyricAt(had = r.line, at, s)) break;
      if (r.from == r.to) continue;
      String part = s.substring(r.from, r.to);
      part.trim();
      canvas.setTextColor(C_WHITE);
      drawText(part, (W - textW(part)) / 2, y + (L_SMALL_ROW - canvas.fontHeight()) / 2);
    }
    canvas.setClipRect(0, 0, W, L_BOTTOM);
    if (lyricMax() > 0) {                    // 一覧と同じ、右の端の細い棒
      int track = L_BOTTOM - 8, bar = max(16, (int)(track * L_BOTTOM / (lyricMax() + L_BOTTOM)));
      canvas.fillRoundRect(W - 5, 4 + (int)((track - bar) * constrain(lScroll / lyricMax(), 0.0f, 1.0f)), 3, bar, 1, C_SMALL);
    }
  } else {
    const char* a = lKind == volumio::Words::Wait   ? TR("歌詞を探しています", "Looking for lyrics")
                    : lKind == volumio::Words::Inst ? TR("歌の無い曲", "Instrumental")
                    : lKind == volumio::Words::None ? TR("歌詞は見つかりません", "No lyrics found")
                                                    : TR("歌詞を取りに行けません", "Can't get lyrics");
    canvas.setFont(&fonts::lgfxJapanGothicP_16);
    canvas.setTextColor(C_WHITE);
    canvas.setTextDatum(middle_center);
    canvas.drawString(a, W / 2, L_MID);
  }
  canvas.clearClipRect();
  peekTouch();
  drawStrip(n);
  drawToast();
  if (timed != lVersion) {                  // 曲ごとに1回だけ、描くのにかかった時間を記録に出す
    timed = lVersion;
    Serial.printf("[encore] 歌詞の画面を描くのに %u ms\n", (unsigned)(millis() - t0));
  }
}

// 歌詞を下から上げる。drag なら指についてくる
void lyricsOpen(const volumio::Now& n) {
  const auto& t = M5.Touch.getDetail();
  bool kept = keepFrame();
  slide.speed.start(originY - t.y, originY - t.y, pressAt);
  view = View::Lyrics;
  queuePressed = -1;
  lDragging = false;
  lVel = 0;
  lMovedAt = 0;
  refreshLyrics();
  lShown = -1;
  stepLyricView(n);
  lScroll = lGoal;
  if (!kept) return;
  drawLyrics(n);
  slide.over = &canvas;
  slide.under = &spare;
  startSlide(Slide::Lyrics, 0, H, t.isPressed());
  if (!slide.drag) slide.to = H;
}

// 歌詞を下へ戻す
void lyricsClose(const volumio::Now& n, bool drag) {
  const auto& t = M5.Touch.getDetail();
  queuePressed = -1;
  if (!keepFrame()) {
    view = View::Player;
    return;
  }
  drawPlayer(n);
  slide.over = &spare;
  slide.under = &canvas;
  slide.speed.start(H - (t.y - originY), originY - t.y, drag ? pressAt : 0);
  startSlide(Slide::Lyrics, H, 0, drag);
}

// 送り終わったら、近いほうの行の頭で止める
void settleLyrics() {
  lGoal = constrain(roundf(lScroll / L_SMALL_ROW) * L_SMALL_ROW, 0.0f, lyricMax());
  lGoalAt = millis();
}

void readLyricsInput(const volumio::Now& n) {
  bool a = dotClicked(M5.BtnA), b = dotClicked(M5.BtnB), c = dotClicked(M5.BtnC);
  const auto& t = M5.Touch.getDetail();
  auto act = [&](int k) {                  // 戻る・再生／一時停止・次の曲（一覧と同じ）
    if (k && !n.reachable) {
      buzz(140);
      showToast(TR("Volumio に届きません", "Can't reach Volumio"));
      return;
    }
    buzz(40);
    if (k == 0) lyricsClose(n, false);
    if (k == 1) volumio::togglePlay();
    if (k == 2) volumio::next();
  };
  if (a || b || c) {
    if (wake()) act(a ? 0 : b ? 1 : 2);
    return;
  }
  bool text = lKind == volumio::Words::Text && lyricMax() > 0;
  // 描いている間に触れて離した（M5Unified からは見えなかった）もの
  if (quickOnly(t)) {
    int x = quick.x, y = quick.y, dy = quick.ly - y, dx = quick.lx - x;
    quick.seen = false;
    if (!wake()) return;
    if (max(abs(dx), abs(dy)) < DRAG_PX) {
      if (y >= RULE_Y) act(constrain(x * 3 / W, 0, 2));
    } else if (y < RULE_Y && abs(dy) > abs(dx)) {
      if (text && !(dy > 0 && lScroll <= 0)) {
        lTouched = true;
        lVel = -dy / float(max<uint32_t>(millis() - pressAt, 30));
        lVelAt = millis();
      } else if (dy > 0) {
        lyricsClose(n, false);
      }
    }
    return;
  }
  if (t.wasPressed()) {
    bool awake = originY >= H || wake();
    gestureOk = awake && originY < RULE_Y;   // 下の帯からは、なぞる操作にしない
    queuePressed = awake && originY < H && originY >= RULE_Y ? Q_STRIP + constrain(originX * 3 / W, 0, 2) : -1;
    pressAt = millis();
    if (lVel != 0) settleLyrics();
    lVel = 0;
    lDirty = true;
  }
  int dx = t.x - originX, dy = t.y - originY;
  if (t.isPressed() && gestureOk && max(abs(dx), abs(dy)) >= DRAG_PX) {
    gestureOk = false;
    if (abs(dy) > abs(dx)) {
      if (text && !(dy > 0 && lScroll <= 0)) {
        lDragging = lTouched = true;
        lScrollStart = lScroll;
        lLast = lScroll;
        lLastAt = millis();
      } else if (dy > 0) {
        lyricsClose(n, true);
        return;
      }
    }
  }
  if (lDragging && t.isPressed()) {
    lScroll = constrain(lScrollStart - dy, 0.0f, lyricMax());
    uint32_t now = millis();
    if (now - lLastAt >= 15) {
      lVel = 0.7f * (lScroll - lLast) / (now - lLastAt) + 0.3f * lVel;
      lLast = lScroll;
      lLastAt = now;
    }
  }
  if (t.wasReleased()) {
    lDirty = true;
    if (lDragging) {
      lDragging = false;
      if (millis() - lLastAt > 120 || fabsf(lVel) < 0.03f) lVel = 0;
      lVelAt = millis();
      if (lVel == 0) settleLyrics();
    } else if (gestureOk && sweptUnseen(DRAG_PX)) {   // 描いている間に素早くなぞって離した
      int qy = quick.ly - originY;
      if (qy > abs(quick.lx - originX) && (!text || lScroll <= 0)) lyricsClose(n, false);
    } else if (queuePressed >= Q_STRIP) {
      int h = queuePressed;
      queuePressed = -1;
      if (t.y >= RULE_Y && constrain(t.x * 3 / W, 0, 2) == h - Q_STRIP) act(h - Q_STRIP);
    }
    gestureOk = false;
    queuePressed = -1;
  }
}

// 勢いで送る（指を離したあと）
void coastLyrics() {
  if (lDragging || lVel == 0) return;
  uint32_t now = millis(), dt = min<uint32_t>(now - lVelAt, 100);
  lVelAt = now;
  lScroll = constrain(lScroll + lVel * dt, 0.0f, lyricMax());
  lVel *= powf(0.998f, dt);
  if (fabsf(lVel) < 0.03f || lScroll <= 0 || lScroll >= lyricMax()) lVel = 0;
  if (lVel == 0) settleLyrics();
  lDirty = true;
}

// ---------- 音量（DAC のリモコン） ----------
// 画面のスピーカーのボタンで、歌詞と同じく下から上がってくる。左の − と右の ＋ を、押すと1回、押したままで離すまで続ける。
// 今の音量は出さない（DAC に聞く方法が無く、覚えだけで出すと、ずれたときに嘘になるため。Glimpse と同じ）
constexpr int V_R = 46, V_Y = 112, V_X[2] = {78, W - 78};
constexpr uint32_t V_HOLD_MS = 400;
int volPress = 0;                      // 押しているボタン（-1 下げる・1 上げる）
bool volHeld = false;                  // 押したままになった
uint32_t volLitUntil = 0;              // 押したと分かるよう、短く白くしておく
int volLit = 0;

void drawVolume(const volumio::Now& n) {
  marqueeActive = false;
  volumio::Remote r = volumio::remote();
  for (int y = 0; y < H; y++) canvas.drawFastHLine(0, y, W, bg[y]);
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  canvas.setTextColor(C_ARTIST);
  String name = fitText(r.dacName, W - 2 * M);
  drawText(name, (W - textW(name)) / 2, 18);
  int lit = volPress ? volPress : millis() < volLitUntil ? volLit : r.sending == "up" ? 1 : r.sending == "down" ? -1 : 0;
  for (int k = 0; k < 2; k++) {
    bool on = lit == (k ? 1 : -1);
    uint16_t ink = on ? rgb(23, 23, 26) : C_WHITE;
    canvas.fillSmoothCircle(V_X[k], V_Y, V_R, on ? rgb(245, 245, 247) : lighten(bg[V_Y], 0.14f));
    canvas.fillRect(V_X[k] - 14, V_Y - 2, 29, 5, ink);
    if (k) canvas.fillRect(V_X[k] - 2, V_Y - 14, 5, 29, ink);
  }
  iconSpeaker(W / 2, V_Y - 12, C_WHITE);
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  canvas.setTextColor(C_WHITE);
  canvas.setTextDatum(middle_center);
  canvas.drawString(TR("音量", "Volume"), W / 2, V_Y + 14);
  drawStrip(n);
  drawToast();
}

void volumeOpen(const volumio::Now& n) {
  bool kept = keepFrame();
  view = View::Volume;
  queuePressed = -1;
  volPress = 0;
  volumio::watchVolume(true);
  if (!kept) return;
  drawVolume(n);
  slide.over = &canvas;
  slide.under = &spare;
  slide.speed.start(0, 0, 0);
  startSlide(Slide::Lyrics, 0, H, false);
}

int volumeHit(int x, int y) {               // 押せる所は、まわり 10 広い
  for (int k = 0; k < 2; k++) {
    int dx = x - V_X[k], dy = y - V_Y;
    if (dx * dx + dy * dy <= (V_R + 10) * (V_R + 10)) return k ? 1 : -1;
  }
  return 0;
}

void volumeTap(int dir) {
  buzz(30);
  volumio::volumeKey(dir);
  volLit = dir;
  volLitUntil = millis() + 250;
}

void readVolumeInput(const volumio::Now& n) {
  bool a = dotClicked(M5.BtnA), b = dotClicked(M5.BtnB), c = dotClicked(M5.BtnC);
  const auto& t = M5.Touch.getDetail();
  auto act = [&](int k) {                  // 戻る・再生／一時停止・次の曲（一覧と同じ）
    if (k && !n.reachable) {
      buzz(140);
      showToast(TR("Volumio に届きません", "Can't reach Volumio"));
      return;
    }
    buzz(40);
    if (k == 0) lyricsClose(n, false);
    if (k == 1) volumio::togglePlay();
    if (k == 2) volumio::next();
  };
  if (a || b || c) {
    if (wake()) act(a ? 0 : b ? 1 : 2);
    return;
  }
  if (quickOnly(t)) {                        // 描いている間に触れて離した
    int x = quick.x, y = quick.y, dx = quick.lx - x, dy = quick.ly - y;
    quick.seen = false;
    if (!wake()) return;
    if (max(abs(dx), abs(dy)) < DRAG_PX) {
      if (y >= RULE_Y) act(constrain(x * 3 / W, 0, 2));
      else if (volumeHit(x, y)) volumeTap(volumeHit(x, y));
    } else if (y < RULE_Y && dy > abs(dx)) {
      lyricsClose(n, false);
    }
    return;
  }
  if (t.wasPressed()) {
    bool awake = originY >= H || wake();
    gestureOk = awake && originY < RULE_Y;
    queuePressed = awake && originY < H && originY >= RULE_Y ? Q_STRIP + constrain(originX * 3 / W, 0, 2) : -1;
    volPress = gestureOk ? volumeHit(originX, originY) : 0;
    volHeld = false;
    pressAt = millis();
  }
  int dx = t.x - originX, dy = t.y - originY;
  if (t.isPressed()) {
    lastInput = millis();                    // 押したままの間に暗くならないように
    if (gestureOk && !volHeld && max(abs(dx), abs(dy)) >= (volPress ? 16 : DRAG_PX)) {   // ボタンの上では、指のわずかなずれを許す
      gestureOk = false;
      volPress = 0;
      if (dy > abs(dx)) {
        lyricsClose(n, true);
        return;
      }
    }
    if (volPress && !volHeld && millis() - pressAt >= V_HOLD_MS) {
      volHeld = true;
      buzz(30);
      volumio::volumeHold(volPress);
    }
  }
  if (t.wasReleased()) {
    if (volPress && !volHeld) volumeTap(volPress);
    else if (gestureOk && !volHeld && !volPress && sweptUnseen(DRAG_PX) && quick.ly - originY > abs(quick.lx - originX)) lyricsClose(n, false);
    else if (queuePressed >= Q_STRIP && t.y >= RULE_Y && constrain(t.x * 3 / W, 0, 2) == queuePressed - Q_STRIP) act(queuePressed - Q_STRIP);
    queuePressed = -1;
    gestureOk = false;
    volPress = 0;
    volHeld = false;
  }
}

// ---------- 左右になぞる曲送り ----------
bool coverMoving() { return cover.phase != Cover::Still && cover.phase != Cover::Wait; }

void startCover(int dir, float dx, const volumio::Now& n) {
  cover.phase = Cover::Drag;
  cover.dir = dir;
  cover.x = dx;
  cover.speed.start(dx, dx, pressAt);
  refreshQueue();                        // ランダム再生のときは、次の曲が一覧の順とは限らないので見せない
  cover.nextArt = !n.random && qReady && !qFailed && qListPos == n.position && qCount ? qItems[0].art : String("");
}

// 送ると決めた：ジャケットを外へ抜き、Volumio に頼む
void commitCover(const volumio::Now& n) {
  cover.phase = Cover::Out;
  cover.at = millis();
  cover.uri = n.uri;
  cover.title = n.title;
  cover.position = n.position;
  cover.art = artVersion;
}

// 1 こま分進める
void stepCover(const volumio::Now& n) {
  uint32_t now = millis();
  switch (cover.phase) {
    case Cover::Out:
      cover.x = approach(cover.x, -cover.dir * (ART + COVER_GAP), cover.at);
      if (cover.x == -cover.dir * (ART + COVER_GAP)) {
        cover.phase = Cover::Wait;
        cover.at = now;
      }
      break;
    case Cover::Wait:
      // となりのジャケットがもう真ん中に来ているときは、本物に替わったら終わり（同じアルバムなら見た目は同じ）
      if (cover.peek) {
        if (artVersion != cover.art || now - cover.at > 1500) cover.phase = Cover::Still;
        break;
      }
      // 見せていないときは、曲が替わるのを待つ。同じアルバムの曲はジャケットが替わらないので、曲のほうも見る。
      if (n.uri != cover.uri || n.title != cover.title || n.position != cover.position || artVersion != cover.art ||
          now - cover.at > 1500) {       // この先に曲が無いときなどは、1.5 秒で戻す
        cover.phase = Cover::In;
        cover.x = cover.dir * ART;
        cover.at = now;
      }
      break;
    case Cover::In:
    case Cover::Back:
      cover.x = approach(cover.x, 0, cover.at);
      if (cover.x == 0) cover.phase = Cover::Still;
      break;
    default: break;
  }
}

// ---------- LED（M5GO Bottom2） ----------
uint32_t ledShown[10];

void updateLeds(const volumio::Now& n) {
  if (!ledsOn) return;
  if (!ledsBegun) {
    leds.begin();
    ledsBegun = true;
  }
  uint32_t t = millis();
  uint32_t want[10] = {0};
  auto wave = [&](uint32_t period) { return 0.5f - 0.5f * cosf(2 * PI * (t % period) / period); };   // 0〜1
  if (screen == Screen::Off || (screen == Screen::Dim && !onUsb)) {
    // 画面が消えているとき、電池で画面が暗いときは光らせない（電池を減らさないため）
  } else if (t < sweepUntil) {                       // おまかせ開始：白い光が端から端へ流れる
    float head = 1.0f - (sweepUntil - t) / 900.0f;   // 0→1
    for (int i = 0; i < 10; i++) {
      float d = fabsf((i % 5) / 4.0f - head);
      uint8_t v = d < 0.35f ? 160 * (1 - d / 0.35f) : 0;
      want[i] = leds.Color(v, v, v);
    }
  } else if (lowBattery) {                           // 電池が少ない：赤の点滅
    uint8_t v = 90 * wave(1200);
    for (auto& w : want) w = leds.Color(v, 0, 0);
  } else if (!n.reachable) {                         // つながらない：橙の点滅
    float k = wave(2000);
    for (auto& w : want) w = leds.Color(110 * k, 60 * k, 0);
  } else if (n.liked) {                              // いいね済み：白くゆっくり呼吸（電池のときは半分の明るさ）
    uint8_t v = onUsb ? 12 + 48 * wave(3200) : 6 + 24 * wave(3200);
    for (auto& w : want) w = leds.Color(v, v, v);
  }
  bool changed = false;
  for (int i = 0; i < 10; i++)
    if (want[i] != ledShown[i]) {
      ledShown[i] = want[i];
      leds.setPixelColor(i, want[i]);
      changed = true;
    }
  if (changed) leds.show();   // 変わったときだけ送る（Wi-Fi と重なって色が乱れるのを減らす）
}

// ---------- おまかせ ----------
void doShuffle() {
  sweepUntil = millis() + 900;
  volumio::shuffle();
  showToast(TR("おまかせで選んでいます", "Picking songs"), "", 4000);
}

// ---------- 操作 ----------
Hit hitAt(int x, int y) {
  if (noSong && x >= TEXT_X - 4 && y >= PICK_Y[0] - 4 && y < BTN_Y + BTN + 4)
    return y < PICK_Y[1] - 4 ? H_SHUFFLE : H_ALBUMS;
  for (int i = 0; i < btnCount() && !noSong; i++)   // 画面のボタン（押せる所はまわり 4 広い）
    if (x >= btnX(i) - 4 && x < btnX(i) + BTN + 4 && y >= BTN_Y - 4 && y < BTN_Y + BTN + 4) return btnHit(i);
  if (y >= RULE_Y) return x < W / 3 ? H_PREV : x < W * 2 / 3 ? H_TOGGLE : H_NEXT;   // 下の細い帯の絵
  if (y >= BTN_Y + BTN + 4) return H_SEEK;  // 再生位置のバーと時間の所（168〜210）
  if (x < TEXT_X && y >= ART_Y && y < ART_Y + ART)
    return x < ART_X + EDGE ? H_EDGE_PREV : x < ART_X + ART - EDGE ? H_TAP : H_EDGE_NEXT;
  return x >= TEXT_X && y >= ART_Y && y < BTN_Y - 4 ? H_TEXT : H_NONE;
}

// ジャケットをたたいた所。すぐ前にたたいた所の近くなら、境目をまたいでも前と同じ所にする
Hit coverHit(Hit h, int x) {
  if (h < H_TAP || h > H_EDGE_NEXT) return h;
  return coverTap != H_NONE && millis() - coverTapAt < 500 && abs(x - coverTapX) < 16 ? coverTap : h;
}
void rememberTap(Hit h, int x) {
  coverTap = h;
  coverTapX = x;
  coverTapAt = millis();
}

void flash(int icon) {
  flashIcon = icon;
  flashUntil = millis() + 600;
}

void doTransport(Hit h, const volumio::Now& n) {
  buzz(40);
  if (h == H_PREV) volumio::prev();
  if (h == H_NEXT) volumio::next();
  if (h == H_TOGGLE) volumio::togglePlay();
}

// 一覧の上でさわった所：行は 0〜、帯の絵は Q_STRIP〜、見出しは Q_TAB（次の曲）・+1（アルバム）、ほかは -1
constexpr int Q_TAB = 9200;
int queueHit(int x, int y) {
  if (y >= RULE_Y) return x < W / 3 ? Q_STRIP : x < W * 2 / 3 ? Q_STRIP + 1 : Q_STRIP + 2;
  if (y < Q_Y) return x < W / 2 ? Q_TAB : Q_TAB + 1;   // 見出し：画面の左半分と右半分
  if (y >= Q_BOTTOM) return -1;
  if (qTab == QTab::Next) {
    if (qShowing && !qFailed && !qCount)     // 次の曲が無いとき：2つのボタン（まわり 4 広い）
      return y >= Q_PICK_Y - 4 && y < Q_PICK_Y + PICK_H + 4 ? (x < W / 2 ? Q_PICK : Q_PICK + 1) : -1;
    int i = (y - Q_Y + (int)qScroll) / Q_ROW - headRows();
    return i < 0 ? Q_STOP : i < rowCount() ? i : -1;
  }
  // アルバム：ジャケットと名前のまわり 8（間の空きの半分）までを、そのアルバムの押せる所にする
  int cy = y - Q_Y - A_PAD + (int)qScroll, cx = x - M + A_GAP / 2;
  if (cy < -A_GAP / 2 || cx < 0) return -1;
  int col = cx / (A_COVER + A_GAP), row = (cy + A_GAP / 2) / A_ROW;
  if (col >= A_COLS) return -1;
  int i = row * A_COLS + col;
  return i < rowCount() ? i : -1;
}

// 一覧の上でたたいた所（queueHit の番号）を動かす
void queueTap(int h, const volumio::Now& n) {
  if (h >= Q_TAB) {                       // 見出し：切り替える
    buzz(30);
    slideTab(h == Q_TAB ? QTab::Next : QTab::Albums, n, false);
    return;
  }
  if (!n.reachable) {
    buzz(140);
    showToast(TR("Volumio に届きません", "Can't reach Volumio"));
    return;
  }
  buzz(40);
  if (h == Q_PICK) {
    if (!volumio::busy()) doShuffle();
    slideClose(n);
    return;
  }
  if (h == Q_STOP) {                      // 押しても一覧は閉じない（変わったのが見えるように）
    volumio::stopAfterThis(!volumio::remote().until);
    return;
  }
  if (h == Q_PICK + 1) {
    slideTab(QTab::Albums, n, false);
    return;
  }
  if (h == Q_STRIP) slideClose(n);
  if (h == Q_STRIP + 1) volumio::togglePlay();
  if (h == Q_STRIP + 2) volumio::next();
  if (h < Q_PICK && qTab == QTab::Next && qShowing && h < qCount) {
    volumio::playAt(qItems[h].index);   // たたいた曲から流して、元の画面に戻る
    slideClose(n);
  }
  if (h < Q_PICK && qTab == QTab::Albums && h < aCount) {
    sweepUntil = millis() + 900;
    volumio::playAlbum(h);              // たたいたアルバムを1曲目から流して、元の画面に戻る
    showToast(TR("アルバムを流す用意をしています", "Getting the album ready"), "", 4000);
    slideClose(n);
  }
}

// 描いている間に素早くなぞった：同じ向きへ、勢いで動かす。y はなぞり始めた高さ
void queueSweep(int y, int dx, int dy, const volumio::Now& n) {
  if (y >= Q_BOTTOM) return;               // 下の細い帯からは、なぞる操作にしない（すぐ下の赤い点と紛らわしいため）
  if (abs(dx) > abs(dy)) {
    slideTab(dx < 0 ? QTab::Albums : QTab::Next, n, false);
  } else if (y >= Q_Y) {
    aWantCenter = false;
    qScroll = constrain(qScroll - dy, 0.0f, maxScroll());
    qVel = -dy / float(max<uint32_t>(millis() - pressAt, 30));
    qVelAt = millis();
  }
}

// 端を越えて引っぱった量を、だんだん重くする（スマホの一覧と同じ式）
float stretch(float over) {
  constexpr float view = Q_BOTTOM - Q_Y;
  return (1 - 1 / (over * 0.55f / view + 1)) * view;
}

// 一覧：上下になぞると送る（8 点より動いたら、なぞったとみなし、行は選ばない）。たたいた行から流す
void readQueueInput(const volumio::Now& n) {
  bool a = dotClicked(M5.BtnA), b = dotClicked(M5.BtnB), c = dotClicked(M5.BtnC);
  const auto& t = M5.Touch.getDetail();
  if (a || b || c || t.isPressed()) queueTouchedAt = millis();
  if (a || b || c) {
    if (!wake()) return;
    buzz(40);
    if (a) slideClose(n);
    if (b) volumio::togglePlay();
    if (c) volumio::next();
    return;
  }
  // 描いている間に触れて離した（M5Unified からは見えなかった）もの
  if (quickOnly(t)) {
    int x = quick.x, y = quick.y, dx = quick.lx - x, dy = quick.ly - y;
    quick.seen = false;
    if (!wake()) return;
    if (max(abs(dx), abs(dy)) >= DRAG_PX) {
      if (y < H) queueSweep(y, dx, dy, n);
    } else if (qVel != 0) {
      qVel = 0;
    } else {
      int h = queueHit(x, y);              // 画面の下の赤い点（240 から下）も、帯の絵と同じ
      if (h >= 0) queueTap(h, n);
    }
    return;
  }
  // アルバムで右の端を押したら、頭文字で飛ぶ（行やパネルは選ばない）
  if (t.wasPressed() && qTab == QTab::Albums && aCount > A_COLS * 2 && t.x >= W - A_INDEX_W && t.y >= Q_Y &&
      t.y < Q_BOTTOM) {
    if (!wake()) return;                     // 暗いときの1回目は、画面を戻すだけ
    aScrubbing = true;
    aWantCenter = false;
    aScrubLabel = "";
    queuePressed = -1;
    scrubTo(t.y);
    return;
  }
  if (aScrubbing) {
    if (t.isPressed()) scrubTo(t.y);
    if (t.wasReleased() || !t.isPressed()) aScrubbing = false;
    return;
  }
  if (t.wasPressed() && originY < H) {
    queuePressed = wake() ? queueHit(originX, originY) : -2;   // -2 は画面を戻すだけの1回目（なぞる操作にもしない）
    qScrollStart = qScroll;
    qDragging = false;
    if (qVel != 0 && queuePressed >= 0) queuePressed = -1;   // 勢いで送っている途中に触ったら、止めるだけ（行は選ばない）
    qVel = 0;
    qLastScroll = qScroll;
    qLastAt = millis();
  }
  if (t.wasPressed()) {
    gestureOk = originY < H && queuePressed != -2;
    pressAt = millis();
  }
  if (t.isPressed() && gestureOk && !qDragging) {
    int dx = t.x - originX, dy = t.y - originY;
    // 一覧を左右になぞると、「次の曲」と「アルバム」が指についてきて入れ替わる（見出しをたたいてもよい）
    if (originY < Q_BOTTOM && abs(dx) >= DRAG_PX && abs(dx) > abs(dy)) {
      gestureOk = false;
      queuePressed = -1;
      QTab to = dx < 0 ? QTab::Albums : QTab::Next;
      if (to != qTab) {
        slideTab(to, n, true);
        return;
      }
    }
  }
  // 描いている間に素早くなぞって離した：同じ向きへ、勢いで動かす
  if (t.wasReleased() && gestureOk && !qDragging && sweptUnseen(DRAG_PX)) {
    int dx = quick.lx - originX, dy = quick.ly - originY;
    gestureOk = false;
    queuePressed = -1;
    queueSweep(originY, dx, dy, n);
    return;
  }
  if (t.isPressed() && gestureOk && originY >= Q_Y && originY < Q_BOTTOM && rowCount()) {
    int dy = t.y - originY;
    if (abs(dy) > 8 && abs(dy) >= abs(t.x - originX)) qDragging = true;
    if (qDragging) {
      aWantCenter = false;                   // 自分で送り始めたら、今のアルバムへは飛ばない
      float want = qScrollStart - dy, edge = constrain(want, 0.0f, maxScroll());
      qPulled = want != edge;
      qScroll = want < edge ? edge - stretch(edge - want) : edge + stretch(want - edge);
      uint32_t now = millis();
      if (now - qLastAt >= 15) {            // 速さを少しならして測る
        float v = (qScroll - qLastScroll) / (now - qLastAt);
        qVel = 0.7f * v + 0.3f * qVel;
        qLastScroll = qScroll;
        qLastAt = now;
      }
    }
  }
  if (t.wasReleased() && queuePressed >= 0) {
    int h = queuePressed;
    queuePressed = -1;
    if (qDragging) {
      qDragging = false;
      if (millis() - qLastAt > 120 || qPulled) qVel = 0;   // 止めてから離したときや、端を越えているときは、勢いをつけない
      qVelAt = millis();
      return;
    }
    if (queueHit(t.x, t.y) != h) return;
    queueTap(h, n);
  }
  if (t.wasReleased() && qDragging) {     // 行の外から始めてなぞったときも、同じく勢いをつける
    qDragging = false;
    if (millis() - qLastAt > 120 || qPulled) qVel = 0;
    qVelAt = millis();
  }
}

// ---------- 設定（Core2 の画面だけで済ませる） ----------
// 真ん中の赤い点の長押しで開く。Wi-Fi が無いまま起動したときは、はじめから Wi-Fi を選ぶ画面になる（戻れない）。
// 題 16（上 12〜28）、一覧は上 40 から 40 ずつ 4 行（200 まで）、下は同じ細い帯（左・真ん中・右の絵。赤い点と同じ働き）。
// パスワードの画面は、入れる欄（上 36〜64）と、28×30 のキーを 4 段（上 72 から 34 ずつ）、帯は 左＝文字の種類・真ん中＝つなぐ・右＝1字消す（長押しで全部）。
// パスワードは Core2 の中（ESP32 の Wi-Fi の記憶）にだけ残り、プログラムやリポジトリには入らない。
String volumioName();
String savedIpOf();

enum class Cfg { Menu, Scan, Wifi, Pass, Join, VolScan, Vol };
Cfg cfgView = Cfg::Menu;
bool cfgFirst = false;                 // Wi-Fi が無いまま起動した（戻れない）
struct Net {
  String ssid;
  int rssi;
  bool lock;
};
std::vector<Net> nets;
struct VolDev {
  String name, ip;
};
std::vector<VolDev> vols;
String passBuf;                        // 入れている途中のパスワード（つないだら消す）
int kbMode = 0;                        // 0 abc・1 ABC・2 123
bool passShow = false;
uint32_t lastKeyAt = 0;
String joinSsid, oldSsid, oldPass;     // 失敗したら元の Wi-Fi に戻すため
uint32_t joinAt = 0;
float cfgScroll = 0, cfgScrollStart = 0;
bool cfgDragging = false;
int cfgPressed = -1;                   // 行 0〜、キー 100〜、帯 300〜302、欄の目 400、題の戻る 401
uint32_t cfgStepAt = 0;
constexpr int C_LIST_Y = 40, C_ROW = 40, C_ROWS = 4;
constexpr int K_Y = 72, K_ROW = 34, K_W = 28, K_H = 30, K_GAP = 2, K_SPACE = 178;
const char* KEYS[3][4] = {{"qwertyuiop", "asdfghjkl", "zxcvbnm", "-_.@ "},
                          {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM", "-_.@ "},
                          {"1234567890", "-/:;()$&@\"", ".,?!'#%*+=", "_\\|~<>[]{}"}};
const char* MODE_NEXT[3] = {"ABC", "123", "abc"};
constexpr uint16_t C_KEY = rgb(52, 52, 58), C_KEY_ON = rgb(110, 110, 118), C_LINE = rgb(40, 40, 44);

void cfgGo(Cfg v) {
  cfgView = v;
  cfgScroll = 0;
  cfgPressed = -1;
  cfgStepAt = millis();
}

void openSettings(bool first) {
  cfgFirst = first;
  view = View::Settings;
  if (first) {
    WiFi.mode(WIFI_STA);
    WiFi.scanNetworks(true);
    cfgGo(Cfg::Scan);
  } else {
    cfgGo(Cfg::Menu);
  }
}

void closeSettings() {
  view = View::Player;
  passBuf = "";
  oldPass = "";
}

// --- 小さな絵 ---
void icWifi(int cx, int cy, int level, uint16_t c) {   // 扇の要が下（cx, cy+6）。強さ 1〜3
  uint16_t dim = rgb(80, 80, 86);
  canvas.fillArc(cx, cy + 6, 0, 3, 225, 315, c);
  canvas.fillArc(cx, cy + 6, 6, 8, 225, 315, level >= 2 ? c : dim);
  canvas.fillArc(cx, cy + 6, 11, 13, 225, 315, level >= 3 ? c : dim);
}
void icLock(int cx, int cy, uint16_t c) {
  canvas.fillRoundRect(cx - 5, cy - 1, 10, 8, 1, c);
  canvas.fillArc(cx, cy - 2, 3, 4, 180, 360, c);
  canvas.fillRect(cx - 4, cy - 2, 1, 2, c);
  canvas.fillRect(cx + 3, cy - 2, 1, 2, c);
}
void icChevron(int cx, int cy, uint16_t c) {
  canvas.drawWideLine(cx - 2, cy - 5, cx + 3, cy, 1, c);
  canvas.drawWideLine(cx + 3, cy, cx - 2, cy + 5, 1, c);
}
void icCheck(int cx, int cy, uint16_t c) {
  canvas.drawWideLine(cx - 7, cy, cx - 2, cy + 5, 1.5f, c);
  canvas.drawWideLine(cx - 2, cy + 5, cx + 7, cy - 5, 1.5f, c);
}
void icRefresh(int cx, int cy, uint16_t c) {
  canvas.fillArc(cx, cy, 7, 5, 30, 300, c);
  canvas.fillTriangle(cx + 4, cy - 9, cx + 10, cy - 3, cx + 3, cy - 2, c);
}
void icDelete(int cx, int cy, uint16_t c) {   // 1字消す（左向きの札と ×）
  canvas.fillTriangle(cx - 10, cy, cx - 4, cy - 7, cx - 4, cy + 7, c);
  canvas.fillRect(cx - 4, cy - 7, 14, 14, c);
  uint16_t b = C_BG;
  canvas.drawWideLine(cx - 1, cy - 3, cx + 5, cy + 3, 1, b);
  canvas.drawWideLine(cx + 5, cy - 3, cx - 1, cy + 3, 1, b);
}
void icEye(int cx, int cy, bool open, uint16_t c) {
  canvas.drawEllipse(cx, cy, 8, 5, c);
  canvas.fillCircle(cx, cy, 2, c);
  if (!open) canvas.drawWideLine(cx - 7, cy + 6, cx + 7, cy - 6, 1, c);
}
void icNote(int cx, int cy, uint16_t c) {
  canvas.fillCircle(cx - 2, cy + 4, 3, c);
  canvas.fillRect(cx, cy - 6, 2, 10, c);
  canvas.fillTriangle(cx + 2, cy - 6, cx + 6, cy - 3, cx + 2, cy - 2, c);
}

int netLevel(int rssi) { return rssi > -60 ? 3 : rssi > -75 ? 2 : 1; }

void cfgTitle(const String& s, bool back = false) {
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  canvas.setTextColor(C_WHITE);
  canvas.setTextDatum(top_left);
  int x = M;
  if (back) {
    if (cfgPressed == 401) canvas.fillCircle(M + 8, 20, 12, C_KEY_ON);
    iconBack(M + 8, 20, C_WHITE);
    x = M + 24;
  }
  canvas.drawString(s, x, 12);
}

// 下の細い帯。kind：0 なし、1 戻る、2 取り直す、3 つなぐ、4 消す、5 文字の種類（mode に文字）
void cfgStrip(int l, int m, int r, bool mOff = false) {
  canvas.drawFastHLine(0, RULE_Y, W, C_LINE);
  int kinds[3] = {l, m, r};
  for (int i = 0; i < 3; i++) {
    int cx = ICON_X[i], cy = ICON_Y;
    if (!kinds[i]) continue;
    if (cfgPressed == 300 + i) canvas.fillCircle(cx, cy, 14, C_KEY_ON);
    uint16_t c = (i == 1 && mOff) ? rgb(80, 80, 86) : C_WHITE;
    switch (kinds[i]) {
      case 1: iconBack(cx, cy, c); break;
      case 2: icRefresh(cx, cy, c); break;
      case 3: icCheck(cx, cy, c); break;
      case 4: icDelete(cx, cy, c); break;
      case 5:
        canvas.setFont(&fonts::lgfxJapanGothicP_12);
        canvas.setTextColor(c);
        canvas.setTextDatum(middle_center);
        canvas.drawString(MODE_NEXT[kbMode], cx, cy);
        break;
      case 6:                                // 言語の切り替え（はじめて設定するとき。もう一方の言語の名前を出す）
        canvas.setFont(&fonts::lgfxJapanGothicP_12);
        canvas.setTextColor(c);
        canvas.setTextDatum(middle_center);
        canvas.drawString(i18n::en ? "日本語" : "English", cx, cy);
        break;
    }
  }
}

void cfgCenter(const String& a, const String& b, bool spin) {
  canvas.setTextDatum(middle_center);
  int y = 120;
  if (spin) {
    int a0 = (millis() / 3) % 360;
    canvas.fillArc(W / 2, 96, 14, 11, a0, a0 + 270, C_WHITE);
    y = 132;
  }
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  canvas.setTextColor(C_WHITE);
  canvas.drawString(a, W / 2, b.length() ? y - 10 : y);
  if (b.length()) {
    canvas.setFont(&fonts::lgfxJapanGothicP_12);
    canvas.setTextColor(C_SMALL);
    canvas.drawString(b, W / 2, y + 12);
  }
}

// 入り切りのスイッチ（たたくと切り替わる行の右端。幅 22・高さ 12）
void icSwitch(int cx, int cy, bool on) {
  if (on) {
    canvas.fillRoundRect(cx - 11, cy - 6, 22, 12, 6, C_WHITE);
    canvas.fillCircle(cx + 5, cy, 4, C_BG);
  } else {
    canvas.drawRoundRect(cx - 11, cy - 6, 22, 12, 6, C_SMALL);
    canvas.fillCircle(cx - 5, cy, 3, C_SMALL);
  }
}
// 切り替え（たたくと次の言語になる行の右端。左右の矢印）
void icSwap(int cx, int cy, uint16_t c) {
  canvas.drawFastHLine(cx - 7, cy - 3, 12, c);
  canvas.fillTriangle(cx + 8, cy - 3, cx + 4, cy - 6, cx + 4, cy, c);
  canvas.drawFastHLine(cx - 5, cy + 3, 12, c);
  canvas.fillTriangle(cx - 8, cy + 3, cx - 4, cy, cx - 4, cy + 6, c);
}

// 一覧の 1 行（絵・名前・右に小さく・右端に印。印は 1 進む・2 選んでいる・3 鍵・4 と 5 スイッチの入と切・6 切り替え）
void cfgRow(int i, int y, void (*icon)(int, int), const String& name, const String& small, int mark) {
  if (cfgPressed == i && !cfgDragging) canvas.fillRect(0, y, W, C_ROW, C_KEY);
  canvas.drawFastHLine(M, y + C_ROW - 1, W - 2 * M, C_LINE);
  if (icon) icon(M + 8, y + C_ROW / 2);
  canvas.setFont(&fonts::lgfxJapanGothicP_12);
  int sw = small.length() ? canvas.textWidth(small) + 8 : 0;
  int right = W - M - (mark ? 30 : 0);   // 右に小さく出す字は、印のある行どうしで右端をそろえる
  canvas.setTextColor(C_SMALL);
  canvas.setTextDatum(middle_right);
  if (sw) canvas.drawString(small, right, y + C_ROW / 2);
  canvas.setFont(&fonts::lgfxJapanGothicP_16);
  canvas.setTextColor(C_WHITE);
  canvas.setTextDatum(middle_left);
  canvas.setClipRect(M + 26, y, right - sw - (M + 26), C_ROW);
  canvas.drawString(name, M + 26, y + C_ROW / 2);
  canvas.clearClipRect();
  if (mark == 1) icChevron(W - M - 6, y + C_ROW / 2, C_SMALL);
  if (mark == 2) icCheck(W - M - 8, y + C_ROW / 2, C_WHITE);
  if (mark == 3) icLock(W - M - 8, y + C_ROW / 2, C_SMALL);
  if (mark == 4 || mark == 5) icSwitch(W - M - 11, y + C_ROW / 2, mark == 4);
  if (mark == 6) icSwap(W - M - 9, y + C_ROW / 2, C_SMALL);
}

int netShown = 0;   // 一覧に並べている Wi-Fi の行の数
void drawNetIcon(int cx, int cy);
int drawNetIdx = 0;
void drawNetIcon(int cx, int cy) { icWifi(cx, cy, netLevel(nets[drawNetIdx].rssi), C_WHITE); }
void drawVolIcon(int cx, int cy) { icNote(cx, cy, C_WHITE); }
void drawWifiMenuIcon(int cx, int cy) { icWifi(cx, cy, 3, C_WHITE); }
void drawLangIcon(int cx, int cy) {         // 言語：丸の中に「A」
  canvas.drawCircle(cx, cy, 9, C_WHITE);
  canvas.setFont(&fonts::lgfxJapanGothicP_12);
  canvas.setTextColor(C_WHITE);
  canvas.setTextDatum(middle_center);
  canvas.drawString("A", cx, cy + 1);
}
void drawLedIcon(int cx, int cy) {          // LED：横に並んだ3つの点
  for (int i = -1; i <= 1; i++) canvas.fillCircle(cx + i * 6, cy, 2, ledsOn ? C_WHITE : C_SMALL);
}

// 言語を切り替えて、本体の記憶に残す
void toggleLang() {
  i18n::en = !i18n::en;
  prefs.putUChar("lang", i18n::en ? 1 : 0);
}

// キーの位置（段 r の k 番目）
void keyRect(int r, int k, int& x, int& y, int& w) {
  const char* row = KEYS[kbMode][r];
  int n = strlen(row), total = 0;
  for (int i = 0; i < n; i++) total += (row[i] == ' ' ? K_SPACE : K_W) + (i ? K_GAP : 0);
  x = (W - total) / 2;
  for (int i = 0; i < k; i++) x += (row[i] == ' ' ? K_SPACE : K_W) + K_GAP;
  w = row[k] == ' ' ? K_SPACE : K_W;
  y = K_Y + r * K_ROW;
}

void drawSettings() {
  canvas.fillScreen(C_BG);
  int listH = C_ROWS * C_ROW;
  switch (cfgView) {
    case Cfg::Menu: {
      cfgTitle(TR("設定", "Settings"));
      cfgRow(0, C_LIST_Y, drawWifiMenuIcon, "Wi-Fi", WiFi.isConnected() ? WiFi.SSID() : String(TR("つながっていません", "Not connected")), 1);
      cfgRow(1, C_LIST_Y + C_ROW, drawVolIcon, "Volumio", volumioName(), 1);
      cfgRow(2, C_LIST_Y + 2 * C_ROW, drawLangIcon, TR("言語", "Language"), i18n::en ? "English" : "日本語", 6);
      cfgRow(3, C_LIST_Y + 3 * C_ROW, drawLedIcon, "LED", ledsOn ? TR("使う", "On") : TR("使わない", "Off"), ledsOn ? 4 : 5);
      cfgStrip(1, 0, 0);
      break;
    }
    case Cfg::Scan:
      cfgTitle(cfgFirst ? TR("Wi-Fi を選んでください", "Choose Wi-Fi") : "Wi-Fi");
      cfgCenter(TR("近くの Wi-Fi を探しています", "Looking for Wi-Fi nearby"), "", true);
      cfgStrip(cfgFirst ? 6 : 1, 0, 0);
      break;
    case Cfg::Wifi: {
      cfgTitle(cfgFirst ? TR("Wi-Fi を選んでください", "Choose Wi-Fi") : "Wi-Fi");
      if (nets.empty()) cfgCenter(TR("Wi-Fi が見つかりませんでした", "No Wi-Fi found"), TR("真ん中で探し直せます", "Tap the middle to search again"), false);
      canvas.setClipRect(0, C_LIST_Y, W, listH);
      int first = (int)cfgScroll / C_ROW;
      for (int i = first; i < (int)nets.size() && i <= first + C_ROWS; i++) {
        drawNetIdx = i;
        bool cur = !cfgFirst && WiFi.isConnected() && nets[i].ssid == WiFi.SSID();
        cfgRow(i, C_LIST_Y + i * C_ROW - (int)cfgScroll, drawNetIcon, nets[i].ssid, "", cur ? 2 : nets[i].lock ? 3 : 0);
        canvas.setClipRect(0, C_LIST_Y, W, listH);
      }
      canvas.clearClipRect();
      if ((int)nets.size() > C_ROWS) {   // 送れるときは右の端に細い棒
        int track = listH - 8, bar = max(16, track * C_ROWS / (int)nets.size());
        int top = C_LIST_Y + 4 + (int)((track - bar) * cfgScroll / ((nets.size() - C_ROWS) * C_ROW));
        canvas.fillRoundRect(W - 5, top, 3, bar, 1, C_SMALL);
      }
      cfgStrip(cfgFirst ? 6 : 1, 2, 0);
      break;
    }
    case Cfg::Pass: {
      cfgTitle(i18n::en ? "Password for " + joinSsid : joinSsid + " のパスワード", true);
      // 入れる欄：打った直後の 1 字だけ 0.9 秒見せ、ほかは ● にする（目の絵で全部見せる）
      canvas.fillRoundRect(M, 36, W - 2 * M, 28, 6, C_KEY);
      String shown;
      if (passShow) {
        shown = passBuf;
      } else {
        bool peek = millis() - lastKeyAt < 900 && passBuf.length();
        for (int i = 0; i < (int)passBuf.length() - (peek ? 1 : 0); i++) shown += "●";
        if (peek) shown += passBuf.substring(passBuf.length() - 1);
      }
      canvas.setFont(&fonts::lgfxJapanGothicP_16);
      canvas.setTextColor(C_WHITE);
      int fieldW = W - 2 * M - 16 - 32;
      int tw = canvas.textWidth(shown);
      canvas.setClipRect(M + 8, 36, fieldW, 28);
      canvas.setTextDatum(middle_left);
      int tx = M + 8 + min(0, fieldW - 2 - tw);   // 長くなったら後ろが見えるように
      canvas.drawString(shown, tx, 50);
      if ((millis() / 500) % 2 == 0) canvas.fillRect(tx + tw + 1, 42, 1, 16, C_WHITE);
      canvas.clearClipRect();
      if (cfgPressed == 400) canvas.fillCircle(W - M - 16, 50, 12, C_KEY_ON);
      icEye(W - M - 16, 50, !passShow, C_SMALL);
      // キー
      for (int r = 0; r < 4; r++) {
        const char* row = KEYS[kbMode][r];
        for (int k = 0; row[k]; k++) {
          int x, y, w;
          keyRect(r, k, x, y, w);
          canvas.fillRoundRect(x, y, w, K_H, 6, cfgPressed == 100 + r * 20 + k ? C_KEY_ON : C_KEY);
          canvas.setTextDatum(middle_center);
          canvas.setTextColor(C_WHITE);
          if (row[k] == ' ') {
            canvas.setFont(&fonts::lgfxJapanGothicP_12);
            canvas.drawString("space", x + w / 2, y + K_H / 2);
          } else {
            canvas.setFont(&fonts::lgfxJapanGothicP_16);
            char ch[2] = {row[k], 0};
            canvas.drawString(ch, x + w / 2, y + K_H / 2);
          }
        }
      }
      cfgStrip(5, 3, 4, passBuf.length() < 8);
      break;
    }
    case Cfg::Join:
      cfgTitle("Wi-Fi");
      if (i18n::en) cfgCenter("Connecting to", joinSsid, true);
      else cfgCenter(joinSsid + " に", TR("つないでいます", "Connecting"), true);
      cfgStrip(0, 0, 0);
      break;
    case Cfg::VolScan:
      cfgTitle("Volumio");
      cfgCenter(TR("Volumio を探しています", "Looking for Volumio"), TR("Core2 と同じ Wi-Fi につながっているもの", "on the same Wi-Fi as this Core2"), true);
      cfgStrip(1, 0, 0);
      break;
    case Cfg::Vol: {
      cfgTitle("Volumio");
      if (vols.empty()) cfgCenter(TR("Volumio が見つかりませんでした", "No Volumio found"), TR("真ん中で探し直せます", "Tap the middle to search again"), false);
      String cur = volumioName();
      for (int i = 0; i < (int)vols.size() && i < C_ROWS; i++)
        cfgRow(i, C_LIST_Y + i * C_ROW, drawVolIcon, vols[i].name, vols[i].ip, vols[i].name == cur ? 2 : 0);
      cfgStrip(1, 2, 0);
      break;
    }
  }
  drawToast();
}

// --- 動き（探す・つなぐ。画面を止めないよう、ループのたびに少しずつ進める） ---
void settingsStep() {
  uint32_t t = millis();
  if (cfgView == Cfg::Scan) {
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_FAILED) {
      WiFi.scanNetworks(true);             // 探しそこねたら、もう一度
    } else if (n >= 0) {
      nets.clear();
      for (int i = 0; i < n; i++) {
        String s = WiFi.SSID(i);
        if (!s.length()) continue;
        bool dup = false;
        for (auto& e : nets)
          if (e.ssid == s) {                // 同じ名前は強いほうだけ
            dup = true;
            e.rssi = max(e.rssi, (int)WiFi.RSSI(i));
          }
        if (!dup) nets.push_back({s, (int)WiFi.RSSI(i), WiFi.encryptionType(i) != WIFI_AUTH_OPEN});
      }
      std::sort(nets.begin(), nets.end(), [](const Net& a, const Net& b) { return a.rssi > b.rssi; });
      WiFi.scanDelete();
      cfgGo(Cfg::Wifi);
    }
  } else if (cfgView == Cfg::Join) {
    wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) {
      Serial.printf("[encore] %s につながった（%s）\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
      showToast(i18n::en ? "Connected to " + joinSsid : joinSsid + " につながりました",
                cfgFirst ? TR("Volumio は自動で見つけます", "Volumio will be found automatically") : "");
      passBuf = "";
      oldPass = "";
      closeSettings();
    } else if (t - joinAt > 15000 || (t - joinAt > 3000 && (st == WL_CONNECT_FAILED || st == WL_NO_SSID_AVAIL))) {
      Serial.printf("[encore] %s につなげなかった（%d）\n", joinSsid.c_str(), (int)st);
      if (oldSsid.length()) WiFi.begin(oldSsid.c_str(), oldPass.c_str());   // 元の Wi-Fi に戻す
      showToast(TR("つなげませんでした", "Couldn't connect"), TR("パスワードを確かめてください", "Check the password"));
      cfgGo(Cfg::Pass);
    }
  } else if (cfgView == Cfg::VolScan && t - cfgStepAt > 300) {
    // mDNS で _Volumio._tcp を探す（数秒かかる。その前に「探しています」を一度出してある）
    vols.clear();
    int n = MDNS.queryService("Volumio", "tcp");
    for (int i = 0; i < n && (int)vols.size() < C_ROWS; i++) {
      String h = MDNS.hostname(i);
      if (h.endsWith(".local")) h.remove(h.length() - 6);
      vols.push_back({h, MDNS.IP(i).toString()});
    }
    cfgGo(Cfg::Vol);
  }
}

void startJoin(const Net& net) {
  joinSsid = net.ssid;
  oldSsid = WiFi.isConnected() ? WiFi.SSID() : String("");
  oldPass = oldSsid.length() ? WiFi.psk() : String("");
  WiFi.disconnect();
  WiFi.begin(net.ssid.c_str(), net.lock ? passBuf.c_str() : nullptr);
  joinAt = millis();
  cfgGo(Cfg::Join);
}

// --- さわる・押す ---
int settingsHit(int x, int y) {
  if (y >= RULE_Y) return 300 + (x < W / 3 ? 0 : x < W * 2 / 3 ? 1 : 2);
  if (cfgView == Cfg::Pass) {
    if (y < 32 && x < M + 32) return 401;
    if (y >= 36 && y < 64 && x >= W - M - 32) return 400;
    for (int r = 0; r < 4; r++)
      for (int k = 0; KEYS[kbMode][r][k]; k++) {
        int kx, ky, kw;
        keyRect(r, k, kx, ky, kw);
        if (x >= kx - 1 && x < kx + kw + 1 && y >= ky - 2 && y < ky + K_H + 2) return 100 + r * 20 + k;
      }
    return -1;
  }
  if (y >= C_LIST_Y && y < C_LIST_Y + C_ROWS * C_ROW) {
    int i = (y - C_LIST_Y + (int)cfgScroll) / C_ROW;
    int count = cfgView == Cfg::Menu ? 4 : cfgView == Cfg::Wifi ? (int)nets.size() : cfgView == Cfg::Vol ? (int)vols.size() : 0;
    return i < count ? i : -1;
  }
  return -1;
}

// 帯（赤い点と同じ）：i は 0 左・1 真ん中・2 右
void settingsStrip(int i, bool longPress) {
  switch (cfgView) {
    case Cfg::Menu:
      if (i == 0) closeSettings();
      break;
    case Cfg::Scan:
    case Cfg::VolScan:
      if (i == 0 && cfgFirst && cfgView == Cfg::Scan) toggleLang();
      else if (i == 0 && !cfgFirst) cfgGo(Cfg::Menu);
      break;
    case Cfg::Wifi:
      if (i == 0 && cfgFirst) toggleLang();
      else if (i == 0 && !cfgFirst) cfgGo(Cfg::Menu);
      if (i == 1) {
        WiFi.scanNetworks(true);
        cfgGo(Cfg::Scan);
      }
      break;
    case Cfg::Vol:
      if (i == 0) cfgGo(Cfg::Menu);
      if (i == 1) cfgGo(Cfg::VolScan);
      break;
    case Cfg::Pass:
      if (i == 0) kbMode = (kbMode + 1) % 3;
      if (i == 1 && passBuf.length() >= 8) {
        Net n{joinSsid, 0, true};
        startJoin(n);
      }
      if (i == 2) {
        if (longPress) passBuf = "";
        else if (passBuf.length()) passBuf.remove(passBuf.length() - 1);
      }
      break;
    case Cfg::Join:
      break;
  }
}

void settingsTap(int h) {
  if (h >= 300) return settingsStrip(h - 300, false);
  if (cfgView == Cfg::Menu) {
    if (h == 0) {
      WiFi.scanNetworks(true);
      cfgGo(Cfg::Scan);
    }
    if (h == 1) cfgGo(Cfg::VolScan);
    if (h == 2) toggleLang();
    if (h == 3) {
      ledsOn = !ledsOn;
      prefs.putUChar("led", ledsOn ? 1 : 0);
      if (!ledsOn && ledsBegun) {           // 消してから、もう送らない
        leds.clear();
        leds.show();
        for (auto& v : ledShown) v = 0;
      }
    }
  } else if (cfgView == Cfg::Wifi && h >= 0 && h < (int)nets.size()) {
    joinSsid = nets[h].ssid;
    passBuf = "";
    kbMode = 0;
    passShow = false;
    if (nets[h].lock) cfgGo(Cfg::Pass);
    else startJoin(nets[h]);
  } else if (cfgView == Cfg::Vol && h >= 0 && h < (int)vols.size()) {
    prefs.putString("volumio", vols[h].name);
    prefs.putString("ip", vols[h].ip);
    volumio::setTarget(vols[h].name, vols[h].ip);
    showToast(i18n::en ? "Using " + vols[h].name : vols[h].name + " を使います");
    closeSettings();
  } else if (cfgView == Cfg::Pass) {
    if (h == 401) cfgGo(Cfg::Wifi);
    if (h == 400) passShow = !passShow;
    if (h >= 100 && h < 200) {
      int r = (h - 100) / 20, k = (h - 100) % 20;
      if (passBuf.length() < 63) {
        passBuf += KEYS[kbMode][r][k];
        lastKeyAt = millis();
        if (kbMode == 1) kbMode = 0;        // 大文字は 1 字だけ（スマホと同じ）
      }
    }
  }
}

void readSettingsInput() {
  // 真ん中の赤い点の長押し：設定を閉じて元の画面に戻る（開くときと同じ操作）。
  // はじめての設定（Wi-Fi がまだ無い）とつないでいる間は、戻る先が無いので閉じない
  if (M5.BtnB.wasHold()) {
    if (!wake()) return;
    if (!cfgFirst && cfgView != Cfg::Join) {
      buzz(80);
      closeSettings();
    }
    return;
  }
  bool a = dotClicked(M5.BtnA), b = dotClicked(M5.BtnB), c = dotClicked(M5.BtnC), cHold = M5.BtnC.wasHold();
  if (a || b || c || cHold) {
    if (!wake()) return;
    buzz(30);
    if (a) settingsStrip(0, false);
    if (b) settingsStrip(1, false);
    if (c) settingsStrip(2, false);
    if (cHold) settingsStrip(2, true);
    return;
  }
  const auto& t = M5.Touch.getDetail();
  if (t.wasPressed() && t.base_y < H) {
    cfgPressed = wake() ? settingsHit(t.x, t.y) : -1;
    cfgScrollStart = cfgScroll;
    cfgDragging = false;
  }
  // 一覧は上下になぞって送る（Wi-Fi の一覧だけ、4 行より多いとき）
  if (t.isPressed() && cfgView == Cfg::Wifi && (int)nets.size() > C_ROWS && t.base_y >= C_LIST_Y && t.base_y < RULE_Y) {
    int dy = t.y - t.base_y;
    if (abs(dy) > 8) cfgDragging = true;
    if (cfgDragging) cfgScroll = constrain(cfgScrollStart - dy, 0.0f, float((nets.size() - C_ROWS) * C_ROW));
  }
  // 右の帯（消す）の長押しで全部消す
  if (cfgPressed == 302 && cfgView == Cfg::Pass && t.isPressed() && t.isHolding()) {
    cfgPressed = -1;
    buzz(60);
    passBuf = "";
  }
  if (t.wasReleased() && cfgPressed >= 0) {
    int h = cfgPressed;
    cfgPressed = -1;
    if (cfgDragging) {
      cfgDragging = false;
      return;
    }
    if (settingsHit(t.x, t.y) != h) return;
    buzz(20);
    settingsTap(h);
  }
  if (t.wasReleased()) cfgDragging = false;
}

// 画面のボタン（おまかせ・いいね・前・再生／一時停止・次）を動かす
void runHit(Hit h, const volumio::Now& n) {
  if (!n.reachable) {
    buzz(140);
    showToast(TR("Volumio に届きません", "Can't reach Volumio"));
    return;
  }
  if (h == H_SHUFFLE) {
    buzz();
    if (millis() < volumio::undoUntil()) volumio::undo();
    else if (!volumio::busy()) doShuffle();
  } else if (h == H_LIKE) {
    buzz();
    volumio::toggleLike();
  } else if (h == H_VOLUME) {
    buzz(40);
    volumeOpen(n);
  } else if (h == H_ALBUMS) {
    buzz(40);
    slideOpen(n, false);                   // 曲が無いときは、アルバムから開く
  } else {
    doTransport(h, n);
  }
}

// 今の再生位置（秒）。取ったあとは手元で進めて見せる（drawPlayer と同じ）
int positionNow(const volumio::Now& n) {
  uint32_t pos = n.seekMs / 1000;
  if (n.playing) pos = (n.seekMs + (millis() - n.fetchedAt)) / 1000;
  if (n.durationS) pos = min(pos, n.durationS);
  return (int)pos;
}

void startScrub(int dir, bool touch, const volumio::Now& n) {
  if (!n.reachable || !n.durationS) return;   // ラジオなど長さの無いものは動かせない
  scrubDir = dir;
  scrubTouch = touch;
  scrubStart = scrubStepAt = millis();
  seekPreview = positionNow(n);
  buzz(30);
}

// 押している間は 0.1 秒ごとに 1 秒（2 秒たったら 3 秒）ずつ動かす。離したらそこへ飛ぶ。動かしている間は true
bool stepScrub(const volumio::Now& n) {
  if (!scrubDir) return false;
  bool held = scrubTouch ? M5.Touch.getDetail().isPressed()
                         : (scrubDir < 0 ? M5.BtnA.isPressed() : M5.BtnC.isPressed());
  uint32_t now = millis();
  if (held) {
    while (now - scrubStepAt >= 100) {
      scrubStepAt += 100;
      int step = now - scrubStart > 2000 ? 3 : 1;
      seekPreview = constrain(seekPreview + scrubDir * step, 0, (int)n.durationS - 1);
    }
    return true;
  }
  scrubDir = 0;
  if (n.reachable && seekPreview >= 0) {
    buzz(30);
    volumio::seek(seekPreview);
  }
  seekPreview = -1;
  return true;
}

// ジャケットや文字の所を2回たたく：いいね
void likeByDoubleTap(const volumio::Now& n) {
  if (!n.reachable) {
    buzz(140);
    showToast(TR("Volumio に届きません", "Can't reach Volumio"));
    return;
  }
  buzz();
  flash(n.liked ? 4 : 3);
  volumio::toggleLike();
}

// 曲名の所をたたく：次に流れる曲の一覧
void openByTap(const volumio::Now& n) {
  if (!n.reachable) {
    buzz(140);
    showToast(TR("Volumio に届きません", "Can't reach Volumio"));
    return;
  }
  buzz(40);
  knowHint();
  slideOpen(n, false);
}

// 上になぞって歌詞を開けるか。受け取れる相手（Glimpse）がいないときと、曲が無いときは、前と同じで何も起きない
bool canLyrics(const volumio::Now& n) {
  int cnt;
  uint32_t ver;
  return n.reachable && n.title.length() && volumio::lyrics(cnt, ver) != volumio::Words::Off;
}

// 画面を描いている間に始まって終わった、素早いなぞり
void quickSwipe(int dx, int dy, const volumio::Now& n) {
  if (abs(dy) >= abs(dx)) {
    if (dy > 0) openByTap(n);
    else if (canLyrics(n)) lyricsOpen(n);
    return;
  }
  if (!n.reachable) {
    buzz(140);
    showToast(TR("Volumio に届きません", "Can't reach Volumio"));
    return;
  }
  startCover(dx < 0 ? 1 : -1, 0, n);
  commitCover(n);
  doTransport(dx < 0 ? H_NEXT : H_PREV, n);
}

// ジャケットの端をたたく：前の曲・次の曲。2回目を待たずにすぐ送るので、続けてたたくとその数だけ進む
void skipByEdge(Hit h, const volumio::Now& n) {
  if (!n.reachable) {
    buzz(140);
    showToast(TR("Volumio に届きません", "Can't reach Volumio"));
    return;
  }
  bool next = h == H_EDGE_NEXT;
  if (cover.phase == Cover::Still) {       // 前の曲送りでジャケットが動いている間は、動きはそのままで曲だけ送る
    startCover(next ? 1 : -1, 0, n);
    commitCover(n);
  }
  doTransport(next ? H_NEXT : H_PREV, n);
}

void readInput(const volumio::Now& n) {
  const auto& touch = M5.Touch.getDetail();
  if (touch.wasPressed()) {
    originX = quick.seen ? quick.x : touch.base_x;
    originY = quick.seen ? quick.y : touch.base_y;
  }
  // 横の電源ボタン：短く押すと画面を消す・つける
  if (M5.BtnPWR.wasClicked()) {
    lastInput = millis();
    setScreen(screen == Screen::Off ? Screen::On : Screen::Off);
  }
  // 一覧が動いている途中：指についている間はその位置を追い、離したあとの動きの途中で触られたら、終わらせてから受け取る
  if (slide.kind != Slide::None) {
    if (slide.drag) {
      lastInput = millis();
      readSlideInput();
      return;
    }
    if (!M5.Touch.getDetail().wasPressed()) return;
    endSlide();
  }
  if (view == View::Queue) {
    readQueueInput(n);
    return;
  }
  if (view == View::Lyrics) {
    readLyricsInput(n);
    return;
  }
  if (view == View::Volume) {
    readVolumeInput(n);
    return;
  }
  if (view == View::Settings) {
    readSettingsInput();
    return;
  }

  // 真ん中の赤い点の長押し：設定
  if (M5.BtnB.wasHold()) {
    if (!wake()) return;
    buzz(80);
    openSettings(false);
    return;
  }

  // 左右の赤い点の長押し：押している間、再生位置を戻す・進める。離したところから流す（短く押したときは曲送り）
  if ((M5.BtnA.wasHold() || M5.BtnC.wasHold()) && wake()) startScrub(M5.BtnA.wasHold() ? -1 : 1, false, n);
  if (stepScrub(n)) return;

  // 画面の下の3つ：前の曲・再生／一時停止・次の曲
  bool a = dotClicked(M5.BtnA), b = dotClicked(M5.BtnB), c = dotClicked(M5.BtnC);
  if (a || b || c) {
    if (!wake()) return;
    if (!n.reachable) {
      buzz(140);
      showToast(TR("Volumio に届きません", "Can't reach Volumio"));
      return;
    }
    buzz(40);
    if (a) volumio::prev();
    if (b) volumio::togglePlay();
    if (c) volumio::next();
  }

  // 画面に触れる
  //   ボタンと細い帯の絵：押した所を光らせ、離したときに同じ所の上なら動かす
  //   曲名の所：たたくと次に流れる曲。ジャケットの端：前の曲・次の曲（待たずにすぐ）。
  //   ジャケットの真ん中：1回たたくと再生／一時停止（2回目が来ないのを 0.3 秒待つ）、
  //   離してから 0.3 秒以内にもう一度押すと、その場でいいね
  const auto& t = M5.Touch.getDetail();
  // 描いている間だけ触れていた短いタップ（M5Unified からは見えなかったもの）を、たたいたことにする
  if (quickOnly(t) && !a && !b && !c && pressed == H_NONE) {
    int qx = quick.x, qy = quick.y;
    quick.seen = false;
    if (!wake()) return;
    if (qy >= H && qy - quick.ly >= 20) return;   // 赤い点から画面へ滑らせた
    if (qy >= H) {                         // 画面の下の3つ（前の曲・再生／一時停止・次の曲）
      if (!n.reachable) {
        buzz(140);
        showToast(TR("Volumio に届きません", "Can't reach Volumio"));
        return;
      }
      buzz(40);
      int k = constrain(qx * 3 / W, 0, 2);
      if (k == 0) volumio::prev();
      else if (k == 1) volumio::togglePlay();
      else volumio::next();
      return;
    }
    Hit h = coverHit(hitAt(qx, qy), qx);
    int dx = quick.lx - qx, dy = quick.ly - qy;
    if (max(abs(dx), abs(dy)) >= DRAG_PX) {  // 描いている間に素早くなぞった
      if (h < H_SEEK || (h == H_SEEK && -dy > abs(dx))) quickSwipe(dx, dy, n);
      return;
    }
    if (h >= H_TAP && h <= H_EDGE_NEXT) rememberTap(h, qx);
    if (h == H_TEXT) {
      openByTap(n);
    } else if (h == H_EDGE_PREV || h == H_EDGE_NEXT) {
      skipByEdge(h, n);
    } else if (h == H_TAP) {
      if (tapAt && millis() - tapAt < DOUBLE_MS) {
        tapAt = 0;
        likeByDoubleTap(n);
      } else {
        tapAt = millis();
      }
    } else if (h != H_NONE && h != H_SEEK) {
      runHit(h, n);
    }
    return;
  }
  if (t.wasPressed() && originY < H) {
    bool awake = wake();
    pressed = awake ? coverHit(hitAt(originX, originY), originX) : H_NONE;
    gestureOk = awake && pressed <= H_SEEK && !coverMoving();   // 下の帯は長押しに使うので、なぞる操作にしない
    pressAt = millis();
    if (pressed == H_TAP && tapAt && millis() - tapAt < DOUBLE_MS) {
      tapAt = 0;
      pressed = H_NONE;
      likeByDoubleTap(n);
    }
  }
  // なぞる：12 点動いたら、向きの大きいほうに決める。たたく・長押しは無かったことにする
  if (t.isPressed() && gestureOk) {
    int dx = t.x - originX, dy = t.y - originY;
    if (max(abs(dx), abs(dy)) >= DRAG_PX) {
      gestureOk = false;
      bool side = abs(dx) > abs(dy), bar = pressed == H_SEEK;
      if (!(bar && side)) pressed = H_NONE;
      if (bar && (side || dy > 0)) {
        // バーの上：横は再生位置、上は歌詞。下は、すぐ下の赤い点へ向かう指なので何もしない
      } else if (!n.reachable && (side || dy > 0)) {
        buzz(140);
        showToast(TR("Volumio に届きません", "Can't reach Volumio"));
      } else if (side) {
        startCover(dx < 0 ? 1 : -1, dx, n);
      } else if (dy > 0) {
        slideOpen(n, true);
        return;
      } else if (canLyrics(n)) {
        lyricsOpen(n);
        return;
      }
    }
  }
  if (cover.phase == Cover::Drag) {
    int dx = t.x - originX;
    if (t.isPressed()) {
      cover.x = constrain(dx, -ART, ART);
      if (dx) cover.dir = dx < 0 ? 1 : -1;   // 指が反対側へ行ったら、向きも替わる
      cover.speed.feed(cover.x);
    } else {
      if (goes(fabsf(cover.x), -cover.dir * cover.speed.v, COVER_GO)) {
        commitCover(n);
        doTransport(cover.dir > 0 ? H_NEXT : H_PREV, n);
      } else {
        cover.phase = Cover::Back;
        cover.at = millis();
      }
    }
    return;
  }
  if (t.wasReleased() && gestureOk && pressed != H_NONE && sweptUnseen(DRAG_PX)) {
    int dx = quick.lx - originX, dy = quick.ly - originY;
    bool bar = pressed == H_SEEK;
    gestureOk = false;
    if (!bar || abs(dy) >= abs(dx)) {
      pressed = H_NONE;
      seekPreview = -1;
      if (!bar || dy < 0) quickSwipe(dx, dy, n);
      return;
    }
  }
  // 再生位置：なぞっている間は指の所を出し、離したらそこへ飛ぶ
  if (pressed == H_SEEK && n.durationS) {
    if (t.isPressed()) {
      float k = constrain((t.x - M) / float(W - 2 * M), 0.0f, 1.0f);
      seekPreview = (int)(k * n.durationS);
    }
    if (t.wasReleased()) {
      pressed = H_NONE;
      if (n.reachable && seekPreview >= 0) {
        buzz(30);
        volumio::seek(seekPreview);
      }
      seekPreview = -1;
      return;
    }
  } else if (pressed != H_SEEK && !scrubDir) {
    seekPreview = -1;
  }
  // 画面の帯の前の曲・次の曲の絵を長押ししたときも、同じく戻す・進める
  if ((pressed == H_PREV || pressed == H_NEXT) && t.isPressed() && max(abs(t.x - originX), abs(t.y - originY)) >= 16)
    pressed = H_NONE;                      // なぞった（下の帯からは、なぞる操作にも長押しにもしない）
  if ((pressed == H_PREV || pressed == H_NEXT) && t.isPressed() && millis() - pressAt >= LONG_MS) {
    int dir = pressed == H_PREV ? -1 : 1;
    pressed = H_NONE;                      // 離したときに曲送りをしない
    startScrub(dir, true, n);
  }

  // 長押し：ジャケットや文字の所は次に流れる曲の一覧、ハートのボタンはいいねした曲からおまかせ
  if (pressed >= H_LIKE && pressed <= H_TEXT && t.isPressed() && millis() - pressAt >= LONG_MS &&
      abs(t.x - originX) < 16 && abs(t.y - originY) < 16) {
    Hit h = pressed;
    pressed = H_NONE;                      // 離したときには何もしない
    if (!n.reachable) {
      buzz(140);
      showToast(TR("Volumio に届きません", "Can't reach Volumio"));
    } else if (h != H_LIKE) {
      buzz(80);
      slideOpen(n, false);
    } else if (!volumio::busy()) {
      buzz(80);
      sweepUntil = millis() + 900;
      volumio::shuffleLiked();
      showToast(TR("いいねした曲から選んでいます", "Picking from liked songs"), "", 4000);
    }
  }
  if (t.wasReleased() && pressed != H_NONE) {
    Hit h = pressed;
    pressed = H_NONE;
    bool still = abs(t.x - originX) < 16 && abs(t.y - originY) < 16;
    if (still && h >= H_TAP && h <= H_EDGE_NEXT) rememberTap(h, originX);
    if (h == H_TAP) {
      if (still) tapAt = millis();
      return;
    }
    if (h == H_EDGE_PREV || h == H_EDGE_NEXT) {
      if (still) skipByEdge(h, n);
      return;
    }
    if (h == H_TEXT) {
      if (still) openByTap(n);
      return;
    }
    if (hitAt(t.x, t.y) != h) return;
    runHit(h, n);
  }
  if (tapAt && millis() - tapAt >= DOUBLE_MS) {
    tapAt = 0;
    if (!n.reachable) {
      buzz(140);
      showToast(TR("Volumio に届きません", "Can't reach Volumio"));
      return;
    }
    flash(n.playing ? 2 : 1);
    doTransport(H_TOGGLE, n);
  }
}

// ---------- 起動と Wi-Fi の設定 ----------
// 無いキーを読むと記録にエラーが出るので、あるときだけ読む
String volumioName() { return prefs.isKey("volumio") ? prefs.getString("volumio") : String("volumio"); }
String savedIpOf() { return prefs.isKey("ip") ? prefs.getString("ip") : String(""); }

void splash(const char* line) {
  canvas.fillScreen(C_BG);
  canvas.setTextDatum(middle_center);
  canvas.setFont(&fonts::lgfxJapanGothicP_24);
  canvas.setTextColor(C_WHITE);
  canvas.drawString("Encore", W / 2, H / 2 - 12);
  canvas.setFont(&fonts::lgfxJapanGothicP_12);
  canvas.setTextColor(rgb(150, 150, 156));
  canvas.drawString(line, W / 2, H / 2 + 20);
  canvas.pushSprite(0, 0);
}

}  // namespace

const char* resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "電源を入れた";
    case ESP_RST_SW: return "プログラムが再起動した";
    case ESP_RST_PANIC: return "プログラムが止まった（例外）";
    case ESP_RST_INT_WDT: return "割り込みの見張りで止まった";
    case ESP_RST_TASK_WDT: return "作業の見張りで止まった";
    case ESP_RST_WDT: return "見張りで止まった";
    case ESP_RST_BROWNOUT: return "電圧が下がった";
    case ESP_RST_DEEPSLEEP: return "眠りから戻った";
    default: return "そのほか";
  }
}

void setup() {
  auto cfg = M5.config();
  cfg.serial_baudrate = 115200;   // M5Unified は、これを決めないと Serial を始めない（[encore] の記録が出なかった）
  M5.begin(cfg);
  // 一覧の写しは PSRAM に置く（50 曲分）
  qItems = (volumio::QItem*)heap_caps_malloc(sizeof(volumio::QItem) * volumio::kQueueMax, MALLOC_CAP_SPIRAM);
  for (int i = 0; i < volumio::kQueueMax; i++) new (&qItems[i]) volumio::QItem();
  Serial.printf("\n[encore] 起動。前に止まった理由: %s\n", resetName(esp_reset_reason()));
  M5.Display.setBrightness(BRIGHT);
  M5.Power.setVibration(0);

  canvas.setPsram(true);
  canvas.setColorDepth(16);
  canvas.createSprite(W, H);
  spare.setPsram(true);
  spare.setColorDepth(16);
  if (!spare.createSprite(W, H)) Serial.println("[encore] 動き用の画面のメモリが取れない（動かさずに替える）");
  art.setPsram(true);
  art.setColorDepth(16);
  art.createSprite(ART, ART);
  art.fillScreen(rgb(48, 48, 56));
  recolor();

  prefs.begin("encore", false);
  // 無いキーを読むと記録にエラーが出るので、あるときだけ読む
  i18n::en = prefs.isKey("lang") && prefs.getUChar("lang") == 1;
  hintCount = prefs.isKey("hint") ? prefs.getUChar("hint") : 0;
  lyricHints = prefs.isKey("hintL") ? prefs.getUChar("hintL") : 0;
  volumeBtn = prefs.isKey("vol") && prefs.getUChar("vol") == 1;
  ledsOn = !prefs.isKey("led") || prefs.getUChar("led") == 1;
  if (ledsOn) {
    leds.begin();
    ledsBegun = true;
    leds.clear();
    leds.show();
  }
  uint64_t mac = ESP.getEfuseMac();
  char id[5];
  snprintf(id, sizeof(id), "%04X", (unsigned)((mac >> 32) & 0xFFFF));
  apName = String("Encore-") + id;

  // 覚えている Wi-Fi につなぐ（ESP32 の Wi-Fi の記憶。前に別のプログラムでつないだものも使う）。
  // 10 秒でつながらなければ、Core2 の画面で Wi-Fi を選ぶ（スマホは要らない）。
  // 真ん中の赤い点を押したまま電源を入れると、つながったあとに設定の画面を開く
  splash(TR("つないでいます", "Connecting"));
  WiFi.mode(WIFI_STA);
  WiFi.begin();
  bool force = false;
  for (uint32_t t0 = millis(); millis() - t0 < 10000 && WiFi.status() != WL_CONNECTED;) {
    M5.update();
    if (M5.BtnB.isPressed()) force = true;
    delay(20);
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[encore] 覚えている Wi-Fi につながらない。画面で選んでもらう");
    openSettings(true);
    while (view == View::Settings) {      // つながるまで、設定の画面だけを動かす
      M5.update();
      readSettingsInput();
      settingsStep();
      drawSettings();
      canvas.pushSprite(0, 0);
      delay(30);
    }
  }

  WiFi.setSleep(false);                   // 画面が出ている間は Wi-Fi の省電力を切る（setScreen を見る）
  String host = apName;
  host.toLowerCase();
  MDNS.begin(host.c_str());
  Serial.printf("[encore] Wi-Fi %s・%s、Volumio の名前 %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(),
                volumioName().c_str());
  volumio::begin(volumioName(), savedIpOf());
  lastInput = millis();
  if (force) openSettings(false);
}

void loop() {
  M5.update();
  if (M5.Touch.getCount()) touchSeenAt = millis();
  volumio::Now n = volumio::snapshot();
  uint32_t t = millis();

  readInput(n);
  quick.seen = false;                      // のぞいた結果は、この M5.update() の分だけ使う
  if (view == View::Settings) settingsStep();
  // 押したままの音量は、離した・画面が替わった・届かなくなった、のどれでも必ず止める
  if (view != View::Volume || !volHeld || !M5.Touch.getDetail().isPressed() || !n.reachable) volumio::volumeHold(0);
  if (view != View::Volume) volumio::watchVolume(false);
  {
    volumio::Remote r = volumio::remote();
    if (r.known && r.dac != volumeBtn && pressed == H_NONE) {   // 次に電源を入れたとき、ボタンの場所が途中で動かないように覚える
      volumeBtn = r.dac;
      prefs.putUChar("vol", volumeBtn);
    }
  }
  // 操作の中で millis() で時刻を記録する（一覧を開いた時刻・最後に触った時刻）ので、ここで今の時刻を取り直す。
  // 古い t のままだと「t - その時刻」が負になり、符号なしでとても大きな数になって、開いた一覧がすぐ閉じたり、
  // 触った直後に画面が暗くなったりする
  t = millis();

  // 作業の側からの知らせ
  volumio::Toast incoming;
  if (volumio::takeToast(incoming)) {
    toast = incoming;
    toastUntil = t + incoming.ms;
  }

  // 新しいジャケット
  if (volumio::copyArt(art, artVersion)) recolor();

  // 最後に届いた IP を覚える（次に起動したとき、名前で見つからなくても使える）
  static String savedIp = savedIpOf();
  String ip = volumio::lastIp();
  if (n.reachable && ip.length() && ip != savedIp) {
    prefs.putString("ip", ip);
    savedIp = ip;
  }

  // 電池（10秒ごと）
  static uint32_t batAt = 0;
  if (!batAt || t - batAt > 10000) {
    batAt = t;
    batteryLevel = M5.Power.getBatteryLevel();
    onUsb = M5.Power.getVBUSVoltage() > 4000;
    lowBattery = batteryLevel >= 0 && batteryLevel <= 15 && M5.Power.isCharging() != m5::Power_Class::is_charging;
  }

  // 本体の緑のランプ：Volumio につながっている間だけ点ける
  static int lampOn = -1;
  int wantLamp = n.reachable && screen != Screen::Off ? 1 : 0;
  if (wantLamp != lampOn) {
    M5.Power.setLed(wantLamp ? 128 : 0);
    lampOn = wantLamp;
  }

  // 一覧は、時間がたっても勝手には戻さない（左の赤い点か帯の「戻る」で戻る）

  // 触らないと暗くし、電池のときは消す（USB につないでいる間は消さない）
  // 歌詞を見ている間は、触らなくても暗くしない（電池のときの 10 分で消すのは同じ）
  bool reading = view == View::Lyrics && n.playing && (lKind == volumio::Words::Time || lKind == volumio::Words::Text);
  if (screen != Screen::Off) {
    uint32_t idle = t - lastInput;
    if (!onUsb && idle > OFF_MS) setScreen(Screen::Off);
    else if (onUsb && !n.playing && idle > OFF_MS_USB_PAUSED) setScreen(Screen::Off);
    else if (!reading && idle > (onUsb ? DIM_MS_USB : DIM_MS) && screen == Screen::On) setScreen(Screen::Dim);
  }

  // メモリの様子（15秒ごと。止まる原因を探すため）
  static uint32_t memAt = 0;
  if (t - memAt > 15000) {
    memAt = t;
    Serial.printf("[encore] 内蔵メモリ 空き %u（最小 %u）、PSRAM 空き %u\n", (unsigned)ESP.getFreeHeap(),
                  (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getFreePsram());
  }

  // 振動を止める
  if (vibeUntil && t >= vibeUntil) {
    M5.Power.setVibration(0);
    vibeUntil = 0;
  }

  updateLeds(n);

  // 画面（動きがある間は 25 こま／秒、止まっているときは 2 こま／秒）
  static uint32_t frameAt = 0;
  bool moving = t < toastUntil || volumio::busy() || !n.reachable || marqueeActive || pressed != H_NONE || scrubDir || t < flashUntil ||
                view == View::Queue || view == View::Volume || view == View::Settings;
  bool scrolling = view == View::Queue && (qDragging || qPulled || qVel != 0);
  // 曲名が流れているだけのときは 20 こま／秒で十分（1 こまに 2 点ほど進む）。描く回数を減らして電池と動きの余裕を作る
  bool onlyText = view == View::Player && marqueeActive && t >= toastUntil && !volumio::busy() && n.reachable &&
                  pressed == H_NONE && t >= flashUntil;
  // 一覧やジャケットが動いている間は、送れるだけ速く。動く所だけを送るので、全部を描き直すより速い
  bool sliding = slide.kind != Slide::None;
  if (cover.phase == Cover::Wait) stepCover(n);
  // 歌詞は、行が替わるときと触ったときだけ描く。行が替わったら、待たずにすぐ
  bool words = view == View::Lyrics && n.reachable && !sliding;
  if (words) coastLyrics();
  if (words && stepLyricView(n)) moving = true;
  if (words && lNow != lShown) frameAt = 0;
  uint32_t every = sliding || coverMoving() ? 15 : words && moving ? 25 : scrolling ? 30 : onlyText ? 50 : moving ? 40 : 500;   // 一覧をなぞっている間は、こまを少し増やす
  if (screen != Screen::Off && t - frameAt >= every) {
    frameAt = t;
    // 焼き付き対策：同じ所に同じ絵が出続けないよう、画面全体を 1 点ずつ円を描くようにずらす。
    static const int8_t SHIFT[8][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}};
    const int8_t* d = SHIFT[(t / SHIFT_MS) % 8];
    if (sliding) {
      drawSlide(d[0], d[1]);
      if (slide.kind == Slide::None) frameAt = 0;   // 動き終わったら、すぐにいつもの描き方へ
      return;
    }
    if (coverMoving() && view == View::Player && n.reachable) {
      stepCover(n);
      drawCover();
      M5.Display.setClipRect(ART_X + d[0], ART_Y + d[1], ART, ART);
      canvas.pushSprite(d[0], d[1]);
      M5.Display.clearClipRect();
      return;
    }
    if (view == View::Settings) drawSettings();
    else if (n.reachable && view == View::Queue) drawQueue(n);
    else if (n.reachable && view == View::Lyrics) drawLyrics(n);
    else if (n.reachable && view == View::Volume) drawVolume(n);
    else if (n.reachable) drawPlayer(n);
    else
      drawFull(false, TR("Volumio を探しています", "Looking for Volumio"), TR("Core2 と同じ Wi-Fi につながった", "It needs to be on the same"),
               TR("Volumio を見つけしだい使えます", "Wi-Fi as this Core2"));
    peekTouch();
    // 送るのにも 30 ms ほどかかるので、上と下の半分に分けて、その間にも触れているかをのぞく
    M5.Display.setClipRect(0, 0, W, H / 2);
    canvas.pushSprite(d[0], d[1]);
    peekTouch();
    M5.Display.setClipRect(0, H / 2, W, H - H / 2);
    canvas.pushSprite(d[0], d[1]);
    M5.Display.clearClipRect();
    peekTouch();
    // あいた 1 点の縁には、その画面の端の 1 列（1 行）をずらさずにもう一度写す。
    // 前は再生の画面の背景の色で塗っていたため、設定や一覧の画面では、上や右の端に別の色の線が出ていた
    if (d[0] > 0) { M5.Display.setClipRect(0, 0, d[0], H); canvas.pushSprite(0, d[1]); }
    if (d[0] < 0) { M5.Display.setClipRect(W + d[0], 0, -d[0], H); canvas.pushSprite(0, d[1]); }
    if (d[1] > 0) { M5.Display.setClipRect(0, 0, W, d[1]); canvas.pushSprite(d[0], 0); }
    if (d[1] < 0) { M5.Display.setClipRect(0, H + d[1], W, -d[1]); canvas.pushSprite(d[0], 0); }
    if (d[0] && d[1]) { M5.Display.setClipRect(d[0] > 0 ? 0 : W - 1, d[1] > 0 ? 0 : H - 1, 1, 1); canvas.pushSprite(0, 0); }   // 角の 1 点
    M5.Display.clearClipRect();
  }
  delay(5);
}
