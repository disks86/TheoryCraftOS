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

// Host test of AV1 decode on the AVP (IntelXeHpgVideoAv1.cpp, XeHPG.VideoProgramming.md section 6): every dword of a two-tile key
// frame and the picture state of an inter frame worked out by hand from XeHPG.CommandsVideo.md and the AV1 specification (the CDF
// set for base_q_idx, the segment map streamed out and back in, the sign bias, the reference side, the motion-field projection mask,
// a rotate-zoom global motion, the reference scale factors), superres steps by hand, the reference slots after each frame and after
// show_existing_frame, every refusal with nothing written and nothing changed, writers one dword short, and random headers whose
// accepted ones write exactly av1_frame_dwords.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAv1.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMfxWait = 0x68000100u;
constexpr uint32_t kSpace = 8192;
constexpr uint32_t kAttr = 3u;                     // MOCS 3
constexpr uint32_t kAttrTiled = 3u | (3u << 13);   // MOCS 3, TRMODE_TILEF
constexpr uint32_t kTileDwordsKey = 12 + 5 + 212 + 9 + 76 + 15 + 4 + 15 + 7 + 3;

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

uint64_t internal_address(uint32_t i) { return 0x100'0000ull + uint64_t{i} * 0x10'0000ull; }
uint64_t cdf_default(uint32_t i) { return 0x8000'0000ull + uint64_t{i} * 0x1'0000ull; }

