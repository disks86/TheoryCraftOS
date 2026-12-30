/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Host test of VP9 decode on the HCP (IntelXeHpgVideoVp9.cpp, XeHPG.VideoProgramming.md section 5): the two default probability
// images byte by byte at every table's place (the VP9 specification's default values written out by hand), the tile-column limits, the
// segment values (dequantizer steps and loop filter levels by hand), every picture command of a keyframe and of an inter frame with
// segmentation worked out by hand from XeHPG.CommandsVideo.md, the frame-context handling of every kind of frame (keyframe, inter frame,
// intra-only with reset_frame_context 0, 2 and 3, error resilience, segmentation probabilities, segment map resets, the MV buffers taking
// turns) against a model of what the engine writes back, 4:4:4 12-bit, every refusal with nothing changed, writers one dword short, and
// random pictures whose accepted ones write exactly vp9_picture_dwords.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoVp9.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMfxWait = 0x68000100u;
constexpr uint32_t kSpace = 4096;
constexpr uint32_t kSegBytes = 11 * 9 * 64;       // 704x576: 11 x 9 superblocks
constexpr uint32_t kMvBytes = 11 * 9 * 9 * 64;

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

uint8_t g_ctx[kVp9FrameContexts][kVp9ProbabilityBytes];
uint8_t g_seg[kSegBytes];
uint8_t g_zero[kMvBytes];

constexpr uint64_t kProb = 0x130'0000, kSegId = 0xe0'0000, kMv0 = 0x100'0000, kMv1 = 0x110'0000, kMvZero = 0x120'0000;

