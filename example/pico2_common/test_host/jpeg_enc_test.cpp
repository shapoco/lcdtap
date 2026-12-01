// Host-side unit test for the streaming JPEG encoder
// (../src/jpeg_enc.cpp, no MCU dependencies).
//
// Encodes synthetic RGB565 images and decodes them with an independent,
// minimal baseline decoder (table-driven Huffman, floating-point IDCT) to
// check that the bitstream is well-formed and the picture survives:
//   - flat images round-trip almost exactly (exercises the flat-block path),
//   - gradient / text-like / noise images stay above a PSNR floor,
//   - sizes that are not multiples of the 16x8 MCU are padded correctly,
//   - output through a wrapping ring sink is identical to a linear buffer,
//   - a sink that runs out of space aborts cleanly.
//
// Build & run:
//   g++ -O2 -Wall -Wextra -I../include
//       -o /tmp/lcdtap_jpeg_enc_test jpeg_enc_test.cpp
//       ../src/jpeg_enc.cpp
//   /tmp/lcdtap_jpeg_enc_test

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "lcdtap/pico2/jpeg_enc.hpp"

using namespace lcdtap::pico2;

static int gFailures = 0;

#define CHECK(cond, ...)            \
  do {                              \
    if (!(cond)) {                  \
      printf("FAIL: " __VA_ARGS__); \
      printf("\n");                 \
      gFailures++;                  \
    }                               \
  } while (0)

// =============================================================================
// Reference decoder (baseline, 3 components, no restart markers)
// =============================================================================

struct RefHuff {
  // Canonical code lookup: for each length, the first code and value index.
  int minCode[17], maxCode[17], valPtr[17];
  uint8_t vals[256];
};

struct RefDecoder {
  const uint8_t* data;
  size_t size, pos;
  uint32_t bitBuf;
  int bitCnt;
  bool error;

  int nextByte() {
    if (pos >= size) {
      error = true;
      return 0;
    }
    return data[pos++];
  }
  int bit() {
    if (bitCnt == 0) {
      int b = nextByte();
      if (b == 0xFF) {
        int b2 = nextByte();
        if (b2 != 0) error = true;  // unexpected marker inside scan data
      }
      bitBuf = static_cast<uint32_t>(b);
      bitCnt = 8;
    }
    bitCnt--;
    return (bitBuf >> bitCnt) & 1;
  }
  int bits(int n) {
    int v = 0;
    for (int i = 0; i < n; i++) v = (v << 1) | bit();
    return v;
  }
  int symbol(const RefHuff& h) {
    int code = 0;
    for (int len = 1; len <= 16; len++) {
      code = (code << 1) | bit();
      if (h.maxCode[len] >= 0 && code <= h.maxCode[len]) {
        return h.vals[h.valPtr[len] + code - h.minCode[len]];
      }
    }
    error = true;
    return 0;
  }
};

static int extend(int v, int n) {
  return (v < (1 << (n - 1))) ? v - (1 << n) + 1 : v;
}