Av1DecoderBuffers buffers() {
  Av1DecoderBuffers b;
  b.max_width = 640;
  b.max_height = 360;
  b.max_bit_depth = 10;
  b.max_tile_columns = 2;
  b.max_tiles = 4;
  for (uint32_t i = 2; i <= 34; ++i) b.internal[i] = VideoBuffer{internal_address(i), 0x10'0000};
  for (uint32_t i = 0; i < kAv1DefaultCdfSets; ++i) b.default_cdf[i] = VideoBuffer{cdf_default(i), kAv1CdfBytes};
  b.mocs = 3;
  return b;
}

Av1SequenceParams sequence() {
  Av1SequenceParams s;
  s.enable_order_hint = true;
  s.order_hint_bits = 7;
  s.enable_cdef = true;
  s.enable_restoration = true;
  s.enable_superres = true;
  return s;
}

void identity_motion(Av1FrameParams& f) {
  for (uint32_t r = 0; r < kAv1Slots; ++r) {
    f.global_motion.type[r] = Av1GlobalMotion::Identity;
    for (uint32_t i = 0; i < 6; ++i) f.global_motion.params[r][i] = i % 3 == 2 ? (1 << 16) : 0;
  }
}

// 640x360 (10 x 6 superblocks), two tile columns of 5, q 100, loop filter {10, 12, 4, 6} sharpness 1, CDEF with two strengths,
// Wiener on Y and self-guided on V at 128-pixel units with halved chroma units, TX_MODE_SELECT.
Av1FrameParams keyframe() {
  Av1FrameParams f;
  f.frame_type = Av1FrameType::Key;
  f.error_resilient_mode = true;
  f.width = 640;
  f.height = 360;
  f.refresh_frame_flags = 0xff;
  f.quantization.base_q_idx = 100;
  f.loop_filter.level[0] = 10;
  f.loop_filter.level[1] = 12;
  f.loop_filter.level[2] = 4;
  f.loop_filter.level[3] = 6;
  f.loop_filter.sharpness = 1;
  f.loop_filter.delta_enabled = true;
  f.cdef.bits = 1;
  f.cdef.damping_minus_3 = 2;
  f.cdef.y_pri[0] = 3;
  f.cdef.y_sec[0] = 1;
  f.cdef.y_pri[1] = 9;
  f.cdef.y_sec[1] = 3;
  f.cdef.uv_pri[0] = 2;
  f.cdef.uv_sec[1] = 2;
  f.restoration.type[0] = Av1Restoration::Wiener;
  f.restoration.type[2] = Av1Restoration::Sgrproj;
  f.restoration.unit_shift = 1;
  f.restoration.uv_shift = 1;
  f.tx_mode = 2;
  identity_motion(f);
  f.tiles.columns = 2;
  f.tiles.rows = 1;
  f.tiles.col_start_sb[1] = 5;
  f.tiles.col_start_sb[2] = 10;
  f.tiles.row_start_sb[1] = 6;
  f.tiles.context_update_tile_id = 1;
  return f;
}

// The first inter frame: order hint 4, every reference the key frame, a coded segment map (segment 1 q -20, 2 Y vertical loop
// filter +5, 3 reference LAST, 4 skip), one tile.
Av1FrameParams inter1() {
  Av1FrameParams f = keyframe();
  f.frame_type = Av1FrameType::Inter;
  f.error_resilient_mode = false;
  f.order_hint = 4;
  f.primary_ref_frame = 0;
  f.refresh_frame_flags = 0x02;
  for (uint32_t i = 0; i < kAv1References; ++i) f.ref_frame_idx[i] = static_cast<uint8_t>(i);
  f.use_ref_frame_mvs = true;
  f.quantization.base_q_idx = 60;
  Av1Segmentation& s = f.segmentation;
  s.enabled = true;
  s.update_map = true;
  s.feature_enabled[1][0] = true;
  s.feature_data[1][0] = -20;
  s.feature_enabled[2][1] = true;
  s.feature_data[2][1] = 5;
  s.feature_enabled[3][5] = true;
  s.feature_data[3][5] = 1;
  s.feature_enabled[4][6] = true;
  f.tiles.columns = 1;
  f.tiles.col_start_sb[1] = 10;
  f.tiles.context_update_tile_id = 0;
  return f;
}

// The second inter frame: order hint 2 between them; LAST to GOLDEN the key frame (slot 0), BWDREF to ALTREF the first inter frame
// (slot 1); primary reference BWDREF; the segment map kept (read back); compound references with skip mode LAST + BWDREF;
// a rotate-zoom on ALTREF whose warp the parser found invalid; luma DC delta -3; no restoration.
Av1FrameParams inter2() {
  Av1FrameParams f = inter1();
  f.order_hint = 2;
  f.primary_ref_frame = 4;
  f.refresh_frame_flags = 0x04;
  const uint8_t idx[kAv1References] = {0, 0, 0, 0, 1, 1, 1};
  for (uint32_t i = 0; i < kAv1References; ++i) f.ref_frame_idx[i] = idx[i];
  f.segmentation.update_map = false;
  f.allow_high_precision_mv = true;
  f.interpolation_filter = 4;
  f.is_motion_mode_switchable = true;
  f.reference_select = true;
  f.skip_mode_present = true;
  f.skip_mode_frame[0] = 1;
  f.skip_mode_frame[1] = 5;
  f.quantization.delta_q_y_dc = -3;
  f.restoration = Av1LoopRestoration{};
  f.global_motion.type[7] = Av1GlobalMotion::RotZoom;
  const int32_t p[6] = {3 << 10, -2048, 65536 + 200, -60, 60, 65536 + 200};
  for (uint32_t i = 0; i < 6; ++i) f.global_motion.params[7][i] = p[i];
  f.global_motion.invalid[7] = true;
  return f;
}

Av1DecodeTarget target(uint32_t n) {
  Av1DecodeTarget t;
  t.output = Av1Surface{0x10'0000ull + n * 0x10'0000ull, 640, 360, true};
  t.mv = VideoBuffer{0x2000'0000ull + n * 0x10'0000ull, 0x1'0000};
  t.cdf = VideoBuffer{0x3000'0000ull + n * 0x10'0000ull, 0x4000};
  t.segment_map = VideoBuffer{0x4000'0000ull + n * 0x10'0000ull, 0x1'0000};
  t.bitstream = VideoBuffer{0x7000'0010, 600};
  return t;
}

const Av1Tile kKeyTiles[2] = {Av1Tile{10, 300, 0}, Av1Tile{310, 200, 0}};
const Av1Tile kOneTile[1] = {Av1Tile{0, 500, 0}};

VideoFrameSetup setup() {
  VideoFrameSetup s;
  s.codec = VideoCodec::Av1;
  s.status_slot = 0x1'0000'0000ull;
  return s;
}

struct Rig {
  XeHpgIdentity id = dg2();
  uint32_t space[kSpace] = {};
  IntelMemCommandWriter w;
  XeHpgVideoFrame frame;
  explicit Rig(uint32_t capacity = kSpace) : w(ArrayView<uint32_t>(space, capacity)), frame(id, w, setup()) {}
  bool begin() { return frame.begin() == XeHpgStatus::Ok; }
};

// The dwords of a key-frame tile's picture state after the pipe-mode select (the surface and AVP_PIPE_BUF_ADDR_STATE).
void check_key_buffers(const uint32_t* d) {
  CHECK(d[0] == 0x71810003u && d[1] == 639u && d[2] == (360u | (4u << 27)) && d[3] == 0 && d[4] == 0);   // ID 0, PLANAR_420_8
  d += 5;
  CHECK(d[0] == 0x718200d2u);
  for (uint32_t i = 1; i <= 17; ++i) CHECK(d[i] == 0);                 // no references in a key frame
  CHECK(d[18] == 0x10'0000u && d[19] == 0 && d[20] == kAttrTiled);
  for (uint32_t i = 21; i <= 26; ++i) CHECK(d[i] == 0);                // no intra-BC output
  CHECK(d[27] == cdf_default(2) && d[28] == 0 && d[29] == kAttr);    // q 100: the third default set
  CHECK(d[30] == 0x3000'0000u && d[31] == 0 && d[32] == kAttr);       // the adapted CDFs
  for (uint32_t i = 33; i <= 55; ++i) CHECK(d[i] == 0);                // no segment maps, no collocated MVs
  CHECK(d[56] == 0x2000'0000u && d[57] == 0 && d[58] == kAttr);
  CHECK(d[59] == 0 && d[60] == 0 && d[61] == 0);
  // The internal buffers in their fields (6.1's deblocker tile-line V before U) and the unused encoder fields.
  const uint32_t at[33] = {62, 65, 68, 71, 74, 77, 80, 83, 86, 89, 92, 95, 98, 101, 107, 104, 110, 113, 116, 119, 128, 137, 140, 143, 146,
                           149, 152, 155, 158, 161, 164, 176, 179};
  bool used[212] = {};
  for (uint32_t i = 0; i < 33; ++i) {
    const uint64_t a = internal_address(i + 2);
    CHECK(d[at[i]] == static_cast<uint32_t>(a) && d[at[i] + 1] == static_cast<uint32_t>(a >> 32) && d[at[i] + 2] == kAttr);
    used[at[i]] = used[at[i] + 1] = used[at[i] + 2] = true;
  }
  for (uint32_t i = 62; i < 212; ++i)
    if (!used[i]) CHECK(d[i] == 0);
}

void check_tile(const uint32_t* d, const uint32_t* first) {
  // The picture state of every tile is the same commands again: VD_CONTROL_STATE initialization and the pipe-mode select included.
  for (uint32_t i = 0; i < 12 + 5 + 212 + 9 + 76 + 15 + 4; ++i) CHECK(d[i] == first[i]);
}

// --- Single values.

void test_helpers() {
  CHECK(av1_default_cdf_set(0) == 0 && av1_default_cdf_set(20) == 0 && av1_default_cdf_set(21) == 1 && av1_default_cdf_set(60) == 1);
  CHECK(av1_default_cdf_set(61) == 2 && av1_default_cdf_set(120) == 2 && av1_default_cdf_set(121) == 3 && av1_default_cdf_set(255) == 3);
  Av1SequenceParams s = sequence();
  // 7-bit order hints: 2 - 4 = -2; 100 - 2 = 98 wraps to -30; 2 - 100 to 30.
  CHECK(av1_relative_dist(s, 2, 4) == -2 && av1_relative_dist(s, 100, 2) == -30 && av1_relative_dist(s, 2, 100) == 30);
  CHECK(av1_relative_dist(s, 64, 0) == -64 && av1_relative_dist(s, 63, 0) == 63);
  s.enable_order_hint = false;
  s.order_hint_bits = 0;
  CHECK(av1_relative_dist(s, 2, 100) == 0);

  Av1FrameParams f = keyframe();
  CHECK(av1_frame_width(f) == 640);
  f.use_superres = true;
  f.coded_denom = 7;                       // denominator 16: 640 * 8 / 16
  CHECK(av1_frame_width(f) == 320);
  f.coded_denom = 2;                       // 11: (5120 + 5) / 11 = 465
  CHECK(av1_frame_width(f) == 465);
}

void test_superres() {
  const Av1SequenceParams s = sequence();
  Av1FrameParams f = keyframe();
  Av1SuperresStep st;
  CHECK(av1_superres_step(s, f, false, 0, &st) == XeHpgStatus::Ok && st.step == 0 && st.x0 == 0);   // no superres
  CHECK(av1_superres_step(s, f, false, 2, &st) == XeHpgStatus::BadArgument);
  // Denominator 11: 465 of 640 luma pixels (8 superblocks: columns {0, 4, 8}), chroma 233 of 320.
  // Luma: step (465 << 14 + 320) / 640 = 11904, error 0, x0 (-(175 << 13) + 320) / 640 + 128 = -2111 -> 14273. The second column
  // starts at 256 downscaled pixels, 352 upscaled: x0 += 352 * 11904 - (256 << 14) = -4096 -> 10177.
  // Chroma: step 11930, error 320 * 11930 - (233 << 14) = 128, x0 (-(87 << 13) + 160) / 320 + 128 - 64 = -2162 -> 14222; then 128 and
  // 176 pixels: x0 += 176 * 11930 - (128 << 14) = 2528 -> 16750.
  f.use_superres = true;
  f.coded_denom = 2;
  f.tiles.col_start_sb[1] = 4;
  f.tiles.col_start_sb[2] = 8;
  CHECK(av1_check_frame(s, f) == XeHpgStatus::Ok);
  CHECK(av1_superres_step(s, f, false, 0, &st) == XeHpgStatus::Ok && st.step == 11904 && st.x0 == 14273);
  CHECK(av1_superres_step(s, f, false, 1, &st) == XeHpgStatus::Ok && st.step == 11904 && st.x0 == 10177);
  CHECK(av1_superres_step(s, f, true, 0, &st) == XeHpgStatus::Ok && st.step == 11930 && st.x0 == 14222);
  CHECK(av1_superres_step(s, f, true, 1, &st) == XeHpgStatus::Ok && st.step == 11930 && st.x0 == 16750);
  // The filter state of the second column: upscaled width 639, denominator 11, the steps above.
  uint32_t lf[15];
  CHECK(encode_av1_inloop_filter_state(s, f, 1, ArrayView<uint32_t>(lf, 15)) == XeHpgStatus::Ok);
  CHECK(lf[9] == (639u | (11u << 16)) && lf[11] == 11904 && lf[12] == 10177 && lf[13] == 11930 && lf[14] == 16750);
  CHECK(encode_av1_inloop_filter_state(s, f, 1, ArrayView<uint32_t>(lf, 14)) == XeHpgStatus::BadArgument);
}

void test_segment_state() {
  Av1FrameParams f = inter2();
  uint32_t d[4];
  const ArrayView<uint32_t> v(d, 4);
  const uint32_t qm_none = (15u << 20) | (15u << 24) | (15u << 28);
  CHECK(encode_av1_segment_state(f, 0, v) == XeHpgStatus::Ok && d[0] == 0x71b20002u && d[1] == 0 && d[2] == qm_none && d[3] == 0);
  // Segment 1: ALT_Q -20 as 9 bits (0x1ec) at 8.
  CHECK(encode_av1_segment_state(f, 1, v) == XeHpgStatus::Ok && d[1] == 1 && d[2] == (1u | (0x1ecu << 8) | qm_none) && d[3] == 0);
  CHECK(encode_av1_segment_state(f, 2, v) == XeHpgStatus::Ok && d[1] == 2 && d[2] == (2u | qm_none) && d[3] == 5);
  CHECK(encode_av1_segment_state(f, 3, v) == XeHpgStatus::Ok && d[2] == ((1u << 5) | qm_none) && d[3] == (1u << 28));
  CHECK(encode_av1_segment_state(f, 4, v) == XeHpgStatus::Ok && d[2] == ((1u << 6) | qm_none) && d[3] == 0);
  CHECK(encode_av1_segment_state(f, 8, v) == XeHpgStatus::BadArgument);
  // Negative loop filter deltas in 7 bits; quantizer matrices; a lossless segment (q 60 - 60 = 0, no DC/AC deltas) has none.
  f.quantization.delta_q_y_dc = 0;
  f.segmentation.feature_enabled[2][4] = true;
  f.segmentation.feature_data[2][4] = -2;
  f.segmentation.feature_data[1][0] = -60;
  f.quantization.using_qmatrix = true;
  f.quantization.qm_y = 5;
  f.quantization.qm_u = 6;
  f.quantization.qm_v = 7;
  CHECK(encode_av1_segment_state(f, 2, v) == XeHpgStatus::Ok && d[1] == 2 && d[3] == (5u | (0x7eu << 21)));
  CHECK(d[2] == ((2u | 16u) | (5u << 20) | (6u << 24) | (7u << 28)));
  CHECK(encode_av1_segment_state(f, 1, v) == XeHpgStatus::Ok && d[2] == (1u | (0x1c4u << 8) | (1u << 19) | qm_none));
  // Without segmentation: segment 0 alone, no features.
  Av1FrameParams k = keyframe();
  CHECK(encode_av1_segment_state(k, 0, v) == XeHpgStatus::Ok && d[1] == 0 && d[2] == qm_none);
  CHECK(encode_av1_segment_state(k, 1, v) == XeHpgStatus::BadArgument);
  CHECK(encode_av1_segment_state(k, 0, ArrayView<uint32_t>(d, 3)) == XeHpgStatus::BadArgument);
  uint32_t m[7];
  CHECK(encode_av1_pipe_mode_select(ArrayView<uint32_t>(m, 7)) == XeHpgStatus::Ok && m[0] == 0x71800005u && m[1] == (2u << 5));
  for (uint32_t i = 2; i < 7; ++i) CHECK(m[i] == 0);
  CHECK(encode_av1_pipe_mode_select(ArrayView<uint32_t>(m, 6)) == XeHpgStatus::BadArgument);
}

void test_tile_coding() {
  // Three columns by two rows in two tile groups (tiles 0-3 and 4-5).
  Av1FrameParams f = keyframe();
  f.width = 640;
  f.tiles.columns = 3;
  f.tiles.rows = 2;
  f.tiles.col_start_sb[1] = 3;
  f.tiles.col_start_sb[2] = 7;
  f.tiles.col_start_sb[3] = 10;
  f.tiles.row_start_sb[1] = 2;
  f.tiles.row_start_sb[2] = 6;
  f.tiles.context_update_tile_id = 4;
  f.disable_cdf_update = true;
  CHECK(av1_check_frame(sequence(), f) == XeHpgStatus::Ok);
  const Av1Tile tiles[6] = {{0, 1, 0}, {1, 1, 0}, {2, 1, 0}, {3, 1, 0}, {4, 1, 1}, {5, 1, 1}};
  const ArrayView<const Av1Tile> tv(tiles, 6);
  uint32_t d[7];
  const ArrayView<uint32_t> v(d, 7);
  const uint32_t layout = 1u | (2u << 12) | (1u << 22);   // one pipe, 3 columns, 2 rows
  CHECK(encode_av1_tile_coding(f, tv, 0, v) == XeHpgStatus::Ok && d[0] == 0x71950005u && d[1] == 0 && d[2] == 0 && d[3] == (2u | (1u << 16)));
  CHECK(d[4] == ((1u << 27) | (1u << 30) | (1u << 31)) && d[5] == layout && d[6] == 0);   // first of its group, no CDF update
  // Tile 4: row 1, column 1 (start 3, 4 wide; row start 2, 4 high), tile 0 of group 1, the context tile: frame context updated.
  CHECK(encode_av1_tile_coding(f, tv, 4, v) == XeHpgStatus::Ok && d[1] == (4u | (0u << 12) | (1u << 24)) && d[2] == (3u | (2u << 16)));
  CHECK(d[3] == (3u | (3u << 16)) && d[4] == ((1u << 25) | (1u << 27) | (1u << 30)));
  // Tile 3: the last of group 0 (row 1, column 0).
  CHECK(encode_av1_tile_coding(f, tv, 3, v) == XeHpgStatus::Ok && d[1] == (3u | (3u << 12)) && d[2] == (2u << 16));
  CHECK(d[4] == ((1u << 25) | (1u << 28) | (1u << 30) | (1u << 31)));
  // Tile 5: last of its row, column, group and frame; tile 1 of group 1.
  CHECK(encode_av1_tile_coding(f, tv, 5, v) == XeHpgStatus::Ok && d[1] == (5u | (1u << 12) | (1u << 24)) && d[3] == (2u | (3u << 16)));
  CHECK(d[4] == ((1u << 25) | (1u << 26) | (1u << 28) | (1u << 29) | (1u << 30) | (1u << 31)));
  CHECK(encode_av1_tile_coding(f, tv, 6, v) == XeHpgStatus::BadArgument);
  Av1FrameParams wide = f;
  wide.tiles.columns = 65;   // past the start arrays
  CHECK(encode_av1_tile_coding(wide, tv, 0, v) == XeHpgStatus::BadArgument);
  CHECK(encode_av1_tile_coding(f, ArrayView<const Av1Tile>(tiles, 5), 0, v) == XeHpgStatus::BadArgument);
  const Av1Tile skip[6] = {{0, 1, 0}, {1, 1, 0}, {2, 1, 2}, {3, 1, 2}, {4, 1, 2}, {5, 1, 2}};   // group 1 skipped
  CHECK(encode_av1_tile_coding(f, ArrayView<const Av1Tile>(skip, 6), 0, v) == XeHpgStatus::BadArgument);
  const Av1Tile back[6] = {{0, 1, 0}, {1, 1, 1}, {2, 1, 0}, {3, 1, 1}, {4, 1, 1}, {5, 1, 1}};   // groups go back
  CHECK(encode_av1_tile_coding(f, ArrayView<const Av1Tile>(back, 6), 0, v) == XeHpgStatus::BadArgument);
}

// --- The key frame, every dword.

void test_keyframe(XeHpgAv1Decoder& dec) {
  const Av1SequenceParams s = sequence();
  const Av1FrameParams k = keyframe();
  const Av1DecodeTarget t = target(0);
  const ArrayView<const Av1Tile> tiles(kKeyTiles, 2);
  Av1FramePlan plan;
  {
    Rig r;
    CHECK(r.begin());
    const uint64_t start = r.w.count();
    CHECK(dec.emit(r.frame, r.w, s, k, t, tiles, &plan) == XeHpgStatus::NotReady && r.w.count() == start);   // before init
  }
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok && dec.ready());
  CHECK(av1_tile_dwords(k) == kTileDwordsKey && av1_frame_dwords(k) == 2 * kTileDwordsKey);
  Rig r;
  CHECK(dec.emit(r.frame, r.w, s, k, t, tiles, &plan) == XeHpgStatus::NotReady && r.w.count() == 0);   // the frame has not begun
  CHECK(!dec.pending());
  CHECK(r.begin());
  const uint32_t start = static_cast<uint32_t>(r.w.count());
  CHECK(dec.emit(r.frame, r.w, s, k, t, tiles, &plan) == XeHpgStatus::Ok && dec.pending());
  CHECK(r.w.count() - start == 2 * kTileDwordsKey);
  CHECK(plan.cdf_init == cdf_default(2) && !plan.segment_stream_in && !plan.segment_stream_out && !plan.segment_map_zero);
  CHECK(plan.active_references == 0 && plan.sign_bias == 0 && plan.frame_side == 0 && !plan.coded_lossless);
  const uint32_t* d = r.space + start;
  const uint32_t* first = d;
  // VD_CONTROL_STATE initialization, MFX_WAIT, AVP_PIPE_MODE_SELECT (decode, AV1: Codec Standard Select 2 at 7:5), MFX_WAIT.
  CHECK(d[1] == 1 && d[2] == 0 && d[3] == kMfxWait && d[4] == 0x71800005u && d[5] == (2u << 5) && d[11] == kMfxWait);
  for (uint32_t i = 6; i < 11; ++i) CHECK(d[i] == 0);
  d += 12;
  check_key_buffers(d);
  d += 5 + 212;
  // AVP_IND_OBJ_BASE_ADDR_STATE: the frame's page, MOCS 3, the upper bound on 4 KiB (0x70000010 + 600 -> 0x70001000).
  CHECK(d[0] == 0x71830007u && d[1] == 0x7000'0000u && d[2] == 0 && d[3] == kAttr && d[4] == 0x7000'1000u && d[5] == 0);
  for (uint32_t i = 6; i < 9; ++i) CHECK(d[i] == 0);
  d += 9;
  // AVP_PIC_STATE.
  CHECK(d[0] == 0x71b0004au && d[1] == (639u | (359u << 16)));
  CHECK(d[2] == (1u | (1u << 9) | (6u << 10)));                                  // 4:2:0, 8-bit, 64x64, 7 order hint bits
  CHECK(d[3] == ((1u << 4) | (1u << 6) | (1u << 19) | (1u << 22) | (7u << 28)));   // CDEF, restoration, key, intra, resilient, no primary
  CHECK(d[4] == (100u << 16) && d[5] == 0 && d[6] == 0 && d[7] == (2u << 1) && d[8] == 0);
  for (uint32_t i = 9; i < 30; ++i) CHECK(d[i] == 0);                           // identity warps
  CHECK(d[30] == 0x76543210u);
  for (uint32_t i = 31; i < 76; ++i) CHECK(d[i] == 0);                          // no reference sizes, order hint 0
  d += 76;
  CHECK(d[0] == 0x7192000du);
  for (uint32_t i = 1; i < 15; ++i) CHECK(d[i] == 0);                           // AVP_INTER_PRED_STATE: nothing in an intra frame
  d += 15;
  CHECK(d[0] == 0x71b20002u && d[1] == 0 && d[2] == ((15u << 20) | (15u << 24) | (15u << 28)) && d[3] == 0);
  d += 4;
  // AVP_INLOOP_FILTER_STATE: levels, sharpness 1, deltas on; reference deltas {1, 0, 0, 0, -1, 0, -1, -1}; CDEF (3 << 2) + 1,
  // (9 << 2) + 3, UV 8, 2, one bit, damping 5; width 639, denominator 8; Wiener / none / self-guided, 128-pixel units, halved chroma.
  CHECK(d[0] == 0x71b3000du && d[1] == (10u | (12u << 6) | (4u << 12) | (6u << 18) | (1u << 24) | (1u << 27)));
  CHECK(d[2] == 1u && d[3] == (0x7fu | (0x7fu << 16) | (0x7fu << 24)) && d[4] == 0);
  CHECK(d[5] == (13u | (39u << 6) | (1u << 28) | (2u << 30)) && d[6] == 0 && d[7] == (8u | (2u << 6)) && d[8] == 0);
  CHECK(d[9] == (639u | (8u << 16)) && d[10] == (1u | (2u << 4) | (2u << 8)));
  for (uint32_t i = 11; i < 15; ++i) CHECK(d[i] == 0);
  d += 15;
  // AVP_TILE_CODING: tile 0 of 2 (5 x 6 superblocks), the start of the group, not the context tile.
  CHECK(d[0] == 0x71950005u && d[1] == 0 && d[2] == 0 && d[3] == (4u | (5u << 16)));
  CHECK(d[4] == ((1u << 25) | (1u << 27) | (1u << 31)) && d[5] == (1u | (1u << 12)) && d[6] == 0);
  d += 7;
  CHECK(d[0] == 0x71a00001u && d[1] == 300 && d[2] == 0x10 + 10);              // AVP_BSD_OBJECT
  d += 3;
  // The second tile: the picture state again, then column 1 (start 5): last of row, group and frame; the context tile.
  check_tile(d, first);
  d += 12 + 5 + 212 + 9 + 76 + 15 + 4;
  CHECK(d[0] == 0x71b3000du && d[9] == (639u | (8u << 16)) && d[11] == 0 && d[12] == 0);
  d += 15;
  CHECK(d[1] == (1u | (1u << 12)) && d[2] == 5u && d[3] == (4u | (5u << 16)));
  CHECK(d[4] == ((1u << 25) | (1u << 26) | (1u << 28) | (1u << 29)));
  d += 7;
  CHECK(d[1] == 200 && d[2] == 0x10 + 310);

  // Another emit while this one is pending; then the slots before and after complete().
  CHECK(dec.emit(r.frame, r.w, s, k, t, tiles, &plan) == XeHpgStatus::NotReady);
  CHECK(!dec.slot(0).valid);
  Av1FramePlan wrong = plan;
  ++wrong.sequence;
  CHECK(dec.complete(wrong) == XeHpgStatus::BadArgument && dec.pending());
  CHECK(dec.complete(plan) == XeHpgStatus::Ok && !dec.pending());
  CHECK(dec.complete(plan) == XeHpgStatus::NotReady && dec.cancel() == XeHpgStatus::NotReady);
  for (uint32_t i = 0; i < kAv1Slots; ++i) {
    const Av1Slot& sl = dec.slot(i);
    CHECK(sl.valid && sl.surface.address == 0x10'0000 && sl.mv == 0x2000'0000u && sl.cdf == 0x3000'0000u && sl.segment_map == 0);
    CHECK(sl.upscaled_width == 640 && sl.frame_width == 640 && sl.height == 360 && sl.mi_cols == 160 && sl.mi_rows == 90);
    CHECK(sl.order_hint == 0 && sl.frame_type == Av1FrameType::Key && sl.bit_depth == 8);
  }
  CHECK(r.frame.end() == XeHpgStatus::Ok);
}

// --- The inter frames.

void test_inter(XeHpgAv1Decoder& dec) {
  const Av1SequenceParams s = sequence();
  const ArrayView<const Av1Tile> one(kOneTile, 1);
  // The first: references all the key frame (no projection: key frames carry no motion), the segment map written.
  {
    Rig r;
    CHECK(r.begin());
    Av1FramePlan plan;
    const Av1DecodeTarget t = target(1);
    const uint32_t start = static_cast<uint32_t>(r.w.count());
    CHECK(dec.emit(r.frame, r.w, s, inter1(), t, one, &plan) == XeHpgStatus::Ok);
    CHECK(r.w.count() - start == 12 + 9 * 5 + 212 + 9 + 76 + 15 + 8 * 4 + 15 + 7 + 3);
    CHECK(plan.cdf_init == 0x3000'0000u && plan.segment_stream_out && !plan.segment_stream_in && !plan.segment_map_zero);
    CHECK(plan.active_references == 0 && plan.sign_bias == 0 && plan.frame_side == 0);
    const uint32_t* d = r.space + start + 12;
    // Nine surfaces: the destination (ID 0), the frame itself as the intra slot (ID 6) and the key frame as LAST .. ALTREF (7 .. 13).
    CHECK(d[1] == 639u && d[6] == (639u | (6u << 28)) && d[11] == (639u | (7u << 28)) && d[41] == (639u | (13u << 28)));
    for (uint32_t i = 0; i < 9; ++i) CHECK(d[i * 5 + 2] == (360u | (4u << 27)));
    d += 45;
    CHECK(d[1] == 0x20'0000u && d[3] == 0x10'0000u && d[15] == 0x10'0000u && d[17] == kAttrTiled);   // references: the frame, the key
    CHECK(d[39] == 0x2010'0000u && d[41] == 0x2000'0000u && d[53] == 0x2000'0000u && d[55] == kAttr);   // their MVs
    CHECK(d[27] == 0x3000'0000u && d[30] == 0x3010'0000u);                  // CDFs from the key frame's slot, adapted into its own
    CHECK(d[33] == 0 && d[35] == 0 && d[36] == 0x4010'0000u && d[38] == kAttr);   // segment IDs written only
    d += 212 + 9;
    CHECK(d[4] == ((1u << 0) | (1u << 1) | (1u << 3) | (4u << 4) | (1u << 13) | (60u << 16)));   // seg on, coded map, preskip, last 4, out
    CHECK(d[3] == ((1u << 4) | (1u << 6) | (1u << 16)));                    // inter, primary LAST (0)
    CHECK(d[6] == ((1u << 7) | (4u << 16)));                                // ref MVs, order hint 4
    // Sizes: the frame and the references all 640x360, scale 1 << 14.
    for (uint32_t i = 31; i < 39; ++i) CHECK(d[i] == (639u | (359u << 16)));
    for (uint32_t i = 39; i < 47; ++i) CHECK(d[i] == (16384u | (16384u << 16)));
    CHECK(d[47] == 4u && d[48] == 0);
    CHECK(dec.complete(plan) == XeHpgStatus::Ok);
    CHECK(dec.slot(1).surface.address == 0x20'0000u && dec.slot(1).segment_map == 0x4010'0000u && dec.slot(1).cdf == 0x3010'0000u);
    CHECK(dec.slot(1).order_hint == 4 && dec.slot(1).frame_type == Av1FrameType::Inter && dec.slot(0).surface.address == 0x10'0000u);
    for (uint32_t j = 1; j < kAv1Slots; ++j) CHECK(dec.slot(1).saved_order_hints[j] == 0);
  }
  // The second: between the key frame (hint 0) and the first inter frame (hint 4).
  Rig r;
  CHECK(r.begin());
  Av1FramePlan plan;
  const Av1FrameParams f = inter2();
  const Av1DecodeTarget t = target(2);
  CHECK(av1_check_frame(s, f) == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(r.w.count());
  CHECK(dec.emit(r.frame, r.w, s, f, t, one, &plan) == XeHpgStatus::Ok);
  CHECK(r.w.count() - start == av1_frame_dwords(f));
  // The map kept: read back from BWDREF's slot (the same size); the CDFs from BWDREF's adapted tables.
  CHECK(plan.segment_stream_in && !plan.segment_stream_out && !plan.segment_map_zero && plan.segment_read == 0x4010'0000u);
  CHECK(plan.cdf_init == 0x3010'0000u);
  // BWDREF, ALTREF2, ALTREF lie ahead (relative distance 2): sign bias and side bits 5 to 7.
  CHECK(plan.sign_bias == 0xe0 && plan.frame_side == 0xe0);
  // Projection (7.9): LAST is an overlay of GOLDEN (its saved ALTREF hint 0 = GOLDEN's) and is skipped, the stack shrinks; BWDREF and
  // ALTREF2 project (the inter frame of this size); ALTREF finds the stack full; LAST2 too.
  CHECK(plan.active_references == ((1u << 4) | (1u << 5)));
  const uint32_t* d = r.space + start + 12;
  d += 45;
  CHECK(d[1] == 0x30'0000u && d[3] == 0x10'0000u && d[9] == 0x10'0000u && d[11] == 0x20'0000u && d[15] == 0x20'0000u);
  CHECK(d[39] == 0x2020'0000u && d[41] == 0x2000'0000u && d[47] == 0x2000'0000u && d[49] == 0x2010'0000u && d[53] == 0x2010'0000u);
  CHECK(d[27] == 0x3010'0000u && d[30] == 0x3020'0000u);
  CHECK(d[33] == 0x4010'0000u && d[35] == kAttr && d[36] == 0 && d[38] == 0);
  d += 212 + 9;
  const uint32_t* pic = d;
  CHECK(pic[3] == ((1u << 4) | (1u << 16) | (4u << 28)));                     // inter, CDEF, primary BWDREF (4)
  CHECK(pic[4] == ((1u << 0) | (1u << 3) | (4u << 4) | (1u << 12) | (60u << 16) | (0x7du << 24)));   // kept map in, DC delta -3
  CHECK(pic[6] == (1u | (1u << 1) | (4u << 2) | (1u << 6) | (1u << 7) | (0xe0u << 8) | (2u << 16)));
  CHECK(pic[7] == ((2u << 1) | (1u << 4) | (1u << 5) | (5u << 9) | (0xe0u << 24)));   // skip mode LAST + BWDREF, side
  CHECK(pic[8] == ((2u << 21) | (0x80u << 24)));                               // ALTREF rotate-zoom, its warp invalid
  // ALTREF's warp: 3072 >> 10, -2048 >> 10, (65736 - 65536) >> 1, -60 >> 1, -(-30), 100: at bit 288 + 36 * 16 (dword 27).
  for (uint32_t i = 9; i < 27; ++i) CHECK(pic[i] == 0);
  CHECK(pic[27] == (3u | (0xfffeu << 16)) && pic[28] == (100u | (0xffe2u << 16)) && pic[29] == (30u | (100u << 16)));
  CHECK(pic[47] == 2u && pic[48] == ((4u << 8) | (4u << 16) | (4u << 24)));   // order hints: frame 2, key 0, the inter frame 4
  d += 76;
  CHECK(d[2] == (0x30u << 24));                                                // AVP_INTER_PRED_STATE: BWDREF, ALTREF2 projected
  for (uint32_t i = 1; i < 15; ++i)
    if (i != 2) CHECK(d[i] == 0);                                              // every saved order hint is 0
  CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  const Av1Slot& sl = dec.slot(2);
  CHECK(sl.surface.address == 0x30'0000u && sl.mv == 0x2020'0000u && sl.cdf == 0x3020'0000u && sl.segment_map == 0x4010'0000u);
  const uint8_t saved[kAv1Slots] = {0, 0, 0, 0, 0, 4, 4, 4};
  CHECK(memcmp(sl.saved_order_hints, saved, kAv1Slots) == 0 && sl.order_hint == 2);
  CHECK(r.frame.end() == XeHpgStatus::Ok);
}

// The CDF and segment-map choices over a few frames: frame-end update off keeps the start tables; a primary reference of another size
// gives a zero map; superres sizes; show_existing_frame.
void test_slots(XeHpgAv1Decoder& dec) {
  const Av1SequenceParams s = sequence();
  const ArrayView<const Av1Tile> one(kOneTile, 1);
  // Inter frame on slot 2 (primary LAST = slot 2) without frame-end update: the slot keeps 0x30200000 as its CDFs.
  Av1FrameParams f = inter1();
  f.order_hint = 6;
  const uint8_t idx[kAv1References] = {2, 0, 0, 0, 1, 1, 1};
  for (uint32_t i = 0; i < kAv1References; ++i) f.ref_frame_idx[i] = idx[i];
  f.refresh_frame_flags = 0x08;
  f.disable_frame_end_update_cdf = true;
  f.segmentation.update_map = false;   // slot 2's map is 0x40100000
  Av1DecodeTarget t = target(3);
  t.cdf = VideoBuffer{};
  {
    Rig r;
    CHECK(r.begin());
    Av1FramePlan plan;
    const uint32_t start = static_cast<uint32_t>(r.w.count());
    CHECK(dec.emit(r.frame, r.w, s, f, t, one, &plan) == XeHpgStatus::Ok);
    CHECK(plan.cdf_init == 0x3020'0000u && plan.segment_read == 0x4010'0000u && plan.segment_stream_in);
    const uint32_t* d = r.space + start + 12 + 45;
    CHECK(d[27] == 0x3020'0000u && d[30] == 0 && d[32] == 0);   // no backward adaptation
    const uint32_t* tile = r.space + start + av1_tile_dwords(f) - 10;
    CHECK((tile[4] >> 31) == 1);                                  // frame context not updated even on the context tile
    CHECK(dec.complete(plan) == XeHpgStatus::Ok);
    CHECK(dec.slot(3).cdf == 0x3020'0000u && dec.slot(3).segment_map == 0x4010'0000u);
    CHECK(r.frame.end() == XeHpgStatus::Ok);
  }
  // A superres inter frame (465 wide): no projection (other MI columns); a map kept from a reference of another size is zero.
  Av1FrameParams sr = inter1();
  sr.order_hint = 8;
  sr.use_superres = true;
  sr.coded_denom = 2;
  sr.tiles.col_start_sb[1] = 8;
  sr.refresh_frame_flags = 0x10;
  sr.segmentation.update_map = false;
  sr.primary_ref_frame = 1;            // LAST2 = slot 1 (640 wide)
  const uint8_t idx2[kAv1References] = {3, 1, 0, 0, 1, 1, 1};
  for (uint32_t i = 0; i < kAv1References; ++i) sr.ref_frame_idx[i] = idx2[i];
  {
    Rig r;
    CHECK(r.begin());
    Av1FramePlan plan;
    const Av1DecodeTarget t4 = target(4);
    const uint32_t start = static_cast<uint32_t>(r.w.count());
    CHECK(dec.emit(r.frame, r.w, s, sr, t4, one, &plan) == XeHpgStatus::Ok);
    CHECK(plan.segment_map_zero && !plan.segment_stream_in && plan.segment_read == 0 && plan.active_references == 0);
    const uint32_t* pic = r.space + start + 12 + 45 + 212 + 9;
    CHECK(pic[1] == (464u | (359u << 16)) && (pic[3] & (1u << 5)) != 0 && (pic[4] & (1u << 11)) != 0);
    // Reference scale: (640 << 14 + 232) / 465 = 22550 horizontally, 1 << 14 vertically; the frame itself at 465.
    CHECK(pic[31] == (464u | (359u << 16)) && pic[39] == (16384u | (16384u << 16)));
    CHECK(pic[32] == (639u | (359u << 16)) && pic[40] == (16384u | (22550u << 16)));
    CHECK(dec.complete(plan) == XeHpgStatus::Ok);
    CHECK(dec.slot(4).upscaled_width == 640 && dec.slot(4).frame_width == 465 && dec.slot(4).mi_cols == 118 && dec.slot(4).segment_map == 0);
    CHECK(r.frame.end() == XeHpgStatus::Ok);
  }
  // show_existing_frame: only a key frame's slot refreshes all.
  CHECK(dec.show_existing_key_frame(1) == XeHpgStatus::BadArgument);
  CHECK(dec.show_existing_key_frame(8) == XeHpgStatus::BadArgument);
  CHECK(dec.slot(5).frame_type == Av1FrameType::Key);
  CHECK(dec.show_existing_key_frame(5) == XeHpgStatus::Ok);
  for (uint32_t i = 0; i < kAv1Slots; ++i) CHECK(dec.slot(i).surface.address == 0x10'0000u && dec.slot(i).frame_type == Av1FrameType::Key);
  // cancel(): the slots stay.
  Rig r;
  CHECK(r.begin());
  Av1FramePlan plan;
  Av1FrameParams k = keyframe();
  k.refresh_frame_flags = 0xff;
  CHECK(dec.emit(r.frame, r.w, s, k, target(6), ArrayView<const Av1Tile>(kKeyTiles, 2), &plan) == XeHpgStatus::Ok);
  CHECK(dec.show_existing_key_frame(0) == XeHpgStatus::NotReady);
  CHECK(dec.cancel() == XeHpgStatus::Ok && !dec.pending() && dec.slot(0).surface.address == 0x10'0000u);
}

// --- Refusals: nothing written, nothing changed.

struct Case {
  void (*change)(Av1SequenceParams&, Av1FrameParams&);
  XeHpgStatus want;
};

void test_check_frame() {
  CHECK(av1_check_frame(sequence(), keyframe()) == XeHpgStatus::Ok);
  CHECK(av1_check_frame(sequence(), inter1()) == XeHpgStatus::Ok);
  CHECK(av1_check_frame(sequence(), inter2()) == XeHpgStatus::Ok);
  const Case key[] = {
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.seq_profile = 1; }, XeHpgStatus::Unsupported},
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.seq_profile = 2; }, XeHpgStatus::Unsupported},
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.seq_profile = 3; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.mono_chrome = true; }, XeHpgStatus::Unsupported},
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.bit_depth = 12; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.order_hint_bits = 9; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.enable_order_hint = false; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.apply_grain = true; }, XeHpgStatus::Unsupported},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.width = 0; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.height = 16385; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams& s, Av1FrameParams& f) { s.enable_superres = false; f.use_superres = true; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.coded_denom = 1; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.frame_type = static_cast<Av1FrameType>(4); }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.order_hint = 128; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.refresh_frame_flags = 0x7f; }, XeHpgStatus::BadArgument},   // shown key frame
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.error_resilient_mode = false; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.primary_ref_frame = 0; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.frame_type = Av1FrameType::IntraOnly; f.show_frame = false; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.allow_intrabc = true; }, XeHpgStatus::BadArgument},   // no screen content tools
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.quantization.delta_q_u_ac = 64; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.quantization.qm_v = 16; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.quantization.delta_q_res = 1; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.quantization.delta_q_present = true; f.quantization.base_q_idx = 0; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.loop_filter.delta_lf_present = true; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.loop_filter.delta_lf_multi = true; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.loop_filter.level[2] = 64; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.loop_filter.sharpness = 8; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.loop_filter.ref_deltas[3] = -64; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.loop_filter.mode_deltas[1] = 64; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.tx_mode = 3; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.quantization.base_q_idx = 0; }, XeHpgStatus::BadArgument},   // lossless, TX_MODE_SELECT
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.cdef.bits = 4; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.cdef.y_pri[2] = 1; }, XeHpgStatus::BadArgument},   // past 1 << cdef_bits
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.cdef.uv_sec[0] = 4; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.cdef.y_pri[0] = 16; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.enable_cdef = false; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.enable_restoration = false; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams& s, Av1FrameParams&) { s.use_128x128_superblock = true; }, XeHpgStatus::BadArgument},   // tiles (5 x 6 of 64)
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.restoration.type[1] = static_cast<Av1Restoration>(4); }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.restoration.unit_shift = 3; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.restoration.type[2] = Av1Restoration::None; }, XeHpgStatus::BadArgument},   // uv shift
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.segmentation.update_map = true; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.segmentation.feature_enabled[1][0] = true; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.segmentation.enabled = true; }, XeHpgStatus::BadArgument},   // no map without primary
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.global_motion.type[3] = Av1GlobalMotion::Translation; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.global_motion.params[2][0] = 1; }, XeHpgStatus::BadArgument},   // identity's defaults
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.use_ref_frame_mvs = true; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.tiles.columns = 0; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.tiles.col_start_sb[2] = 9; }, XeHpgStatus::BadArgument},   // short of the frame
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.tiles.col_start_sb[1] = 0; }, XeHpgStatus::BadArgument},   // empty column
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.tiles.row_start_sb[1] = 7; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.tiles.context_update_tile_id = 2; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.tiles.columns = 65; }, XeHpgStatus::BadArgument},
  };
  for (const Case& c : key) {
    Av1SequenceParams s = sequence();
    Av1FrameParams f = keyframe();
    c.change(s, f);
    const XeHpgStatus got = av1_check_frame(s, f);
    if (got != c.want) printf("  key case %u: got %u\n", static_cast<unsigned>(&c - key), static_cast<unsigned>(got));
    CHECK(got == c.want);
  }
  const Case inter[] = {
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.ref_frame_idx[3] = 8; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.interpolation_filter = 5; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.force_integer_mv = true; }, XeHpgStatus::BadArgument},   // with high precision
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.skip_mode_frame[0] = 5; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.skip_mode_frame[1] = 8; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.reference_select = false; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.skip_mode_present = false; }, XeHpgStatus::BadArgument},   // frames left over
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.error_resilient_mode = true; }, XeHpgStatus::BadArgument},   // primary set
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.primary_ref_frame = 8; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.allow_intrabc = true; f.allow_screen_content_tools = true; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.segmentation.temporal_update = true; }, XeHpgStatus::BadArgument},   // no coded map
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.segmentation.feature_data[1][0] = -256; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.segmentation.feature_data[2][1] = 64; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.segmentation.feature_data[3][5] = 8; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.segmentation.feature_data[4][6] = 1; }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.segmentation.feature_data[5][0] = 1; }, XeHpgStatus::BadArgument},   // feature off
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.global_motion.params[7][2] = 65536 + 70000; }, XeHpgStatus::BadArgument},   // > 16 bits
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.global_motion.type[7] = static_cast<Av1GlobalMotion>(4); }, XeHpgStatus::BadArgument},
      {[](Av1SequenceParams& s, Av1FrameParams& f) { s.enable_order_hint = false; s.order_hint_bits = 0; f.order_hint = 0; f.skip_mode_present = false;
                                                     f.skip_mode_frame[0] = f.skip_mode_frame[1] = 0; },
       XeHpgStatus::BadArgument},   // use_ref_frame_mvs without order hints
      {[](Av1SequenceParams&, Av1FrameParams& f) { f.frame_type = Av1FrameType::Switch; }, XeHpgStatus::BadArgument},
  };
  for (const Case& c : inter) {
    Av1SequenceParams s = sequence();
    Av1FrameParams f = inter2();
    c.change(s, f);
    const XeHpgStatus got = av1_check_frame(s, f);
    if (got != c.want) printf("  inter case %u: got %u\n", static_cast<unsigned>(&c - inter), static_cast<unsigned>(got));
    CHECK(got == c.want);
  }
  // What is allowed: intra BC in a key frame with screen content tools (no loop filters, CDEF or restoration); a switch frame.
  Av1FrameParams bc = keyframe();
  bc.allow_screen_content_tools = true;
  bc.allow_intrabc = true;
  CHECK(av1_check_frame(sequence(), bc) == XeHpgStatus::BadArgument);   // filters on
  bc.loop_filter.level[0] = bc.loop_filter.level[1] = 0;
  bc.cdef = Av1Cdef{};
  bc.restoration = Av1LoopRestoration{};
  CHECK(av1_check_frame(sequence(), bc) == XeHpgStatus::Ok);
  Av1FrameParams sw = inter2();
  sw.frame_type = Av1FrameType::Switch;
  sw.error_resilient_mode = true;
  sw.refresh_frame_flags = 0xff;
  sw.primary_ref_frame = kAv1PrimaryRefNone;
  sw.use_ref_frame_mvs = false;
  sw.segmentation.update_map = true;
  CHECK(av1_check_frame(sequence(), sw) == XeHpgStatus::Ok);
  // A lossless key frame: 4x4 transforms only, no filters.
  Av1FrameParams ll = bc;
  ll.allow_intrabc = false;
  ll.quantization.base_q_idx = 0;
  ll.tx_mode = 0;
  CHECK(av1_check_frame(sequence(), ll) == XeHpgStatus::Ok);
  ll.cdef.damping_minus_3 = 1;
  CHECK(av1_check_frame(sequence(), ll) == XeHpgStatus::BadArgument);
}

