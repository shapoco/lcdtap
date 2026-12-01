#pragma once

// Streaming baseline JPEG encoder for RGB565 sources (YCbCr 4:2:2).
//
// Built for the UVC MJPEG output: the image is fed in stripes of 8 scanlines
// so no full-frame source buffer is needed, and the bitstream is written
// through a JpegSink that may be a ring buffer drained by another context.
// Integer-only (AAN DCT with reciprocal quantization). MCU-independent; the
// hot path is placed in SRAM on the Pico build only.
//
// 4:2:2 is used because it matches an 8-line stripe (MCU = 16x8), keeps full
// vertical chroma resolution for text / pixel-art content, and has the same
// chroma sampling as the uncompressed YUY2 stream.

#include <cstddef>
#include <cstdint>

namespace lcdtap::pico2 {

// Scanlines consumed per jpegEncStripe() call.
static constexpr uint32_t JPEG_ENC_STRIPE_ROWS = 8u;

// Byte sink. Bytes go to base[wr & mask]; `space` is how many more bytes may
// be written before refill() must be called. refill() either makes space
// (returns true, space > 0) or aborts the frame (returns false). A linear
// buffer is expressed as mask = 0xFFFFFFFF with refill returning false.
struct JpegSink {
  uint8_t* base;
  uint32_t mask;
  uint32_t wr;
  uint32_t space;
  bool (*refill)(JpegSink* sink);
  void* user;
  bool aborted;  // sticky; once set all further output is discarded
};

struct JpegEnc {
  uint16_t recip[2][64];  // 65536 / (quant * AAN scale), natural order
  uint8_t qtbl[2][64];    // quantization tables, natural order
  uint16_t hcode[4][256];
  uint8_t hsize[4][256];
  int quality;

  // Per-frame state
  JpegSink* sink;
  uint16_t width, height;
  int dcY, dcCb, dcCr;
  uint32_t bitAcc;
  int bitCount;
};

// Build the Huffman tables and set the quality (1..100). Call once.
void jpegEncInit(JpegEnc* e, int quality);

// Change the quality (1..100). Takes effect at the next jpegEncBegin().
void jpegEncSetQuality(JpegEnc* e, int quality);

// Start a frame: resets predictors and writes the headers.
void jpegEncBegin(JpegEnc* e, JpegSink* sink, uint16_t width, uint16_t height);

// Encode one MCU row from `numRows` (1..8) RGB565 scanlines laid out with
// `stride` pixels per row. When numRows < 8 the last row is replicated
// (bottom edge of an image whose height is not a multiple of 8).
void jpegEncStripe(JpegEnc* e, const uint16_t* rows, uint32_t stride,
                   uint32_t numRows);

// Flush and write EOI. Returns false if the sink aborted the frame.
bool jpegEncEnd(JpegEnc* e);

}  // namespace lcdtap::pico2
