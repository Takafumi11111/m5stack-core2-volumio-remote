// Volumio とのやりとり（Volumio が公開している REST API と socket.io、ジャケットには Volumio の中の MPD を使う）
// 通信は別の作業（FreeRTOS のタスク）でまとめて行い、画面の動きを止めない。
#pragma once
#include <Arduino.h>
#include <M5GFX.h>

namespace volumio {

// 画面に出す「いまの様子」。画面側は snapshot() で写しを受け取る
struct Now {
  bool reachable = false;      // Volumio に届いているか
  bool playing = false;
  String title, artist, album, uri;
  uint32_t seekMs = 0;         // 取ったときの再生位置
  uint32_t durationS = 0;
  uint32_t fetchedAt = 0;      // 取った時刻（millis）。ここから再生位置を進めて見せる
  bool liked = false;
  int position = 0;            // 待ち行列の中で今の曲が何番目か（0 から）
  bool random = false;         // Volumio のランダム再生（次の曲が待ち行列の順とは限らない）
  bool outside = false;        // AirPlay など、Volumio の並びの外から鳴っている（getState の volatile）
  uint32_t artVersion = 0;     // ジャケットが替わるたびに増える
};

// 次に流れる曲（待ち行列で今の曲の後ろ）
struct QItem {
  String title, artist, art;   // art はジャケットの場所（小さく出すため）
  int index = 0;               // 待ち行列の中の番号（0 から）。たたいたらここから流す
};
constexpr int kQueueMax = 50;   // 一覧に並べる数（今の曲の後ろから）

// 知らせ（画面の真ん中に少し出す文字）
struct Toast {
  String text, sub;
  uint32_t ms = 0;
};

void begin(const String& name, const String& cachedIp);
void setTarget(const String& name, const String& ip);   // 使う Volumio を替える（設定の画面から）
Now snapshot();
bool takeToast(Toast& out);
bool copyArt(M5Canvas& dst, uint32_t& version);   // 新しいジャケットがあれば写す
bool busy();                   // おまかせ・いいねの途中か
uint32_t undoUntil();          // この時刻（millis）までは「元に戻す」が使える
String lastIp();               // 最後に届いた IP（次に起動したときの手がかり）

// 頼みごと（すぐに戻る。結果は snapshot と知らせに出る）
void togglePlay();
void next();
void seek(int seconds);        // 曲の途中へ（秒）
void prev();
void shuffle();
void undo();
void toggleLike();
void pause();
void play();
void pollSoon();               // 画面が戻ったときなどに、すぐ様子を取り直す
void shuffleLiked();           // いいねした曲（Volumio のお気に入り）から 25 曲をおまかせで
void requestQueue();           // 次に流れる曲を取り直してもらう
// 一覧が新しくなるたびに増える数。画面の側は、変わったときだけ queueSnapshot で写す
uint32_t queueVersion();
// 次に流れる曲を写す（out は kQueueMax 個）。まだ一度も届いていなければ false。
// 届いていれば n に数（0 なら後ろに曲が無い）、failed は Volumio から一覧をもらえなかったとき true、
// forPosition は一覧を取ったときの今の曲の位置（今の位置と違えば、取り直している途中）
// 曲が替わるたびに作業の側で先に取っておくので、長押ししたときはたいてい届いている
bool queueSnapshot(QItem* out, int& n, bool& failed, int& forPosition);
void wantThumbs(const String* arts, int n);   // 一覧で見えている行の小さなジャケットを読んでほしい（8 個まで）

// アルバムの一覧（Volumio の albums://）。初めて見るときに requestAlbums で取ってもらう（10 分覚える）
void requestAlbums();
uint32_t albumsVersion();                // 一覧が新しくなるたびに増える
int albumCount(bool& failed);            // まだ取っていなければ 0。failed はもらえなかったとき true
bool albumAt(int i, String& title, String& artist, String& art);
void playAlbum(int index);               // このアルバムを1曲目から流す（6 秒は元に戻せる）
void playAt(int index);        // 待ち行列のこの番号の曲から流す
// 一覧の曲のジャケットを、dst の (x, y) に size 角で描く。まだ読めていなければ false（そのときは何も描かない）
bool drawThumb(const String& art, M5Canvas& dst, int x, int y, int size);
// 今の曲の歌詞。Encore は自分では探さず、Volumio と同じ機械で動く Glimpse（/api/lyrics）が見つけたものを受け取る。
//   Off  受け取れる相手がいない（歌詞の画面は出さない）
//   Wait 探している　Time 時間つき　Text 時間なし　Inst 歌の無い曲　None 見つからない　Fail 取りに行けない
enum class Words : uint8_t { Off, Wait, Time, Text, Inst, None, Fail };
Words lyrics(int& n, uint32_t& version);        // version は中身が変わるたびに増える
bool lyricAt(int i, float& at, String& text);   // i 行目（at は始まりの秒）。無ければ false
// Glimpse に頼めること（/api/remote）。Glimpse がいない・古い版・ほかの Volumio を映しているときは here が false
struct Remote {
  bool known = false;          // 一度でも返事をもらって、here と dac が分かっている
  bool here = false;
  bool until = false;          // 今の曲が終わったら止まる
  bool canUntil = false;       // 今の曲に「この曲で止める」を使える（長さの無いラジオなどは使えない）
  bool dac = false;            // DAC のリモコンが登録してある
  String dacName;
  String sending;              // DAC に送っているボタン（up・down。送っていなければ空）
};
Remote remote();
void stopAfterThis(bool on);           // この曲で止める・取り消す
void volumeKey(int dir);               // DAC の音量を1回（1 上げる・-1 下げる）
void volumeHold(int dir);              // 押したまま（離したら 0）。同じ値を何度渡してもよい
void watchVolume(bool on);             // 音量の画面を開いている間は、送れたかをこまめに見る
void setSlow(bool slow);       // 画面が消えている間は、様子を取る間隔をのばす

}  // namespace volumio