static const uint8_t REF_ZIGZAG[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static void idct8x8(const int* coef, const uint8_t* q, double* out) {
  static double c[8][8];
  static bool init = false;
  if (!init) {
    for (int x = 0; x < 8; x++) {
      for (int u = 0; u < 8; u++) {
        c[x][u] = (u == 0 ? std::sqrt(0.125) : 0.5) *
                  std::cos((2 * x + 1) * u * M_PI / 16.0);
      }
    }
    init = true;
  }
  double tmp[64];
  for (int y = 0; y < 8; y++) {
    for (int u = 0; u < 8; u++) {
      double s = 0;
      for (int v = 0; v < 8; v++) s += c[y][v] * coef[v * 8 + u] * q[v * 8 + u];
      tmp[y * 8 + u] = s;
    }
  }
  for (int y = 0; y < 8; y++) {
    for (int x = 0; x < 8; x++) {
      double s = 0;
      for (int u = 0; u < 8; u++) s += c[x][u] * tmp[y * 8 + u];
      out[y * 8 + x] = s + 128.0;
    }
  }
}

// Decodes into 8-bit RGB (3 bytes per pixel). Returns false on any error.
static bool refDecode(const std::vector<uint8_t>& jpg, int* width, int* height,
                      std::vector<uint8_t>* rgb) {
  RefDecoder d = {jpg.data(), jpg.size(), 0, 0, 0, false};
  uint8_t qt[2][64] = {};
  RefHuff huff[4] = {};  // [class * 2 + id]
  int hs[3] = {}, vs[3] = {}, tq[3] = {}, td[3] = {}, ta[3] = {};
  int w = 0, h = 0;

  if (d.nextByte() != 0xFF || d.nextByte() != 0xD8) return false;
  while (true) {
    if (d.nextByte() != 0xFF) return false;
    const int marker = d.nextByte();
    int len = d.nextByte() << 8;
    len |= d.nextByte();
    const size_t segEnd = d.pos + static_cast<size_t>(len) - 2;
    if (d.error || segEnd > d.size) return false;
    if (marker == 0xDB) {
      const int id = d.nextByte();
      if (id > 1) return false;
      for (int i = 0; i < 64; i++) qt[id][REF_ZIGZAG[i]] = d.nextByte();
    } else if (marker == 0xC0) {
      if (d.nextByte() != 8) return false;
      h = d.nextByte() << 8;
      h |= d.nextByte();
      w = d.nextByte() << 8;
      w |= d.nextByte();
      if (d.nextByte() != 3) return false;
      for (int i = 0; i < 3; i++) {
        d.nextByte();
        const int hv = d.nextByte();
        hs[i] = hv >> 4;
        vs[i] = hv & 15;
        tq[i] = d.nextByte();
      }
    } else if (marker == 0xC4) {
      const int tc = d.nextByte();
      RefHuff& t = huff[(tc >> 4) * 2 + (tc & 15)];
      int counts[17] = {};
      int total = 0;
      for (int i = 1; i <= 16; i++) {
        counts[i] = d.nextByte();
        total += counts[i];
      }
      if (total > 256) return false;
      for (int i = 0; i < total; i++) t.vals[i] = d.nextByte();
      int code = 0, k = 0;
      for (int i = 1; i <= 16; i++) {
        t.valPtr[i] = k;
        t.minCode[i] = code;
        code += counts[i];
        k += counts[i];
        t.maxCode[i] = counts[i] ? code - 1 : -1;
        code <<= 1;
      }
    } else if (marker == 0xDA) {
      if (d.nextByte() != 3) return false;
      for (int i = 0; i < 3; i++) {
        d.nextByte();
        const int t = d.nextByte();
        td[i] = t >> 4;
        ta[i] = t & 15;
      }
      d.pos = segEnd;
      break;
    }
    d.pos = segEnd;
  }
  if (w <= 0 || h <= 0) return false;
  // This encoder always emits 4:2:2 (H2V1 luma, H1V1 chroma).
  if (hs[0] != 2 || vs[0] != 1 || hs[1] != 1 || vs[1] != 1 || hs[2] != 1 ||
      vs[2] != 1) {
    return false;
  }

  const int mcuW = 16, mcuH = 8;
  const int mcusX = (w + mcuW - 1) / mcuW, mcusY = (h + mcuH - 1) / mcuH;
  rgb->assign(static_cast<size_t>(w) * h * 3, 0);
  int pred[3] = {};
  for (int my = 0; my < mcusY; my++) {
    for (int mx = 0; mx < mcusX; mx++) {
      double blocks[4][64];  // Y0, Y1, Cb, Cr
      static const int COMP[4] = {0, 0, 1, 2};
      for (int b = 0; b < 4; b++) {
        const int ci = COMP[b];
        int coef[64] = {};
        const int t = d.symbol(huff[td[ci]]);
        const int diff = t ? extend(d.bits(t), t) : 0;
        pred[ci] += diff;
        coef[0] = pred[ci];
        for (int k = 1; k < 64;) {
          const int rs = d.symbol(huff[2 + ta[ci]]);
          const int r = rs >> 4, s = rs & 15;
          if (s == 0) {
            if (r != 15) break;  // EOB
            k += 16;
            continue;
          }
          k += r;
          if (k > 63) return false;
          coef[REF_ZIGZAG[k]] = extend(d.bits(s), s);
          k++;
        }
        if (d.error) return false;
        idct8x8(coef, qt[tq[ci]], blocks[b]);
      }
      for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 16; x++) {
          const int px = mx * 16 + x, py = my * 8 + y;
          if (px >= w || py >= h) continue;
          const double yy = blocks[x >> 3][y * 8 + (x & 7)];
          const double cb = blocks[2][y * 8 + (x >> 1)] - 128.0;
          const double cr = blocks[3][y * 8 + (x >> 1)] - 128.0;
          const double c[3] = {yy + 1.402 * cr,
                               yy - 0.344136 * cb - 0.714136 * cr,
                               yy + 1.772 * cb};
          for (int i = 0; i < 3; i++) {
            double v = c[i] < 0 ? 0 : (c[i] > 255 ? 255 : c[i]);
            (*rgb)[(static_cast<size_t>(py) * w + px) * 3 + i] =
                static_cast<uint8_t>(v + 0.5);
          }
        }
      }
    }
  }
  // Expect EOI after the (byte-aligned) scan data.
  d.bitCnt = 0;
  if (d.nextByte() != 0xFF || d.nextByte() != 0xD9) return false;
  *width = w;
  *height = h;
  return !d.error;
}