Vp9DecoderBuffers buffers(uint8_t depth = 8, ChromaFormat chroma = ChromaFormat::Yuv420) {
  Vp9DecoderBuffers b;
  b.max_width = 704;
  b.max_height = 576;
  b.max_bit_depth = depth;
  b.chroma = chroma;
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i) {
    b.probability[i] = VideoBuffer{kProb + i * 0x1000, kVp9ProbabilityBytes};
    b.probability_cpu[i] = ByteView(g_ctx[i], kVp9ProbabilityBytes);
  }
  b.segment_id = VideoBuffer{kSegId, kSegBytes};
  b.segment_id_cpu = ByteView(g_seg, kSegBytes);
  b.mv[0] = VideoBuffer{kMv0, 0x10'0000};
  b.mv[1] = VideoBuffer{kMv1, 0x10'0000};
  b.mv_zero = VideoBuffer{kMvZero, kMvBytes};
  b.mv_zero_cpu = ByteView(g_zero, kMvBytes);
  VideoBuffer* stores[] = {&b.deblocking_line, &b.deblocking_tile_line, &b.deblocking_tile_column, &b.metadata_line,
                           &b.metadata_tile_line, &b.metadata_tile_column, &b.hvd_line, &b.hvd_tile};
  uint64_t at = 0x60'0000;
  for (VideoBuffer* s : stores) {
    *s = VideoBuffer{at, 0x10'0000};
    at += 0x10'0000;
  }
  b.mocs = 3;
  return b;
}

// 352x288, profile 0, keyframe, loop filter 36 / sharpness 2 with the default deltas, q 100, headers 20 + 100 bytes.
Vp9PictureParams keyframe() {
  Vp9PictureParams p;
  p.width = 352;
  p.height = 288;
  p.refresh_frame_context = true;
  p.loop_filter.level = 36;
  p.loop_filter.sharpness = 2;
  p.loop_filter.delta_enabled = true;
  p.base_q_idx = 100;
  p.uncompressed_header_bytes = 20;
  p.compressed_header_bytes = 100;
  return p;
}

// An inter frame on context 2: switchable filter, high-precision MVs, altref sign bias, previous MVs; loop filter 20 with mode delta
// 1; q 60 with luma DC delta -2; segmentation with a new map: segment 1 q -20, 2 filter +10, 3 reference last, 4 skip.
Vp9PictureParams inter_frame() {
  Vp9PictureParams p = keyframe();
  p.key_frame = false;
  p.frame_context_idx = 2;
  p.interp_filter = 4;
  p.allow_high_precision_mv = true;
  p.sign_bias = 4;
  p.use_prev_frame_mvs = true;
  p.loop_filter.level = 20;
  p.loop_filter.sharpness = 0;
  p.loop_filter.mode_deltas[1] = 1;
  p.base_q_idx = 60;
  p.delta_q_y_dc = -2;
  Vp9Segmentation& s = p.segmentation;
  s.enabled = true;
  s.update_map = true;
  for (uint32_t i = 0; i < 7; ++i) s.tree_probs[i] = static_cast<uint8_t>(10 * (i + 1));
  s.feature_enabled[1][0] = true;
  s.feature_data[1][0] = -20;
  s.feature_enabled[2][1] = true;
  s.feature_data[2][1] = 10;
  s.feature_enabled[3][2] = true;
  s.feature_data[3][2] = 1;
  s.feature_enabled[4][3] = true;
  return p;
}

struct Refs {
  Vp9Reference r[kVp9References];
  Refs() {
    r[0] = Vp9Reference{Vp9Surface{0x40'0000, 384, 288, true}, 352, 288};
    r[1] = Vp9Reference{Vp9Surface{0x41'0000, 192, 144, true}, 176, 144};
    r[2] = Vp9Reference{Vp9Surface{0x42'0000, 704, 576, true}, 704, 576};
  }
  ArrayView<const Vp9Reference> view() const { return ArrayView<const Vp9Reference>(r, kVp9References); }
};

Vp9DecodeTarget target() {
  Vp9DecodeTarget t;
  t.output = Vp9Surface{0x10'0000, 384, 288, true};
  t.bitstream = VideoBuffer{0x30'0010, 1000};
  return t;
}

VideoFrameSetup setup() {
  VideoFrameSetup s;
  s.codec = VideoCodec::Vp9;
  s.status_slot = 0x1'0000'0000ull;
  return s;
}

const ArrayView<const Vp9Reference> kNoRefs;

bool equal_image(uint32_t i, Vp9ProbabilityImage image) {
  uint8_t want[kVp9ProbabilityBytes];
  if (!vp9_default_probabilities(image, ByteView(want, kVp9ProbabilityBytes))) return false;
  return memcmp(g_ctx[i], want, kVp9ProbabilityBytes) == 0;
}
bool all_zero(const uint8_t* p, uint32_t n) {
  for (uint32_t i = 0; i < n; ++i)
    if (p[i] != 0) return false;
  return true;
}

// --- The probability images.

void test_images() {
  static uint8_t img[kVp9ProbabilityBytes];
  CHECK(!vp9_default_probabilities(Vp9ProbabilityImage::Inter, ByteView(img, 100)));
  CHECK(vp9_default_probabilities(Vp9ProbabilityImage::Inter, ByteView(img, kVp9ProbabilityBytes)));
  // tx 8x8 {100}, {66}; 16x16 {20, 152}, {15, 101}; 32x32 {3, 136, 37}, {5, 52, 13}; then zero to 64.
  const uint8_t tx[12] = {100, 66, 20, 152, 15, 101, 3, 136, 37, 5, 52, 13};
  CHECK(memcmp(img, tx, 12) == 0 && all_zero(img + 12, 52));
  // 4x4 coefficients, Y intra: band 0 {195, 29, 183}, {84, 49, 136}, {8, 42, 71}; band 1 {31, 107, 169}, ...
  const uint8_t coef[12] = {195, 29, 183, 84, 49, 136, 8, 42, 71, 31, 107, 169};
  CHECK(memcmp(img + 64, coef, 12) == 0);
  // 8x8 Y intra band 0 starts {125, 34, 187}; 16x16 {7, 27, 153}; 32x32 {17, 38, 140}: 396 bytes per size.
  CHECK(img[64 + 396] == 125 && img[64 + 397] == 34 && img[64 + 398] == 187);
  CHECK(img[64 + 792] == 7 && img[64 + 793] == 27 && img[64 + 794] == 153);
  CHECK(img[64 + 1188] == 17 && img[64 + 1189] == 38 && img[64 + 1190] == 140);
  // The last coefficient triple of 32x32 (UV inter, band 5, context 5) ends at 1647; 16 zero bytes; skip {192, 128, 64}.
  CHECK(all_zero(img + 1648, 16) && img[1664] == 192 && img[1665] == 128 && img[1666] == 64);
  CHECK(img[1667] == 2 && img[1668] == 173 && img[1669] == 34);           // inter mode context 0 {2, 173, 34}
  CHECK(img[1685] == 25 && img[1686] == 29 && img[1687] == 30);           // inter mode context 6 {25, 29, 30}
  CHECK(img[1688] == 235 && img[1689] == 162 && img[1694] == 149 && img[1695] == 144);   // switchable filter {235, 162} .. {149, 144}
  const uint8_t intra_inter[4] = {9, 102, 187, 225}, comp_inter[5] = {239, 183, 119, 96, 41};
  CHECK(memcmp(img + 1696, intra_inter, 4) == 0 && memcmp(img + 1700, comp_inter, 5) == 0);
  CHECK(img[1705] == 33 && img[1706] == 16 && img[1713] == 238 && img[1714] == 247);   // single reference {33, 16} .. {238, 247}
  const uint8_t comp_ref[5] = {50, 126, 123, 221, 226};
  CHECK(memcmp(img + 1715, comp_ref, 5) == 0);
  CHECK(img[1720] == 65 && img[1721] == 32 && img[1722] == 18);           // luma mode group 0 {65, 32, 18, ...}
  CHECK(img[1756] == 199 && img[1757] == 122 && img[1758] == 141);        // partition context 0 {199, 122, 141}
  // MVs: joints {32, 64, 96}; the vertical component: sign 128, classes {224, 144, ...}, class0 {216}, bits {136, ...}; the horizontal:
  // classes {216, 128, ...}, class0 {208}; class0_fp {128, 128, 64}, {96, 112, 64} and fp {64, 96, 64} of each; class0_hp 160, hp 128.
  CHECK(img[1804] == 32 && img[1805] == 64 && img[1806] == 96);
  CHECK(img[1807] == 128 && img[1808] == 224 && img[1809] == 144 && img[1818] == 216 && img[1819] == 136 && img[1828] == 240);
  CHECK(img[1829] == 128 && img[1830] == 216 && img[1831] == 128 && img[1840] == 208 && img[1841] == 136);
  const uint8_t fp[9] = {128, 128, 64, 96, 112, 64, 64, 96, 64};
  CHECK(memcmp(img + 1851, fp, 9) == 0 && memcmp(img + 1860, fp, 9) == 0);
  CHECK(img[1869] == 160 && img[1870] == 128 && img[1871] == 160 && img[1872] == 128);
  CHECK(all_zero(img + 1873, 47));
  CHECK(img[1920] == 120 && img[1921] == 7 && img[1922] == 76);           // chroma mode for DC {120, 7, 76, ...}
  CHECK(all_zero(img + 2010, 38));                                        // segmentation probabilities and padding

  static uint8_t intra[kVp9ProbabilityBytes];
  CHECK(vp9_default_probabilities(Vp9ProbabilityImage::Intra, ByteView(intra, kVp9ProbabilityBytes)));
  CHECK(memcmp(intra, img, kVp9ProbabilityInterOffset) == 0);             // tx, coefficients, skip: the same
  CHECK(all_zero(intra + 1667, 89));                                       // inter mode .. luma modes: zero
  CHECK(intra[1756] == 158 && intra[1757] == 97 && intra[1758] == 94);    // keyframe partition {158, 97, 94}
  CHECK(all_zero(intra + 1804, 116));
  CHECK(intra[1920] == 144 && intra[1921] == 11 && intra[1922] == 54);    // keyframe chroma mode for DC {144, 11, 54, ...}
  CHECK(all_zero(intra + 2010, 38));
}

void test_tile_limits() {
  uint32_t lo = 9, hi = 9;
  vp9_tile_column_limits(64, &lo, &hi);
  CHECK(lo == 0 && hi == 0);
  vp9_tile_column_limits(4096, &lo, &hi);     // 64 superblocks: 1 to 16 columns
  CHECK(lo == 0 && hi == 4);
  vp9_tile_column_limits(16384, &lo, &hi);    // 256 superblocks: at least 4 columns, at most 64
  CHECK(lo == 2 && hi == 6);
  vp9_tile_column_limits(4097, &lo, &hi);     // 65 superblocks: at least 2
  CHECK(lo == 1 && hi == 4);
}

void test_segment_values() {
  Vp9SegmentValues v;
  Vp9PictureParams k = keyframe();
  CHECK(vp9_segment_values(k, 0, &v) == XeHpgStatus::Ok);
  // q 100: DC 93, AC 112. Filter 36 (deltas doubled): intra 36 + 2 = 38; last 36; golden and altref 36 - 2 = 34.
  CHECK(v.luma_dc == 93 && v.luma_ac == 112 && v.chroma_dc == 93 && v.chroma_ac == 112);
  CHECK(v.filter_level[0][0] == 38 && v.filter_level[0][1] == 38 && v.filter_level[1][0] == 36 && v.filter_level[1][1] == 36);
  CHECK(v.filter_level[2][0] == 34 && v.filter_level[3][1] == 34 && !v.skip && !v.reference_enabled);
  CHECK(vp9_segment_values(k, 1, &v) == XeHpgStatus::BadArgument);   // one segment without segmentation

  const Vp9PictureParams p = inter_frame();
  // Segment 0: q 60: luma DC q(58) = 56, AC 67; chroma DC q(60) 57, AC 67. Filter 20: intra 21; last 20 / 21; golden, altref 19 / 20.
  CHECK(vp9_segment_values(p, 0, &v) == XeHpgStatus::Ok);
  CHECK(v.luma_dc == 56 && v.luma_ac == 67 && v.chroma_dc == 57 && v.chroma_ac == 67);
  CHECK(v.filter_level[0][0] == 21 && v.filter_level[0][1] == 21 && v.filter_level[1][0] == 20 && v.filter_level[1][1] == 21);
  CHECK(v.filter_level[2][0] == 19 && v.filter_level[2][1] == 20 && v.filter_level[3][0] == 19 && v.filter_level[3][1] == 20);
  // Segment 1: q 40: luma DC q(38) 39, AC 47, chroma DC 41.
  CHECK(vp9_segment_values(p, 1, &v) == XeHpgStatus::Ok && v.luma_dc == 39 && v.luma_ac == 47 && v.chroma_dc == 41 && v.chroma_ac == 47);
  // Segment 2: filter 30.
  CHECK(vp9_segment_values(p, 2, &v) == XeHpgStatus::Ok && v.filter_level[0][0] == 31 && v.filter_level[1][0] == 30 && v.filter_level[3][1] == 30);
  CHECK(v.luma_dc == 56);
  CHECK(vp9_segment_values(p, 3, &v) == XeHpgStatus::Ok && v.reference_enabled && v.reference == 1 && !v.skip);
  CHECK(vp9_segment_values(p, 4, &v) == XeHpgStatus::Ok && v.skip && !v.reference_enabled);
  CHECK(vp9_segment_values(p, 8, &v) == XeHpgStatus::BadArgument);

  // Absolute data, clamping, the delta multiplier from the frame's level (not the segment's), no deltas, level 0, 10 and 12 bits.
  Vp9PictureParams a = inter_frame();
  a.segmentation.abs_or_delta_update = true;
  a.segmentation.feature_data[1][0] = 255;
  a.segmentation.feature_data[2][1] = 40;   // segment level 40, frame level 20: deltas not doubled
  CHECK(vp9_segment_values(a, 1, &v) == XeHpgStatus::Ok && v.luma_ac == 1828 && v.luma_dc == 1232 && v.chroma_dc == 1336);   // DC q(253), q(255)
  CHECK(vp9_segment_values(a, 2, &v) == XeHpgStatus::Ok && v.filter_level[0][0] == 41 && v.filter_level[2][0] == 39);
  a.segmentation.abs_or_delta_update = false;
  a.segmentation.feature_data[1][0] = -255;   // 60 - 255 clamps to 0: q(0) = 4, and DC q(-2) clamps to 4 as well
  a.segmentation.feature_data[2][1] = 63;     // 20 + 63 clamps to 63, then + 1 still 63
  CHECK(vp9_segment_values(a, 1, &v) == XeHpgStatus::Ok && v.luma_dc == 4 && v.luma_ac == 4);
  CHECK(vp9_segment_values(a, 2, &v) == XeHpgStatus::Ok && v.filter_level[0][0] == 63 && v.filter_level[1][1] == 63 && v.filter_level[2][0] == 62);
  a.loop_filter.delta_enabled = false;
  CHECK(vp9_segment_values(a, 0, &v) == XeHpgStatus::Ok && v.filter_level[0][0] == 20 && v.filter_level[3][1] == 20);
  a.loop_filter.level = 0;   // no loop filter at all, whatever the segments say
  CHECK(vp9_segment_values(a, 2, &v) == XeHpgStatus::Ok && v.filter_level[0][0] == 0 && v.filter_level[1][1] == 0 && v.filter_level[3][0] == 0);
  Vp9PictureParams d = keyframe();
  d.profile = 2;
  d.bit_depth = 10;
  d.base_q_idx = 1;
  CHECK(vp9_segment_values(d, 0, &v) == XeHpgStatus::Ok && v.luma_dc == 9 && v.luma_ac == 9);
  d.bit_depth = 12;
  CHECK(vp9_segment_values(d, 0, &v) == XeHpgStatus::Ok && v.luma_dc == 12 && v.luma_ac == 13);
}

void test_check_picture() {
  CHECK(vp9_check_picture(keyframe()) == XeHpgStatus::Ok);
  CHECK(vp9_check_picture(inter_frame()) == XeHpgStatus::Ok);
  struct Case {
    void (*change)(Vp9PictureParams&);
    XeHpgStatus want;
  };
  const Case cases[] = {
      {[](Vp9PictureParams& p) { p.profile = 4; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.bit_depth = 10; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.profile = 2; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.profile = 2; p.bit_depth = 9; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.subsampling_x = false; p.subsampling_y = false; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.profile = 1; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.profile = 1; p.subsampling_y = false; }, XeHpgStatus::Unsupported},   // 4:2:2
      {[](Vp9PictureParams& p) { p.profile = 1; p.subsampling_x = false; }, XeHpgStatus::Unsupported},   // 4:4:0
      {[](Vp9PictureParams& p) { p.width = 0; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.height = 16385; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.intra_only = true; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.key_frame = false; p.intra_only = true; }, XeHpgStatus::BadArgument},   // shown
      {[](Vp9PictureParams& p) { p.error_resilient = true; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.error_resilient = true; p.refresh_frame_context = false; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.reset_frame_context = 4; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.frame_context_idx = 4; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.interp_filter = 5; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.sign_bias = 8; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.loop_filter.level = 64; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.loop_filter.sharpness = 8; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.loop_filter.ref_deltas[2] = -64; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.loop_filter.mode_deltas[1] = 64; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.delta_q_uv_ac = 16; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.delta_q_y_dc = -16; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.segmentation.update_map = true; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.segmentation.enabled = true; p.segmentation.temporal_update = true; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.segmentation.enabled = p.segmentation.update_map = p.segmentation.temporal_update = true; },
       XeHpgStatus::BadArgument},   // temporal update in an intra frame
      {[](Vp9PictureParams& p) { p.segmentation.enabled = true; p.segmentation.feature_enabled[0][0] = true; p.segmentation.feature_data[0][0] = 256; },
       XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.segmentation.enabled = true; p.segmentation.feature_enabled[0][1] = true; p.segmentation.feature_data[0][1] = -64; },
       XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.segmentation.enabled = true; p.segmentation.feature_enabled[0][2] = true; p.segmentation.feature_data[0][2] = 4; },
       XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.segmentation.enabled = true; p.segmentation.feature_enabled[0][3] = true; p.segmentation.feature_data[0][3] = 1; },
       XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.segmentation.enabled = true; p.segmentation.feature_data[5][0] = 3; }, XeHpgStatus::BadArgument},   // data of an off feature
      {[](Vp9PictureParams& p) { p.tile_cols_log2 = 1; }, XeHpgStatus::BadArgument},   // 352 wide: one tile column only
      {[](Vp9PictureParams& p) { p.tile_rows_log2 = 3; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.width = 16384; p.tile_cols_log2 = 1; }, XeHpgStatus::BadArgument},   // at least 4 columns
      {[](Vp9PictureParams& p) { p.uncompressed_header_bytes = 0; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.uncompressed_header_bytes = 256; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.compressed_header_bytes = 0; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams& p) { p.compressed_header_bytes = 65536; }, XeHpgStatus::BadArgument},
  };
  for (const Case& c : cases) {
    Vp9PictureParams p = keyframe();
    c.change(p);
    CHECK(vp9_check_picture(p) == c.want);
  }
  Vp9PictureParams ok = keyframe();
  ok.width = 16384;
  ok.tile_cols_log2 = 2;
  ok.tile_rows_log2 = 2;
  CHECK(vp9_check_picture(ok) == XeHpgStatus::Ok);
  ok.tile_cols_log2 = 6;
  CHECK(vp9_check_picture(ok) == XeHpgStatus::Ok);
  ok.tile_cols_log2 = 7;
  CHECK(vp9_check_picture(ok) == XeHpgStatus::BadArgument);
}

// --- The decoder.

// What the engine might write back into a context while decoding (adapted probabilities): a marker over the whole image.
void engine_writes(uint32_t i, uint8_t value) { memset(g_ctx[i], value, kVp9ProbabilityBytes); }

void test_keyframe() {
  const XeHpgIdentity id = dg2();
  XeHpgVp9Decoder dec;
  Vp9FramePlan plan;
  memset(g_ctx, 0xee, sizeof(g_ctx));
  memset(g_seg, 0xee, sizeof(g_seg));
  memset(g_zero, 0xee, sizeof(g_zero));
  CHECK(dec.prepare(keyframe(), kNoRefs, &plan) == XeHpgStatus::NotReady);   // before init
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok && dec.ready());
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i) CHECK(equal_image(i, Vp9ProbabilityImage::Inter));
  CHECK(all_zero(g_seg, kSegBytes) && all_zero(g_zero, kMvBytes));
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i) engine_writes(i, 0x11);

  static uint32_t space[kSpace];
  memset(space, 0, sizeof(space));
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  const Vp9PictureParams k = keyframe();
  const Vp9DecodeTarget t = target();
  CHECK(dec.emit(f, w, k, kNoRefs, t, plan) == XeHpgStatus::NotReady);   // nothing prepared
  CHECK(dec.complete(plan) == XeHpgStatus::NotReady);
  memset(g_seg, 0x55, sizeof(g_seg));
  CHECK(dec.prepare(k, kNoRefs, &plan) == XeHpgStatus::Ok && dec.prepared());
  CHECK(plan.context == 0 && plan.intra && plan.key_frame && plan.reset_inter && !plan.restore_inter && !plan.size_changed);
  CHECK(plan.mv_current == 0 && plan.collocated_zero && plan.last_frame_type == 0 && !plan.use_prev_mvs);
  CHECK(equal_image(0, Vp9ProbabilityImage::Intra));
  for (uint32_t i = 1; i < kVp9FrameContexts; ++i) CHECK(equal_image(i, Vp9ProbabilityImage::Inter));
  CHECK(all_zero(g_seg, kSegBytes));                         // a keyframe starts a new segment map
  Vp9FramePlan again;
  CHECK(dec.prepare(k, kNoRefs, &again) == XeHpgStatus::NotReady);

  CHECK(dec.emit(f, w, k, kNoRefs, t, plan) == XeHpgStatus::NotReady && w.count() == 0);   // the frame has not begun
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  CHECK(dec.emit(f, w, k, kNoRefs, t, plan) == XeHpgStatus::Ok);
  CHECK(w.count() - start == video_pipe_mode_dwords(VideoCodec::Vp9) + vp9_picture_dwords(k));
  CHECK(vp9_picture_dwords(k) == 5 + 121 + 29 + 8 + 42 + 3);
  const uint32_t* d = space + start;
  // VD_CONTROL_STATE initialization, MFX_WAIT, HCP_PIPE_MODE_SELECT (decode, VP9: Codec Standard Select 1 at 7:5), MFX_WAIT.
  CHECK(d[1] == 1 && d[2] == 0 && d[3] == kMfxWait);
  CHECK(d[4] == 0x73800005u && d[5] == (1u << 5) && d[6] == 0 && d[7] == 0 && d[11] == kMfxWait);
  d += 12;
  // HCP_SURFACE_STATE: pitch-1 383, ID 0, Cb row 288, PLANAR_420_8 (4 << 27), alpha 0xffff.
  CHECK(d[0] == 0x73810003u && d[1] == 383u && d[2] == (288u | (4u << 27)) && d[3] == 0xffffu && d[4] == 0);
  d += 5;
  // HCP_PIPE_BUF_ADDR_STATE.
  CHECK(d[0] == 0x73820077u && d[1] == 0x10'0000 && d[2] == 0 && d[3] == (3u | (3u << 13)));
  const uint32_t stores[6] = {4, 7, 10, 13, 16, 19};
  for (uint32_t i = 0; i < 6; ++i) CHECK(d[stores[i]] == 0x60'0000u + i * 0x10'0000u && d[stores[i] + 1] == 0 && d[stores[i] + 2] == 3);
  for (uint32_t i = 22; i < 31; ++i) CHECK(d[i] == 0);       // no SAO buffers in VP9
  CHECK(d[31] == kMv0 && d[32] == 0 && d[33] == 3);
  for (uint32_t i = 34; i < 66; ++i) CHECK(d[i] == 0);       // no references in a keyframe
  CHECK(d[66] == kMvZero && d[67] == 0 && d[82] == 3);
  for (uint32_t i = 68; i < 82; ++i) CHECK(d[i] == 0);
  CHECK(d[83] == kProb && d[84] == 0 && d[85] == 3 && d[86] == kSegId && d[88] == 3);
  CHECK(d[89] == 0x60'0000u + 6 * 0x10'0000u && d[91] == 3 && d[92] == 0x60'0000u + 7 * 0x10'0000u && d[94] == 3);
  for (uint32_t i = 95; i < 121; ++i) CHECK(d[i] == 0);
  d += 121;
  // HCP_IND_OBJ_BASE_ADDR_STATE: the frame's page, MOCS 3, the upper bound on 4 KiB.
  CHECK(d[0] == 0x7383001bu && d[1] == 0x30'0000 && d[3] == 3 && d[4] == 0x30'1000 && d[5] == 0);
  for (uint32_t i = 6; i < 29; ++i) CHECK(d[i] == 0);
  d += 29;
  // HCP_VP9_SEGMENT_STATE (segment 0): filter levels 38 38 36 36 / 34 34 34 34, DC 93 AC 112 for luma and chroma.
  CHECK(d[0] == 0x73b20006u && d[1] == 0 && d[2] == 0);
  CHECK(d[3] == (38u | (38u << 8) | (36u << 16) | (36u << 24)) && d[4] == (34u | (34u << 8) | (34u << 16) | (34u << 24)));
  CHECK(d[5] == (93u | (112u << 16)) && d[6] == (93u | (112u << 16)) && d[7] == 0);
  d += 8;
  // HCP_VP9_PIC_STATE: 351 x 287; adapt, refresh, level 36, sharpness 2, segment IDs streamed in (a new map from zero).
  CHECK(d[0] == 0x73b00028u && d[1] == 0x011f015fu && d[2] == 0x81484002u && d[3] == 0);
  for (uint32_t i = 4; i < 10; ++i) CHECK(d[i] == 0);
  CHECK(d[10] == (20u | (100u << 16)) && d[11] == 2u);
  for (uint32_t i = 12; i < 42; ++i) CHECK(d[i] == 0);
  d += 42;
  // HCP_BSD_OBJECT: from the compressed header (page offset 0x10 + 20) to the end of the frame (1000 - 20).
  CHECK(d[0] == 0x73a00001u && d[1] == 980u && d[2] == 36u);
  CHECK(f.end() == XeHpgStatus::Ok);

  // The engine adapts the probabilities into context 0; afterwards its inter region holds the defaults again.
  engine_writes(0, 0x22);
  Vp9FramePlan other = plan;
  other.mv_current = 1;
  CHECK(dec.complete(other) == XeHpgStatus::BadArgument && dec.prepared());
  CHECK(dec.complete(plan) == XeHpgStatus::Ok && !dec.prepared());
  uint8_t inter[kVp9ProbabilityBytes];
  CHECK(vp9_default_probabilities(Vp9ProbabilityImage::Inter, ByteView(inter, kVp9ProbabilityBytes)));
  for (uint32_t i = 0; i < kVp9ProbabilityBytes; ++i) {
    const bool region = i >= kVp9ProbabilityInterOffset && i < kVp9ProbabilitySegmentOffset;
    if (g_ctx[0][i] != (region ? inter[i] : 0x22)) {
      CHECK(false && "context 0 after the keyframe");
      break;
    }
  }
}

// A keyframe, then the inter frame of inter_frame() and a second inter frame: references, segmentation, the MV buffers taking turns.
void test_inter_frames() {
  const XeHpgIdentity id = dg2();
  XeHpgVp9Decoder dec;
  Vp9FramePlan plan;
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok);
  CHECK(dec.prepare(keyframe(), kNoRefs, &plan) == XeHpgStatus::Ok && dec.complete(plan) == XeHpgStatus::Ok);
  const Refs refs;
  Vp9PictureParams p = inter_frame();
  CHECK(dec.prepare(p, kNoRefs, &plan) == XeHpgStatus::BadArgument);        // an inter frame needs three references
  engine_writes(2, 0x33);
  memset(g_seg, 0x44, sizeof(g_seg));
  CHECK(dec.prepare(p, refs.view(), &plan) == XeHpgStatus::Ok);
  CHECK(plan.context == 2 && !plan.intra && !plan.reset_inter && !plan.restore_inter && plan.last_frame_type == 0);
  CHECK(plan.use_prev_mvs && plan.collocated_zero && plan.mv_current == 0 && !plan.size_changed);
  // Context 2 keeps what the engine wrote but takes the header's segmentation tree probabilities (prediction: the defaults 255).
  for (uint32_t i = 0; i < kVp9ProbabilityBytes; ++i) {
    const uint32_t s = i - kVp9ProbabilitySegmentOffset;
    const uint8_t want = i < kVp9ProbabilitySegmentOffset || s >= 10 ? 0x33 : (s < 7 ? static_cast<uint8_t>(10 * (s + 1)) : 255);
    if (g_ctx[2][i] != want) {
      CHECK(false && "context 2 of the inter frame");
      break;
    }
  }
  CHECK(g_seg[0] == 0x44 && g_seg[kSegBytes - 1] == 0x44);   // the map carries over

  static uint32_t space[kSpace];
  memset(space, 0, sizeof(space));
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  const Vp9DecodeTarget t = target();
  CHECK(dec.emit(f, w, p, refs.view(), t, plan) == XeHpgStatus::Ok);
  CHECK(w.count() - start == video_pipe_mode_dwords(VideoCodec::Vp9) + vp9_picture_dwords(p));
  CHECK(vp9_picture_dwords(p) == 4 * 5 + 121 + 29 + 8 * 8 + 42 + 3);
  const uint32_t* d = space + start + 12;
  // Four HCP_SURFACE_STATE: the decoded picture, then last (ID 2), golden (3) and altref (4) with their own pitches and rows.
  CHECK(d[1] == 383u && d[2] == (288u | (4u << 27)));
  CHECK(d[5] == 0x73810003u && d[6] == (383u | (2u << 28)) && d[7] == (288u | (4u << 27)));
  CHECK(d[11] == (191u | (3u << 28)) && d[12] == (144u | (4u << 27)));
  CHECK(d[16] == (703u | (4u << 28)) && d[17] == (576u | (4u << 27)) && d[18] == 0xffffu);
  d += 20;
  // The references at 37, 39, 41 (slots 3 to 7 empty), attributes MOCS 3 + Tile4; collocated MVs: the zero buffer after a keyframe.
  CHECK(d[37] == 0x40'0000 && d[39] == 0x41'0000 && d[41] == 0x42'0000 && d[43] == 0 && d[53] == (3u | (3u << 13)));
  CHECK(d[31] == kMv0 && d[66] == kMvZero && d[83] == kProb + 2 * 0x1000);
  d += 121 + 29;
  // Eight HCP_VP9_SEGMENT_STATE.
  for (uint32_t i = 0; i < 8; ++i) CHECK(d[i * 8] == 0x73b20006u && d[i * 8 + 1] == i);
  CHECK(d[3] == (21u | (21u << 8) | (20u << 16) | (21u << 24)) && d[4] == (19u | (20u << 8) | (19u << 16) | (20u << 24)));
  CHECK(d[5] == (56u | (67u << 16)) && d[6] == (57u | (67u << 16)));
  CHECK(d[8 + 5] == (39u | (47u << 16)) && d[8 + 6] == (41u | (47u << 16)));
  CHECK(d[16 + 3] == (31u | (31u << 8) | (30u << 16) | (31u << 24)));
  CHECK(d[24 + 2] == ((1u << 1) | (1u << 3)));   // segment 3: reference last, enabled
  CHECK(d[32 + 2] == 1u);                         // segment 4: skipped
  for (uint32_t i = 5; i < 8; ++i) CHECK(d[i * 8 + 2] == 0 && d[i * 8 + 3] == d[3] && d[i * 8 + 5] == d[5]);
  d += 64;
  // HCP_VP9_PIC_STATE.
  CHECK(d[0] == 0x73b00028u && d[1] == 0x011f015fu);
  CHECK(d[2] == 0x4c28464bu);   // inter, adapt, high-precision MVs, switchable, altref bias, previous MVs, refresh, level 20,
                                // segmentation with a new map streamed out
  CHECK(d[3] == 0 && d[4] == 0x40004000u && d[5] == 0x20002000u && d[6] == 0x80008000u);
  CHECK(d[7] == 0x011f015fu && d[8] == 0x008f00afu && d[9] == 0x023f02bfu);
  CHECK(d[10] == (20u | (100u << 16)) && d[11] == 2u);
  CHECK(f.end() == XeHpgStatus::Ok);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);

  // The second inter frame: the first one's MVs are collocated, the other MV buffer is written, the last frame was not a keyframe;
  // segmentation without a new map on context 2 keeps the probabilities (the copy flag holds).
  Vp9PictureParams q = inter_frame();
  q.segmentation.update_map = false;
  engine_writes(2, 0x66);
  CHECK(dec.prepare(q, refs.view(), &plan) == XeHpgStatus::Ok);
  CHECK(plan.mv_current == 1 && !plan.collocated_zero && plan.last_frame_type == 1 && plan.use_prev_mvs);
  CHECK(g_ctx[2][kVp9ProbabilitySegmentOffset] == 0x66);
  uint32_t pic[42];
  CHECK(encode_vp9_pic_state(q, refs.view(), plan, ArrayView<uint32_t>(pic, 42)) == XeHpgStatus::Ok);
  CHECK((pic[2] & (1u << 13)) != 0 && (pic[2] & (1u << 31)) != 0 && (pic[2] & (1u << 27)) == 0 && (pic[2] & (1u << 30)) == 0);
  static uint32_t space2[kSpace];
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space2, kSpace));
  XeHpgVideoFrame g(id, w2, setup());
  CHECK(g.begin() == XeHpgStatus::Ok);
  const uint32_t start2 = static_cast<uint32_t>(w2.count());
  CHECK(dec.emit(g, w2, q, refs.view(), t, plan) == XeHpgStatus::Ok);
  const uint32_t* e = space2 + start2 + 12 + 20;
  CHECK(e[31] == kMv1 && e[66] == kMv0);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  // A third: back to buffer 0.
  q.segmentation.enabled = false;
  q.segmentation.feature_enabled[1][0] = q.segmentation.feature_enabled[2][1] = q.segmentation.feature_enabled[3][2] = false;
  q.segmentation.feature_enabled[4][3] = false;
  q.segmentation.feature_data[1][0] = q.segmentation.feature_data[2][1] = q.segmentation.feature_data[3][2] = 0;
  CHECK(dec.prepare(q, refs.view(), &plan) == XeHpgStatus::Ok && plan.mv_current == 0 && !plan.collocated_zero);
  CHECK(vp9_picture_dwords(q) == 4 * 5 + 121 + 29 + 8 + 42 + 3);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
}

// Intra-only frames with reset_frame_context 0 / 1, 2 and 3, and error resilience.
void test_context_resets() {
  XeHpgVp9Decoder dec;
  Vp9FramePlan plan;
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok);
  CHECK(dec.prepare(keyframe(), kNoRefs, &plan) == XeHpgStatus::Ok && dec.complete(plan) == XeHpgStatus::Ok);
  uint8_t intra[kVp9ProbabilityBytes], inter[kVp9ProbabilityBytes];
  CHECK(vp9_default_probabilities(Vp9ProbabilityImage::Intra, ByteView(intra, kVp9ProbabilityBytes)));
  CHECK(vp9_default_probabilities(Vp9ProbabilityImage::Inter, ByteView(inter, kVp9ProbabilityBytes)));
  const uint32_t lo = kVp9ProbabilityInterOffset, n = kVp9ProbabilityInterBytes;

  Vp9PictureParams io = keyframe();
  io.key_frame = false;
  io.intra_only = true;
  io.show_frame = false;
  io.frame_context_idx = 3;
  // reset_frame_context 0: context 0 lends its inter region (saved) for the keyframe tables, and gets it back.
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i) engine_writes(i, static_cast<uint8_t>(0x70 + i));
  for (uint32_t i = 0; i < n; ++i) g_ctx[0][lo + i] = static_cast<uint8_t>(i);
  memset(g_seg, 0x44, sizeof(g_seg));
  CHECK(dec.prepare(io, kNoRefs, &plan) == XeHpgStatus::Ok);
  CHECK(plan.context == 0 && plan.intra && !plan.key_frame && plan.restore_inter && !plan.reset_inter && plan.last_frame_type == 0);
  CHECK(memcmp(g_ctx[0] + lo, intra + lo, n) == 0 && g_ctx[0][0] == 0x70 && g_ctx[0][kVp9ProbabilitySegmentOffset] == 0x70);
  CHECK(g_ctx[1][0] == 0x71 && g_ctx[3][lo] == 0x73);
  CHECK(all_zero(g_seg, kSegBytes));
  engine_writes(0, 0x99);   // adapted coefficients written back over the whole image
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  bool restored = true;
  for (uint32_t i = 0; i < n; ++i) restored = restored && g_ctx[0][lo + i] == static_cast<uint8_t>(i);
  CHECK(restored && g_ctx[0][0] == 0x99 && g_ctx[0][kVp9ProbabilitySegmentOffset] == 0x99);

  // reset_frame_context 2 naming context 1: context 1 gets the defaults; context 0 lends its region as above.
  io.reset_frame_context = 2;
  io.frame_context_idx = 1;
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i) engine_writes(i, static_cast<uint8_t>(0x80 + i));
  CHECK(dec.prepare(io, kNoRefs, &plan) == XeHpgStatus::Ok && plan.restore_inter && !plan.reset_inter);
  CHECK(equal_image(1, Vp9ProbabilityImage::Inter) && g_ctx[2][0] == 0x82 && g_ctx[3][0] == 0x83);
  CHECK(memcmp(g_ctx[0] + lo, intra + lo, n) == 0 && g_ctx[0][0] == 0x80);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok && g_ctx[0][lo] == 0x80 && g_ctx[0][lo + n - 1] == 0x80);

  // reset_frame_context 2 naming context 0: context 0 is the intra image, its inter region the defaults after the frame.
  io.frame_context_idx = 0;
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i) engine_writes(i, static_cast<uint8_t>(0x90 + i));
  CHECK(dec.prepare(io, kNoRefs, &plan) == XeHpgStatus::Ok && plan.reset_inter && !plan.restore_inter);
  CHECK(equal_image(0, Vp9ProbabilityImage::Intra) && g_ctx[1][0] == 0x91);
  engine_writes(0, 0x55);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok && memcmp(g_ctx[0] + lo, inter + lo, n) == 0 && g_ctx[0][0] == 0x55);

  // reset_frame_context 3: every context.
  io.reset_frame_context = 3;
  io.frame_context_idx = 2;
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i) engine_writes(i, 0xa0);
  CHECK(dec.prepare(io, kNoRefs, &plan) == XeHpgStatus::Ok && plan.reset_inter && plan.context == 0);
  CHECK(equal_image(0, Vp9ProbabilityImage::Intra));
  for (uint32_t i = 1; i < kVp9FrameContexts; ++i) CHECK(equal_image(i, Vp9ProbabilityImage::Inter));
  CHECK(dec.complete(plan) == XeHpgStatus::Ok && equal_image(0, Vp9ProbabilityImage::Inter));

  // An error-resilient inter frame: context 0 whatever the index, every context reset to the inter defaults, nothing to undo, the
  // segment map reset and no previous MVs.
  const Refs refs;
  Vp9PictureParams er = inter_frame();
  er.error_resilient = true;
  er.refresh_frame_context = false;
  er.frame_parallel = true;
  er.segmentation = Vp9Segmentation{};
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i) engine_writes(i, 0xb0);
  memset(g_seg, 0x44, sizeof(g_seg));
  CHECK(dec.prepare(er, refs.view(), &plan) == XeHpgStatus::Ok);
  CHECK(plan.context == 0 && !plan.intra && !plan.reset_inter && !plan.restore_inter && !plan.use_prev_mvs && plan.last_frame_type == 1);
  for (uint32_t i = 0; i < kVp9FrameContexts; ++i) CHECK(equal_image(i, Vp9ProbabilityImage::Inter));
  CHECK(all_zero(g_seg, kSegBytes));
  uint32_t pic[42];
  CHECK(encode_vp9_pic_state(er, refs.view(), plan, ArrayView<uint32_t>(pic, 42)) == XeHpgStatus::Ok);
  // Not adapting, error resilient, frame parallel, segment IDs streamed in; no refresh.
  CHECK((pic[2] & 2u) == 0 && (pic[2] & (1u << 15)) != 0 && (pic[2] & (1u << 16)) != 0 && (pic[2] & (1u << 31)) != 0 && (pic[2] & (1u << 14)) == 0);
  CHECK((pic[2] & (1u << 10)) == 0);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
}

