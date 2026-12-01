#include "lcdtap/pico2/jpeg_enc.hpp"

#include <cstring>

// SRAM placement of the per-block hot path on the Pico build. The host test
// compiles this file without LCDTAP_TARGET_PICO, so it stays MCU-independent.
#if defined(LCDTAP_TARGET_PICO)
#define JPEG_ENC_HOT __attribute__((section(".time_critical.jpeg_enc")))
#define JPEG_ENC_HOT_DATA \
  __attribute__((section(".time_critical.jpeg_enc_data")))
#else
#define JPEG_ENC_HOT
#define JPEG_ENC_HOT_DATA
#endif

namespace lcdtap::pico2 {

JPEG_ENC_HOT_DATA static const uint8_t ZIGZAG[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// ITU-T T.81 Annex K example quantization tables (0 = luma, 1 = chroma).
static const uint8_t STD_QUANT[2][64] = {
    {16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
     14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
     18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
     49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99},
    {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
     24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
     99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
     99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99}};

// AAN DCT output scale factors (14-bit fixed point), natural order.
static const uint16_t AAN_SCALE[64] = {
    16384, 22725, 21407, 19266, 16384, 12873, 8867,  4520,  22725, 31521, 29692,
    26722, 22725, 17855, 12299, 6270,  21407, 29692, 27969, 25172, 21407, 16819,
    11585, 5906,  19266, 26722, 25172, 22654, 19266, 15137, 10426, 5315,  16384,
    22725, 21407, 19266, 16384, 12873, 8867,  4520,  12873, 17855, 16819, 15137,
    12873, 10114, 6967,  3552,  8867,  12299, 11585, 10426, 8867,  6967,  4926,
    2512,  4520,  6270,  5906,  5315,  4520,  3552,  2512,  1296};

// ITU-T T.81 Annex K typical Huffman tables.
// Table index: 0 = DC luma, 1 = AC luma, 2 = DC chroma, 3 = AC chroma.
static const uint8_t BITS_DC_LUMA[16] = {0, 1, 5, 1, 1, 1, 1, 1,
                                         1, 0, 0, 0, 0, 0, 0, 0};
static const uint8_t BITS_DC_CHROMA[16] = {0, 3, 1, 1, 1, 1, 1, 1,
                                           1, 1, 1, 0, 0, 0, 0, 0};
static const uint8_t VALS_DC[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t BITS_AC_LUMA[16] = {0, 2, 1, 3, 3, 2, 4, 3,
                                         5, 5, 4, 4, 0, 0, 1, 0x7d};
static const uint8_t VALS_AC_LUMA[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06,
    0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08,
    0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75,
    0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3,
    0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9,
    0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4,
    0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
static const uint8_t BITS_AC_CHROMA[16] = {0, 2, 1, 2, 4, 4, 3, 4,
                                           7, 5, 4, 4, 0, 1, 2, 0x77};
static const uint8_t VALS_AC_CHROMA[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41,
    0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1,
    0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44,
    0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74,
    0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a,
    0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7,
    0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4,
    0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

static const uint8_t* const HUFF_BITS[4] = {BITS_DC_LUMA, BITS_AC_LUMA,
                                            BITS_DC_CHROMA, BITS_AC_CHROMA};
static const uint8_t* const HUFF_VALS[4] = {VALS_DC, VALS_AC_LUMA, VALS_DC,
                                            VALS_AC_CHROMA};
static const uint8_t HUFF_NUM_VALS[4] = {12, 162, 12, 162};

// -----------------------------------------------------------------------------
// Sink / bit writer
// -----------------------------------------------------------------------------

static inline void putByte(JpegSink* s, uint8_t b) {
  if (s->space == 0) {
    if (s->aborted || !s->refill(s)) {
      s->aborted = true;
      return;
    }
  }
  s->base[s->wr & s->mask] = b;
  s->wr++;
  s->space--;
}

static inline void putBits(JpegEnc* e, uint32_t code, int size) {
  e->bitAcc = (e->bitAcc << size) | (code & ((1u << size) - 1u));
  e->bitCount += size;
  while (e->bitCount >= 8) {
    uint8_t b = static_cast<uint8_t>(e->bitAcc >> (e->bitCount - 8));
    putByte(e->sink, b);
    if (b == 0xFF) putByte(e->sink, 0);  // byte stuffing
    e->bitCount -= 8;
  }
}

static void putMarker(JpegSink* s, uint8_t marker) {
  putByte(s, 0xFF);
  putByte(s, marker);
}

static void putWord(JpegSink* s, uint32_t v) {
  putByte(s, static_cast<uint8_t>(v >> 8));
  putByte(s, static_cast<uint8_t>(v));
}

// -----------------------------------------------------------------------------
// Tables
// -----------------------------------------------------------------------------

void jpegEncSetQuality(JpegEnc* e, int quality) {
  if (quality < 1) quality = 1;
  if (quality > 100) quality = 100;
  e->quality = quality;
  const int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
  for (int t = 0; t < 2; t++) {
    for (int i = 0; i < 64; i++) {
      int q = (STD_QUANT[t][i] * scale + 50) / 100;
      if (q < 1) q = 1;
      if (q > 255) q = 255;
      e->qtbl[t][i] = static_cast<uint8_t>(q);
      // The AAN DCT output is scaled by 8 * AAN_SCALE; fold both into the
      // divisor and store its reciprocal so quantization is a multiply.
      const uint32_t div =
          (static_cast<uint32_t>(q) * AAN_SCALE[i] + (1u << 10)) >> 11;
      const uint32_t r = (65536u + div / 2u) / div;
      e->recip[t][i] = static_cast<uint16_t>(r > 65535u ? 65535u : r);
    }
  }
}

void jpegEncInit(JpegEnc* e, int quality) {
  for (int t = 0; t < 4; t++) {
    memset(e->hsize[t], 0, sizeof(e->hsize[t]));
    memset(e->hcode[t], 0, sizeof(e->hcode[t]));
    uint32_t code = 0;
    int k = 0;
    for (int len = 1; len <= 16; len++) {
      for (int n = 0; n < HUFF_BITS[t][len - 1]; n++) {
        const uint8_t v = HUFF_VALS[t][k++];
        e->hcode[t][v] = static_cast<uint16_t>(code++);
        e->hsize[t][v] = static_cast<uint8_t>(len);
      }
      code <<= 1;
    }
  }
  jpegEncSetQuality(e, quality);
  e->sink = nullptr;
}

// -----------------------------------------------------------------------------
// Frame header
// -----------------------------------------------------------------------------

void jpegEncBegin(JpegEnc* e, JpegSink* sink, uint16_t width, uint16_t height) {
  e->sink = sink;
  e->width = width;
  e->height = height;
  e->dcY = e->dcCb = e->dcCr = 0;
  e->bitAcc = 0;
  e->bitCount = 0;

  putMarker(sink, 0xD8);  // SOI
  for (int t = 0; t < 2; t++) {
    putMarker(sink, 0xDB);  // DQT
    putWord(sink, 67);
    putByte(sink, static_cast<uint8_t>(t));
    for (int i = 0; i < 64; i++) putByte(sink, e->qtbl[t][ZIGZAG[i]]);
  }
  putMarker(sink, 0xC0);  // SOF0
  putWord(sink, 17);
  putByte(sink, 8);
  putWord(sink, height);
  putWord(sink, width);
  putByte(sink, 3);
  putByte(sink, 1);  // Y: H2 V1, quant table 0
  putByte(sink, 0x21);
  putByte(sink, 0);
  putByte(sink, 2);  // Cb: H1 V1, quant table 1
  putByte(sink, 0x11);
  putByte(sink, 1);
  putByte(sink, 3);  // Cr: H1 V1, quant table 1
  putByte(sink, 0x11);
  putByte(sink, 1);
  static const uint8_t TABLE_ID[4] = {0x00, 0x10, 0x01, 0x11};
  for (int t = 0; t < 4; t++) {
    putMarker(sink, 0xC4);  // DHT
    putWord(sink, 2u + 1u + 16u + HUFF_NUM_VALS[t]);
    putByte(sink, TABLE_ID[t]);
    for (int i = 0; i < 16; i++) putByte(sink, HUFF_BITS[t][i]);
    for (int i = 0; i < HUFF_NUM_VALS[t]; i++) putByte(sink, HUFF_VALS[t][i]);
  }
  putMarker(sink, 0xDA);  // SOS
  putWord(sink, 12);
  putByte(sink, 3);
  putByte(sink, 1);
  putByte(sink, 0x00);
  putByte(sink, 2);
  putByte(sink, 0x11);
  putByte(sink, 3);
  putByte(sink, 0x11);
  putByte(sink, 0);
  putByte(sink, 63);
  putByte(sink, 0);
}

// -----------------------------------------------------------------------------
// Block coding
// -----------------------------------------------------------------------------

#define JPEG_MULS(v, c) (((v) * (c)) >> 8)

// One AAN forward DCT pass over 8 elements spaced `s` apart.
static inline __attribute__((always_inline)) void fdct1d(int32_t* d, int s) {
  const int32_t t0 = d[0] + d[7 * s], t7 = d[0] - d[7 * s];
  const int32_t t1 = d[1 * s] + d[6 * s], t6 = d[1 * s] - d[6 * s];
  const int32_t t2 = d[2 * s] + d[5 * s], t5 = d[2 * s] - d[5 * s];
  const int32_t t3 = d[3 * s] + d[4 * s], t4 = d[3 * s] - d[4 * s];
  int32_t t10 = t0 + t3, t13 = t0 - t3, t11 = t1 + t2, t12 = t1 - t2;
  d[0] = t10 + t11;
  d[4 * s] = t10 - t11;
  const int32_t z1 = JPEG_MULS(t12 + t13, 181);
  d[2 * s] = t13 + z1;
  d[6 * s] = t13 - z1;
  t10 = t4 + t5;
  t11 = t5 + t6;
  t12 = t6 + t7;
  const int32_t z5 = JPEG_MULS(t10 - t12, 98);
  const int32_t z2 = JPEG_MULS(t10, 139) + z5;
  const int32_t z4 = JPEG_MULS(t12, 334) + z5;
  const int32_t z3 = JPEG_MULS(t11, 181);
  const int32_t z11 = t7 + z3, z13 = t7 - z3;
  d[5 * s] = z13 + z2;
  d[3 * s] = z13 - z2;
  d[1 * s] = z11 + z4;
  d[7 * s] = z11 - z4;
}

static inline int bitLength(uint32_t v) {
  return v ? 32 - __builtin_clz(v) : 0;
}

// Encode one 8x8 block (level-shifted samples, destroyed). `flat` means all
// 64 samples are equal, which is very common on LCD content (backgrounds,
// borders): the DCT is skipped and only the DC term is coded.
// Returns the quantized DC value (the next predictor).
JPEG_ENC_HOT static int encodeBlock(JpegEnc* e, int32_t* blk, int tbl,
                                    int prevDc, bool flat) {
  const uint16_t* recip = e->recip[tbl];
  const uint16_t* dcCode = e->hcode[tbl * 2];
  const uint8_t* dcSize = e->hsize[tbl * 2];
  const uint16_t* acCode = e->hcode[tbl * 2 + 1];
  const uint8_t* acSize = e->hsize[tbl * 2 + 1];

  int32_t c;
  if (flat) {
    c = blk[0] * 64;
  } else {
    for (int i = 0; i < 8; i++) fdct1d(blk + i * 8, 1);
    for (int i = 0; i < 8; i++) fdct1d(blk + i, 8);
    c = blk[0];
  }

  // DC coefficient (differential)
  int32_t a = c < 0 ? -c : c;
  int32_t q = static_cast<int32_t>(
      (static_cast<uint32_t>(a) * recip[0] + 32768u) >> 16);
  const int dc = c < 0 ? -q : q;
  const int diff = dc - prevDc;
  int n = bitLength(static_cast<uint32_t>(diff < 0 ? -diff : diff));
  putBits(e, dcCode[n], dcSize[n]);
  if (n) putBits(e, static_cast<uint32_t>(diff < 0 ? diff - 1 : diff), n);

  if (flat) {
    putBits(e, acCode[0], acSize[0]);  // EOB
    return dc;
  }

  // AC coefficients (run-length)
  int run = 0;
  for (int k = 1; k < 64; k++) {
    const int idx = ZIGZAG[k];
    c = blk[idx];
    a = c < 0 ? -c : c;
    q = static_cast<int32_t>((static_cast<uint32_t>(a) * recip[idx] + 32768u) >>
                             16);
    if (q == 0) {
      run++;
      continue;
    }
    while (run >= 16) {
      putBits(e, acCode[0xF0], acSize[0xF0]);  // ZRL
      run -= 16;
    }
    n = bitLength(static_cast<uint32_t>(q));
    const int sym = (run << 4) | n;
    putBits(e, acCode[sym], acSize[sym]);
    putBits(e, static_cast<uint32_t>(c < 0 ? -q - 1 : q), n);
    run = 0;
  }
  if (run) putBits(e, acCode[0], acSize[0]);  // EOB
  return dc;
}

// RGB565 -> YCbCr (JFIF full range) with the 5/6-bit to 8-bit expansion
// folded into the coefficients: Y is level-shifted, Cb/Cr are zero-centred.
// Convert a horizontal pixel pair to two luma samples and one chroma pair.
static inline __attribute__((always_inline)) void pairToYcc(
    uint32_t p0, uint32_t p1, int32_t* y, int32_t* cb, int32_t* cr) {
  const int32_t r0 = static_cast<int32_t>(p0 >> 11);
  const int32_t g0 = static_cast<int32_t>((p0 >> 5) & 0x3Fu);
  const int32_t b0 = static_cast<int32_t>(p0 & 0x1Fu);
  const int32_t r1 = static_cast<int32_t>(p1 >> 11);
  const int32_t g1 = static_cast<int32_t>((p1 >> 5) & 0x3Fu);
  const int32_t b1 = static_cast<int32_t>(p1 & 0x1Fu);
  y[0] = ((633 * r0 + 607 * g0 + 239 * b0 + 128) >> 8) - 128;
  y[1] = ((633 * r1 + 607 * g1 + 239 * b1 + 128) >> 8) - 128;
  const int32_t rs = r0 + r1, gs = g0 + g1, bs = b0 + b1;
  *cb = (-354 * rs - 344 * gs + 1053 * bs) >> 9;
  *cr = (1053 * rs - 433 * gs - 173 * bs) >> 9;
}

JPEG_ENC_HOT void jpegEncStripe(JpegEnc* e, const uint16_t* rows,
                                uint32_t stride, uint32_t numRows) {
  static int32_t yBlk[2][64], cbBlk[64], crBlk[64];
  if (numRows == 0 || e->sink == nullptr) return;
  if (numRows > JPEG_ENC_STRIPE_ROWS) numRows = JPEG_ENC_STRIPE_ROWS;
  const uint32_t width = e->width;

  for (uint32_t mx = 0; mx < width; mx += 16u) {
    const bool inside = (mx + 16u <= width);
    for (uint32_t j = 0; j < 8u; j++) {
      const uint16_t* row = rows + (j < numRows ? j : numRows - 1u) * stride;
      int32_t* y0 = &yBlk[0][j * 8u];
      int32_t* y1 = &yBlk[1][j * 8u];
      int32_t* cb = &cbBlk[j * 8u];
      int32_t* cr = &crBlk[j * 8u];
      if (inside) {
        const uint16_t* p = row + mx;
        for (uint32_t i = 0; i < 4u; i++) {
          pairToYcc(p[i * 2u], p[i * 2u + 1u], &y0[i * 2u], &cb[i], &cr[i]);
          pairToYcc(p[8u + i * 2u], p[9u + i * 2u], &y1[i * 2u], &cb[4u + i],
                    &cr[4u + i]);
        }
      } else {
        // Right edge: replicate the last column.
        for (uint32_t i = 0; i < 8u; i++) {
          uint32_t x0 = mx + i * 2u, x1 = x0 + 1u;
          if (x0 >= width) x0 = width - 1u;
          if (x1 >= width) x1 = width - 1u;
          int32_t* y = (i < 4u) ? &y0[i * 2u] : &y1[(i - 4u) * 2u];
          pairToYcc(row[x0], row[x1], y, &cb[i], &cr[i]);
        }
      }
    }

    // Flat-block detection (all samples equal to the first one).
    int32_t dY0 = 0, dY1 = 0, dCb = 0, dCr = 0;
    for (uint32_t i = 1; i < 64u; i++) {
      dY0 |= yBlk[0][i] ^ yBlk[0][0];
      dY1 |= yBlk[1][i] ^ yBlk[1][0];
      dCb |= cbBlk[i] ^ cbBlk[0];
      dCr |= crBlk[i] ^ crBlk[0];
    }

    e->dcY = encodeBlock(e, yBlk[0], 0, e->dcY, dY0 == 0);
    e->dcY = encodeBlock(e, yBlk[1], 0, e->dcY, dY1 == 0);
    e->dcCb = encodeBlock(e, cbBlk, 1, e->dcCb, dCb == 0);
    e->dcCr = encodeBlock(e, crBlk, 1, e->dcCr, dCr == 0);
    if (e->sink->aborted) return;
  }
}

bool jpegEncEnd(JpegEnc* e) {
  JpegSink* sink = e->sink;
  if (sink == nullptr) return false;
  if (e->bitCount) putBits(e, 0x7Fu, 8 - e->bitCount);  // pad with ones
  putMarker(sink, 0xD9);                                // EOI
  e->sink = nullptr;
  return !sink->aborted;
}

}  // namespace lcdtap::pico2