// =============================================================================
// Helpers
// =============================================================================

static uint16_t rgb565(int r, int g, int b) {
  return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static void expand565(uint16_t p, int* rgb) {
  const int r = p >> 11, g = (p >> 5) & 63, b = p & 31;
  rgb[0] = (r << 3) | (r >> 2);
  rgb[1] = (g << 2) | (g >> 4);
  rgb[2] = (b << 3) | (b >> 2);
}

static bool failRefill(JpegSink*) { return false; }

// Encode a whole image into a linear buffer. Returns the size (0 on abort).
static size_t encodeLinear(JpegEnc* e, const std::vector<uint16_t>& img, int w,
                           int h, std::vector<uint8_t>* out, size_t cap) {
  out->assign(cap, 0);
  JpegSink s = {out->data(), 0xFFFFFFFFu, 0,    static_cast<uint32_t>(cap),
                failRefill,  nullptr,     false};
  jpegEncBegin(e, &s, static_cast<uint16_t>(w), static_cast<uint16_t>(h));
  for (int y = 0; y < h; y += 8) {
    const int rows = (h - y < 8) ? (h - y) : 8;
    jpegEncStripe(e, &img[static_cast<size_t>(y) * w], static_cast<uint32_t>(w),
                  static_cast<uint32_t>(rows));
  }
  if (!jpegEncEnd(e)) return 0;
  out->resize(s.wr);
  return s.wr;
}

static double psnrVsSource(const std::vector<uint16_t>& img,
                           const std::vector<uint8_t>& rgb, int w, int h) {
  double se = 0;
  for (int i = 0; i < w * h; i++) {
    int ref[3];
    expand565(img[i], ref);
    for (int c = 0; c < 3; c++) {
      const double d = ref[c] - rgb[static_cast<size_t>(i) * 3 + c];
      se += d * d;
    }
  }
  const double mse = se / (static_cast<double>(w) * h * 3);
  return mse <= 0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
}

enum class Pattern { FLAT, GRADIENT, TEXT, NOISE };

static std::vector<uint16_t> makeImage(Pattern p, int w, int h) {
  std::vector<uint16_t> img(static_cast<size_t>(w) * h);
  uint32_t seed = 12345;
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      uint16_t v = 0;
      switch (p) {
        case Pattern::FLAT: v = rgb565(40, 120, 200); break;
        case Pattern::GRADIENT:
          v = rgb565(x * 255 / w, y * 255 / h, 255 - x * 255 / w);
          break;
        case Pattern::TEXT:
          // Dark background with bright 2-pixel strokes, like UI text. Kept
          // achromatic so the result measures the luma path rather than the
          // 4:2:2 chroma loss.
          v = (((x / 2) * 5 + (y / 2) * 3) % 9 < 2 && (y % 12) < 8)
                  ? rgb565(232, 232, 232)
                  : rgb565(24, 24, 24);
          break;
        case Pattern::NOISE: {
          // Gray noise: every coefficient is busy (long codes, ZRL runs).
          seed = seed * 1664525u + 1013904223u;
          const int g = static_cast<int>(seed >> 24);
          v = rgb565(g, g, g);
          break;
        }
      }
      img[static_cast<size_t>(y) * w + x] = v;
    }
  }
  return img;
}

// =============================================================================
// Tests
// =============================================================================

static void testRoundTrip(JpegEnc* e, Pattern p, const char* name, int w, int h,
                          double minPsnr) {
  const std::vector<uint16_t> img = makeImage(p, w, h);
  std::vector<uint8_t> jpg, rgb;
  const size_t n = encodeLinear(e, img, w, h, &jpg, 1u << 20);
  CHECK(n > 0, "%s %dx%d: encode aborted", name, w, h);
  if (n == 0) return;
  int dw = 0, dh = 0;
  const bool ok = refDecode(jpg, &dw, &dh, &rgb);
  CHECK(ok, "%s %dx%d: reference decode failed", name, w, h);
  if (!ok) return;
  CHECK(dw == w && dh == h, "%s: decoded size %dx%d != %dx%d", name, dw, dh, w,
        h);
  const double psnr = psnrVsSource(img, rgb, w, h);
  CHECK(psnr >= minPsnr, "%s %dx%d: PSNR %.2f dB < %.2f dB", name, w, h, psnr,
        minPsnr);
  printf("  %-8s %3dx%-3d q=%-3d %6zu bytes  PSNR %.1f dB\n", name, w, h,
         e->quality, n, psnr);
}