// Segmentation probabilities: written as defaults the first time a context is used without a new map, then left alone.
void test_segment_probabilities() {
  XeHpgVp9Decoder dec;
  Vp9FramePlan plan;
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok);
  Vp9PictureParams k = keyframe();
  k.segmentation.enabled = true;   // a keyframe without a new map (the map is all segment 0)
  CHECK(dec.prepare(k, kNoRefs, &plan) == XeHpgStatus::Ok);
  for (uint32_t i = 0; i < kVp9ProbabilitySegmentBytes; ++i) CHECK(g_ctx[0][kVp9ProbabilitySegmentOffset + i] == 255);
  uint32_t pic[42];
  CHECK(encode_vp9_pic_state(k, kNoRefs, plan, ArrayView<uint32_t>(pic, 42)) == XeHpgStatus::Ok);
  CHECK((pic[2] & (1u << 26)) != 0 && (pic[2] & (1u << 27)) == 0 && (pic[2] & (1u << 31)) != 0 && (pic[2] & (1u << 30)) == 0);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  const Refs refs;
  Vp9PictureParams p = inter_frame();
  p.frame_context_idx = 1;
  p.segmentation.update_map = false;
  engine_writes(1, 0x12);
  CHECK(dec.prepare(p, refs.view(), &plan) == XeHpgStatus::Ok && g_ctx[1][kVp9ProbabilitySegmentOffset] == 255);   // first use of 1
  CHECK(g_ctx[1][kVp9ProbabilitySegmentOffset - 1] == 0x12);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  engine_writes(1, 0x13);
  CHECK(dec.prepare(p, refs.view(), &plan) == XeHpgStatus::Ok && g_ctx[1][kVp9ProbabilitySegmentOffset] == 0x13);   // already copied
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  // A new map on context 3 makes every other context's copy stale: context 1 gets the defaults again on its next use.
  p.frame_context_idx = 3;
  p.segmentation.update_map = true;
  p.segmentation.temporal_update = true;
  p.segmentation.pred_probs[0] = 7;
  CHECK(dec.prepare(p, refs.view(), &plan) == XeHpgStatus::Ok && g_ctx[3][kVp9ProbabilitySegmentOffset + 7] == 7);
  CHECK(encode_vp9_pic_state(p, refs.view(), plan, ArrayView<uint32_t>(pic, 42)) == XeHpgStatus::Ok);
  CHECK((pic[2] & (1u << 28)) != 0 && (pic[2] & (1u << 31)) != 0 && (pic[2] & (1u << 30)) != 0);   // temporal: streamed in and out
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  p.frame_context_idx = 1;
  p.segmentation.update_map = p.segmentation.temporal_update = false;
  engine_writes(1, 0x14);
  CHECK(dec.prepare(p, refs.view(), &plan) == XeHpgStatus::Ok && g_ctx[1][kVp9ProbabilitySegmentOffset] == 255);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
}