void test_intrabc() {
  XeHpgAv1Decoder dec;
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok);
  Av1FrameParams bc = keyframe();
  bc.allow_screen_content_tools = true;
  bc.allow_intrabc = true;
  bc.loop_filter.level[0] = bc.loop_filter.level[1] = 0;
  bc.cdef = Av1Cdef{};
  bc.restoration = Av1LoopRestoration{};
  Rig r;
  CHECK(r.begin());
  Av1FramePlan plan;
  const uint32_t start = static_cast<uint32_t>(r.w.count());
  CHECK(dec.emit(r.frame, r.w, sequence(), bc, target(0), ArrayView<const Av1Tile>(kKeyTiles, 2), &plan) == XeHpgStatus::Ok);
  CHECK(r.w.count() - start == 2 * (kTileDwordsKey + 5));
  const uint32_t* d = r.space + start + 12;
  CHECK(d[6] == (639u | (14u << 28)) && d[7] == (360u | (4u << 27)));   // the intra-BC picture (ID 14): the destination
  d += 10;
  CHECK(d[24] == 0x10'0000u && d[26] == kAttrTiled);
  d += 212 + 9;
  CHECK((d[3] & (1u << 4)) == 0 && (d[3] & (1u << 23)) != 0);             // no CDEF, intra BC
}

