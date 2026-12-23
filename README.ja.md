# Encore

[English](README.md) | 日本語

M5Stack Core2 で使う、[Volumio](https://volumio.com/) の非公式のリモコン。ジャケット・次の曲・アルバム・いいねを手元で。

![Encore の動き](docs/demo_ja.gif)

- ジャケットを**たたく**と再生／一時停止、**2回たたく**といいね
- ジャケットを**長押し**で次の曲、**なぞる**とアルバム
- 真ん中のボタンを**長押し**で設定（Wi-Fi・Volumio・言語・LED）

![画面](docs/screens_ja.png)

## はじめかた

M5Stack Core2 と、同じ Wi-Fi の Volumio があれば使える。M5GO Bottom2 を重ねると LED で様子も分かる（無くても使える）。

```sh
pio run -t upload
```

画面で Wi-Fi を選べば、Volumio は自動で見つかる。

## 注意

- Volumio・M5Stack とは関係のない、個人のプロジェクト。
- Wi-Fi のパスワードは本体（ESP32 の NVS。暗号化はされない）にだけ残る。
- 上の画像は、試しのデータで描いたもの。
- MIT ライセンス。使っているライブラリのライセンスは [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。Claude を使って作った。