// A size change: no previous MVs, a fresh segment map; the scale factors follow the references.
void test_size_change() {
  XeHpgVp9Decoder dec;
  Vp9FramePlan plan;
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok);
  CHECK(dec.prepare(keyframe(), kNoRefs, &plan) == XeHpgStatus::Ok && dec.complete(plan) == XeHpgStatus::Ok);
  Vp9PictureParams p = inter_frame();
  p.width = 704;
  p.height = 576;
  p.segmentation = Vp9Segmentation{};
  Refs refs;   // last 352x288 is half the size: 2 * 352 >= 704
  memset(g_seg, 0x44, sizeof(g_seg));
  CHECK(dec.prepare(p, refs.view(), &plan) == XeHpgStatus::Ok && plan.size_changed && !plan.use_prev_mvs && all_zero(g_seg, kSegBytes));
  uint32_t pic[42];
  CHECK(encode_vp9_pic_state(p, refs.view(), plan, ArrayView<uint32_t>(pic, 42)) == XeHpgStatus::Ok);
  CHECK(pic[1] == (703u | (575u << 16)) && pic[4] == 0x20002000u && pic[5] == 0x10001000u && pic[6] == 0x40004000u);
  CHECK((pic[2] & (1u << 31)) != 0 && (pic[2] & (1u << 10)) == 0);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  // A frame of 701x575 (not a multiple of 8): the sizes round up to 8 in the command.
  p.width = 701;
  p.height = 575;
  CHECK(dec.prepare(p, refs.view(), &plan) == XeHpgStatus::Ok && plan.size_changed);
  CHECK(encode_vp9_pic_state(p, refs.view(), plan, ArrayView<uint32_t>(pic, 42)) == XeHpgStatus::Ok && pic[1] == (703u | (575u << 16)));
  CHECK(pic[4] == (((288u << 14) / 575u) | (((352u << 14) / 701u) << 16)));
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
}

