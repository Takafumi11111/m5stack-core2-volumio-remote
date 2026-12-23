#include "jpeg_dc.h"

#include <string.h>

namespace {

struct Huff {
  bool ok = false;
  uint16_t code[256];
  uint8_t size[256];
  uint8_t sym[256];
  int n = 0;
  int maxcode[18];
  int valptr[17];
  int mincode[17];
};

struct Comp {
  int id = 0, h = 1, v = 1, tq = 0;
  int bw = 0, bh = 0;          // かたまりの数（この成分の）
  int16_t* dc = nullptr;       // かたまりごとの DC（量子化したまま）
  bool done = false;
  int pred = 0;
  int td = 0;
};

struct Reader {
  const uint8_t* p;
  const uint8_t* end;
  uint32_t bits = 0;
  int nbits = 0;
  bool marker = false;         // 走査の中で印（0xFF xx）に当たった
  Reader(const uint8_t* from, const uint8_t* to) : p(from), end(to) {}   // C++11 では {} で作れないので
  int getByte() {
    if (marker || p >= end) return 0;
    uint8_t b = *p;
    if (b == 0xFF) {
      uint8_t n = p + 1 < end ? p[1] : 0;
      if (n == 0x00) {
        p += 2;
        return 0xFF;
      }
      marker = true;           // RSTn や次の印。ここで止まる（読まない）
      return 0;
    }
    p++;
    return b;
  }
  int bit() {
    if (nbits == 0) {
      bits = getByte();
      nbits = 8;
    }
    nbits--;
    return (bits >> nbits) & 1;
  }
  int get(int n) {
    int v = 0;
    while (n--) v = (v << 1) | bit();
    return v;
  }
  void align() { nbits = 0; }
};

int extend(int v, int t) { return t && v < (1 << (t - 1)) ? v - (1 << t) + 1 : v; }

int decodeSym(Reader& r, const Huff& h) {
  int code = 0;
  for (int l = 1; l <= 16; l++) {
    code = (code << 1) | r.bit();
    if (h.maxcode[l] >= 0 && code <= h.maxcode[l] && code >= h.mincode[l]) return h.sym[h.valptr[l] + code - h.mincode[l]];
  }
  return -1;
}

void buildHuff(Huff& h, const uint8_t* counts, const uint8_t* syms) {
  int k = 0, code = 0;
  for (int l = 1; l <= 16; l++) {
    h.valptr[l] = k;
    h.mincode[l] = code;
    for (int i = 0; i < counts[l - 1]; i++) {
      h.sym[k] = syms[k];
      k++;
      code++;
    }
    h.maxcode[l] = counts[l - 1] ? code - 1 : -1;
    code <<= 1;
  }
  h.n = k;
  h.ok = true;
}

inline uint8_t clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

}  // namespace

