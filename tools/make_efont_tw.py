"""src/efont_tw.h を作り直す：M5GFX の efont（繁体字）から、日本語・簡体字の efont に無いよく使う字だけを抜き出す。

繁体字の efont を丸ごと入れると、ESP32 が読める字などのデータの上限（4MB）を超えて組み立てられないため。
使い方: python3 tools/make_efont_tw.py <M5GFX のフォルダ>/src/lgfx/Fonts/efont/lgfx_efont_tw.c
"""
import re
import sys

CHARS = (
    "丟伕侷偭偯偺傢傯僱儅儐儳儸內剎劊卹吳啟喲嗆嗶嘍嘮噥噹嚐囌囪塭塽墦夠妳姅娛嬝嬤嬸尷"
    "屘屜屝崁巔廄弒彆彥徬悅戶抆拋揹摟摻撐撢撳擭擰攆攙斕杗梡楛榣樁檯櫥歜歲氫氬沬湩溼澦"
    "澴燴燸牠玀玆琍產瘺癟眾睏睞瞇矓硿稅穋箄箠篛籣籲粵糰紼絕綁綑綞縯縴縿繈缽罈羋脫脰腳"
    "臢螞蟈衹裯褕褽襬覜觼訏詖詨詻說誶諉賅賒賬贗跦踫蹺躂躉軏輥鄉鄗釅釙釩鈉鈣鈽鈾鉍鉻銨"
    "銬銳銻銼鋁鋅鋇鋰錳錶鎂鎊鎘鎢鎳鏍鐮鑤閒閡閱闆雊韹頜頹颳餵餿饞馱騵鬍鯈鱖鵪鷥鼴齜"
)


def c_string(text):
    """C の文字列（8進の書き方を含む）をバイト列にする"""
    simple = {"n": 10, "t": 9, "r": 13, "a": 7, "b": 8, "f": 12, "v": 11}
    out = bytearray()
    for part in re.findall(r'"((?:[^"\\]|\\.)*)"', text, re.S):
        for m in re.finditer(r"\\([0-7]{1,3})|\\x([0-9a-fA-F]+)|\\(.)|([^\\])", part, re.S):
            octal, hexa, esc, plain = m.groups()
            if octal:
                out.append(int(octal, 8))
            elif hexa:
                out.append(int(hexa, 16))
            elif esc:
                out.append(simple.get(esc, ord(esc)))
            else:
                out.append(ord(plain))
    return bytes(out) + b"\0"               # C の文字列の終わりの 0。字の終わりの印を兼ねている


def subset(font):
    """u8g2 の字の形のまま、CHARS だけを残す"""
    body = font[23:]
    lut = pos = font[21] << 8 | font[22]
    pos += body[lut] << 8 | body[lut + 1]
    want, glyphs = {ord(c) for c in CHARS}, b""
    while code := body[pos] << 8 | body[pos + 1]:
        size = body[pos + 2]
        if code in want:
            glyphs += body[pos:pos + size]
            want.discard(code)
        pos += size
    if want:
        sys.exit("無い字: " + "".join(map(chr, sorted(want))))
    # 英数字は無し（0,0）。その後ろに、字の表（1行だけ）と字
    return font[:17] + bytes([0, 0, 0, 0, 0, 2]) + b"\0\0" + bytes([0, 4, 0xFF, 0xFF]) + glyphs + b"\0\0"


def main():
    source = open(sys.argv[1], encoding="latin-1").read()
    out = ["// 自動で作ったもの（tools/make_efont_tw.py）。手で直さない",
           "// efont (c) 2000-2001 /efont/ The Electronic Font Open Laboratory. ライセンスは THIRD_PARTY_NOTICES.md",
           "#pragma once", "#include <stdint.h>", ""]
    for size in (12, 16):
        m = re.search(r"lgfx_efont_tw_%d\[[^\]]*\][^=]*=\s*((?:\"(?:[^\"\\]|\\.)*\"\s*)+);" % size, source, re.S)
        data = subset(c_string(m.group(1)))
        out.append("const uint8_t efont_tw_%d[] = {" % size)
        out += ["  " + ",".join(map(str, data[i:i + 32])) + "," for i in range(0, len(data), 32)]
        out += ["};", ""]
    open("src/efont_tw.h", "w", encoding="utf-8", newline="\n").write("\n".join(out))


if __name__ == "__main__":
    main()