void test_emit_refusals() {
  const Av1SequenceParams s = sequence();
  XeHpgAv1Decoder dec;
  Av1DecoderBuffers b = buffers();
  // init(): every internal buffer at least its 6.1 size for the maxima; the CDF sets; the limits.
  b.internal[12].bytes = 1;
  CHECK(dec.init(b) == XeHpgStatus::BadArgument && !dec.ready());
  b = buffers();
  b.internal[34].address = 0;
  CHECK(dec.init(b) == XeHpgStatus::BadArgument);
  b = buffers();
  b.default_cdf[3].bytes = kAv1CdfBytes - 1;
  CHECK(dec.init(b) == XeHpgStatus::BadArgument);
  b = buffers();
  b.default_cdf[1].address += 8;
  CHECK(dec.init(b) == XeHpgStatus::BadArgument);
  b = buffers();
  b.max_tile_columns = 11;
  CHECK(dec.init(b) == XeHpgStatus::BadArgument);
  b = buffers();
  b.max_tiles = 1;
  CHECK(dec.init(b) == XeHpgStatus::BadArgument);
  b = buffers();
  b.mocs = 128;
  CHECK(dec.init(b) == XeHpgStatus::BadArgument);
  b = buffers();
  b.max_bit_depth = 12;
  CHECK(dec.init(b) == XeHpgStatus::BadArgument);
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok);

  const ArrayView<const Av1Tile> tiles(kKeyTiles, 2);
  struct TargetCase {
    void (*change)(Av1FrameParams&, Av1DecodeTarget&);
  };
  const TargetCase cases[] = {
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.output.address = 0; }},
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.output.address += 32; }},
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.output.pitch = 639; }},
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.output.pitch = 65537; }},
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.output.uv_row = 356; }},
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.output.uv_row = 361; }},
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.output.uv_row = 1u << 15; }},
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.mv.bytes = 15359; }},   // 4 x 10 x 6 lines
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.cdf.bytes = kAv1CdfBytes - 1; }},
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.cdf.address = cdf_default(2); }},   // the start tables
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.cdf.address = cdf_default(0); }},   // a default set
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.bitstream.address = 0; }},
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.bitstream.bytes = 509; }},   // the second tile runs past
      {[](Av1FrameParams&, Av1DecodeTarget& t) { t.bitstream.address = (1ull << 48) - 100; }},
      {[](Av1FrameParams& f, Av1DecodeTarget&) { f.width = 642; }},   // beyond the buffers (and the tiles)
      {[](Av1FrameParams& f, Av1DecodeTarget&) { f.tiles.columns = 1; f.tiles.col_start_sb[1] = 10; }},   // two tiles given
      {[](Av1FrameParams& f, Av1DecodeTarget&) { f.quantization.qm_y = 16; }},
  };
  for (const TargetCase& c : cases) {
    Av1FrameParams f = keyframe();
    Av1DecodeTarget t = target(0);
    c.change(f, t);
    Rig r;
    CHECK(r.begin());
    const uint64_t start = r.w.count();
    Av1FramePlan plan;
    const XeHpgStatus got = dec.emit(r.frame, r.w, s, f, t, tiles, &plan);
    if (got != XeHpgStatus::BadArgument) printf("  target case %u: got %u\n", static_cast<unsigned>(&c - cases), static_cast<unsigned>(got));
    CHECK(got == XeHpgStatus::BadArgument && r.w.count() == start && !dec.pending());
  }
  // 10-bit: P010 and twice the bytes per row.
  {
    Av1SequenceParams ten = s;
    ten.bit_depth = 10;
    Av1DecodeTarget t = target(0);
    Rig r;
    CHECK(r.begin());
    Av1FramePlan plan;
    CHECK(dec.emit(r.frame, r.w, ten, keyframe(), t, tiles, &plan) == XeHpgStatus::BadArgument);   // pitch 640 < 1280
    t.output.pitch = 1280;
    const uint32_t start = static_cast<uint32_t>(r.w.count());
    CHECK(dec.emit(r.frame, r.w, ten, keyframe(), t, tiles, &plan) == XeHpgStatus::Ok);
    const uint32_t* d = r.space + start + 12;
    CHECK(d[1] == 1279u && d[2] == (360u | (13u << 27)));
    CHECK((d[5 + 212 + 9 + 2] >> 3 & 3u) == 1u);   // AVP_PIC_STATE bit depth idc 1
    CHECK(dec.cancel() == XeHpgStatus::Ok);
  }
  // A writer one dword short: NoSpace, nothing written, nothing pending; then the same frame fits exactly.
  {
    const uint32_t need = 2 * kTileDwordsKey;
    Rig probe;
    CHECK(probe.begin());
    const uint32_t before = static_cast<uint32_t>(probe.w.count());
    Rig r(before + need - 1);
    CHECK(r.begin() && r.w.count() == before);
    Av1FramePlan plan;
    CHECK(dec.emit(r.frame, r.w, s, keyframe(), target(0), tiles, &plan) == XeHpgStatus::NoSpace && r.w.count() == before && !dec.pending());
    Rig exact(before + need);
    CHECK(exact.begin());
    CHECK(dec.emit(exact.frame, exact.w, s, keyframe(), target(0), tiles, &plan) == XeHpgStatus::Ok && exact.w.count() == before + need);
    CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  }
  // Inter frames against the slots: an empty slot, another bit depth or tiling, too small, aliasing what survives or is referenced.
  {
    XeHpgAv1Decoder fresh;
    CHECK(fresh.init(buffers()) == XeHpgStatus::Ok);
    Rig r;
    CHECK(r.begin());
    Av1FramePlan plan;
    CHECK(fresh.emit(r.frame, r.w, s, inter1(), target(1), ArrayView<const Av1Tile>(kOneTile, 1), &plan) == XeHpgStatus::BadArgument);
  }
  struct InterCase {
    void (*change)(Av1SequenceParams&, Av1FrameParams&, Av1DecodeTarget&);
  };
  const InterCase inter[] = {
      {[](Av1SequenceParams& q, Av1FrameParams&, Av1DecodeTarget& t) { q.bit_depth = 10; t.output.pitch = 1280; }},
      {[](Av1SequenceParams&, Av1FrameParams&, Av1DecodeTarget& t) { t.output.tiled = false; }},
      {[](Av1SequenceParams&, Av1FrameParams& f, Av1DecodeTarget&) { f.width = 300; f.tiles.col_start_sb[1] = 5; }},   // 2 x 300 < 640
      {[](Av1SequenceParams&, Av1FrameParams&, Av1DecodeTarget& t) { t.output.address = 0x10'0000; }},   // the key frame (referenced)
      {[](Av1SequenceParams&, Av1FrameParams&, Av1DecodeTarget& t) { t.mv.address = 0x2000'0000; }},
      {[](Av1SequenceParams&, Av1FrameParams&, Av1DecodeTarget& t) { t.cdf.address = 0x3000'0000; }},   // the start tables
      {[](Av1SequenceParams&, Av1FrameParams&, Av1DecodeTarget& t) { t.segment_map.bytes = 7679; }},   // 2 x 10 x 6 lines
      {[](Av1SequenceParams&, Av1FrameParams&, Av1DecodeTarget& t) { t.segment_map.address = 0; }},
  };
  for (const InterCase& c : inter) {
    Av1SequenceParams q = s;
    Av1FrameParams f = inter1();
    Av1DecodeTarget t = target(1);
    c.change(q, f, t);
    Rig r;
    CHECK(r.begin());
    const uint64_t start = r.w.count();
    Av1FramePlan plan;
    const XeHpgStatus got = dec.emit(r.frame, r.w, q, f, t, ArrayView<const Av1Tile>(kOneTile, 1), &plan);
    if (got != XeHpgStatus::BadArgument) printf("  inter target case %u: got %u\n", static_cast<unsigned>(&c - inter), static_cast<unsigned>(got));
    CHECK(got == XeHpgStatus::BadArgument && r.w.count() == start && !dec.pending());
  }
  // A slot that is neither referenced nor refreshed survives: overwriting its picture is refused; one that is refreshed is free.
  {
    Rig r;
    CHECK(r.begin());
    Av1FramePlan plan;
    Av1FrameParams f = inter1();
    for (uint8_t& i : f.ref_frame_idx) i = 0;
    f.refresh_frame_flags = 0x80;
    CHECK(dec.emit(r.frame, r.w, s, f, target(0), ArrayView<const Av1Tile>(kOneTile, 1), &plan) == XeHpgStatus::BadArgument);
    for (uint8_t& i : f.ref_frame_idx) i = 7;
    f.refresh_frame_flags = 0x7f;   // slots 0 to 6 (the key frame) refreshed; slot 7 referenced, and it holds the key frame too
    CHECK(dec.emit(r.frame, r.w, s, f, target(0), ArrayView<const Av1Tile>(kOneTile, 1), &plan) == XeHpgStatus::BadArgument);
    Av1DecodeTarget t = target(1);
    CHECK(dec.emit(r.frame, r.w, s, f, t, ArrayView<const Av1Tile>(kOneTile, 1), &plan) == XeHpgStatus::Ok);
    CHECK(dec.cancel() == XeHpgStatus::Ok);
  }
}

// --- Random headers: accepted ones write exactly av1_frame_dwords, refused ones nothing.

// The header as bytes for the bit flips: Av1FrameParams is trivially copyable, and a byte pointer may alias any object.
uint8_t* bytes_of(Av1FrameParams& f) { return reinterpret_cast<uint8_t*>(&f); }

uint32_t g_seed = 0x5eed1234u;
uint32_t rnd() {
  g_seed = g_seed * 1664525u + 1013904223u;
  return g_seed >> 8;
}

void test_random() {
  const Av1SequenceParams s = sequence();
  XeHpgAv1Decoder dec;
  CHECK(dec.init(buffers()) == XeHpgStatus::Ok);
  {
    Rig r;
    CHECK(r.begin());
    Av1FramePlan plan;
    CHECK(dec.emit(r.frame, r.w, s, keyframe(), target(0), ArrayView<const Av1Tile>(kKeyTiles, 2), &plan) == XeHpgStatus::Ok);
    CHECK(dec.complete(plan) == XeHpgStatus::Ok);
  }
  uint32_t accepted = 0;
  for (uint32_t iter = 0; iter < 3000; ++iter) {
    Av1FrameParams f = (rnd() & 1) ? inter2() : keyframe();
    Av1SequenceParams q = s;
    // Flip one byte of the frame header or one field of the sequence.
    uint8_t* bytes = bytes_of(f);
    const uint32_t flips = 1 + rnd() % 3;
    for (uint32_t i = 0; i < flips; ++i) {
      const uint32_t at = rnd() % sizeof(Av1FrameParams);
      bytes[at] = static_cast<uint8_t>(bytes[at] ^ (1u << (rnd() % 8)));
    }
    // bool fields must stay 0 or 1: normalize what the flips made of them.
    bool* flags[] = {&f.show_frame, &f.error_resilient_mode, &f.disable_cdf_update, &f.allow_screen_content_tools, &f.force_integer_mv,
                     &f.use_superres, &f.allow_intrabc, &f.allow_high_precision_mv, &f.is_motion_mode_switchable, &f.use_ref_frame_mvs,
                     &f.allow_warped_motion, &f.reduced_tx_set, &f.reference_select, &f.skip_mode_present,
                     &f.disable_frame_end_update_cdf, &f.apply_grain, &f.quantization.using_qmatrix, &f.quantization.delta_q_present,
                     &f.segmentation.enabled, &f.segmentation.update_map, &f.segmentation.temporal_update, &f.loop_filter.delta_enabled,
                     &f.loop_filter.delta_lf_present, &f.loop_filter.delta_lf_multi};
    for (bool* b : flags) {
      uint8_t v;
      memcpy(&v, b, 1);
      v &= 1u;
      memcpy(b, &v, 1);
    }
    for (uint32_t i = 0; i < kAv1Segments; ++i)
      for (uint32_t j = 0; j < kAv1SegmentFeatures; ++j) {
        uint8_t v;
        memcpy(&v, &f.segmentation.feature_enabled[i][j], 1);
        v &= 1u;
        memcpy(&f.segmentation.feature_enabled[i][j], &v, 1);
      }
    for (uint32_t r2 = 0; r2 < kAv1Slots; ++r2) {
      uint8_t v;
      memcpy(&v, &f.global_motion.invalid[r2], 1);
      v &= 1u;
      memcpy(&f.global_motion.invalid[r2], &v, 1);
    }
    const uint32_t tiles_n = uint32_t{f.tiles.columns} * f.tiles.rows;
    Av1Tile tiles[4] = {{0, 100, 0}, {100, 100, 0}, {200, 100, 0}, {300, 100, 0}};
    const ArrayView<const Av1Tile> tv(tiles, tiles_n <= 4 ? tiles_n : 0);
    Rig r;
    CHECK(r.begin());
    const uint64_t start = r.w.count();
    Av1FramePlan plan;
    const XeHpgStatus st = dec.emit(r.frame, r.w, q, f, target(3), tv, &plan);
    if (st == XeHpgStatus::Ok) {
      ++accepted;
      CHECK(av1_check_frame(q, f) == XeHpgStatus::Ok);
      CHECK(r.w.count() - start == av1_frame_dwords(f));
      CHECK(dec.cancel() == XeHpgStatus::Ok);
    } else {
      CHECK(r.w.count() == start && !dec.pending());
    }
  }
  CHECK(accepted > 100);
  printf("  random: %u of 3000 accepted\n", accepted);
}

}  // namespace

int main() {
  test_helpers();
  test_superres();
  test_segment_state();
  test_tile_coding();
  XeHpgAv1Decoder dec;
  test_keyframe(dec);
  test_inter(dec);
  test_slots(dec);
  test_check_frame();
  test_intrabc();
  test_emit_refusals();
  test_random();
  if (g_failed != 0) {
    printf("IntelXeHpgVideoAv1Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgVideoAv1Test: all passed\n");
  return 0;
}