// 4:4:4 12-bit (profile 3): Y416 surfaces, the chroma and depth fields, alpha 0xfff0, the larger buffers.
void test_444_12bit() {
  const XeHpgIdentity id = dg2();
  XeHpgVp9Decoder dec;
  Vp9FramePlan plan;
  Vp9PictureParams k = keyframe();
  k.profile = 3;
  k.bit_depth = 12;
  k.subsampling_x = k.subsampling_y = false;
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok);
  CHECK(dec.prepare(k, kNoRefs, &plan) == XeHpgStatus::Ok);   // buffers of 4:2:0 8-bit at 704x576 are large enough for 352x288 here
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  Vp9DecoderBuffers small = buffers();
  small.deblocking_line.bytes = 11 * 18 * 64;   // the 4:2:0 8-bit line size of 704 wide
  CHECK(dec.init(small) == XeHpgStatus::Ok);
  Vp9PictureParams big = k;
  big.width = 704;
  big.height = 576;
  CHECK(dec.prepare(big, kNoRefs, &plan) == XeHpgStatus::BadArgument);   // 4:4:4 12-bit needs 54 lines per superblock
  CHECK(dec.init(buffers(12, ChromaFormat::Yuv444)) == XeHpgStatus::Ok);
  Vp9DecodeTarget t = target();
  t.output.uv_row = 0;
  t.output.pitch = 352 * 8;
  CHECK(dec.prepare(k, kNoRefs, &plan) == XeHpgStatus::Ok);
  static uint32_t space[kSpace];
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  Vp9DecodeTarget bad = t;
  bad.output.pitch = 352 * 4;   // Y416 takes 8 bytes a pixel
  CHECK(dec.emit(f, w, k, kNoRefs, bad, plan) == XeHpgStatus::BadArgument && w.count() == start);
  bad = t;
  bad.output.uv_row = 288;      // one plane
  CHECK(dec.emit(f, w, k, kNoRefs, bad, plan) == XeHpgStatus::BadArgument && w.count() == start);
  CHECK(dec.emit(f, w, k, kNoRefs, t, plan) == XeHpgStatus::Ok);
  const uint32_t* d = space + start + 12;
  CHECK(d[1] == 352u * 8 - 1 && d[2] == (12u << 27) && d[3] == 0xfff0u);
  const uint32_t* pic = d + 5 + 121 + 29 + 8;
  CHECK(pic[0] == 0x73b00028u && pic[3] == ((2u << 22) | (4u << 24) | (3u << 28)));
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
}