uint8_t* jpegDcDecode(const uint8_t* data, size_t len, int* ow, int* oh, const char** why, void* (*alloc_fn)(size_t),
                      void (*free_fn)(void*)) {
  *why = "";
  if (len < 4 || data[0] != 0xFF || data[1] != 0xD8) {
    *why = "JPEG ではない";
    return nullptr;
  }
  uint16_t qt[4] = {1, 1, 1, 1};
  Huff dcT[4];
  Comp comp[4];
  int nc = 0, W = 0, H = 0, hmax = 1, vmax = 1, ri = 0;
  bool frame = false;
  const uint8_t* p = data + 2;
  const uint8_t* end = data + len;
  uint8_t* out = nullptr;
  auto fail = [&](const char* m) -> uint8_t* {
    *why = m;
    for (int i = 0; i < nc; i++) free_fn(comp[i].dc);
    return nullptr;
  };
  while (p + 4 <= end) {
    if (p[0] != 0xFF) {
      p++;
      continue;
    }
    uint8_t m = p[1];
    if (m == 0xFF) {
      p++;
      continue;
    }
    p += 2;
    if (m == 0xD9) break;                          // EOI
    if (m >= 0xD0 && m <= 0xD7) continue;          // RSTn（走査の外）
    if (p + 2 > end) break;
    int seg = (p[0] << 8) | p[1];
    const uint8_t* s = p + 2;
    const uint8_t* segEnd = p + seg;
    if (seg < 2 || segEnd > end) return fail("途中で切れている");
    // 印ごとに、読む分の長さが印の中にあるかを確かめる（壊れた・悪意のある絵で、はみ出して読まないため）
    if (m == 0xDB) {                               // DQT：DC の量子化の値だけ使う
      while (s < segEnd) {
        int pq = s[0] >> 4, tq = s[0] & 3;
        if (pq > 1 || segEnd - s < 1 + (pq ? 128 : 64)) return fail("量子化の表が壊れている");
        qt[tq] = pq ? (s[1] << 8) | s[2] : s[1];
        s += 1 + (pq ? 128 : 64);
      }
    } else if (m == 0xC4) {                        // DHT：DC の表だけ作る
      while (s + 17 <= segEnd) {
        int tc = s[0] >> 4, th = s[0] & 3;
        const uint8_t* counts = s + 1;
        int total = 0;
        for (int i = 0; i < 16; i++) total += counts[i];
        if (s + 17 + total > segEnd || total > 256) return fail("表が壊れている");
        if (tc == 0) buildHuff(dcT[th], counts, s + 17);
        s += 17 + total;
      }
    } else if (m == 0xDD) {                        // DRI
      if (segEnd - s < 2) return fail("DRI が壊れている");
      ri = (s[0] << 8) | s[1];
    } else if (m == 0xC0 || m == 0xC1 || m == 0xC2) {   // SOF
      if (frame) return fail("SOF が2つある");
      if (segEnd - s < 6) return fail("SOF が壊れている");
      if (s[0] != 8) return fail("8 ビットでない");
      H = (s[1] << 8) | s[2];
      W = (s[3] << 8) | s[4];
      if (s[5] != 1 && s[5] != 3) return fail("色の数が 1 でも 3 でもない");
      nc = s[5];
      if (W <= 0 || H <= 0) return fail("大きさが無い");
      if (segEnd - s < 6 + nc * 3) return fail("SOF が壊れている");
      for (int i = 0; i < nc; i++) {
        comp[i].id = s[6 + i * 3];
        comp[i].h = s[7 + i * 3] >> 4;
        comp[i].v = s[7 + i * 3] & 15;
        comp[i].tq = s[8 + i * 3] & 3;
        if (comp[i].h < 1 || comp[i].v < 1 || comp[i].h > 4 || comp[i].v > 4) return fail("間引き方が変");
        if (comp[i].h > hmax) hmax = comp[i].h;
        if (comp[i].v > vmax) vmax = comp[i].v;
      }
      int mcux = (W + 8 * hmax - 1) / (8 * hmax), mcuy = (H + 8 * vmax - 1) / (8 * vmax);
      for (int i = 0; i < nc; i++) {
        comp[i].bw = mcux * comp[i].h;             // MCU の数にそろえた広さで持つ（交互の走査がはみ出さない）
        comp[i].bh = mcuy * comp[i].v;
        comp[i].dc = (int16_t*)alloc_fn((size_t)comp[i].bw * comp[i].bh * 2);
        if (!comp[i].dc) return fail("メモリが足りない");
        memset(comp[i].dc, 0, (size_t)comp[i].bw * comp[i].bh * 2);
      }
      frame = true;
    } else if (m == 0xDA) {                        // SOS
      if (!frame) return fail("SOS が先に来た");
      if (segEnd - s < 1) return fail("SOS が壊れている");
      int ns = s[0];
      if (ns < 1 || ns > nc || segEnd - s < 4 + ns * 2) return fail("SOS が壊れている");
      Comp* sc[4] = {nullptr, nullptr, nullptr, nullptr};
      for (int i = 0; i < ns; i++) {
        int cid = s[1 + i * 2];
        sc[i] = nullptr;
        for (int k = 0; k < nc; k++)
          if (comp[k].id == cid) sc[i] = &comp[k];
        if (!sc[i]) return fail("成分が見つからない");
        sc[i]->td = s[2 + i * 2] >> 4;
        if (sc[i]->td > 3) return fail("表の番号が変");
      }
      int ss = s[1 + ns * 2], se = s[2 + ns * 2], ah = s[3 + ns * 2] >> 4, al = s[3 + ns * 2] & 15;
      p = segEnd;
      bool want = ss == 0 && se == 0 && ah == 0;   // DC の最初の走査だけ読む（あとの細かい所は飛ばす）
      for (int i = 0; i < ns && want; i++)
        if (sc[i]->done || !dcT[sc[i]->td].ok) want = false;
      if (want) {
        Reader r(p, end);
        for (int i = 0; i < ns; i++) sc[i]->pred = 0;
        int mcux, mcuy;
        if (ns == 1) {                             // 成分ごとの走査：その成分のかたまりの並び（はみ出しは無い）
          Comp* c = sc[0];
          mcux = (((W * c->h + hmax - 1) / hmax) + 7) / 8;
          mcuy = (((H * c->v + vmax - 1) / vmax) + 7) / 8;
        } else {
          mcux = (W + 8 * hmax - 1) / (8 * hmax);
          mcuy = (H + 8 * vmax - 1) / (8 * vmax);
        }
        int count = 0;
        for (int my = 0; my < mcuy; my++)
          for (int mx = 0; mx < mcux; mx++) {
            if (ri && count && count % ri == 0) {   // リスタート：印を読み飛ばして、予測を戻す
              r.align();
              if (r.marker && r.p + 1 < end && r.p[1] >= 0xD0 && r.p[1] <= 0xD7) {
                r.p += 2;
                r.marker = false;
              }
              for (int i = 0; i < ns; i++) sc[i]->pred = 0;
            }
            count++;
            for (int i = 0; i < ns; i++) {
              Comp* c = sc[i];
              int bh = ns == 1 ? 1 : c->h, bv = ns == 1 ? 1 : c->v;
              for (int v = 0; v < bv; v++)
                for (int h = 0; h < bh; h++) {
                  int t = decodeSym(r, dcT[c->td]);
                  if (t < 0 || t > 11) return fail("DC が読めない");
                  int diff = extend(r.get(t), t);
                  c->pred += diff;
                  if (c->pred > 4095 || c->pred < -4096) return fail("DC の値が大きすぎる");
                  int bx = ns == 1 ? mx : mx * c->h + h, by = ns == 1 ? my : my * c->v + v;
                  if (bx < c->bw && by < c->bh) c->dc[by * c->bw + bx] = (int16_t)(al < 4 ? c->pred * (1 << al) : 0);
                }
            }
          }
        for (int i = 0; i < ns; i++) sc[i]->done = true;
        p = r.p;
      }
      // 走査の中身を飛ばして、次の印（RSTn と 0xFF00 以外）を探す
      while (p + 1 < end) {
        if (p[0] == 0xFF && p[1] != 0x00 && !(p[1] >= 0xD0 && p[1] <= 0xD7) && p[1] != 0xFF) break;
        p++;
      }
      bool all = true;
      for (int i = 0; i < nc; i++) all = all && comp[i].done;
      if (all) break;
      continue;
    }
    p = segEnd;
  }
  for (int i = 0; i < nc; i++)
    if (!comp[i].done) return fail("DC の走査が足りない");
  // 1 点 = 8×8 のかたまりの平均。明るさのかたまりの広さに合わせて、色の成分は間引きの分だけ引き伸ばす
  int w = (W + 7) / 8, h = (H + 7) / 8;
  out = (uint8_t*)alloc_fn((size_t)w * h * 3);
  if (!out) return fail("メモリが足りない");
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      int val[3];
      for (int i = 0; i < nc; i++) {
        Comp& c = comp[i];
        int cx = x * c.h / hmax, cy = y * c.v / vmax;
        if (cx >= c.bw) cx = c.bw - 1;
        if (cy >= c.bh) cy = c.bh - 1;
        val[i] = c.dc[cy * c.bw + cx] * qt[c.tq] / 8 + 128;   // DC を 8 で割ると、かたまりの平均（-128 してあるので戻す）
      }
      uint8_t* o = out + ((size_t)y * w + x) * 3;
      if (nc == 1) {
        o[0] = o[1] = o[2] = clamp8(val[0]);
      } else {
        float Y = val[0], cb = val[1] - 128.0f, cr = val[2] - 128.0f;
        o[0] = clamp8((int)(Y + 1.402f * cr));
        o[1] = clamp8((int)(Y - 0.344136f * cb - 0.714136f * cr));
        o[2] = clamp8((int)(Y + 1.772f * cb));
      }
    }
  for (int i = 0; i < nc; i++) free_fn(comp[i].dc);
  *ow = w;
  *oh = h;
  return out;
}