// Ring sink: the refill callback drains everything written so far into a
// growing vector, emulating a consumer that keeps up.
struct RingCtx {
  std::vector<uint8_t> ring;
  std::vector<uint8_t> drained;
  uint32_t rd;
};

static bool ringRefill(JpegSink* s) {
  RingCtx* c = static_cast<RingCtx*>(s->user);
  while (c->rd != s->wr) c->drained.push_back(c->ring[c->rd++ & s->mask]);
  s->space = static_cast<uint32_t>(c->ring.size());
  return true;
}

static void testRingSink(JpegEnc* e) {
  const int w = 320, h = 240;
  const std::vector<uint16_t> img = makeImage(Pattern::NOISE, w, h);
  std::vector<uint8_t> linear;
  const size_t n = encodeLinear(e, img, w, h, &linear, 1u << 20);

  RingCtx ctx;
  ctx.ring.assign(4096, 0);
  // Start near the 32-bit wrap so the position arithmetic is exercised too.
  ctx.rd = 0xFFFFF000u;
  JpegSink s = {ctx.ring.data(), 4095u, ctx.rd, 0, ringRefill, &ctx, false};
  jpegEncBegin(e, &s, w, h);
  for (int y = 0; y < h; y += 8) {
    jpegEncStripe(e, &img[static_cast<size_t>(y) * w], w, 8);
  }
  const bool ok = jpegEncEnd(e);
  ringRefill(&s);  // drain the tail
  CHECK(ok, "ring sink: aborted");
  CHECK(ctx.drained.size() == n && n > 4096,
        "ring sink: size %zu != linear %zu", ctx.drained.size(), n);
  CHECK(ctx.drained == linear, "ring sink: bytes differ from linear output");
}

static void testOverflowAbort(JpegEnc* e) {
  const int w = 320, h = 240;
  const std::vector<uint16_t> img = makeImage(Pattern::NOISE, w, h);
  std::vector<uint8_t> out;
  const size_t n = encodeLinear(e, img, w, h, &out, 2000);
  CHECK(n == 0, "overflow: expected abort, got %zu bytes", n);
  // The encoder must be reusable after an abort.
  const size_t n2 = encodeLinear(e, img, w, h, &out, 1u << 20);
  CHECK(n2 > 2000, "overflow: encoder not reusable after abort");
}

int main() {
  static JpegEnc enc;
  jpegEncInit(&enc, 85);

  printf("round trip:\n");
  testRoundTrip(&enc, Pattern::FLAT, "flat", 320, 240, 40.0);
  testRoundTrip(&enc, Pattern::GRADIENT, "gradient", 320, 240, 36.0);
  testRoundTrip(&enc, Pattern::TEXT, "text", 320, 240, 30.0);
  testRoundTrip(&enc, Pattern::NOISE, "noise", 320, 240, 28.0);
  // Sizes that are not multiples of the 16x8 MCU (right / bottom padding).
  testRoundTrip(&enc, Pattern::GRADIENT, "gradient", 322, 242, 36.0);
  testRoundTrip(&enc, Pattern::TEXT, "text", 134, 68, 30.0);
  testRoundTrip(&enc, Pattern::GRADIENT, "gradient", 480, 320, 36.0);

  // Quality must trade size for fidelity monotonically.
  {
    const std::vector<uint16_t> img = makeImage(Pattern::GRADIENT, 320, 240);
    std::vector<uint8_t> out;
    size_t prev = 0;
    for (int q : {20, 50, 85, 95}) {
      jpegEncSetQuality(&enc, q);
      const size_t n = encodeLinear(&enc, img, 320, 240, &out, 1u << 20);
      CHECK(n > prev, "quality %d: size %zu not larger than %zu", q, n, prev);
      prev = n;
    }
    jpegEncSetQuality(&enc, 85);
  }

  testRingSink(&enc);
  testOverflowAbort(&enc);

  if (gFailures == 0) {
    printf("ALL PASS\n");
    return 0;
  }
  printf("%d FAILURE(S)\n", gFailures);
  return 1;
}
