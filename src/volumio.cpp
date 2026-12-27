// Volumio とのやりとり。PC やほかのサーバーを通さず、Core2 の上で直接行う。
//   様子        REST の getState を1秒ごと（画面が消えている間は5秒ごと）
//   おまかせ    REST の browse?uri=albums:// からアルバムをランダムに選び、1枚から1曲ずつ 25 曲。
//               先に 3 曲だけ replaceAndPlay で鳴らし、残りは addToQueue で足す
//               入れ替える前の並び（getQueue）を覚えておき、6秒の間だけ「元に戻す」で戻せる
//   いいね      Volumio のお気に入り。照らし合わせは REST の browse?uri=favourites、
//               入れる・外すは REST に無いので socket.io（ロングポーリング）の addToFavourites・removeFromFavourites
#include "volumio.h"
#include "i18n.h"
#include "jpeg_dc.h"

#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <JPEGDEC.h>
#include <LittleFS.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>

#include <new>
#include <algorithm>
#include <vector>

#include "third_party/stb_image.h"

namespace volumio {
namespace {

constexpr int kCount = 25;             // おまかせで入れる曲の数
constexpr int kFirst = 3;              // そのうち、先に選んで鳴らす数（残りは鳴っている間に足す）
constexpr uint32_t kUndoMs = 6000;     // 「元に戻す」が使える長さ
constexpr uint32_t kUndoAlbumMs = 15000;  // アルバムを流したあとは 15 秒（CM4Stack の画面と同じ）
constexpr size_t kArtMax = 5600 * 1024;     // ジャケットの読み込みの上限（Volumio は 5MB までの絵を返すので、それより少し大きく）
constexpr int kArt = 140;              // 画面のジャケットの大きさ（点）
constexpr int kArtCache = 24;          // 覚えておくジャケットの数（1枚 約 39KB、PSRAM に置く）
constexpr int kArtDisk = 220;          // 本体の記憶（LittleFS、約 9.9MB。partitions.csv）に残すジャケットの数。1枚 40KB 分の場所を使う
constexpr size_t kArtBytes = kArt * kArt * 2;

// 大きな JSON は PSRAM に置く（内蔵のメモリは Wi-Fi が使うため）
struct SpiRam : ArduinoJson::Allocator {
  void* allocate(size_t n) override { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }
  void deallocate(void* p) override { heap_caps_free(p); }
  void* reallocate(void* p, size_t n) override { return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM); }
};
SpiRam psram;

enum JobType : uint8_t { J_CMD, J_SHUFFLE, J_SHUFFLE_LIKED, J_UNDO, J_LIKE, J_POLL, J_QUEUE, J_ALBUMS, J_PLAY_ALBUM, J_REMOTE, J_HOLD };
struct Job {
  JobType type;
  char cmd[20];                         // play&N=番号 も入る長さ
};

void post(JobType t, const char* cmd = "");   // 作業のタスクに頼む（下で定める）
void saveUndo();                               // 入れ替える前の並びを覚える（下で定める）
void showArt(M5Canvas* src, const String& why = String());   // 画面に出すジャケットを入れ替える（下で定める）

SemaphoreHandle_t mtx;
QueueHandle_t jobs;
Now now_;
Toast toast_;
bool hasToast_ = false;
volatile bool shuffling_ = false;     // おまかせの途中（画面のおまかせのボタンが回る）
volatile bool liking_ = false;        // いいねの途中
volatile uint32_t undoUntil_ = 0;
volatile bool fillStop_ = false;      // おまかせの残りを足すのをやめる（元に戻す・別のものを流す、と頼まれた）
volatile bool slow_ = false;

String name_, ip_, base_;              // ip_ と base_ は作業のタスクだけが書き、読むときは baseUrl()・lastIp() で（錠をかけて写す）
QueueHandle_t cmds;                    // 再生・一時停止・曲送りは別のタスクで、すぐに送る（ほかの作業の後ろで待たせない）
TaskHandle_t artTask_ = nullptr;       // ジャケットは別のタスクで読む（読む間も操作を止めない）
String artWant_;                       // 出したいジャケット（錠をかけて読み書き）
constexpr int kAhead = 4;              // 先に読んでおくジャケット：次の 3 曲と前の 1 曲
String aheadWant_[kAhead];             // 先に読んでおくジャケット（錠をかけて読み書き。読んだら空にする）
bool aheadWanted_ = false;
bool previewArt_ = false;              // 今の曲のジャケットを読んでいる間だけ true（プログレッシブ JPEG の粗い絵を先に出す）
bool artRequested_ = false;
QItem* queue_ = nullptr;               // 次に流れる曲（kQueueMax 個、PSRAM。錠をかけて読み書き）
int queueN_ = 0, queueFor_ = -1;       // queueFor_ は一覧を取ったときの今の曲の位置
bool queueReady_ = false, queueFailed_ = false;
uint32_t queueVersion_ = 0;
bool thumbsWanted_ = false;            // 一覧の見えている行のジャケットを読んでほしい（錠をかけて読み書き）
constexpr int kThumbs = 12;            // 一覧の見えている所と、その少し先（アルバムは 3 列 × 4 段）
String thumbWant_[kThumbs];
uint32_t holdUntil_ = 0;
uint32_t seekHoldUntil_ = 0;           // 再生位置を動かした直後は、古い位置で戻さない               // 再生／一時停止を押してから、Volumio の様子が追いつくまでは画面の値を保つ
bool holdPlaying_ = false;
int fails_ = 0;

M5Canvas* artWork_ = nullptr;          // 作業の側で描いている途中のジャケット
M5Canvas* artNext_ = nullptr;          // 描き終えたジャケット（画面の側はここから写す）
uint32_t artVersion_ = 0;
String artPath_;

struct ArtSlot {
  uint32_t key = 0;
  uint32_t used = 0;
  M5Canvas* c = nullptr;
};
ArtSlot artCache_[kArtCache];

JsonDocument favs_(&psram);            // お気に入りの一覧（30秒覚える）
uint32_t favsAt_ = 0;
bool favsValid_ = false;

char* albums_ = nullptr;               // アルバムごとに「場所\0名前\0アーティスト\0ジャケット\0」を並べたもの（10分覚える。錠をかけて入れ替える）
uint32_t* albumOfs_ = nullptr;
size_t albumN_ = 0;
uint32_t albumsAt_ = 0;
uint32_t albumsVersion_ = 0;           // アルバムの一覧が新しくなるたびに増える
bool albumsFailed_ = false;

// 今の曲の歌詞（錠をかけて読み書き）。文字は PSRAM に「行\0行\0」と並べる
struct LyricLine {
  float at;
  uint32_t ofs;
};
constexpr size_t kLyricMax = 600, kLyricBytes = 64 * 1024;
constexpr int kLyricsPort = 4780;      // Glimpse の窓口
Words lyricKind_ = Words::Off;
LyricLine* lyricLines_ = nullptr;
char* lyricText_ = nullptr;
int lyricN_ = 0;
uint32_t lyricVersion_ = 0;
String lyricSong_;                     // どの曲の歌詞か（作業のタスクだけが使う）
bool lyricHost_ = false;               // Glimpse がいると分かっている
uint32_t lyricRetryAt_ = 0;            // 次に聞きに行く時刻（0 なら曲が替わるまで聞かない）
int lyricTries_ = 0;
volatile bool lyricReset_ = false;    // 使う Volumio を替えたので、はじめから聞き直す

// Glimpse に頼めること（錠をかけて読み書き）
Remote remote_;
String remoteUri_;                     // どの曲についての様子か
uint32_t remoteAt_ = 0;                // 次に様子を聞く時刻
uint32_t remoteDone_ = 0;              // 最後に見た「送り終わり」の番号
bool remoteDoneSeen_ = false;
volatile uint32_t remotePosts_ = 0;    // 頼んだ回数。聞いている間に頼んだら、その返事は古いので捨てる
volatile bool volumeWatch_ = false;
volatile int8_t holdWant_ = 0;         // 押したままの向き（0 離した）

JsonDocument undo_(&psram);            // おまかせの前の並び {"list": [...], "index": n}
bool undoValid_ = false;

uint32_t recent_[300];                 // 直前に選んだ曲（同じ曲が続かないように）
size_t recentN_ = 0, recentAt_ = 0;

struct Lock {
  Lock() { xSemaphoreTake(mtx, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mtx); }
};

String baseUrl() {
  Lock l;
  return base_;
}

void toast(const String& text, const String& sub = "", uint32_t ms = 1600) {
  Lock l;
  toast_.text = text;
  toast_.sub = sub;
  toast_.ms = sub.length() ? 3000 : ms;
  hasToast_ = true;
}

// ---------- 文字の処理 ----------
// アドレスの中の、日本語などの ASCII でない字と空白だけを %XX にする（ほかの記号と、もう %XX のものはそのまま）
String encodeLoose(const String& s) {
  static const char* hex = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() + 16);
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if (c > 0x20 && c < 0x7F) {
      out += (char)c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

String urlEncode(const String& s) {
  static const char* hex = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() * 3);
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

String urlDecode(const String& s) {
  String out;
  out.reserve(s.length());
  for (size_t i = 0; i < s.length(); i++) {
    if (s[i] == '%' && i + 2 < s.length() && isxdigit(s[i + 1]) && isxdigit(s[i + 2])) {
      out += (char)strtol(s.substring(i + 1, i + 3).c_str(), nullptr, 16);
      i += 2;
    } else {
      out += s[i];
    }
  }
  return out;
}

// 曲の場所の書き方をそろえる（getState と favourites で頭が違うことがあるため）
String normUri(const String& u) {
  String s = urlDecode(u);
  while (s.startsWith("/")) s.remove(0, 1);
  if (s.startsWith("music-library/")) s.remove(0, 14);
  else if (s.startsWith("mnt/")) s.remove(0, 4);
  return s;
}

uint32_t hashOf(const String& s) {  // FNV-1a
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < s.length(); i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
  return h;
}

// ジャケットを覚える鍵。読み方を変えた（埋め込みのジャケットも見る）ので、前の版で覚えた絵（Volumio のいつもの絵など）を使わないよう、頭に版を付ける
// 同じフォルダのジャケットは、今の曲・次の曲・アルバムの一覧で場所の書き方が少し違う（/mnt の有る無し・icon・アーティスト名）ので、
// path= があればフォルダで覚える
String albumartFolder(const String& path);
uint32_t artKey(const String& path) {
  String f = path.indexOf("/albumart?") >= 0 ? albumartFolder(path) : String("");
  return f.length() ? hashOf("art3:p:" + f) : hashOf("art3:" + path);
}

bool recentHas(uint32_t h) {
  for (size_t i = 0; i < recentN_; i++)
    if (recent_[i] == h) return true;
  return false;
}

void recentAdd(uint32_t h) {
  recent_[recentAt_] = h;
  recentAt_ = (recentAt_ + 1) % 300;
  if (recentN_ < 300) recentN_++;
}

// ---------- Volumio を探す ----------
bool looksLikeIp(const String& s) {
  for (size_t i = 0; i < s.length(); i++)
    if (!isdigit(s[i]) && s[i] != '.') return false;
  return s.length() >= 7;
}

bool resolve() {
  String host;
  {
    Lock l;
    host = name_;
  }
  if (host.endsWith(".local")) host.remove(host.length() - 6);   // ESP32 の mDNS は .local を付けずに聞く
  IPAddress ip;
  if (looksLikeIp(host)) {
    ip.fromString(host);
  } else {
    ip = MDNS.queryHost((char*)host.c_str(), 2500);
  }
  if (ip == IPAddress()) {
    // 名前で見つからないときは、Volumio が知らせているサービス（_Volumio._tcp）から探す。
    // 1台だけならそれを使う。何台かあれば、名前が合うものを選ぶ
    int n = MDNS.queryService("Volumio", "tcp");
    for (int i = 0; i < n; i++) {
      String h = MDNS.hostname(i);
      h.toLowerCase();
      if (n == 1 || h.startsWith(host + ".") || h == host) {
        ip = MDNS.IP(i);
        break;
      }
    }
    Serial.printf("[encore] Volumio のサービスを %d 台見つけた\n", n);
  }
  if (ip == IPAddress()) {
    if (ip_.length()) {          // 見つからないときは、前回届いた IP を使う
      Lock l;
      base_ = "http://" + ip_;
      return true;
    }
    return false;
  }
  {
    Lock l;
    ip_ = ip.toString();
    base_ = "http://" + ip_;
  }
  Serial.printf("[encore] Volumio は %s\n", ip_.c_str());
  return true;
}

// ---------- HTTP ----------
constexpr uint32_t kReadLimitMs = 120000;   // 1つの返事を読むのにかける時間の上限（届き続けていても）

// 返事を全部 PSRAM に読み込む。届くのを待つ間は delay(1) で譲る。
// （ストリームから直接読むと、届くまで休まずに回り続け、作業の見張り（task_wdt）が働いて再起動する）
uint8_t* readAll(HTTPClient& http, size_t cap, uint32_t timeoutMs, size_t& len) {
  len = 0;
  int total = http.getSize();
  size_t size = total > 0 ? min((size_t)total, cap) : min((size_t)65536, cap);
  uint8_t* buf = (uint8_t*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
  if (!buf) return nullptr;
  WiFiClient* s = http.getStreamPtr();
  uint32_t last = millis(), start = last;
  while (len < cap && (total < 0 || (int)len < total)) {
    if (millis() - start > kReadLimitMs) break;   // 少しずつしか送らない相手でも、いつまでも待たない
    int a = s->available();
    if (a > 0) {
      if (len + a > size) {           // 足りなければ広げる（上限まで）
        size_t want = min(cap, max(size * 2, len + a));
        uint8_t* more = (uint8_t*)heap_caps_realloc(buf, want, MALLOC_CAP_SPIRAM);
        if (!more) break;
        buf = more;
        size = want;
      }
      len += s->readBytes(buf + len, min((size_t)a, size - len));
      last = millis();
    } else {
      if (!http.connected() || millis() - last > timeoutMs) break;
      delay(1);
    }
  }
  return buf;
}

// 返事を届いた順に読みながら JSON にする（全部を貯めないので、大きな一覧でもメモリを食わない）。
// 届くのを待つ間は delay(1) で譲る（休まずに待つと、作業の見張り（task_wdt）が働いて再起動する）
struct SlowReader {
  WiFiClient* s;
  uint32_t timeoutMs;
  uint32_t last, start;
  size_t count;                        // 渡した大きさ
  size_t limit = SIZE_MAX;             // これより大きい返事は、途中でやめる
  // 届いた分をまとめて受け取っておき、1文字ずつはここから渡す。
  // （WiFiClient に1文字ごとに聞くと、そのたびに通信の側へ問い合わせるので、大きな返事ほど遅くなる）
  char buf[1024];
  size_t pos = 0, fill = 0;
  SlowReader(WiFiClient* stream, uint32_t timeout)
      : s(stream), timeoutMs(timeout), last(millis()), start(millis()), count(0) {}
  // 次の分が届くまで待って受け取る。もう来なければ false
  bool more() {
    if (millis() - start > kReadLimitMs) return false;
    int a;
    while ((a = s->available()) <= 0) {
      if (!s->connected() || millis() - last > timeoutMs) return false;
      delay(1);
    }
    int r = s->read((uint8_t*)buf, min((size_t)a, sizeof(buf)));
    if (r <= 0) return false;
    pos = 0;
    fill = r;
    last = millis();
    return true;
  }
  int read() {
    if (count >= limit || (pos >= fill && !more())) return -1;
    count++;
    return (uint8_t)buf[pos++];
  }
  size_t readBytes(char* dst, size_t n) {
    size_t got = 0;
    while (got < n && count < limit) {
      if (pos >= fill && !more()) break;
      size_t k = min(min(n - got, fill - pos), limit - count);
      memcpy(dst + got, buf + pos, k);
      pos += k;
      got += k;
      count += k;
    }
    return got;
  }
};

size_t lastJsonBytes_ = 0;             // 直前に読んだ返事の大きさ（記録用）

int lastCode_ = 0;                     // 直前の返事の番号（200・404 など。届かなければ負の数）

bool getJsonUrl(const String& url, JsonDocument& doc, JsonDocument* filter, uint32_t timeoutMs, uint32_t connectMs = 3000,
                size_t limit = SIZE_MAX) {
  WiFiClient client;
  HTTPClient http;
  http.useHTTP10(true);          // 分割された返事（chunked）の区切りが混ざらないように
  http.setConnectTimeout(connectMs);
  http.setTimeout(timeoutMs);
  lastCode_ = -1;
  if (!http.begin(client, url)) return false;
  int code = lastCode_ = http.GET();
  if (code != 200) {
    http.end();
    return false;
  }
  SlowReader r(http.getStreamPtr(), timeoutMs);
  r.limit = limit;
  DeserializationError err = filter ? deserializeJson(doc, r, DeserializationOption::Filter(*filter))
                                    : deserializeJson(doc, r);
  lastJsonBytes_ = r.count;
  http.end();
  return !err;
}

bool getJson(const String& path, JsonDocument& doc, JsonDocument* filter, uint32_t timeoutMs) {
  return getJsonUrl(baseUrl() + path, doc, filter, timeoutMs);
}

bool postJson(const String& path, const String& body, uint32_t timeoutMs = 8000) {
  WiFiClient client;
  HTTPClient http;
  http.setConnectTimeout(3000);
  http.setTimeout(timeoutMs);
  if (!http.begin(client, baseUrl() + path)) return false;
  http.addHeader("Content-Type", "application/json");
  int code = http.POST((uint8_t*)body.c_str(), body.length());
  http.end();
  return code >= 200 && code < 300;
}

// POST して、返事の JSON も読む
bool postJsonUrl(const String& url, const String& body, JsonDocument& doc, uint32_t timeoutMs, uint32_t connectMs) {
  WiFiClient client;
  HTTPClient http;
  http.useHTTP10(true);
  http.setConnectTimeout(connectMs);
  http.setTimeout(timeoutMs);
  if (!http.begin(client, url)) return false;
  http.addHeader("Content-Type", "application/json");
  if (http.POST((uint8_t*)body.c_str(), body.length()) != 200) {
    http.end();
    return false;
  }
  SlowReader r(http.getStreamPtr(), timeoutMs);
  r.limit = 8192;
  DeserializationError err = deserializeJson(doc, r);
  http.end();
  return !err;
}

bool command(const String& query) {
  JsonDocument d(&psram);
  return getJson("/api/v1/commands/?" + query, d, nullptr, 4000);
}

// browse の答えから中身の並び（navigation.lists[].items[]）を1つずつ渡す
template <typename F>
void eachItem(JsonDocument& d, F f) {
  for (JsonObject lst : d["navigation"]["lists"].as<JsonArray>())
    for (JsonObject it : lst["items"].as<JsonArray>()) f(it);
}

// replaceAndPlay に渡す形（Volumio の画面が送るものと同じ項目だけ）
const char* kSongKeys[] = {"service", "type", "uri", "title", "artist", "album", "albumart", "trackType", "duration", "tracknumber"};

void copySong(JsonObject src, JsonObject dst) {
  for (const char* k : kSongKeys) {
    JsonVariant v = src[k];
    if (v.isNull()) continue;
    if (v.is<const char*>() && !strlen(v.as<const char*>())) continue;
    dst[k] = v;
  }
}

void songFilter(JsonDocument& f, const char* arrayPath) {
  JsonObject item;
  if (!strcmp(arrayPath, "queue")) {
    item = f["queue"][0].to<JsonObject>();
  } else {
    item = f["navigation"]["lists"][0]["items"][0].to<JsonObject>();
  }
  for (const char* k : kSongKeys) item[k] = true;
}

// ---------- ジャケット ----------
// PNG の大きさを、中身を広げずに読む
bool pngSize(const uint8_t* b, size_t n, int& w, int& h) {
  if (n < 24 || b[0] != 0x89 || b[1] != 'P' || b[2] != 'N' || b[3] != 'G') return false;
  w = (b[16] << 24) | (b[17] << 16) | (b[18] << 8) | b[19];
  h = (b[20] << 24) | (b[21] << 16) | (b[22] << 8) | b[23];
  return w > 0 && h > 0 && w <= 4096 && h <= 4096;   // 大きすぎる絵は描かない（壊れた・悪意のある絵で固まらないため）
}

M5Canvas* newArtCanvas(int w = kArt, int h = kArt) {
  M5Canvas* c = new M5Canvas(&M5.Display);
  c->setPsram(true);
  c->setColorDepth(16);
  if (!c->createSprite(w, h)) {
    delete c;
    return nullptr;
  }
  return c;
}

// 読み込み中・無いときの絵。音符はかたまり全体（幅 56・高さ 64）を正方形の真ん中に置く。
// why があれば、出せなかった理由を下の端に小さく書く（記録を見なくても、画面で分かるように）
void drawNoArt(M5Canvas& c, bool note, const String& why = String()) {
  c.fillScreen(c.color888(48, 48, 56));
  if (!note) return;
  if (why.length()) {
    c.setFont(&fonts::lgfxJapanGothicP_12);
    c.setTextColor(c.color888(150, 150, 160));
    c.setTextDatum(bottom_center);
    c.setClipRect(4, 0, kArt - 8, kArt);
    c.drawString(i18n::en ? "No cover art" : why.c_str(), kArt / 2, kArt - 6);   // 理由の細かい所は日本語だけ（記録にも出る）
    c.clearClipRect();
  }
  uint32_t w = c.color888(150, 150, 160);
  int cx = kArt / 2, cy = kArt / 2;
  c.fillCircle(cx - 16, cy + 20, 12, w);                         // 左の玉（下の端が cy+32）
  c.fillCircle(cx + 16, cy + 12, 12, w);                         // 右の玉（右の端が cx+28）
  c.fillRect(cx - 8, cy - 24, 4, 44, w);                         // 左の棒
  c.fillRect(cx + 24, cy - 32, 4, 44, w);                        // 右の棒（上の端が cy-32）
  c.fillTriangle(cx - 8, cy - 24, cx + 28, cy - 32, cx + 28, cy - 20, w);   // はり（太さ 12）
  c.fillTriangle(cx - 8, cy - 24, cx - 8, cy - 12, cx + 28, cy - 20, w);
}

// JPEG は JPEGDEC で、なるべく小さく（1/2・1/4・1/8）広げてから 140 角に縮める。
// プログレッシブ JPEG は JPEGDEC が 1/8 の大きさで描ける（M5GFX の drawJpg は描けない）
M5Canvas* jpgSrc_ = nullptr;

int jpgDraw(JPEGDRAW* d) {
  // 端のかたまりは絵の外にはみ出すが、スプライトの外は描かれない
  jpgSrc_->pushImage(d->x, d->y, d->iWidth, d->iHeight, reinterpret_cast<const lgfx::rgb565_t*>(d->pPixels));
  return 1;
}

// RGB の絵（幅 w・高さ h）の真ん中の正方形を、140 角に平均して縮める（小さいときはなめらかに引き伸ばす）
void boxScale(const uint8_t* rgb, int w, int h, M5Canvas* work) {
  int side = min(w, h), ox = (w - side) / 2, oy = (h - side) / 2;
  if (side < kArt) {                       // 引き伸ばすとき：まわり4点から間を取る
    for (int y = 0; y < kArt; y++) {
      float fy = oy + (y + 0.5f) * side / kArt - 0.5f;
      int y0 = max(0, (int)fy), y1 = min(h - 1, y0 + 1);
      float ty = constrain(fy - y0, 0.0f, 1.0f);
      for (int x = 0; x < kArt; x++) {
        float fx = ox + (x + 0.5f) * side / kArt - 0.5f;
        int x0 = max(0, (int)fx), x1 = min(w - 1, x0 + 1);
        float tx = constrain(fx - x0, 0.0f, 1.0f);
        const uint8_t *a = rgb + ((size_t)y0 * w + x0) * 3, *b = rgb + ((size_t)y0 * w + x1) * 3;
        const uint8_t *c = rgb + ((size_t)y1 * w + x0) * 3, *d = rgb + ((size_t)y1 * w + x1) * 3;
        uint8_t px[3];
        for (int k = 0; k < 3; k++) {
          float top = a[k] + (b[k] - a[k]) * tx, bottom = c[k] + (d[k] - c[k]) * tx;
          px[k] = (uint8_t)(top + (bottom - top) * ty + 0.5f);
        }
        work->drawPixel(x, y, work->color888(px[0], px[1], px[2]));
      }
    }
    return;
  }
  for (int y = 0; y < kArt; y++) {
    int y0 = oy + y * side / kArt, y1 = max(y0 + 1, oy + (y + 1) * side / kArt);
    for (int x = 0; x < kArt; x++) {
      int x0 = ox + x * side / kArt, x1 = max(x0 + 1, ox + (x + 1) * side / kArt);
      uint32_t r = 0, g = 0, b = 0, n = 0;
      for (int yy = y0; yy < y1; yy++) {
        const uint8_t* p = rgb + ((size_t)yy * w + x0) * 3;
        for (int xx = x0; xx < x1; xx++, p += 3) r += p[0], g += p[1], b += p[2], n++;
      }
      work->drawPixel(x, y, work->color888(r / n, g / n, b / n));
    }
  }
}

// プログレッシブ JPEG を全部広げる。1画素に約 8 バイト要るので、PSRAM の空きに収まる大きさだけ
bool drawProgressiveFull(M5Canvas* work, uint8_t* buf, size_t len, int w, int h, String& info) {
  size_t need = (size_t)w * h * 8, free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  if (need > free * 7 / 10) {
    info += "（全部広げるにはメモリが足りない）";
    return false;
  }
  int iw, ih, comp;
  uint8_t* rgb = stbi_load_from_memory(buf, (int)len, &iw, &ih, &comp, 3);
  if (!rgb) {
    info += String("（stb で広げられない：") + stbi_failure_reason() + "）";
    return false;
  }
  boxScale(rgb, iw, ih, work);
  stbi_image_free(rgb);
  info += "（全部広げた）";
  return true;
}

// プログレッシブ JPEG の最初の DC の走査だけを読んで 1/8 の絵にし、140 角に引き伸ばす（jpeg_dc.cpp）。
// 速く、メモリも少しで済む。JPEGDEC の 1/8 で広げられない形（DC の走査が成分ごとに分かれているなど）も読める
void* psAlloc(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }
void psFree(void* p) { heap_caps_free(p); }

bool drawProgressiveDc(M5Canvas* work, const uint8_t* buf, size_t len, String& info) {
  int w = 0, h = 0;
  const char* why = "";
  uint8_t* rgb = jpegDcDecode(buf, len, &w, &h, &why, psAlloc, psFree);
  if (!rgb) {
    info += String("（DC だけでも読めない：") + why + "）";
    return false;
  }
  boxScale(rgb, w, h, work);
  psFree(rgb);
  info += "（DC だけ " + String(w) + "×" + h + "）";
  return true;
}

// JPEGDEC を PSRAM に置く（作業用の領域が大きく、内蔵のメモリは Wi-Fi が使うため）
JPEGDEC& jpegDec() {
  static JPEGDEC* jp = new (heap_caps_malloc(sizeof(JPEGDEC), MALLOC_CAP_SPIRAM)) JPEGDEC();
  return *jp;
}

// 1/s の大きさで広げて、140 角いっぱいに縮める（はみ出しは切る）
bool decodeScaled(M5Canvas* work, uint8_t* buf, size_t len, int s, String& info) {
  JPEGDEC& jpeg = jpegDec();
  if (!jpeg.openRAM(buf, (int)len, jpgDraw)) return false;
  int sw = (jpeg.getWidth() + s - 1) / s, sh = (jpeg.getHeight() + s - 1) / s;
  jpgSrc_ = newArtCanvas(sw, sh);
  if (!jpgSrc_) {
    jpeg.close();
    info += "（メモリが足りない）";
    return false;
  }
  jpeg.setPixelType(RGB565_LITTLE_ENDIAN);
  int opt = s == 8 ? JPEG_SCALE_EIGHTH : s == 4 ? JPEG_SCALE_QUARTER : s == 2 ? JPEG_SCALE_HALF : 0;
  bool ok = jpeg.decode(0, 0, opt);
  jpeg.close();
  if (ok) {
    float k = (float)kArt / (float)min(sw, sh);
    jpgSrc_->setPivot((sw - 1) / 2.0f, (sh - 1) / 2.0f);
    work->fillScreen(TFT_BLACK);
    jpgSrc_->pushRotateZoomWithAA(work, (kArt - 1) / 2.0f, (kArt - 1) / 2.0f, 0, k, k);
  } else {
    info += "（広げられない " + String(jpeg.getLastError()) + "）";
  }
  delete jpgSrc_;
  jpgSrc_ = nullptr;
  return ok;
}

bool drawJpeg(M5Canvas* work, uint8_t* buf, size_t len, String& info) {
  JPEGDEC& jpeg = jpegDec();
  if (!jpeg.openRAM(buf, (int)len, jpgDraw)) {
    info = "JPEG を開けない（" + String(jpeg.getLastError()) + "）";
    return false;
  }
  int w = jpeg.getWidth(), h = jpeg.getHeight();
  bool progressive = jpeg.getJPEGType() == JPEG_MODE_PROGRESSIVE;
  jpeg.close();
  if (progressive) {
    // プログレッシブは、最初の DC の走査だけで 1/8 の絵を作る（速く、メモリも少し）。1/8 で 140 に足りない
    // （元が 1120 より小さい）ときだけ、メモリが足りれば全部広げてきれいにする。その間は 1/8 の絵を先に出しておく
    info = "プログレッシブ JPEG " + String(w) + "×" + h;
    bool dc = drawProgressiveDc(work, buf, len, info);
    if (min(w, h) / 8 >= kArt) return dc;
    if (dc && previewArt_) showArt(work);
    if (drawProgressiveFull(work, buf, len, w, h, info)) return true;
    return dc;                             // 全部広げるのがだめでも、work には DC だけの絵が残っている
  }
  int s = 8;
  while (s > 1 && min(w, h) / s < kArt) s /= 2;   // 140 を下回らない一番小さい広げ方
  info = "JPEG " + String(w) + "×" + h + " → 1/" + String(s);
  if (decodeScaled(work, buf, len, s, info)) return true;
  return drawProgressiveFull(work, buf, len, w, h, info);   // JPEGDEC で広げられない種類（CMYK など）は、stb で全部広げてみる
}

// 届いた画像（JPEG か PNG）を 140 角に描く
bool decodeArt(uint8_t* buf, size_t len, M5Canvas* work, String& info) {
  if (len >= 3 && buf[0] == 0xFF && buf[1] == 0xD8) return drawJpeg(work, buf, len, info);
  int w, h;
  if (pngSize(buf, len, w, h)) {
    float k = (float)kArt / (float)min(w, h);
    work->fillScreen(TFT_BLACK);
    info = "PNG " + String(w) + "×" + h;
    return work->drawPng(buf, len, 0, 0, kArt, kArt, 0, 0, k, k, middle_center);
  }
  info = "JPEG でも PNG でもない";
  return false;
}

// ---------- MPD から曲のファイルの絵をもらう ----------
// Volumio は、フォルダに cover.jpg などが無く、曲のファイル（m4a など）に埋め込まれた絵しか無いアルバムの絵を作れない
// （埋め込みを読むのは mp3・flac・aif だけ）。Volumio の中で曲を流している MPD（ポート 6600）は、どの形の曲からも
// 埋め込みの絵を返せる（readpicture）ので、Volumio でだめだったときはそちらに頼む。フォルダの cover.jpg も albumart で返せる
String albumartFolder(const String& path) {        // ジャケットの場所の path= を、MPD の場所（/mnt/ の下）にする
  int i = path.indexOf("path=");
  if (i < 0) return "";
  int j = path.indexOf('&', i);
  String f = urlDecode(path.substring(i + 5, j < 0 ? path.length() : j));
  while (f.startsWith("/")) f.remove(0, 1);
  if (f.startsWith("mnt/")) f.remove(0, 4);
  while (f.endsWith("/")) f.remove(f.length() - 1);
  return f;
}

// MPD の命令の引数を "" で囲む。改行などが入っていると別の命令が混ざるので、そういう場所は使わない（空を返す）
String mpdQuote(const String& s) {
  String q = "\"";
  for (size_t i = 0; i < s.length(); i++) {
    if ((uint8_t)s[i] < 0x20 || s[i] == 0x7F) return "";
    if (s[i] == '"' || s[i] == '\\') q += '\\';
    q += s[i];
  }
  return q + "\"";
}

// MPD の返事の数（size: や binary: のあと）を読む。数字だけでなければ false
bool mpdNumber(const String& v, size_t& n) {
  if (!v.length() || v.length() > 9) return false;
  n = 0;
  for (size_t i = 0; i < v.length(); i++) {
    if (v[i] < '0' || v[i] > '9') return false;
    n = n * 10 + (v[i] - '0');
  }
  return true;
}

// 1つの命令の、OK か ACK までの返事を読む。binary: の中身は out に足す（readpicture と albumart）。
// file に渡したときは、最初の「file: 」の行（曲の場所）だけを残す（大きなフォルダでも、全部は覚えない）。
// ACK（MPD が「無い」「知らない」と答えた）で終わったときは mpdAck_ が true。それ以外でだめなとき（つなぎが切れた・
// 中身が大きすぎる）は、返事を読み切れていないので、つなぎを切る（次は、つなぎ直す）
bool mpdAck_ = false;
bool mpdCall(WiFiClient& c, const String& cmd, String* file, uint8_t** out, size_t* outLen, size_t* total) {
  mpdAck_ = false;
  if (cmd.indexOf('\n') >= 0 || cmd.indexOf('\r') >= 0) return false;
  c.print(cmd + "\n");
  for (;;) {
    String l = c.readStringUntil('\n');
    if (!l.length()) {                      // MPD は空の行を返さないので、待ちきれなかったか切れた
      c.stop();
      return false;
    }
    if (l == "OK") return true;
    if (l.startsWith("ACK")) {
      mpdAck_ = true;
      return false;
    }
    if (l.startsWith("size: ") && total) {
      size_t n;
      // 大きさは最初の返事で決めて、その大きさの場所を作る。あとで違う大きさが来たら、おかしいのでやめる
      if (!mpdNumber(l.substring(6), n) || n == 0 || n > kArtMax || (*out && n != *total)) {
        c.stop();
        return false;
      }
      *total = n;
      continue;
    }
    if (l.startsWith("binary: ") && out) {
      size_t n;
      if (!mpdNumber(l.substring(8), n) || !total || !*total) {
        c.stop();
        return false;
      }
      if (!*out && !(*out = (uint8_t*)heap_caps_malloc(*total, MALLOC_CAP_SPIRAM))) {
        c.stop();
        return false;
      }
      if (*outLen > *total || n > *total - *outLen || c.readBytes(*out + *outLen, n) != n) {
        c.stop();
        return false;
      }
      *outLen += n;
      c.read();                                     // 中身のあとの改行
      continue;
    }
    if (file && !file->length() && l.startsWith("file: ")) *file = l.substring(6);
  }
}

// MPD へのつなぎは、ジャケットのタスクだけが使い、つないだままにしておく（毎回つなぎ直すと遅い）。
// MPD は 60 秒ほど黙っているとつなぎを切るので、だめだったら1回だけつなぎ直す
WiFiClient mpd_;
String mpdHost_;
uint32_t mpdUsedAt_ = 0;

bool mpdOpen(String& info) {
  String host;
  {
    Lock l;
    host = ip_;
  }
  if (!host.length()) {
    info = "Volumio の IP が分からない";
    return false;
  }
  uint32_t now = millis();
  bool fresh = now - mpdUsedAt_ < 50000;   // MPD は 60 秒ほど黙っていると切るので、少し早めにつなぎ直す
  mpdUsedAt_ = now;
  if (mpd_.connected() && host == mpdHost_ && fresh) return true;
  mpd_.stop();
  mpd_.setTimeout(5);
  if (!mpd_.connect(host.c_str(), 6600, 3000)) {
    info = "MPD につながらない";
    return false;
  }
  String hello = mpd_.readStringUntil('\n');
  if (!hello.startsWith("OK MPD")) {
    mpd_.stop();
    info = "MPD の返事が変";
    return false;
  }
  mpdHost_ = host;
  mpdCall(mpd_, "binarylimit 65536", nullptr, nullptr, nullptr, nullptr);   // 古い MPD は知らない命令なので、だめでも続ける
  return true;
}

// 曲かフォルダ（MPD の場所）の絵を、albumart（フォルダの cover.jpg など）→ readpicture（曲のファイルの埋め込み）の順にもらう。
// Volumio と同じ順（フォルダの絵が先）
bool loadArtMpdOnce(const String& folder, M5Canvas* work, String& info, bool& broken);
bool loadArtMpd(const String& path, M5Canvas* work, String& info) {
  String folder = albumartFolder(path);
  if (!folder.length()) {
    info = "MPD に聞く場所が無い";
    return false;
  }
  for (int attempt = 0; attempt < 2; attempt++) {
    if (!mpdOpen(info)) return false;
    bool broken = false;
    if (loadArtMpdOnce(folder, work, info, broken)) return true;
    if (!broken) return false;
    mpd_.stop();                            // つなぎが切れていた：つなぎ直してもう1回
  }
  return false;
}

bool loadArtMpdOnce(const String& folder, M5Canvas* work, String& info, bool& broken) {
  WiFiClient& c = mpd_;
  uint32_t t0 = millis();
  // フォルダなら、その中の最初の曲を使う（曲なら、その曲が返る）
  String q = mpdQuote(folder);
  if (!q.length()) {
    info = "MPD に聞けない場所";
    return false;
  }
  String song;
  if (!mpdCall(c, "lsinfo " + q, &song, nullptr, nullptr, nullptr)) {
    broken = !mpdAck_;
    info = broken ? "MPD のつなぎが切れた" : "MPD がフォルダを知らない";
    return false;
  }
  if (!song.length() || !mpdQuote(song).length()) {
    info = "MPD のフォルダに曲が無い";
    return false;
  }
  for (const char* how : {"albumart", "readpicture"}) {
    uint8_t* buf = nullptr;
    size_t len = 0, total = 0;
    bool ok = true;
    while (ok && (!total || len < total)) {
      size_t before = len;
      ok = mpdCall(c, String(how) + " " + mpdQuote(song) + " " + String((unsigned)len), nullptr, &buf, &len, &total);
      if (ok && len == before) break;               // 絵が無い（OK だけが返る）
    }
    if (ok && buf && total && len == total) {
      uint32_t t1 = millis();
      ok = decodeArt(buf, len, work, info);
      Serial.printf("[encore] ジャケット MPD の %s %s：%u KB、読む %u ms・描く %u ms、%s\n", how, ok ? "OK" : "（中身）",
                    (unsigned)(len / 1024), (unsigned)(t1 - t0), (unsigned)(millis() - t1), info.c_str());
      heap_caps_free(buf);
      if (ok) return true;
    } else {
      heap_caps_free(buf);
    }
  }
  if (!info.length()) info = "MPD にも絵が無い";
  return false;
}

// 画像を読んで 140 角に描く。うまくいかなければ false（なぜかは info に）。
// 読む前に終わったとき（返事が 200 でないなど）も、どこを読もうとしたかと一緒に記録に出す
bool loadArtBody(const String& url, M5Canvas* work, String& info);
bool loadArt(const String& path, M5Canvas* work, String& info) {
  String url = encodeLoose(path.startsWith("http") ? path : baseUrl() + (path.startsWith("/") ? "" : "/") + path);
  // Volumio は metadata=false だと、曲のファイルに埋め込まれたジャケットを見ない。フォルダに cover.jpg などが無い
  // アルバム（シングルなど）は、ネットで探して見つからず、Volumio のいつもの絵（音符）になる。true にして埋め込みも見てもらう
  if (url.indexOf("/albumart?") >= 0 && url.indexOf("path=") >= 0) {
    url.replace("metadata=false", "metadata=true");
    // 見つからないとき、Volumio はいつもの絵（音符の JPEG）を返すので、見つからなかったと分からない。
    // icon を付けると、見つからないときは小さな SVG の印が返るので、だめだったと分かって MPD に頼める
    if (url.indexOf("icon=") < 0) url += "&icon=dot-circle-o";
  }
  // ライブラリの曲（path= があるもの）は、先に MPD に頼む。だめなとき（MPD につながらない、絵が無い）と、
  // ネットのラジオなど path= の無いものは Volumio に頼む（Volumio はネットでアルバムの絵を探してくれる）
  String mpdWhy;
  if (albumartFolder(path).length()) {
    if (loadArtMpd(path, work, mpdWhy)) {
      info = mpdWhy;
      return true;
    }
    Serial.printf("[encore] ジャケット MPD ではだめ（%s）\n", mpdWhy.c_str());
  }
  bool ok = loadArtBody(url, work, info);
  if (!ok) {
    if (mpdWhy.length()) info = mpdWhy + "・" + info;
    Serial.printf("[encore] ジャケット だめ（%s）：%s\n", info.c_str(), url.c_str());
  }
  return ok;
}

bool loadArtBody(const String& url, M5Canvas* work, String& info) {
  uint32_t t0 = millis();
  bool secure = url.startsWith("https://");
  WiFiClient plain;
  WiFiClientSecure tls;
  if (secure) tls.setInsecure();          // ジャケットの絵を読むだけなので、証明書は確かめない
  HTTPClient http;
  http.useHTTP10(true);                   // 分割された返事（chunked）の区切りが絵に混ざらないように
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setConnectTimeout(4000);
  http.setTimeout(8000);
  bool begun = secure ? http.begin(tls, url) : http.begin(plain, url);
  if (!begun) {
    info = "アドレスが読めない";
    return false;
  }
  int code = http.GET();
  if (code != 200) {
    info = code < 0 ? "つながらない " + http.errorToString(code) : "返事 " + String(code);
    http.end();
    return false;
  }
  int total = http.getSize();
  size_t len;
  uint8_t* buf = readAll(http, kArtMax, 8000, len);
  http.end();
  uint32_t t1 = millis();
  if (!buf) {
    info = "メモリが足りない";
    return false;
  }
  bool ok = false;
  if (total > 0 && (int)len < total) {
    info = "途中で切れた（" + String(len) + " / " + total + " バイト）";
  } else {
    ok = decodeArt(buf, len, work, info);
  }
  heap_caps_free(buf);
  Serial.printf("[encore] ジャケット %s：%u KB、読む %u ms・描く %u ms、%s\n", ok ? "OK" : "（中身）", (unsigned)(len / 1024),
                (unsigned)(t1 - t0), (unsigned)(millis() - t1), info.c_str());
  return ok;
}

ArtSlot* findArt(uint32_t key) {
  for (auto& a : artCache_)
    if (a.c && a.key == key) return &a;
  return nullptr;
}

// 読んで覚える（覚えてあれば読まない）。描けなかったものも覚えて、何度も読み直さない
// ---------- 本体の記憶に残すジャケット ----------
// 縮めた 140 角の絵をそのまま（1枚 39,200 バイト）、/art/ に名前を場所の値（FNV-1a）にして置く。
// /art/index には新しく使った順に値を並べ、kArtDisk を超えたら古いものから消す。触るのはジャケットのタスクだけ
bool diskOk_ = false;
std::vector<uint32_t> diskIndex_;      // 新しく使った順

String diskPath(uint32_t key) {
  char b[24];
  snprintf(b, sizeof(b), "/art/%08lx", (unsigned long)key);
  return String(b);
}

void diskSaveIndex() {
  File f = LittleFS.open("/art/index", FILE_WRITE);
  if (!f) return;
  f.write((const uint8_t*)diskIndex_.data(), diskIndex_.size() * sizeof(uint32_t));
  f.close();
}

void diskBegin() {
  uint32_t t0 = millis();
  // 初めてのときや区画を替えたあとは、読めない（「Corrupted dir pair」などの記録が出る）ので、場所を整え直す（数秒かかる）
  diskOk_ = LittleFS.begin(true);
  if (!diskOk_) diskOk_ = LittleFS.format() && LittleFS.begin(false);
  if (!diskOk_) {
    Serial.println("[encore] 本体の記憶を使えない。ジャケットは電源を切ると忘れる");
    return;
  }
  if (!LittleFS.exists("/art")) LittleFS.mkdir("/art");
  File f = LittleFS.open("/art/index", FILE_READ);
  if (f) {
    size_t n = min((size_t)kArtDisk, (size_t)f.size() / sizeof(uint32_t));
    diskIndex_.resize(n);
    f.read((uint8_t*)diskIndex_.data(), n * sizeof(uint32_t));
    f.close();
  }
  Serial.printf("[encore] 本体の記憶にジャケット %u 枚（%u ms、空き %u KB）\n", (unsigned)diskIndex_.size(),
                (unsigned)(millis() - t0), (unsigned)((LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024));
}

void diskTouch(uint32_t key) {             // 使った値を先頭へ
  auto it = std::find(diskIndex_.begin(), diskIndex_.end(), key);
  if (it != diskIndex_.end()) diskIndex_.erase(it);
  diskIndex_.insert(diskIndex_.begin(), key);
}

bool diskLoad(uint32_t key, M5Canvas* dst) {
  if (!diskOk_ || std::find(diskIndex_.begin(), diskIndex_.end(), key) == diskIndex_.end()) return false;
  File f = LittleFS.open(diskPath(key), FILE_READ);
  bool ok = f && f.size() == kArtBytes && f.read((uint8_t*)dst->getBuffer(), kArtBytes) == kArtBytes;
  if (f) f.close();
  if (ok) {
    if (diskIndex_.front() != key) {     // 順番が変わったときだけ書き直す
      diskTouch(key);
      diskSaveIndex();
    }
  } else {                               // 壊れていたら忘れる
    diskIndex_.erase(std::remove(diskIndex_.begin(), diskIndex_.end(), key), diskIndex_.end());
    LittleFS.remove(diskPath(key));
    diskSaveIndex();
  }
  return ok;
}

void diskStore(uint32_t key, M5Canvas* src) {
  if (!diskOk_) return;
  while ((int)diskIndex_.size() >= kArtDisk) {   // 古いものから消して場所を空ける
    LittleFS.remove(diskPath(diskIndex_.back()));
    diskIndex_.pop_back();
  }
  File f = LittleFS.open(diskPath(key), FILE_WRITE);
  if (!f) return;
  bool ok = f.write((const uint8_t*)src->getBuffer(), kArtBytes) == kArtBytes;
  f.close();
  if (!ok) {                               // 書ききれなかったら（場所が足りないなど）残さない
    LittleFS.remove(diskPath(key));
    return;
  }
  diskTouch(key);
  diskSaveIndex();
}

// 画面の側も一覧の小さなジャケットを写すので、読み込みは下書き用の絵で行い、できてから錠をかけて入れる
M5Canvas* artScratch_ = nullptr;

ArtSlot* cacheArt(const String& path) {
  uint32_t key = artKey(path);
  {
    Lock l;
    if (ArtSlot* hit = findArt(key)) return hit;
  }
  if (!artScratch_) artScratch_ = newArtCanvas();
  if (!artScratch_) {
    Serial.printf("[encore] ジャケット だめ（下書きの絵を作れない。PSRAM 空き %u）\n", (unsigned)ESP.getFreePsram());
    return nullptr;
  }
  // 本体の記憶にあればそれを、無ければ読んで、うまく描けたものは本体の記憶にも残す
  if (!diskLoad(key, artScratch_)) {
    String info;
    if (loadArt(path, artScratch_, info)) diskStore(key, artScratch_);
    else drawNoArt(*artScratch_, true, info);
  }
  Lock l;
  ArtSlot* slot = &artCache_[0];
  for (auto& a : artCache_)
    if (!a.c || a.used < slot->used) slot = &a;
  if (!slot->c) slot->c = newArtCanvas();
  if (!slot->c) {
    Serial.printf("[encore] ジャケット だめ（覚える場所を作れない。PSRAM 空き %u）\n", (unsigned)ESP.getFreePsram());
    return nullptr;
  }
  artScratch_->pushSprite(slot->c, 0, 0);
  slot->key = key;
  slot->used = millis();
  return slot;
}

void showArt(M5Canvas* src, const String& why) {
  Lock l;                                  // 描き終えたものだけを入れ替える（画面が描きかけを写さないように）
  if (!artNext_) artNext_ = newArtCanvas();
  if (!artNext_) return;
  if (src) src->pushSprite(artNext_, 0, 0);
  else drawNoArt(*artNext_, true, why);
  artVersion_++;
  now_.artVersion = artVersion_;
}

void fetchArt(const String& path) {
  if (!path.length()) {
    Serial.println("[encore] ジャケット 無い（Volumio がジャケットの場所を返さない）");
    showArt(nullptr, "ジャケットの場所が無い");
    return;
  }
  bool cached;
  {
    Lock l;
    cached = findArt(artKey(path)) != nullptr;
  }
  if (!cached) {                           // まだ無いときは、読み込みの間は無地の四角を見せる
    if (!artWork_) artWork_ = newArtCanvas();
    if (artWork_) {
      drawNoArt(*artWork_, false);
      showArt(artWork_);
    }
  }
  previewArt_ = true;
  ArtSlot* a = cacheArt(path);
  previewArt_ = false;
  if (a) a->used = millis();
  showArt(a ? a->c : nullptr, "メモリが足りない");   // showArt は錠をかけてから写す
}


// ---------- お気に入り ----------
bool refreshFavs() {
  JsonDocument f;
  JsonObject it = f["navigation"]["lists"][0]["items"][0].to<JsonObject>();
  it["uri"] = true;
  it["service"] = true;
  favs_.clear();
  favsValid_ = getJson("/api/v1/browse?uri=favourites", favs_, &f, 6000);
  favsAt_ = millis();
  return favsValid_;
}

// 今の曲に当たるお気に入りを探す（見つかれば uri と service を返す）
bool findFav(const String& uri, String* favUri = nullptr, String* favService = nullptr) {
  String want = normUri(uri);
  if (!want.length() || !favsValid_) return false;
  bool hit = false;
  eachItem(favs_, [&](JsonObject it) {
    if (hit) return;
    String u = it["uri"] | "";
    if (u.length() && normUri(u) == want) {
      hit = true;
      if (favUri) *favUri = u;
      if (favService) *favService = String(it["service"] | "");
    }
  });
  return hit;
}

// ---------- socket.io（ロングポーリングで1回だけ送る） ----------
int sioWorks_ = -1;   // 通じた組み合わせ（0〜3）。-1 はまだ分からない

size_t utf16Len(const String& s) {
  size_t n = 0;
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if ((c & 0xC0) == 0x80) continue;      // 続きのバイト
    n += (c >= 0xF0) ? 2 : 1;              // 4バイトの文字は UTF-16 で2つ分
  }
  return n;
}

bool sioTry(const String& base, char eio, const String& pkt) {
  String q = String("/socket.io/?EIO=") + eio + "&transport=polling&t=" + millis();
  String sid;
  {
    WiFiClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(5000);
    if (!http.begin(client, base + q)) return false;
    if (http.GET() != 200) {
      http.end();
      return false;
    }
    String hello = http.getString();
    http.end();
    int a = hello.indexOf("\"sid\":\"");
    if (a < 0) return false;
    a += 7;
    int b = hello.indexOf('"', a);
    if (b < 0) return false;
    sid = hello.substring(a, b);
  }
  String url = base + q + "&sid=" + urlEncode(sid);
  String bodies[2];
  int n = 0;
  if (eio == '4') {
    bodies[n++] = "40";                     // EIO=4 は名前空間に入ってから送る
    bodies[n++] = pkt;
  } else {
    bodies[n++] = String(utf16Len(pkt)) + ":" + pkt;   // EIO=3 は「長さ:中身」
  }
  for (int i = 0; i < n; i++) {
    WiFiClient client;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(5000);
    if (!http.begin(client, url)) return false;
    http.addHeader("Content-Type", "text/plain;charset=UTF-8");
    int code = http.POST((uint8_t*)bodies[i].c_str(), bodies[i].length());
    http.end();
    if (code != 200) return false;
  }
  return true;
}

bool sioEmit(const char* event, JsonDocument& data) {
  JsonDocument pktDoc;
  pktDoc.add(event);
  pktDoc.add(data.as<JsonObject>());
  String json;
  serializeJson(pktDoc, json);
  String pkt = "42" + json;
  String bases[2] = {base_, "http://" + ip_ + ":3000"};   // Volumio の画面と同じ所（80）と、本体の 3000
  if (sioWorks_ >= 0 && sioTry(bases[sioWorks_ / 2], sioWorks_ % 2 ? '4' : '3', pkt)) return true;
  for (int k = 0; k < 4; k++) {
    if (sioTry(bases[k / 2], k % 2 ? '4' : '3', pkt)) {
      sioWorks_ = k;
      return true;
    }
  }
  sioWorks_ = -1;
  return false;
}

// ---------- 様子を取る ----------
void poll() {
  if (!base_.length() && !resolve()) {
    Lock l;
    now_.reachable = false;
    return;
  }
  JsonDocument d(&psram);
  if (!getJson("/api/v1/getState", d, nullptr, 4000)) {
    fails_++;
    Serial.printf("[encore] %s の getState に届かない（%d 回目）\n", base_.c_str(), fails_);
    if (fails_ % 5 == 0) resolve();         // IP が変わったかもしれないので、名前から引き直す
    if (fails_ >= 3) {
      Lock l;
      now_.reachable = false;
    }
    return;
  }
  fails_ = 0;
  String uri = d["uri"] | "";
  String art = d["albumart"] | "";
  bool newSong;
  {
    Lock l;
    newSong = uri != now_.uri;
    now_.reachable = true;
    bool playing = String(d["status"] | "") == "play";
    bool hold = millis() < holdUntil_ && playing != holdPlaying_;   // 押した直後で、まだ追いついていない
    if (!hold) holdUntil_ = 0;
    now_.title = String(d["title"] | "");
    now_.artist = String(d["artist"] | "");
    now_.album = String(d["album"] | "");
    now_.uri = uri;
    now_.durationS = d["duration"] | 0;
    now_.position = d["position"] | 0;
    now_.random = d["random"] | false;
    now_.outside = d["volatile"] | false;
    if (!hold) {
      now_.playing = playing;
      if (millis() >= seekHoldUntil_) {
        now_.seekMs = d["seek"] | 0;
        now_.fetchedAt = millis();
      }
    }
  }
  if (art != artPath_ || !artRequested_ || newSong) {
    artPath_ = art;
    artRequested_ = true;
    {
      Lock l;
      artWant_ = art;

    }
    if (artTask_) xTaskNotifyGive(artTask_);
  }
  if (newSong)
    Serial.printf("[encore] 曲：%s／%s、ジャケットの場所：%s\n", String(d["title"] | "").c_str(), String(d["album"] | "").c_str(),
                  art.length() ? art.c_str() : "（無い）");
  if (newSong) post(J_QUEUE);              // 曲が替わったら、次に流れる曲を先に取っておく（一覧と次のジャケットに使う）
  if (newSong || !favsValid_ || millis() - favsAt_ > 30000) {
    if (refreshFavs()) {
      bool liked = findFav(uri);
      Lock l;
      now_.liked = liked;
    }
  }
}

// ---------- おまかせ再生 ----------
// アルバムの一覧は本体の記憶（/albums）にも残し、電源を入れ直したあとも、まずそれを出す（そのあと Volumio から取り直す）。
// 中身は「数 n・大きさ bytes・場所 ofs[n]・欄を並べたもの」
void storeAlbums(const char* buf, const uint32_t* ofs, uint32_t n, uint32_t bytes) {
  if (!diskOk_) return;
  File f = LittleFS.open("/albums.tmp", FILE_WRITE);
  if (!f) return;
  bool ok = f.write((const uint8_t*)&n, 4) == 4 && f.write((const uint8_t*)&bytes, 4) == 4 &&
            f.write((const uint8_t*)ofs, n * 4) == n * 4 && f.write((const uint8_t*)buf, bytes) == bytes;
  f.close();
  if (ok) {
    LittleFS.rename("/albums.tmp", "/albums");   // 前のものがあれば置き換わる
  } else {
    LittleFS.remove("/albums.tmp");
  }
}

bool restoreAlbums() {
  if (!diskOk_ || !LittleFS.exists("/albums")) return false;
  File f = LittleFS.open("/albums", FILE_READ);
  if (!f) return false;
  uint32_t n = 0, bytes = 0;
  bool ok = f.read((uint8_t*)&n, 4) == 4 && f.read((uint8_t*)&bytes, 4) == 4 && n > 0 && n < 20000 &&
            bytes < 4 * 1024 * 1024 && f.size() == 8 + n * 4 + bytes;
  char* buf = ok ? (char*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM) : nullptr;
  uint32_t* ofs = ok ? (uint32_t*)heap_caps_malloc(n * 4, MALLOC_CAP_SPIRAM) : nullptr;
  ok = buf && ofs && f.read((uint8_t*)ofs, n * 4) == n * 4 && f.read((uint8_t*)buf, bytes) == bytes;
  f.close();
  // 記憶が壊れていても読み越さないよう、どの行も4つの欄（それぞれ \0 で終わる）が中に収まっているかを確かめる
  ok = ok && bytes > 0 && buf[bytes - 1] == 0;
  for (uint32_t i = 0; ok && i < n; i++) {
    ok = ofs[i] < bytes;
    const char* p = buf + (ok ? ofs[i] : 0);
    for (int k = 0; ok && k < 4; k++) {
      const char* z = (const char*)memchr(p, 0, buf + bytes - p);
      ok = z && (k == 3 || z + 1 < buf + bytes);
      p = z + 1;
    }
  }
  if (!ok) {
    heap_caps_free(buf);
    heap_caps_free(ofs);
    return false;
  }
  Lock l;                                  // まだ一覧が無いときだけ呼ぶので、入れ替える古いものは無い
  albums_ = buf;
  albumOfs_ = ofs;
  albumN_ = n;
  albumsAt_ = 0;                           // 古いかもしれないので、このあとすぐ取り直す
  albumsFailed_ = false;
  albumsVersion_++;
  Serial.printf("[encore] アルバム 本体の記憶から %u 枚\n", (unsigned)n);
  return true;
}

bool loadAlbums() {
  if (!albumN_) restoreAlbums();
  if (albumN_ && albumsAt_ && millis() - albumsAt_ < 600000) return true;
  JsonDocument f;
  JsonObject fi = f["navigation"]["lists"][0]["items"][0].to<JsonObject>();
  for (const char* k : {"uri", "title", "artist", "albumart"}) fi[k] = true;
  uint32_t t0 = millis();
  JsonDocument d(&psram);
  bool ok = getJson("/api/v1/browse?uri=" + urlEncode("albums://"), d, &f, 20000);
  size_t n = 0, bytes = 0;
  auto field = [](JsonObject it, const char* k) -> const char* { return it[k] | ""; };
  if (ok) eachItem(d, [&](JsonObject it) {
    if (!*field(it, "uri")) return;
    n++;
    for (const char* k : {"uri", "title", "artist", "albumart"}) bytes += strlen(field(it, k)) + 1;
  });
  Serial.printf("[encore] アルバム %s：%u 枚、%u KB、%u ms\n", ok && n ? "OK" : "だめ", (unsigned)n,
                (unsigned)(lastJsonBytes_ / 1024), (unsigned)(millis() - t0));
  char* buf = n ? (char*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM) : nullptr;
  uint32_t* ofs = n ? (uint32_t*)heap_caps_malloc(n * sizeof(uint32_t), MALLOC_CAP_SPIRAM) : nullptr;
  if (!buf || !ofs) {
    heap_caps_free(buf);
    heap_caps_free(ofs);
    Lock l;
    albumsFailed_ = albumN_ == 0;          // 本体の記憶から出した一覧があれば、そのまま使う
    albumsVersion_++;
    return albumN_ > 0;
  }
  size_t at = 0, i = 0;
  eachItem(d, [&](JsonObject it) {
    if (!*field(it, "uri")) return;
    ofs[i++] = at;
    for (const char* k : {"uri", "title", "artist", "albumart"}) {
      strcpy(buf + at, field(it, k));
      at += strlen(field(it, k)) + 1;
    }
  });
  char* oldBuf;
  uint32_t* oldOfs;
  {
    Lock l;                                // 画面の側も読むので、錠をかけて入れ替える
    oldBuf = albums_;
    oldOfs = albumOfs_;
    albums_ = buf;
    albumOfs_ = ofs;
    albumN_ = n;
    albumsAt_ = millis();
    albumsFailed_ = false;
    albumsVersion_++;
  }
  heap_caps_free(oldBuf);
  heap_caps_free(oldOfs);
  storeAlbums(buf, ofs, (uint32_t)n, (uint32_t)bytes);   // 錠：albums_ を書き換えるのはこの作業のタスクだけ
  return true;
}

// アルバムの i 番目の欄（0 場所・1 名前・2 アーティスト・3 ジャケット）。錠をかけて呼ぶ
const char* albumField(size_t i, int k) {
  const char* p = albums_ + albumOfs_[i];
  while (k-- > 0) p += strlen(p) + 1;
  return p;
}

// アルバムを1曲目から流す
void doPlayAlbum(int index) {
  String uri, title;
  {
    Lock l;
    if (index < 0 || (size_t)index >= albumN_) return;
    uri = albumField(index, 0);
    title = albumField(index, 1);
  }
  JsonDocument f;
  songFilter(f, "browse");
  JsonDocument a(&psram);
  if (!getJson("/api/v1/browse?uri=" + urlEncode(uri), a, &f, 8000)) {
    toast(TR("Volumio に接続できません", "Can't reach Volumio"));
    return;
  }
  JsonDocument out(&psram);
  JsonArray list = out["list"].to<JsonArray>();
  eachItem(a, [&](JsonObject it) {
    String type = it["type"] | "";
    if ((type == "song" || type == "track") && !it["uri"].isNull()) copySong(it, list.add<JsonObject>());
  });
  if (!list.size()) {
    toast(TR("再生できる曲がありません", "No playable songs"));
    return;
  }
  saveUndo();
  out["item"] = list[0];
  out["index"] = 0;
  String body;
  serializeJson(out, body);
  if (!postJson("/api/v1/replaceAndPlay", body)) {
    toast(TR("Volumio に接続できません", "Can't reach Volumio"));
    return;
  }
  undoUntil_ = undoValid_ ? millis() + kUndoAlbumMs : 0;
  toast(title);                              // 元に戻せる間は、おまかせのボタンが「元に戻す」の絵になる
}

void saveUndo() {
  undoValid_ = false;
  JsonDocument f;
  songFilter(f, "queue");
  JsonDocument q(&psram);
  if (!getJson("/api/v1/getQueue", q, &f, 8000)) return;
  JsonDocument st(&psram);
  int index = getJson("/api/v1/getState", st, nullptr, 4000) ? (st["position"] | 0) : 0;
  JsonArray src = q["queue"].as<JsonArray>();
  if (src.isNull() || !src.size() || src.size() > 500) return;   // 長すぎる並びは覚えない
  undo_.clear();
  JsonArray list = undo_["list"].to<JsonArray>();
  for (JsonObject s : src) copySong(s, list.add<JsonObject>());
  undo_["index"] = constrain(index, 0, (int)list.size() - 1);
  undoValid_ = true;
}

void doShuffle() {
  uint32_t t0 = millis();
  // 一覧があれば、古くてもまず使う（取り直すのは、鳴らしたあと）。
  // 錠：albums_ を書くのは、この作業のタスクだけなので、ここで読むのに錠は要らない
  if (!albumN_ && !restoreAlbums() && !loadAlbums()) {
    toast(TR("アルバムがありません", "No albums"));
    return;
  }
  fillStop_ = false;
  saveUndo();
  // アルバムをランダムな順に並べ、1枚から1曲ずつ選ぶ（曲の無いアルバムがあっても足りるよう、多めに見る）
  uint32_t* order = (uint32_t*)heap_caps_malloc(albumN_ * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
  if (!order) return;
  for (size_t i = 0; i < albumN_; i++) order[i] = i;
  for (size_t i = albumN_ - 1; i > 0; i--) std::swap(order[i], order[esp_random() % (i + 1)]);
  JsonDocument f;
  songFilter(f, "browse");
  JsonDocument out(&psram);
  JsonArray chosen = out["list"].to<JsonArray>();
  uint32_t seen[kCount];
  size_t looked = 0;
  // 先の数曲がそろったら鳴らす。鳴り始めたら「元に戻す」も押せるように、回すのをやめる
  bool started = false, failed = false;
  auto start = [&]() {
    out["item"] = chosen[0];
    out["index"] = 0;
    String body;
    serializeJson(out, body);
    out.remove("item");
    out.remove("index");
    uint32_t t1 = millis();
    if (!postJson("/api/v1/replaceAndPlay", body)) {
      toast(TR("Volumio に接続できません", "Can't reach Volumio"));
      failed = true;
      return;
    }
    started = true;
    Serial.printf("[encore] おまかせ 先の %u 曲：選ぶ %u ms・鳴らすまで %u ms\n", (unsigned)chosen.size(), (unsigned)(t1 - t0),
                  (unsigned)(millis() - t0));
    for (size_t k = 0; k < chosen.size(); k++) recentAdd(seen[k]);
    undoUntil_ = undoValid_ ? millis() + kUndoMs : 0;
    shuffling_ = false;
    toast(TR("おまかせ", "Shuffle"));
    poll();
  };
  for (size_t i = 0; i < albumN_ && (int)chosen.size() < kCount && looked < (size_t)kCount * 3; i++, looked++) {
    if (fillStop_) break;
    JsonDocument a(&psram);
    if (!getJson("/api/v1/browse?uri=" + urlEncode(albums_ + albumOfs_[order[i]]), a, &f, 8000)) continue;
    JsonObject pick;
    int fresh = 0;
    eachItem(a, [&](JsonObject it) {
      String type = it["type"] | "";
      String u = it["uri"] | "";
      if ((type != "song" && type != "track") || !u.length()) return;
      uint32_t h = hashOf(normUri(u));
      if (recentHas(h)) return;
      for (size_t k = 0; k < chosen.size(); k++) if (seen[k] == h) return;
      if (esp_random() % (++fresh) == 0) pick = it;      // 候補の中から1曲を同じ確からしさで選ぶ
    });
    if (pick.isNull()) continue;
    seen[chosen.size()] = hashOf(normUri(pick["uri"] | ""));
    copySong(pick, chosen.add<JsonObject>());
    if (!started && (int)chosen.size() == kFirst) {
      start();
      if (failed) break;
    } else if (started && chosen.size() % 5 == 0) {
      poll();                                // 選んでいる間も、画面の曲と時間を合わせておく
    }
  }
  heap_caps_free(order);
  if (failed || fillStop_) return;
  if (!chosen.size()) {
    toast(TR("再生できる曲がありません", "No playable songs"));
    return;
  }
  if (!started) start();                     // 3 曲に満たないとき
  if (failed) return;
  size_t n = chosen.size(), first = min(n, (size_t)kFirst);
  if (n > first) {
    for (size_t k = 0; k < first; k++) chosen.remove(0);
    String body;
    serializeJson(chosen, body);
    bool ok = postJson("/api/v1/addToQueue", body);
    if (ok) for (size_t k = first; k < n; k++) recentAdd(seen[k]);
    Serial.printf("[encore] おまかせ 残りの %u 曲：%s、全部で %u ms\n", (unsigned)(n - first), ok ? "OK" : "だめ",
                  (unsigned)(millis() - t0));
    post(J_QUEUE);                           // 次の曲の一覧を、足したあとの並びにする
  }
  if (!albumsAt_ || millis() - albumsAt_ >= 600000) post(J_ALBUMS);
}

void doUndo() {
  undoUntil_ = 0;
  if (!undoValid_) return;
  undoValid_ = false;
  JsonArray list = undo_["list"].as<JsonArray>();
  int i = undo_["index"] | 0;
  JsonDocument out(&psram);
  out["item"] = list[i];
  out["list"] = list;
  out["index"] = i;
  String body;
  serializeJson(out, body);
  if (postJson("/api/v1/replaceAndPlay", body)) toast(TR("元に戻しました", "Restored"));
  else toast(TR("Volumio に接続できません", "Can't reach Volumio"));
}

// ---------- いいね ----------
bool likedBefore_ = false;              // 押す前のいいね（先に画面だけ変えたので、うまくいかなければ戻す）

void restoreLiked(bool v) {
  Lock l;
  now_.liked = v;
}

void doLike() {
  JsonDocument st(&psram);
  if (!getJson("/api/v1/getState", st, nullptr, 4000)) {
    restoreLiked(likedBefore_);
    toast(TR("Volumio に接続できません", "Can't reach Volumio"));
    return;
  }
  String uri = st["uri"] | "";
  if (!uri.length()) {
    restoreLiked(likedBefore_);
    toast(TR("曲が流れていません", "Nothing is playing"));
    return;
  }
  String service = st["service"] | "mpd";
  if (!service.length()) service = "mpd";
  refreshFavs();
  String favUri, favService;
  bool was = findFav(uri, &favUri, &favService);
  JsonDocument data;
  if (was) {
    data["uri"] = favUri;
    data["service"] = favService.length() ? favService : service;
  } else {
    data["uri"] = uri;
    data["title"] = String(st["title"] | "");
    data["service"] = service;
  }
  if (!sioEmit(was ? "removeFromFavourites" : "addToFavourites", data)) {
    restoreLiked(was);
    toast(TR("Volumio に接続できません", "Can't reach Volumio"));
    return;
  }
  for (int i = 0; i < 6; i++) {          // 反映を確かめる（届いても少し遅れることがある）
    delay(350);
    if (refreshFavs() && findFav(uri) != was) {
      {
        Lock l;
        now_.liked = !was;
      }
      if (was) toast(TR("お気に入りから削除しました", "Removed from favorites"));
      else toast(TR("お気に入りに追加しました", "Added to favorites"));
      return;
    }
  }
  restoreLiked(was);
  toast(TR("お気に入りを変更できませんでした", "Couldn't change favorites"));
}

// ---------- いいねした曲からおまかせ ----------
void doShuffleLiked() {
  JsonDocument f;
  songFilter(f, "browse");
  f["navigation"]["lists"][0]["items"][0]["name"] = true;
  JsonDocument d(&psram);
  if (!getJson("/api/v1/browse?uri=favourites", d, &f, 8000)) {
    toast(TR("Volumio に接続できません", "Can't reach Volumio"));
    return;
  }
  // 流せる曲だけを数え、ランダムな順に並べて先頭から選ぶ
  std::vector<JsonObject> songs;
  eachItem(d, [&](JsonObject it) {
    String type = it["type"] | "song";
    String u = it["uri"] | "";
    if (u.length() && (type == "song" || type == "track")) songs.push_back(it);
  });
  if (songs.empty()) {
    toast(TR("いいねした曲がありません", "No liked songs"));
    return;
  }
  for (size_t i = songs.size() - 1; i > 0; i--) std::swap(songs[i], songs[esp_random() % (i + 1)]);
  saveUndo();
  JsonDocument out(&psram);
  JsonArray chosen = out["list"].to<JsonArray>();
  for (size_t i = 0; i < songs.size() && (int)chosen.size() < kCount; i++) {
    JsonObject dst = chosen.add<JsonObject>();
    copySong(songs[i], dst);
    if (dst["title"].isNull() && !songs[i]["name"].isNull()) dst["title"] = songs[i]["name"];
  }
  out["item"] = chosen[0];
  out["index"] = 0;
  String body;
  serializeJson(out, body);
  if (!postJson("/api/v1/replaceAndPlay", body)) {
    toast(TR("Volumio に接続できません", "Can't reach Volumio"));
    return;
  }
  undoUntil_ = undoValid_ ? millis() + kUndoMs : 0;
  if (i18n::en)
    toast("Shuffle: " + String(chosen.size()) + " liked songs");
  else toast("いいねした曲から " + String(chosen.size()) + "曲");
}

// ---------- 次に流れる曲 ----------
// getQueue の曲名は name に入ることがある（Volumio の説明では name）。title が無ければ name を使う
void doQueue() {
  JsonDocument f;
  JsonObject it = f["queue"][0].to<JsonObject>();
  it["title"] = true;
  it["name"] = true;
  it["artist"] = true;
  it["albumart"] = true;
  uint32_t t0 = millis();
  JsonDocument q(&psram);
  JsonDocument st(&psram);
  bool ok = getJson("/api/v1/getQueue", q, &f, 10000);
  size_t bytes = lastJsonBytes_;
  ok = ok && getJson("/api/v1/getState", st, nullptr, 4000);
  JsonArray all = q["queue"].as<JsonArray>();
  Serial.printf("[encore] 一覧 %s：全部で %u 曲、%u KB、%u ms\n", ok ? "OK" : "だめ", all.isNull() ? 0u : (unsigned)all.size(),
                (unsigned)(bytes / 1024), (unsigned)(millis() - t0));
  Lock l;
  queueN_ = 0;
  queueReady_ = true;                      // もらえなかったときも「もらえなかった」と出して、待たせ続けない
  queueFailed_ = !ok;
  queueVersion_++;
  if (!ok) return;
  int pos = st["position"] | 0;
  JsonArray list = q["queue"].as<JsonArray>();
  // くり返しとシャッフルのときは、頭に戻って今の曲の前まで続ける（Glimpse の「残りの曲」と同じ並び）
  int all_ = list.isNull() ? 0 : (int)list.size();
  int more = (st["random"] | false) || (st["repeat"] | false) ? max(all_ - 1, 0) : max(all_ - 1 - pos, 0);
  for (int k = 0; k < more && queueN_ < kQueueMax; k++) {
    int i = (pos + 1 + k) % all_;
    JsonObject s = list[i];
    QItem& qi = queue_[queueN_++];
    const char* t = s["title"] | "";
    if (!*t) t = s["name"] | "";
    qi.title = String(t);
    qi.artist = String(s["artist"] | "");
    qi.art = String(s["albumart"] | "");
    qi.index = i;
  }
  queueFor_ = pos;
  // 次の 3 曲と前の 1 曲のジャケットを先に読んでもらう（端は反対の端につなげる）。
  // 本体の記憶に残るので、曲が替わったときや前の曲に戻ったときに、すぐ出る
  int n = list.isNull() ? 0 : (int)list.size();
  if (n > 1) {
    String cur = String(list[pos % n]["albumart"] | "");
    int k = 0;
    const int order[kAhead] = {1, 2, 3, -1};
    for (int d : order) {
      String a = String(list[((pos + d) % n + n) % n]["albumart"] | "");
      bool dup = !a.length() || a == cur;
      for (int j = 0; j < k && !dup; j++) dup = aheadWant_[j] == a;
      if (!dup) aheadWant_[k++] = a;
    }
    for (int j = k; j < kAhead; j++) aheadWant_[j] = "";
    aheadWanted_ = k > 0;
    if (artTask_ && k) xTaskNotifyGive(artTask_);
  }
}

// ---------- 歌詞 ----------
// 中身を入れ替える（list が空なら、様子だけ）
void setLyrics(Words kind, JsonArray list = JsonArray()) {
  LyricLine* lines = nullptr;
  char* text = nullptr;
  int n = 0;
  if (list.size()) {
    size_t bytes = 0, count = 0;
    for (JsonObject o : list) {
      size_t len = strlen(o["s"] | "") + 1;
      if (count == kLyricMax || bytes + len > kLyricBytes) break;
      bytes += len;
      count++;
    }
    lines = (LyricLine*)heap_caps_malloc(sizeof(LyricLine) * count, MALLOC_CAP_SPIRAM);
    text = (char*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (lines && text) {
      uint32_t ofs = 0;
      for (JsonObject o : list) {
        if (n == (int)count) break;
        const char* s = o["s"] | "";
        lines[n++] = {o["t"] | 0.0f, ofs};
        strcpy(text + ofs, s);
        ofs += strlen(s) + 1;
      }
    } else {
      heap_caps_free(lines);
      heap_caps_free(text);
      lines = nullptr;
      text = nullptr;
      kind = Words::Fail;
    }
  }
  Lock l;
  std::swap(lyricLines_, lines);
  std::swap(lyricText_, text);
  heap_caps_free(lines);
  heap_caps_free(text);
  lyricN_ = n;
  lyricKind_ = kind;
  lyricVersion_++;
}

// 様子を取るたびに呼ぶ。曲が替わったら聞きに行き、まだ探している間は少しずつ間を空けて聞き直す
void stepLyrics() {
  if (slow_ || !base_.length()) return;     // 画面が消えている間は聞かない（ついたら聞く）
  String title, uri;
  uint32_t songLen;
  {
    Lock l;
    if (!now_.reachable) return;
    title = now_.title;
    uri = now_.uri;
    songLen = now_.durationS;
  }
  if (lyricReset_) {
    lyricReset_ = false;
    lyricHost_ = false;
    lyricRetryAt_ = 0;
    lyricSong_ = "";
    setLyrics(Words::Off);
  }
  String song = title + "\n" + uri;
  uint32_t t = millis();
  bool fresh = song != lyricSong_;
  if (!fresh && !(lyricRetryAt_ && (int32_t)(t - lyricRetryAt_) >= 0)) return;
  if (fresh && !lyricHost_ && lyricRetryAt_ && (int32_t)(t - lyricRetryAt_) < 0) return;   // 相手がいないときは、曲ごとには聞かない
  if (fresh) {
    lyricSong_ = song;
    lyricTries_ = 0;
    if (lyricHost_) setLyrics(title.length() ? Words::Wait : Words::None);
  }
  lyricRetryAt_ = 0;
  if (!title.length()) return;
  JsonDocument d(&psram);
  if (!getJsonUrl(baseUrl() + ":" + kLyricsPort + "/api/lyrics", d, nullptr, 3000, 1500, 256 * 1024)) {
    // 403・404 は、窓口の無い版か、ほかの Volumio を映している。前はいたのに届かないだけなら、いなくなったとはみなさない
    bool closed = lastCode_ == 403 || lastCode_ == 404;
    if (lyricHost_ && !closed) {
      setLyrics(Words::Fail);
      lyricRetryAt_ = millis() + 30000;
      return;
    }
    if (lyricHost_) setLyrics(Words::Off);
    lyricHost_ = false;
    lyricRetryAt_ = millis() + (closed ? 300000 : 120000);   // 数分ごとに、いるかを見る
    return;
  }
  if (!lyricHost_) Serial.println("[encore] Glimpse から歌詞を受け取れる");
  lyricHost_ = true;
  String kind = d["kind"] | "";
  // 同じ曲かは場所で見る。ラジオは場所が同じまま曲名だけ替わるので、曲名も見る（向こうは &amp; を & に直してある）
  title.replace("&amp;", "&");
  bool same = normUri(uri) == normUri(d["uri"] | "") && (songLen || title == (d["title"] | ""));
  JsonArray list = d["list"].as<JsonArray>();
  Words k = !same || kind == "wait" ? Words::Wait
            : kind == "time" && list.size() ? Words::Time
            : kind == "text" && list.size() ? Words::Text
            : kind == "inst" ? Words::Inst
            : kind == "fail" ? Words::Fail : Words::None;
  if (k == Words::Wait) {                    // 相手がまだ探している、またはまだ前の曲
    lyricRetryAt_ = millis() + min(1000 + 500 * lyricTries_++, 10000);
    if (lyricKind_ != Words::Wait) setLyrics(k);
    return;
  }
  if (k == Words::Fail) lyricRetryAt_ = millis() + 45000;
  setLyrics(k, k == Words::Time || k == Words::Text ? list : JsonArray());
  Serial.printf("[encore] 歌詞：%s、%d 行\n", kind.c_str(), lyricN_);
}

// ---------- この曲で止める・DAC の音量（Glimpse に頼む） ----------
String remoteUrl() { return baseUrl() + ":" + kLyricsPort + "/api/remote"; }

// 返事を写す。送れなかった音量のボタンがあれば知らせる
void readRemote(JsonDocument& d) {
  String key;
  int how = 1;                               // 1 知らせ無し・0 断られた・-1 そのボタンが無い・2 返事が無い
  {
    Lock l;
    remote_.known = remote_.here = true;
    remote_.until = d["until"] | false;
    remote_.canUntil = d["canUntil"] | false;
    remoteUri_ = normUri(d["uri"] | "");
    JsonObject dac = d["dac"].as<JsonObject>();
    remote_.dac = !dac.isNull();
    remote_.dacName = String(dac["name"] | "");
    remote_.sending = String(dac["on"] | "");
    JsonObject done = dac["done"].as<JsonObject>();
    uint32_t n = done["n"] | 0;
    if (remoteDoneSeen_ && n != remoteDone_ && volumeWatch_) {
      key = String(done["key"] | "");
      JsonVariant ok = done["ok"];
      how = !key.length() ? 1 : ok.isNull() ? 2 : ok.is<const char*>() ? -1 : ok.as<bool>() ? 1 : 0;
    }
    remoteDone_ = n;
    remoteDoneSeen_ = true;
  }
  if (how == -1) {
    toast(i18n::en ? "\"" + key + "\" isn't set up" : "「" + key + "」が未登録");
  } else if (how == 0) {
    toast(TR("動かせません", "Refused"));
  } else if (how == 2) {
    toast(TR("応答なし", "No response"));
  }
}

// 頼める相手がいない（錠をかけて呼ぶ）
void noRemote() {
  remote_ = Remote();
  remote_.known = true;
}

// 様子を聞く。ふだんは5秒ごと、音量の画面を開いている間は1秒ごと、曲が替わったらすぐ
void stepRemote() {
  static String song;
  if (slow_) return;
  String uri;
  {
    Lock l;
    if (!now_.reachable) return;
    uri = now_.uri;
    if (!lyricHost_) {                       // 相手がいるかは、歌詞のほうで確かめている
      if (lyricRetryAt_) noRemote();
      remoteDoneSeen_ = false;
      remoteAt_ = 0;
      return;
    }
  }
  uint32_t t = millis();
  bool fresh = uri != song;
  if (!fresh && !volumeWatch_ && remoteAt_ && (int32_t)(t - remoteAt_) < 0) return;
  song = uri;
  uint32_t posts = remotePosts_;
  JsonDocument d(&psram);
  if (getJsonUrl(remoteUrl(), d, nullptr, 2000, 1500, 8192)) {
    if (posts == remotePosts_) readRemote(d);
    remoteAt_ = (millis() + 5000) | 1;
    return;
  }
  bool closed = lastCode_ == 403 || lastCode_ == 404;   // 歌詞だけの版
  if (closed) {
    Lock l;
    noRemote();
  }
  remoteAt_ = (millis() + (closed ? 300000 : 15000)) | 1;
}

// 1つ頼む。what は u1・u0（この曲で止める・取り消す）、k1・k-1（音量を1回）、h1・h-1・h0（押したまま・離した）
void askRemote(const String& what) {
  JsonDocument b;
  String body;
  int v = what.substring(1).toInt();
  if (what[0] == 'u') {
    b["a"] = "until";
    b["v"] = v == 1;
    Lock l;
    b["uri"] = now_.uri;
  } else {
    b["a"] = what[0] == 'k' ? "key" : "hold";
    b["v"] = v > 0 ? "up" : v < 0 ? "down" : "";
  }
  serializeJson(b, body);
  remotePosts_ = remotePosts_ + 1;
  JsonDocument d(&psram);
  bool ok = postJsonUrl(remoteUrl(), body, d, 2500, 1500);
  remotePosts_ = remotePosts_ + 1;
  if (ok) {
    readRemote(d);
    return;
  }
  if (what[0] == 'u') {
    Lock l;
    remote_.until = !(v == 1);               // 先に変えた表示を戻す
  }
  static uint32_t told = 0;                  // 押したままのときに、何度も知らせない
  if (what != "h0" && (!told || millis() - told > 4000)) {
    told = millis();
    toast(TR("Volumio に接続できません", "Can't reach Volumio"));
  }
}

// ---------- 作業のタスク ----------
void worker(void*) {
  for (;;) {
    Job j;
    uint32_t wait = slow_ ? 5000 : 1000;
    if (xQueueReceive(jobs, &j, pdMS_TO_TICKS(wait)) != pdTRUE) {
      poll();
      stepLyrics();
      stepRemote();
      continue;
    }
    if (!base_.length() && !resolve()) continue;
    switch (j.type) {
      case J_CMD:
        command(String("cmd=") + j.cmd);
        break;
      case J_SHUFFLE:
        shuffling_ = true;                 // 前のおまかせの残りを足している間に押されたときのため
        doShuffle();
        shuffling_ = false;
        break;
      case J_SHUFFLE_LIKED:
        doShuffleLiked();
        shuffling_ = false;
        break;
      case J_QUEUE:
        doQueue();
        break;
      case J_ALBUMS:
        loadAlbums();
        break;
      case J_PLAY_ALBUM:
        shuffling_ = true;                 // おまかせのボタンを回して、入れ替えている途中だとわかるように
        doPlayAlbum(atoi(j.cmd));
        shuffling_ = false;
        break;
      case J_UNDO:
        doUndo();
        break;
      case J_LIKE:
        doLike();
        liking_ = false;
        break;
      case J_POLL:
        break;
    }
    poll();
    if (!uxQueueMessagesWaiting(jobs)) {     // 頼まれごとが残っていれば、そちらを先に
      stepLyrics();
      stepRemote();
    }
  }
}

void post(JobType t, const char* cmd) {
  Job j{t, {0}};
  strncpy(j.cmd, cmd, sizeof(j.cmd) - 1);
  xQueueSend(jobs, &j, 0);
}

// 再生・一時停止・曲送りのタスク。届いたらすぐ送り、様子を取り直してもらう
void cmdWorker(void*) {
  int8_t held = 0;                           // 押したままと伝えてある向き
  for (;;) {
    Job j{J_HOLD, {0}};
    // 音量を押したままの間は 0.4 秒ごとに伝え直す（届かなくなれば、相手が 1.5 秒で止める）
    if (xQueueReceive(cmds, &j, held ? pdMS_TO_TICKS(400) : portMAX_DELAY) != pdTRUE) j.type = J_HOLD;
    if (j.type == J_HOLD) {
      int8_t want = holdWant_;
      if ((want || held) && baseUrl().length()) askRemote("h" + String((int)want));
      held = want;
      continue;
    }
    if (j.type == J_REMOTE) {
      if (baseUrl().length()) askRemote(j.cmd);
      continue;
    }
    if (baseUrl().length()) command(String("cmd=") + j.cmd);
    post(J_POLL);
  }
}

void postCmd(const char* cmd, JobType type = J_CMD) {
  Job j{type, {0}};
  strncpy(j.cmd, cmd, sizeof(j.cmd) - 1);
  xQueueSend(cmds, &j, 0);
}

// ジャケットのタスク。出したい絵が替わったら読み、次の曲の絵も先に読む
void artWorker(void*) {
  diskBegin();
  String shown;
  bool first = true;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (;;) {
      String want, ahead[kAhead];
      bool doAhead;
      {
        Lock l;
        want = artWant_;
        doAhead = aheadWanted_;
        aheadWanted_ = false;
        for (int i = 0; doAhead && i < kAhead; i++) ahead[i] = aheadWant_[i];
      }
      if (first || want != shown) {
        first = false;
        shown = want;
        fetchArt(want);
      }
      for (int i = 0; doAhead && i < kAhead; i++) {
        if (!ahead[i].length()) continue;
        {
          Lock l;
          if (artWant_ != shown) break;    // 今の曲のジャケットが替わったら、そちらを先に
        }
        cacheArt(ahead[i]);
      }
      // 一覧の曲のジャケット（覚えていないものだけ読む。今の曲のジャケットが替わったら、そちらを先に）
      String thumbs[kThumbs];
      bool doThumbs;
      {
        Lock l;
        doThumbs = thumbsWanted_;
        thumbsWanted_ = false;
        for (int i = 0; doThumbs && i < kThumbs; i++) thumbs[i] = thumbWant_[i];
      }
      for (int i = 0; doThumbs && i < kThumbs; i++) {
        if (!thumbs[i].length()) continue;
        {
          Lock l;
          if (artWant_ != shown || thumbsWanted_) break;   // 今の曲のジャケットや、なぞって見える行が替わったらそちらを先に
        }
        cacheArt(thumbs[i]);
      }
      Lock l;
      if (artWant_ == shown && !aheadWanted_ && !thumbsWanted_) break;   // 読んでいる間に替わっていなければ待つ
    }
  }
}

}  // namespace

void setTarget(const String& name, const String& ip) {
  {
    Lock l;
    name_ = name;
    ip_ = ip;
    base_ = ip.length() ? "http://" + ip : String("");
    now_.reachable = false;               // 新しい Volumio の様子が届くまでは「探しています」
    lyricReset_ = true;
  }
  pollSoon();
}

void begin(const String& name, const String& cachedIp) {
  name_ = name;
  ip_ = cachedIp;
  mtx = xSemaphoreCreateMutex();
  jobs = xQueueCreate(8, sizeof(Job));
  cmds = xQueueCreate(8, sizeof(Job));
  queue_ = (QItem*)heap_caps_malloc(sizeof(QItem) * kQueueMax, MALLOC_CAP_SPIRAM);
  for (int i = 0; i < kQueueMax; i++) new (&queue_[i]) QItem();
  // 優先度は IDLE と同じ 0（大きなジャケットを広げる間も、作業の見張りが待たされないように）
  xTaskCreatePinnedToCore(worker, "volumio", 24576, nullptr, tskIDLE_PRIORITY, nullptr, 0);
  xTaskCreatePinnedToCore(cmdWorker, "volumio-cmd", 12288, nullptr, tskIDLE_PRIORITY, nullptr, 0);
  xTaskCreatePinnedToCore(artWorker, "volumio-art", 20480, nullptr, tskIDLE_PRIORITY, &artTask_, 0);
}

Now snapshot() {
  Lock l;
  return now_;
}

bool takeToast(Toast& out) {
  Lock l;
  if (!hasToast_) return false;
  out = toast_;
  hasToast_ = false;
  return true;
}

bool copyArt(M5Canvas& dst, uint32_t& version) {
  Lock l;
  if (!artNext_ || version == artVersion_) return false;
  artNext_->pushSprite(&dst, 0, 0);
  version = artVersion_;
  return true;
}

bool busy() { return shuffling_; }
uint32_t undoUntil() { return undoUntil_; }
String lastIp() {
  Lock l;
  return ip_;
}

// 再生／一時停止は、Volumio の返事を待たずに画面を先に変える（次の様子の取得で正しい値に戻る）
// 「toggle」は Volumio の側の様子で向きが決まるので、曲の読み込み中などに押すと効かないことがある。
// 画面に出している向きから「play」か「pause」をはっきり送る。
// ただし AirPlay などの続きは「toggle」で頼む（「play」は Volumio の並びを鳴らす命令なので、AirPlay が切れて前のアルバムが鳴る。
// 「toggle」なら、止まっているときは Volumio が元の相手に続きを頼んでくれる）
void togglePlay() {
  bool to, outside;
  {
    Lock l;
    if (now_.playing) now_.seekMs += millis() - now_.fetchedAt;
    now_.fetchedAt = millis();
    to = !now_.playing;
    outside = now_.outside;
    now_.playing = to;
    holdPlaying_ = to;
    holdUntil_ = millis() + 3000;
  }
  postCmd(!to ? "pause" : outside ? "toggle" : "play");
}
// 止めているときの曲送りは、送った直後に一時停止も送って、止まったままにする
// （Volumio の next・prev は流し始めてしまうため。読み込みが始まる前に止めるので、ふつうは音は出ない）
void skip(const char* cmd) {
  bool playing;
  {
    Lock l;
    playing = now_.playing;
    if (!playing) {
      holdPlaying_ = false;
      holdUntil_ = millis() + 3000;
    }
  }
  postCmd(cmd);
  if (!playing) postCmd("pause");
}
void seek(int seconds) {
  {
    Lock l;
    now_.seekMs = (uint32_t)seconds * 1000;
    now_.fetchedAt = millis();
    seekHoldUntil_ = millis() + 2500;
  }
  char b[20];
  snprintf(b, sizeof(b), "seek&position=%d", seconds);   // Volumio の commands：seek は秒で渡す
  postCmd(b);
}
void next() { skip("next"); }
void prev() { skip("prev"); }
void pause() { postCmd("pause"); }
void play() { postCmd("play"); }
void shuffle() {
  if (shuffling_) return;
  fillStop_ = true;
  shuffling_ = true;
  post(J_SHUFFLE);
}
void undo() {
  fillStop_ = true;
  post(J_UNDO);
}
void shuffleLiked() {
  if (shuffling_) return;
  fillStop_ = true;
  shuffling_ = true;
  post(J_SHUFFLE_LIKED);
}
void requestQueue() {                     // 取り直す間も、前に取った一覧はそのまま持っておく
  {
    Lock l;
    if (queueFailed_) {                     // もらえなかったあとなら「読み込んでいます」に戻す
      queueFailed_ = false;
      queueReady_ = false;
      queueVersion_++;
    }
  }
  post(J_QUEUE);
}
uint32_t queueVersion() {
  Lock l;
  return queueVersion_;
}
bool queueSnapshot(QItem* out, int& n, bool& failed, int& forPosition) {
  Lock l;
  n = 0;
  failed = false;
  forPosition = queueFor_;
  if (!queueReady_) return false;
  n = queueN_;
  failed = queueFailed_;
  for (int i = 0; i < queueN_; i++) out[i] = queue_[i];
  return true;
}
void wantThumbs(const String* arts, int n) {
  {
    Lock l;
    bool same = true;
    for (int i = 0; i < kThumbs; i++) {
      const String& a = i < n ? arts[i] : String();
      if (thumbWant_[i] != a) same = false;
    }
    if (same) return;                      // 見えている行が変わったときだけ頼む
    for (int i = 0; i < kThumbs; i++) thumbWant_[i] = i < n ? arts[i] : String();
    thumbsWanted_ = true;
  }
  if (artTask_) xTaskNotifyGive(artTask_);
}

void requestAlbums() { post(J_ALBUMS); }
uint32_t albumsVersion() {
  Lock l;
  return albumsVersion_;
}
int albumCount(bool& failed) {
  Lock l;
  failed = albumsFailed_;
  return (int)albumN_;
}
bool albumAt(int i, String& title, String& artist, String& art) {
  Lock l;
  if (i < 0 || (size_t)i >= albumN_) return false;
  title = albumField(i, 1);
  artist = albumField(i, 2);
  art = albumField(i, 3);
  return true;
}
void playAlbum(int index) {
  if (shuffling_) return;
  fillStop_ = true;
  shuffling_ = true;
  char b[12];
  snprintf(b, sizeof(b), "%d", index);
  post(J_PLAY_ALBUM, b);
}
// 一覧の小さなジャケットは、縮めた絵を覚えておき、毎回はそれを写すだけにする（縮めるのは重いので、なぞる動きが重くなる）
struct ThumbSlot {
  uint32_t key = 0;
  int size = 0;
  M5Canvas* c = nullptr;
  uint32_t used = 0;
};
constexpr int kThumbCache = 30;            // 88 角で 1 枚 約 15KB（PSRAM）
ThumbSlot thumbCache_[kThumbCache];

bool drawThumb(const String& art, M5Canvas& dst, int x, int y, int size) {
  if (!art.length()) return false;
  uint32_t key = artKey(art);
  Lock l;
  ThumbSlot* t = nullptr;
  for (auto& s : thumbCache_)
    if (s.c && s.key == key && s.size == size) t = &s;
  if (!t) {
    ArtSlot* a = findArt(key);
    if (!a) return false;
    t = &thumbCache_[0];
    for (auto& s : thumbCache_)
      if (!s.c || s.used < t->used) t = &s;
    if (t->c && t->size != size) {
      delete t->c;
      t->c = nullptr;
    }
    if (!t->c) t->c = newArtCanvas(size, size);
    if (!t->c) return false;
    float k = (float)size / kArt;
    t->c->fillScreen(TFT_BLACK);
    a->c->setPivot((kArt - 1) / 2.0f, (kArt - 1) / 2.0f);
    a->c->pushRotateZoomWithAA(t->c, (size - 1) / 2.0f, (size - 1) / 2.0f, 0, k, k);
    t->key = key;
    t->size = size;
  }
  t->used = millis();
  t->c->pushSprite(&dst, x, y);
  return true;
}

void playAt(int index) {
  {
    Lock l;
    holdPlaying_ = true;                   // 流し始めるので、画面は再生中にしておく
    holdUntil_ = millis() + 3000;
    now_.playing = true;
  }
  postCmd(("play&N=" + String(index)).c_str());   // N は待ち行列の 0 から数えた番号
}
void toggleLike() {
  if (liking_) return;
  liking_ = true;
  {
    Lock l;
    likedBefore_ = now_.liked;
    now_.liked = !now_.liked;              // 先に画面を変える（確かめた結果で直す）
  }
  post(J_LIKE);
}
void pollSoon() { post(J_POLL); }
Words lyrics(int& n, uint32_t& version) {
  Lock l;
  n = lyricN_;
  version = lyricVersion_;
  return lyricKind_;
}
bool lyricAt(int i, float& at, String& text) {
  Lock l;
  if (i < 0 || i >= lyricN_) return false;
  at = lyricLines_[i].at;
  text = String(lyricText_ + lyricLines_[i].ofs);
  return true;
}
Remote remote() {
  Lock l;
  Remote r = remote_;
  bool same = remoteUri_ == normUri(now_.uri);   // 曲が替わった直後は、前の曲の様子が残っている
  r.until = r.here && r.until && same;
  r.canUntil = r.here && now_.title.length() && (same ? r.canUntil : now_.durationS > 0);
  return r;
}
void stopAfterThis(bool on) {
  {
    Lock l;
    remote_.until = on;                      // 返事を待たずに画面を変える
    remoteUri_ = normUri(now_.uri);
    remotePosts_ = remotePosts_ + 1;
  }
  postCmd(on ? "u1" : "u0", J_REMOTE);
}
void volumeKey(int dir) { postCmd(dir > 0 ? "k1" : "k-1", J_REMOTE); }
void volumeHold(int dir) {
  if (holdWant_ == dir) return;
  holdWant_ = dir;
  postCmd("", J_HOLD);
}
void watchVolume(bool on) { volumeWatch_ = on; }
void setSlow(bool slow) { slow_ = slow; }

}  // namespace volumio
