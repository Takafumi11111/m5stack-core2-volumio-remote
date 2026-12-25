# M5Stack Core2 Volumio Remote

[English](README.md) | 日本語

M5Stack Core2（ESP32）で動く、[Volumio](https://volumio.com/) の非公式のタッチ式リモコン。

![動き](docs/demo_ja.webp)

- ジャケットの**左右の端をたたく**と前の曲・次の曲、**真ん中**は再生／一時停止、真ん中を**2回たたく**といいね。端の印（‹ ›）は触ってから4秒だけ、ジャケットの外に出る
- 曲が選ばれていないときと、次の曲が決まっていないときは、「**おまかせで流す**」「**アルバムを選ぶ**」のボタンが出る
- **左右になぞる**と曲送り、**下になぞる**（曲名をたたく）と次の曲。そこで左になぞるとアルバム、← で閉じる
- **上になぞる**と歌詞。今の行が明るく出て、曲に合わせて進む（下の「[もっと使う](#もっと使う)」のプログラムがあるときだけ）
- 「次の曲」のいちばん上の「**この曲で止める**」で、今の曲が終わったら止まる。**スピーカー**のボタンで DAC の音量（どちらも同じく、プログラムがあるときだけ）
- ◀◀ / ▶▶ を**長押し**で巻き戻し・早送り
- 真ん中のボタンを**長押し**で設定を開く・閉じる（Wi-Fi・Volumio・言語・LED）

![画面](docs/screens_ja.png)

## 要るもの

- **M5Stack Core2。** ほかの M5Stack では動かない（Core2 のタッチ画面と 8MB の PSRAM を使うため）。Core2 for AWS は中身が同じだが、試していない。
- **Core2 と同じ Wi-Fi につながっている Volumio。** Core2 がつなげるのは 2.4GHz の Wi-Fi だけ。
- **[PlatformIO](https://platformio.org/) を入れた PC**（書き込みに使う）。
- あれば **M5GO Bottom2**（LED で様子が分かる）。無いときは、設定で LED を「使わない」にする。

## 入れかた

```sh
pio run -t upload
```

Core2 の画面で Wi-Fi を選べば、Volumio は自動で見つかる。

## もっと使う

歌詞・「この曲で止める」・DAC の音量は、Volumio だけではできないので、Volumio と同じ機械で動く、下の2つに答えるプログラムが別に要る（このリポジトリには入っていない）。無いときは、ボタンも行も出ず、上になぞっても何も起きない。ほかの操作は同じ。

**歌詞**：`GET http://＜Volumio＞:4780/api/lyrics`

```json
{"title": "曲名", "uri": "Volumio の getState と同じ uri", "kind": "time", "list": [{"t": 1.2, "s": "1行目"}, {"t": 4, "s": ""}]}
```

`kind` は `time`（時間つき。`t` は秒）、`text`（時間なし）、`inst`（歌の無い曲）、`none`（見つからない）、`wait`（探している）、`fail`（取れなかった）。空の `s` は間奏。

**この曲で止める・音量**：`GET http://＜Volumio＞:4780/api/remote`

```json
{"uri": "同じく uri", "until": false, "canUntil": true, "dac": {"name": "DAC の名前", "on": "", "done": {"key": "音量上", "ok": false, "n": 12}}}
```

DAC の音量を動かせないときは、`dac` を `null` にする。`done` は最後に送れなかったボタンで、起こるたびに `n` を増やす（`ok` は、断られたら `false`、そのボタンが無ければ `"none"`、分からなければ `null`）。頼むときは同じ所へ POST する（JSON。返事は GET と同じ形）。

- `{"a": "until", "v": true, "uri": "…"}`：この曲で止める（`false` で取り消す）
- `{"a": "key", "v": "up"}`：音量を1回（`up`・`down`）
- `{"a": "hold", "v": "up"}`：押したまま。0.4 秒ごとに送り直し、離すと `v` を空にして送る。1.5 秒届かなければ止めること

## 注意

- Volumio・M5Stack とは関係のない、個人のプロジェクト。
- Wi-Fi のパスワードは Core2 の中（ESP32 の NVS。暗号化はされない）にだけ残る。
- 動きの絵は、このプログラムを PC で動かし、試しの曲で撮ったもの。
- MIT ライセンス。使っているライブラリのライセンスは [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。Claude を使って作った。