void test_refusals() {
  const XeHpgIdentity id = dg2();
  XeHpgVp9Decoder dec;
  Vp9FramePlan plan;
  // Buffers against the rules: nothing is written.
  struct BufferCase {
    void (*change)(Vp9DecoderBuffers&);
  };
  const BufferCase cases[] = {
      {[](Vp9DecoderBuffers& b) { b.max_width = 0; }},
      {[](Vp9DecoderBuffers& b) { b.max_height = 16385; }},
      {[](Vp9DecoderBuffers& b) { b.max_bit_depth = 9; }},
      {[](Vp9DecoderBuffers& b) { b.chroma = ChromaFormat::Yuv422; }},
      {[](Vp9DecoderBuffers& b) { b.mocs = 128; }},
      {[](Vp9DecoderBuffers& b) { b.probability[2].bytes = 2047; }},
      {[](Vp9DecoderBuffers& b) { b.probability[1].address += 32; }},
      {[](Vp9DecoderBuffers& b) { b.probability_cpu[3] = ByteView(g_ctx[3], 2047); }},
      {[](Vp9DecoderBuffers& b) { b.probability[1].address = b.probability[0].address; }},   // overlapping contexts
      {[](Vp9DecoderBuffers& b) { b.mv[1].address = b.mv[0].address + 0x8000; }},
      {[](Vp9DecoderBuffers& b) { b.segment_id.bytes = kSegBytes - 64; b.segment_id_cpu = ByteView(g_seg, kSegBytes - 64); }},
      {[](Vp9DecoderBuffers& b) { b.segment_id_cpu = ByteView(g_seg, kSegBytes - 1); }},
      {[](Vp9DecoderBuffers& b) { b.mv_zero_cpu = ByteView(); }},
      {[](Vp9DecoderBuffers& b) { b.hvd_tile.bytes = 11 * 64 - 1; }},
      {[](Vp9DecoderBuffers& b) { b.metadata_tile_column.address = 0; }},
      {[](Vp9DecoderBuffers& b) { b.deblocking_line.address = 1ull << 48; }},
  };
  for (const BufferCase& c : cases) {
    Vp9DecoderBuffers b = buffers();
    c.change(b);
    memset(g_ctx, 0xcc, sizeof(g_ctx));
    CHECK(dec.init(b) == XeHpgStatus::BadArgument && !dec.ready() && g_ctx[0][0] == 0xcc && g_ctx[3][2047] == 0xcc);
  }

  CHECK(dec.init(buffers()) == XeHpgStatus::Ok);
  CHECK(dec.prepare(keyframe(), kNoRefs, &plan) == XeHpgStatus::Ok && dec.complete(plan) == XeHpgStatus::Ok);
  // prepare refusals change nothing.
  const Refs good;
  struct PrepareCase {
    void (*change)(Vp9PictureParams&, Refs&);
    XeHpgStatus want;
  };
  const PrepareCase prep[] = {
      {[](Vp9PictureParams& p, Refs&) { p.width = 705; }, XeHpgStatus::BadArgument},   // over the buffers' size
      {[](Vp9PictureParams& p, Refs&) { p.loop_filter.level = 64; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams&, Refs& r) { r.r[2].width = 705; r.r[2].surface.pitch = 705; }, XeHpgStatus::BadArgument},   // 2 * 352 < 705
      {[](Vp9PictureParams&, Refs& r) { r.r[0].width = 21; r.r[0].surface.pitch = 64; }, XeHpgStatus::BadArgument},     // 352 > 16 * 21
      {[](Vp9PictureParams&, Refs& r) { r.r[0].height = 0; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams&, Refs& r) { r.r[0].surface.address = 0x40'0020; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams&, Refs& r) { r.r[1].surface.pitch = 175; }, XeHpgStatus::BadArgument},
      {[](Vp9PictureParams&, Refs& r) { r.r[1].surface.uv_row = 140; }, XeHpgStatus::BadArgument},   // below the height
      {[](Vp9PictureParams&, Refs& r) { r.r[1].surface.uv_row = 148; }, XeHpgStatus::BadArgument},   // not a multiple of 8
  };
  for (const PrepareCase& c : prep) {
    Vp9PictureParams p = inter_frame();
    Refs refs = good;
    c.change(p, refs);
    memset(g_ctx, 0xcd, sizeof(g_ctx));
    memset(g_seg, 0xcd, sizeof(g_seg));
    CHECK(dec.prepare(p, refs.view(), &plan) == c.want);
    CHECK(!dec.prepared() && g_ctx[2][kVp9ProbabilitySegmentOffset] == 0xcd && g_ctx[0][0] == 0xcd && g_seg[0] == 0xcd);
  }
  Vp9PictureParams key = keyframe();
  CHECK(dec.prepare(key, good.view(), &plan) == XeHpgStatus::BadArgument);   // references with an intra frame

  // emit refusals (nothing written) and a writer one dword short.
  const Vp9PictureParams p = inter_frame();
  CHECK(dec.prepare(p, good.view(), &plan) == XeHpgStatus::Ok);
  static uint32_t space[kSpace];
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint64_t begun = w.count();
  Vp9DecodeTarget t = target();
  struct EmitCase {
    void (*change)(Vp9DecodeTarget&, Refs&, Vp9PictureParams&);
    XeHpgStatus want;
  };
  const EmitCase emits[] = {
      {[](Vp9DecodeTarget& t, Refs&, Vp9PictureParams&) { t.output.address = 0; }, XeHpgStatus::BadArgument},
      {[](Vp9DecodeTarget& t, Refs&, Vp9PictureParams&) { t.output.pitch = 351; }, XeHpgStatus::BadArgument},
      {[](Vp9DecodeTarget& t, Refs&, Vp9PictureParams&) { t.output.uv_row = 0; }, XeHpgStatus::BadArgument},
      {[](Vp9DecodeTarget& t, Refs& r, Vp9PictureParams&) { t.output.address = r.r[1].surface.address; }, XeHpgStatus::BadArgument},
      {[](Vp9DecodeTarget&, Refs& r, Vp9PictureParams&) { r.r[2].surface.tiled = false; }, XeHpgStatus::BadArgument},
      {[](Vp9DecodeTarget& t, Refs&, Vp9PictureParams&) { t.bitstream.bytes = 120; }, XeHpgStatus::BadArgument},   // headers only
      {[](Vp9DecodeTarget& t, Refs&, Vp9PictureParams&) { t.bitstream.address = 0; }, XeHpgStatus::BadArgument},
      {[](Vp9DecodeTarget& t, Refs&, Vp9PictureParams&) { t.bitstream.address = (1ull << 48) - 16; }, XeHpgStatus::BadArgument},
      {[](Vp9DecodeTarget& t, Refs&, Vp9PictureParams&) { t.bitstream.bytes = 1u << 29; }, XeHpgStatus::BadArgument},
      {[](Vp9DecodeTarget&, Refs&, Vp9PictureParams& q) { q.width = 344; }, XeHpgStatus::BadArgument},   // not the prepared picture
      {[](Vp9DecodeTarget&, Refs&, Vp9PictureParams& q) { q.loop_filter.sharpness = 9; }, XeHpgStatus::BadArgument},
  };
  for (const EmitCase& c : emits) {
    Vp9DecodeTarget tt = t;
    Refs refs = good;
    Vp9PictureParams q = p;
    c.change(tt, refs, q);
    CHECK(dec.emit(f, w, q, refs.view(), tt, plan) == c.want && w.count() == begun);
  }
  Vp9FramePlan wrong = plan;
  wrong.context = 1;
  CHECK(dec.emit(f, w, p, good.view(), t, wrong) == XeHpgStatus::NotReady && w.count() == begun);
  const uint32_t need = video_pipe_mode_dwords(VideoCodec::Vp9) + vp9_picture_dwords(p);
  static uint32_t tight[kSpace];
  IntelMemCommandWriter s(ArrayView<uint32_t>(tight, need - 1 + kVideoBeginMaxDwords));
  XeHpgVideoFrame g(id, s, setup());
  CHECK(g.begin() == XeHpgStatus::Ok);
  const uint64_t at = s.count();
  IntelMemCommandWriter s2(ArrayView<uint32_t>(tight, at + need - 1));
  XeHpgVideoFrame g2(id, s2, setup());
  CHECK(g2.begin() == XeHpgStatus::Ok && s2.count() == at);
  CHECK(dec.emit(g2, s2, p, good.view(), t, plan) == XeHpgStatus::NoSpace && s2.count() == at);
  IntelMemCommandWriter s3(ArrayView<uint32_t>(tight, at + need));
  XeHpgVideoFrame g3(id, s3, setup());
  CHECK(g3.begin() == XeHpgStatus::Ok && dec.emit(g3, s3, p, good.view(), t, plan) == XeHpgStatus::Ok && s3.count() == at + need);
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  // Single encoders with the wrong length.
  uint32_t small[4];
  CHECK(encode_vp9_pipe_mode_select(ArrayView<uint32_t>(small, 4)) == XeHpgStatus::BadArgument);
  CHECK(encode_vp9_segment_state(p, 0, ArrayView<uint32_t>(small, 4)) == XeHpgStatus::BadArgument);
  CHECK(encode_vp9_pic_state(p, good.view(), plan, ArrayView<uint32_t>(small, 4)) == XeHpgStatus::BadArgument);
}

// Random pictures: an accepted one writes exactly vp9_picture_dwords; a refused one writes nothing and leaves the decoder unprepared.
void test_random() {
  const XeHpgIdentity id = dg2();
  XeHpgVp9Decoder dec;
  CHECK(dec.init(buffers(12, ChromaFormat::Yuv444)) == XeHpgStatus::Ok);
  Vp9FramePlan plan;
  CHECK(dec.prepare(keyframe(), kNoRefs, &plan) == XeHpgStatus::Ok && dec.complete(plan) == XeHpgStatus::Ok);
  srand(9);
  static uint32_t space[kSpace];
  uint32_t accepted = 0, refused = 0;
  for (uint32_t n = 0; n < 3000; ++n) {
    Vp9PictureParams p;
    p.profile = static_cast<uint8_t>(rand() % 4);
    p.bit_depth = p.profile < 2 ? 8 : (rand() % 2 ? 10 : 12);
    const bool s444 = (p.profile & 1) != 0;
    p.subsampling_x = p.subsampling_y = !s444;
    if (rand() % 40 == 0) p.subsampling_y = !p.subsampling_y;
    p.width = static_cast<uint16_t>(8 + rand() % 690);
    p.height = static_cast<uint16_t>(8 + rand() % 570);
    p.key_frame = rand() % 4 == 0;
    p.show_frame = rand() % 3 != 0;
    p.intra_only = !p.key_frame && !p.show_frame && rand() % 3 == 0;
    p.error_resilient = rand() % 6 == 0;
    p.refresh_frame_context = !p.error_resilient && rand() % 2;
    p.frame_parallel = p.error_resilient || rand() % 2;
    p.reset_frame_context = static_cast<uint8_t>(rand() % 4);
    p.frame_context_idx = static_cast<uint8_t>(rand() % 4);
    p.interp_filter = static_cast<uint8_t>(rand() % 5);
    p.sign_bias = static_cast<uint8_t>(rand() % 8);
    p.use_prev_frame_mvs = rand() % 2;
    p.loop_filter.level = static_cast<uint8_t>(rand() % 66);
    p.loop_filter.delta_enabled = rand() % 2;
    p.base_q_idx = static_cast<uint8_t>(rand() % 256);
    p.delta_q_uv_ac = static_cast<int8_t>(rand() % 33 - 16);
    p.segmentation.enabled = rand() % 2;
    p.segmentation.update_map = p.segmentation.enabled && rand() % 2;
    p.segmentation.temporal_update = p.segmentation.update_map && !p.key_frame && !p.intra_only && rand() % 2;
    for (uint32_t i = 0; i < 8 && p.segmentation.enabled; ++i) {
      if (rand() % 3 == 0) {
        p.segmentation.feature_enabled[i][0] = true;
        p.segmentation.feature_data[i][0] = static_cast<int16_t>(rand() % 513 - 256);
      }
      if (rand() % 3 == 0) {
        p.segmentation.feature_enabled[i][2] = true;
        p.segmentation.feature_data[i][2] = static_cast<int16_t>(rand() % 4);
      }
    }
    uint32_t lo = 0, hi = 0;
    vp9_tile_column_limits(p.width, &lo, &hi);
    p.tile_cols_log2 = static_cast<uint8_t>(lo + rand() % 2);
    p.tile_rows_log2 = static_cast<uint8_t>(rand() % 3);
    p.uncompressed_header_bytes = static_cast<uint32_t>(1 + rand() % 100);
    p.compressed_header_bytes = static_cast<uint32_t>(1 + rand() % 500);
    Refs refs;
    for (Vp9Reference& r : refs.r) {
      r.width = static_cast<uint16_t>(p.width / 2 + rand() % (p.width + p.width / 2 + 1));
      r.height = static_cast<uint16_t>(p.height / 2 + rand() % (p.height + p.height / 2 + 1));
      r.surface.pitch = 8u * 704u;
      r.surface.uv_row = s444 ? 0u : 1152u;
    }
    const bool intra = p.key_frame || p.intra_only;
    const ArrayView<const Vp9Reference> rv = intra ? kNoRefs : refs.view();
    Vp9DecodeTarget t = target();
    t.output.pitch = 8u * 704u;
    t.output.uv_row = s444 ? 0u : 1152u;
    t.bitstream.bytes = p.uncompressed_header_bytes + p.compressed_header_bytes + 1u + static_cast<uint32_t>(rand() % 1000);
    const XeHpgStatus st = dec.prepare(p, rv, &plan);
    if (st != XeHpgStatus::Ok) {
      ++refused;
      CHECK(!dec.prepared());
      continue;
    }
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
    XeHpgVideoFrame f(id, w, setup());
    CHECK(f.begin() == XeHpgStatus::Ok);
    const uint64_t begun = w.count();
    const XeHpgStatus e = dec.emit(f, w, p, rv, t, plan);
    CHECK(e == XeHpgStatus::Ok);
    if (e == XeHpgStatus::Ok) {
      CHECK(w.count() - begun == video_pipe_mode_dwords(VideoCodec::Vp9) + vp9_picture_dwords(p));
      ++accepted;
    } else {
      CHECK(w.count() == begun);
    }
    CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  }
  CHECK(accepted > 500 && refused > 100);
}

}  // namespace

int main() {
  test_images();
  test_tile_limits();
  test_segment_values();
  test_check_picture();
  test_keyframe();
  test_inter_frames();
  test_context_resets();
  test_segment_probabilities();
  test_size_change();
  test_444_12bit();
  test_refusals();
  test_random();
  if (g_failed != 0) {
    printf("IntelXeHpgVideoVp9Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgVideoVp9Test: all passed\n");
  return 0;
}
