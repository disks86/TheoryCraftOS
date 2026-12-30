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

// Host test of the long-format HEVC decode commands (IntelXeHpgVideoHevc.cpp, XeHPG.VideoProgramming.md section 4): every picture
// command of an 8-bit 4:2:0 picture on DG2 worked out by hand from the field tables of XeHPG.CommandsVideo.md and XeHPG.Structures.md,
// the scaling lists in raster order, the surface formats of the range extension, HCP_TILE_STATE with explicit, uniform and 10-bit
// positions, a weighted B slice by hand (HCP_SLICE_STATE, both HCP_REF_IDX_STATE, both HCP_WEIGHTOFFSET_STATE with the derived chroma
// offsets and the MSB bytes, HCP_BSD_OBJECT), a slice segment over six tiles cut at its entry points (with and without wavefronts),
// dependent slice segments and the collocated-picture rule, every refusal (nothing written), writers one dword short, and random slice
// lists whose accepted ones write exactly hevc_slice_dwords.
#include <stdio.h>
#include <string.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoHevc.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMfxWait = 0x68000100u;
constexpr uint32_t kSpace = 8192;

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

// 64x64, 4:2:0 8-bit, CTB 32 (min CB 8), TB 4 to 32, SAO, AMP, strong intra smoothing, sign hiding, CU QP delta depth 1, weighted
// prediction and bi-prediction, POC 8.
HevcPictureParams picture() {
  HevcPictureParams p;
  p.width = 64;
  p.height = 64;
  p.log2_min_luma_coding_block_size_minus3 = 0;
  p.log2_diff_max_min_luma_coding_block_size = 2;
  p.log2_min_luma_transform_block_size_minus2 = 0;
  p.log2_diff_max_min_luma_transform_block_size = 3;
  p.max_transform_hierarchy_depth_inter = 1;
  p.max_transform_hierarchy_depth_intra = 2;
  p.amp = true;
  p.sample_adaptive_offset = true;
  p.strong_intra_smoothing = true;
  p.sign_data_hiding = true;
  p.cu_qp_delta = true;
  p.diff_cu_qp_delta_depth = 1;
  p.init_qp_minus26 = -2;
  p.pps_cb_qp_offset = 1;
  p.pps_cr_qp_offset = -3;
  p.weighted_pred = true;
  p.weighted_bipred = true;
  p.poc = 8;
  return p;
}

struct Rig {
  HevcReference refs[kHevcRefSlots];
  HevcDecodeTarget target;
  explicit Rig(uint32_t pitch = 64, uint32_t uv_row = 64) {
    refs[0] = HevcReference{true, 0x40'0000, 0x50'0000, 4, false, false, false};
    refs[1] = HevcReference{true, 0x41'0000, 0x51'0000, 12, false, false, false};
    refs[2] = HevcReference{true, 0x42'0000, 0x52'0000, 0, true, false, false};
    target.output = HevcSurface{0x10'0000, pitch, uv_row, true};
    target.mv_buffer = VideoBuffer{0x20'0000, 0x1'0000};
    target.bitstream = VideoBuffer{0x30'0010, 1000};
    VideoBuffer* internal[] = {&target.deblocking_line, &target.deblocking_tile_line, &target.deblocking_tile_column,
                               &target.metadata_line, &target.metadata_tile_line, &target.metadata_tile_column,
                               &target.sao_line, &target.sao_tile_line, &target.sao_tile_column,
                               &target.mv_up_right_column, &target.intra_up_right_column, &target.intra_left_recon_column};
    uint64_t at = 0x60'0000;
    for (VideoBuffer* b : internal) {
      *b = VideoBuffer{at, 0x10'0000};
      at += 0x10'0000;
    }
    target.mocs = 3;
  }
  ArrayView<const HevcReference> view() const { return ArrayView<const HevcReference>(refs, kHevcRefSlots); }
};

VideoFrameSetup setup() {
  VideoFrameSetup s;
  s.codec = VideoCodec::Hevc;
  s.status_slot = 0x1'0000'0000ull;
  return s;
}

// The weighted B slice of test_b_slice.
HevcSliceParams b_slice() {
  HevcSliceParams s;
  s.slice_type = 0;
  s.data_offset = 0x20;
  s.data_bytes = 200;
  s.header_bytes = 10;
  s.header_emulation_bytes = 1;
  s.slice_qp_delta = 3;
  s.slice_cb_qp_offset = -1;
  s.slice_cr_qp_offset = 2;
  s.beta_offset_div2 = 2;
  s.tc_offset_div2 = -1;
  s.loop_filter_across_slices = true;
  s.sao_luma = true;
  s.temporal_mvp = true;
  s.mvd_l1_zero = true;
  s.cabac_init = true;
  s.collocated_from_l0 = false;
  s.collocated_ref_idx = 0;
  s.five_minus_max_num_merge_cand = 2;
  s.num_ref_idx_l0_active_minus1 = 1;
  s.num_ref_idx_l1_active_minus1 = 0;
  s.ref_list[0][0] = 0;
  s.ref_list[0][1] = 2;
  s.ref_list[1][0] = 1;
  s.luma_log2_weight_denom = 3;
  s.delta_chroma_log2_weight_denom = -1;
  s.delta_luma_weight[0][0] = 5;
  s.luma_offset[0][0] = -3;
  s.delta_chroma_weight[0][0][0] = 2;
  s.delta_chroma_offset[0][0][0] = 10;
  s.delta_chroma_weight[0][0][1] = -1;
  s.delta_chroma_offset[0][0][1] = -20;
  return s;
}

uint8_t qm_byte(const uint32_t* q, uint32_t i) { return static_cast<uint8_t>(q[2 + i / 4] >> (8 * (i % 4))); }

void test_scans_and_formats() {
  // H.265 6.5.3: (0,0), (0,1), (1,0), (0,2), (1,1), (2,0), ... as raster positions y * n + x.
  const uint8_t want4[16] = {0, 4, 1, 8, 5, 2, 12, 9, 6, 3, 13, 10, 7, 14, 11, 15};
  CHECK(memcmp(kHevcDiag4x4, want4, 16) == 0);
  const uint8_t want8[10] = {0, 8, 1, 16, 9, 2, 24, 17, 10, 3};
  CHECK(memcmp(kHevcDiag8x8, want8, 10) == 0);
  bool seen[64] = {};
  for (const uint8_t v : kHevcDiag8x8) seen[v] = true;
  bool all = true;
  for (const bool b : seen) all = all && b;
  CHECK(all && kHevcDiag8x8[63] == 63 && kHevcDiag8x8[62] == 55 && kHevcDiag8x8[61] == 62);

  HevcPictureParams p = picture();
  HevcSurfaceFormat f;
  struct Case { uint8_t chroma, luma, chroma_depth; HevcSurfaceFormat want; };
  const Case cases[] = {
      {1, 0, 0, HevcSurfaceFormat::Planar420_8}, {1, 2, 0, HevcSurfaceFormat::P010}, {1, 1, 2, HevcSurfaceFormat::P010},
      {1, 4, 0, HevcSurfaceFormat::P016},        {1, 3, 3, HevcSurfaceFormat::P016}, {2, 0, 0, HevcSurfaceFormat::Yuy2},
      {2, 2, 2, HevcSurfaceFormat::Y210},        {2, 4, 4, HevcSurfaceFormat::Y210}, {3, 0, 0, HevcSurfaceFormat::Ayuv},
      {3, 2, 1, HevcSurfaceFormat::Y410},        {3, 0, 4, HevcSurfaceFormat::Y416},
  };
  for (const Case& c : cases) {
    p.chroma_format_idc = c.chroma;
    p.bit_depth_luma_minus8 = c.luma;
    p.bit_depth_chroma_minus8 = c.chroma_depth;
    CHECK(hevc_surface_format(p, &f) == XeHpgStatus::Ok && f == c.want);
  }
  p.chroma_format_idc = 0;
  CHECK(hevc_surface_format(p, &f) == XeHpgStatus::Unsupported);
  p.chroma_format_idc = 4;
  CHECK(hevc_surface_format(p, &f) == XeHpgStatus::BadArgument);
  p.chroma_format_idc = 1;
  p.bit_depth_luma_minus8 = 5;
  CHECK(hevc_surface_format(p, &f) == XeHpgStatus::BadArgument);
}

void test_picture() {
  const XeHpgIdentity id = dg2();
  Rig rig;
  const HevcPictureParams p = picture();
  static uint32_t space[kSpace];
  memset(space, 0, sizeof(space));
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::NotReady);   // before begin
  CHECK(w.count() == 0);
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  CHECK(emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  CHECK(w.count() - start == video_pipe_mode_dwords(VideoCodec::Hevc) + kHevcPictureDwords);
  CHECK(hevc_picture_dwords(p) == kHevcPictureDwords);
  const uint32_t* d = space + start;
  // VD_CONTROL_STATE initialization (3), MFX_WAIT, HCP_PIPE_MODE_SELECT (decode, HEVC: dword 1 zero), MFX_WAIT.
  CHECK(d[1] == 1 && d[2] == 0 && d[3] == kMfxWait);
  CHECK(d[4] == 0x73800005u && d[5] == 0 && d[6] == 0 && d[7] == 0 && d[8] == 0 && d[9] == 0 && d[10] == 0 && d[11] == kMfxWait);
  d += 12;
  // HCP_SURFACE_STATE x2: pitch-1 63, surface ID 0 then 5 at 31:28, Y offset for Cb 64, PLANAR_420_8 (4) at 31:27, alpha 0xffff.
  CHECK(d[0] == 0x73810003u && d[1] == 63u && d[2] == (64u | (4u << 27)) && d[3] == 0xffffu && d[4] == 0);
  CHECK(d[5] == 0x73810003u && d[6] == (63u | (5u << 28)) && d[7] == (64u | (4u << 27)) && d[8] == 0xffffu && d[9] == 0);
  d += 10;
  // HCP_PIPE_BUF_ADDR_STATE: the decoded picture (MOCS 3, TRMODE_TILEF 3 at 14:13), each row/column store at its dword with MOCS 3,
  // the current MV buffer at 31, references from 37 (slots 3..7 slot 0's), their attributes at 53, collocated MV from 66, at 82.
  CHECK(d[0] == 0x73820077u && d[1] == 0x10'0000 && d[2] == 0 && d[3] == (3u | (3u << 13)));
  const uint32_t stores[] = {4, 7, 10, 13, 16, 19, 22, 25, 28};
  for (uint32_t i = 0; i < 9; ++i) CHECK(d[stores[i]] == 0x60'0000u + i * 0x10'0000u && d[stores[i] + 1] == 0 && d[stores[i] + 2] == 3);
  CHECK(d[31] == 0x20'0000 && d[33] == 3 && d[34] == 0 && d[35] == 0 && d[36] == 0);
  const uint32_t surf[8] = {0x40'0000, 0x41'0000, 0x42'0000, 0x40'0000, 0x40'0000, 0x40'0000, 0x40'0000, 0x40'0000};
  const uint32_t mv[8] = {0x50'0000, 0x51'0000, 0x52'0000, 0x50'0000, 0x50'0000, 0x50'0000, 0x50'0000, 0x50'0000};
  for (uint32_t i = 0; i < 8; ++i) CHECK(d[37 + 2 * i] == surf[i] && d[38 + 2 * i] == 0 && d[66 + 2 * i] == mv[i] && d[67 + 2 * i] == 0);
  CHECK(d[53] == (3u | (3u << 13)) && d[82] == 3);
  for (uint32_t i = 54; i < 66; ++i) CHECK(d[i] == 0);
  for (uint32_t i = 83; i < 110; ++i) CHECK(d[i] == 0);
  CHECK(d[110] == 0x60'0000u + 9 * 0x10'0000u && d[112] == 3 && d[113] == 0x60'0000u + 10 * 0x10'0000u && d[115] == 3);
  CHECK(d[116] == 0x60'0000u + 11 * 0x10'0000u && d[118] == 3 && d[119] == 0 && d[120] == 0);
  d += 121;
  // HCP_IND_OBJ_BASE_ADDR_STATE: the bitstream's page, MOCS 3, the upper bound rounded up to 4 KiB.
  CHECK(d[0] == 0x7383001bu && d[1] == 0x30'0000 && d[2] == 0 && d[3] == 3 && d[4] == 0x30'1000 && d[5] == 0);
  for (uint32_t i = 6; i < 29; ++i) CHECK(d[i] == 0);
  d += 29;
  // HCP_QM_STATE x20, flat: 4x4 (16 bytes of 16, DC 0), the others 64 bytes of 16 with DC 16 for 16x16 and 32x32.
  for (uint32_t n = 0; n < kHevcQmCommands; ++n) {
    const uint32_t* q = d + n * 18;
    const uint32_t size = n < 18 ? n / 6 : 3u, pred = n < 18 ? (n % 6) / 3 : n - 18, color = n < 18 ? n % 3 : 0u;
    const uint32_t dc = size > 1 ? 16u : 0u;
    CHECK(q[0] == 0x73840010u && q[1] == (pred | (size << 1) | (color << 3) | (dc << 5)));
    for (uint32_t i = 0; i < 64; ++i) CHECK(qm_byte(q, i) == ((size == 0 && i >= 16) ? 0u : 16u));
  }
  d += kHevcQmCommands * 18;
  // HCP_PIC_STATE.
  CHECK(d[0] == 0x73900027u);
  CHECK(d[1] == (7u | (7u << 16)));
  CHECK(d[2] == 0x200008c8u);   // LCU 32 (2 << 2), max TU 32 (3 << 6), max PCM 32 (2 << 10, PCM off), 4:2:0 (1 << 29)
  CHECK(d[3] == (2u << 20));    // Log2 Max Transform Skip Size 2
  CHECK(d[4] == 0x4aca068u);    // SAO, CU QP delta + depth 1, sign hiding, loop filter across tiles (inferred), weights, top, AMP, strong
  CHECK(d[5] == 0x772ba1u);     // Cb +1, Cr -3 (0x1d), intra depth 2, inter 1, PCM depths 7 / 7, 8-bit
  for (uint32_t i = 6; i < 41; ++i) CHECK(d[i] == 0);
}

void test_scaling_lists() {
  const XeHpgIdentity id = dg2();
  Rig rig;
  HevcPictureParams p = picture();
  p.scaling_list = true;
  memset(&p.scaling, 16, sizeof(p.scaling));
  p.scaling.list4x4[4][1] = 20;      // inter Cb, diagonal position 1 = raster 4
  p.scaling.list8x8[0][3] = 25;      // intra Y 8x8, position 3 = raster 16
  p.scaling.list16x16[2][63] = 26;   // intra Cr 16x16, position 63 = raster 63
  p.scaling.dc16x16[5] = 30;         // inter Cr 16x16 DC
  p.scaling.list32x32[1][3] = 40;    // inter Y 32x32, raster 16
  p.scaling.dc32x32[1] = 41;
  p.scaling.dc32x32[0] = 7;
  static uint32_t space[kSpace];
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  CHECK(emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint32_t* q = space + start + 12 + 10 + 121 + 29;
  auto marked = [&](uint32_t n, uint32_t* where) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < (n < 6 ? 16u : 64u); ++i)
      if (qm_byte(q + n * 18, i) != 16) {
        ++count;
        *where = i;
      }
    return count;
  };
  uint32_t at = 0;
  CHECK(marked(4, &at) == 1 && at == 4 && qm_byte(q + 4 * 18, 4) == 20);
  CHECK(marked(6, &at) == 1 && at == 16 && qm_byte(q + 6 * 18, 16) == 25);
  CHECK(marked(14, &at) == 1 && at == 63 && qm_byte(q + 14 * 18, 63) == 26);
  CHECK(marked(19, &at) == 1 && at == 16 && qm_byte(q + 19 * 18, 16) == 40);
  CHECK(q[17 * 18 + 1] == (1u | (2u << 1) | (2u << 3) | (30u << 5)));
  CHECK(q[19 * 18 + 1] == (1u | (3u << 1) | (41u << 5)) && q[18 * 18 + 1] == ((3u << 1) | (7u << 5)));
  CHECK(q[12 * 18 + 1] == ((2u << 1) | (16u << 5)));
  for (uint32_t n = 0; n < 20; ++n) {
    if (n == 4 || n == 6 || n == 14 || n == 19) continue;
    CHECK(marked(n, &at) == 0);
  }
  // A zero factor is against 7.4.5.
  p.scaling.list16x16[1][9] = 0;
  const uint64_t before = w.count();
  XeHpgVideoFrame g(id, w, setup());
  CHECK(g.begin() == XeHpgStatus::Ok);
  const uint64_t begun = w.count();
  CHECK(emit_hevc_picture(g, w, p, rig.view(), rig.target) == XeHpgStatus::BadArgument && w.count() == begun && begun > before);
}

void test_range_extension_picture() {
  // 4:2:2 10-bit with PCM, tiles off, the range-extension tools and chroma QP offset lists.
  HevcPictureParams p = picture();
  p.chroma_format_idc = 2;
  p.bit_depth_luma_minus8 = 2;
  p.bit_depth_chroma_minus8 = 2;
  p.pcm = true;
  p.pcm_sample_bit_depth_luma_minus1 = 9;
  p.pcm_sample_bit_depth_chroma_minus1 = 8;
  p.log2_min_pcm_luma_coding_block_size_minus3 = 0;
  p.log2_diff_max_min_pcm_luma_coding_block_size = 1;
  p.pcm_loop_filter_disabled = true;
  p.sps_range_extension = true;
  p.transform_skip = true;
  p.transform_skip_rotation = p.transform_skip_context = p.implicit_rdpcm = p.explicit_rdpcm = true;
  p.intra_smoothing_disabled = p.high_precision_offsets = p.persistent_rice_adaptation = p.cabac_bypass_alignment = true;
  p.log2_max_transform_skip_block_size_minus2 = 3;
  p.cross_component_prediction = true;
  p.chroma_qp_offset_list = true;
  p.diff_cu_chroma_qp_offset_depth = 2;
  p.chroma_qp_offset_list_len_minus1 = 5;
  const int8_t cb[6] = {-12, -1, 0, 1, 5, 12}, cr[6] = {12, 3, -3, -7, 0, -12};
  memcpy(p.cb_qp_offset_list, cb, 6);
  memcpy(p.cr_qp_offset_list, cr, 6);
  p.init_qp_minus26 = -38;   // -(26 + 12): the lowest for 10-bit
  uint32_t pic[41] = {};
  CHECK(encode_hevc_pic_state(p, ArrayView<uint32_t>(pic, 41)) == XeHpgStatus::Ok);
  CHECK(pic[2] == (0x8u | 0xc0u | (0u << 8) | (1u << 10) | (5u << 20) | (2u << 24) | (1u << 28) | (2u << 29)));
  CHECK(pic[3] == ((1u << 19) | (5u << 20) | (1u << 23) | 0xfc000000u | (1u << 24) | (1u << 25)));
  CHECK((pic[4] & ((1u << 4) | (1u << 8) | (1u << 22))) == ((1u << 4) | (1u << 8) | (1u << 22)));
  CHECK((pic[5] >> 16) == (8u | (9u << 4) | (2u << 8) | (2u << 11)));
  uint32_t want32 = 0, want33 = 0;
  for (uint32_t i = 0; i < 6; ++i) {
    want32 |= (static_cast<uint32_t>(cb[i]) & 0x1fu) << (5 * i);
    want33 |= (static_cast<uint32_t>(cr[i]) & 0x1fu) << (5 * i);
  }
  CHECK(pic[32] == want32 && pic[33] == want33);
  // Field picture (bottom): Field Pic 4.20 on, Top Field 4.21 off.
  p.field_pic = p.bottom_field = true;
  CHECK(encode_hevc_pic_state(p, ArrayView<uint32_t>(pic, 41)) == XeHpgStatus::Ok);
  CHECK((pic[4] & (3u << 20)) == (1u << 20));
  // The surface of 4:2:2 10-bit is the packed Y210 (8): no chroma row, pitch at least 4 bytes per pixel, alpha 0xffff; 12-bit 0xfff0.
  const XeHpgIdentity id = dg2();
  Rig rig;
  p.field_pic = p.bottom_field = false;
  rig.target.output = HevcSurface{0x10'0000, 256, 0, false};
  static uint32_t space[kSpace];
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok);
  uint64_t at = w.count();
  CHECK(emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  CHECK(space[at + 12 + 1] == 255u && space[at + 12 + 2] == (8u << 27) && space[at + 12 + 3] == 0xffffu);
  CHECK(space[at + 12 + 5 + 3] == 0xffffu && (space[at + 12 + 10 + 3] >> 13) == 0);   // linear: no tiled resource mode
  rig.target.output.pitch = 255;   // 64 pixels of 4 bytes do not fit
  XeHpgVideoFrame g(id, w, setup());
  CHECK(g.begin() == XeHpgStatus::Ok);
  at = w.count();
  CHECK(emit_hevc_picture(g, w, p, rig.view(), rig.target) == XeHpgStatus::BadArgument && w.count() == at);
  rig.target.output = HevcSurface{0x10'0000, 256, 64, false};   // a chroma row on a packed format
  CHECK(emit_hevc_picture(g, w, p, rig.view(), rig.target) == XeHpgStatus::BadArgument && w.count() == at);
  // 4:4:4 12-bit: Y416 (12), 8 bytes per pixel, alpha 0xfff0.
  p.chroma_format_idc = 3;
  p.bit_depth_luma_minus8 = 4;
  p.bit_depth_chroma_minus8 = 4;
  p.init_qp_minus26 = 0;
  rig.target.output = HevcSurface{0x10'0000, 512, 0, false};
  CHECK(emit_hevc_picture(g, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  CHECK(space[at + 12 + 2] == (12u << 27) && space[at + 12 + 3] == 0xfff0u);
}

void test_tile_state() {
  HevcPictureParams p = picture();
  p.width = 256;
  p.height = 128;
  p.log2_diff_max_min_luma_coding_block_size = 1;   // CTB 16: 16 x 8 CTBs
  p.log2_diff_max_min_luma_transform_block_size = 2;
  p.max_transform_hierarchy_depth_intra = 2;
  p.tiles = true;
  p.num_tile_columns_minus1 = 2;
  p.num_tile_rows_minus1 = 1;
  p.uniform_spacing = false;
  p.column_width_minus1[0] = 4;
  p.column_width_minus1[1] = 5;
  p.row_height_minus1[0] = 3;
  p.loop_filter_across_tiles = false;
  uint32_t bounds[32] = {}, count = 0;
  CHECK(hevc_tile_bounds(p, true, bounds, &count) && count == 3 && bounds[0] == 0 && bounds[1] == 5 && bounds[2] == 11 && bounds[3] == 16);
  CHECK(hevc_tile_bounds(p, false, bounds, &count) && count == 2 && bounds[1] == 4 && bounds[2] == 8);
  uint32_t t[17] = {};
  CHECK(encode_hevc_tile_state(p, ArrayView<uint32_t>(t, 17)) == XeHpgStatus::Ok);
  CHECK(t[0] == 0x7391000fu && t[1] == (1u | (2u << 5)) && t[2] == (0u | (5u << 8) | (11u << 16) | (16u << 24)));
  CHECK(t[3] == 0 && t[6] == 0 && t[7] == (0u | (4u << 8) | (8u << 16)) && t[8] == 0 && t[13] == 0 && t[14] == 0 && t[15] == 0 && t[16] == 0);
  uint32_t pic[41] = {};
  CHECK(encode_hevc_pic_state(p, ArrayView<uint32_t>(pic, 41)) == XeHpgStatus::Ok);
  CHECK((pic[4] & ((1u << 15) | (1u << 17))) == (1u << 17));   // tiling on, loop filter across tiles off
  CHECK(hevc_picture_dwords(p) == kHevcPictureDwords + kHevcTileStateDwords);
  // A last column that would be empty, more columns than CTBs, tiles on with one tile: refused.
  p.column_width_minus1[1] = 10;
  CHECK(encode_hevc_tile_state(p, ArrayView<uint32_t>(t, 17)) == XeHpgStatus::BadArgument);
  p.column_width_minus1[1] = 5;
  p.num_tile_columns_minus1 = 0;
  p.num_tile_rows_minus1 = 0;
  CHECK(encode_hevc_tile_state(p, ArrayView<uint32_t>(t, 17)) == XeHpgStatus::BadArgument);
  // 16384 x 16384 at CTB 16 (1024 x 1024 CTBs), 20 x 22 uniform tiles: positions (i * 1024) / n with the two MSBs; the ends (1024)
  // cannot be held and are left out.
  p.width = p.height = 16384;
  p.uniform_spacing = true;
  p.num_tile_columns_minus1 = 19;
  p.num_tile_rows_minus1 = 21;
  CHECK(encode_hevc_tile_state(p, ArrayView<uint32_t>(t, 17)) == XeHpgStatus::Ok);
  CHECK(t[1] == (21u | (19u << 5)));
  for (uint32_t i = 0; i < 20; ++i) {
    const uint32_t v = (i * 1024) / 20;
    CHECK(((t[2 + i / 4] >> (8 * (i % 4))) & 0xffu) == (v & 0xffu));
    const uint64_t msb = uint64_t{t[13]} | (uint64_t{t[14]} << 32);
    CHECK(((msb >> (2 * i)) & 3u) == (v >> 8));
  }
  for (uint32_t i = 0; i < 24; ++i) {
    const uint32_t v = i <= 21 ? (i * 1024) / 22 : 0u;
    CHECK(((t[7 + i / 4] >> (8 * (i % 4))) & 0xffu) == (v & 0xffu));
    if (i < 22) {
      const uint64_t msb = uint64_t{t[15]} | (uint64_t{t[16]} << 32);
      CHECK(((msb >> (2 * i)) & 3u) == (v >> 8));
    }
  }
  p.num_tile_columns_minus1 = 20;   // 21 columns
  CHECK(encode_hevc_tile_state(p, ArrayView<uint32_t>(t, 17)) == XeHpgStatus::BadArgument);
  uint32_t short_out[16] = {};
  p.num_tile_columns_minus1 = 2;
  CHECK(encode_hevc_tile_state(p, ArrayView<uint32_t>(short_out, 16)) == XeHpgStatus::BadArgument);
}

void test_b_slice() {
  const XeHpgIdentity id = dg2();
  Rig rig;
  const HevcPictureParams p = picture();
  static uint32_t space[kSpace];
  memset(space, 0, sizeof(space));
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  const HevcSliceParams s = b_slice();
  const ArrayView<const HevcSliceParams> slices(&s, 1);
  CHECK(f.begin() == XeHpgStatus::Ok);
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, slices) == XeHpgStatus::NotReady);   // before the pipe-mode select
  CHECK(emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, slices) == XeHpgStatus::Ok);
  CHECK(w.count() - start == 13u + 2 * 18 + 2 * 42 + 3 && hevc_slice_dwords(p, rig.view(), rig.target, slices) == w.count() - start);
  const uint32_t* d = space + start;
  // HCP_SLICE_STATE.
  CHECK(d[0] == 0x7394000bu && d[1] == 0 && d[2] == 0);
  CHECK(d[3] == 0x305f6e4u);   // B, last slice, TMVP, QP 27, Cb -1, Cr +2, last of tile and of tile column
  CHECK(d[4] == 0x55a345eu);   // tc -1, beta 2, across slices, SAO luma, mvd L1 zero, not low delay, from L1, denominators 3 / 2,
                               // CABAC init, max merge index 2, collocated index 1 (list 1 entry 0 = slot 1)
  CHECK(d[5] == 10 && d[6] == 0 && d[7] == 0 && d[8] == 0 && d[9] == 0 && d[10] == 0 && d[11] == 0 && d[12] == 0);
  d += 13;
  // HCP_REF_IDX_STATE list 0 (two entries: slot 0 POC 4 -> tb 4, top; slot 2 long-term POC 0 -> tb 8) and list 1 (slot 1 POC 12 ->
  // tb -4).
  CHECK(d[0] == 0x73920010u && d[1] == (0u | (1u << 1)) && d[2] == 0x8004u && d[3] == 0xa208u);
  for (uint32_t i = 4; i < 18; ++i) CHECK(d[i] == 0);
  CHECK(d[18] == 0x73920010u && d[19] == 1u && d[20] == 0x81fcu);
  for (uint32_t i = 21; i < 36; ++i) CHECK(d[i] == 0);
  d += 36;
  // HCP_WEIGHTOFFSET_STATE list 0: luma (weight 5, offset -3 with MSB 0xff), chroma (Cb: weight +2, ChromaOffset -54; Cr: -1, +12),
  // the MSB bytes of entry 0 in ext dword 34; entry 1 all zero.
  CHECK(d[0] == 0x73930028u && d[1] == 0 && d[2] == 0xff00fd05u && d[3] == 0);
  CHECK(d[18] == 0x0cffca02u && d[19] == 0 && d[34] == 0x000000ffu && d[35] == 0);
  CHECK(hevc_chroma_offset(p, s, 0, 0, 0) == -54 && hevc_chroma_offset(p, s, 0, 0, 1) == 12 && hevc_chroma_offset(p, s, 0, 1, 0) == 0);
  CHECK(d[42] == 0x73930028u && d[43] == 1);
  for (uint32_t i = 44; i < 84; ++i) CHECK(d[i] == 0);
  d += 84;
  // HCP_BSD_OBJECT: the NAL unit's 200 bytes at 0x20 from the bitstream base (0x10 into its page).
  CHECK(d[0] == 0x73a00001u && d[1] == 200 && d[2] == 0x30);
  CHECK(f.end() == XeHpgStatus::Ok);
}

void test_chroma_offset_rules() {
  HevcPictureParams p = picture();
  HevcSliceParams s = b_slice();
  // Clipped to [-128, 127] (7-56): weight 4 + 127, offset -512.
  s.delta_chroma_log2_weight_denom = -1;
  s.delta_chroma_weight[0][1][0] = 127;
  s.delta_chroma_offset[0][1][0] = -512;
  CHECK(hevc_chroma_offset(p, s, 0, 1, 0) == -128);
  s.delta_chroma_weight[0][1][0] = -128;
  s.delta_chroma_offset[0][1][0] = 511;
  CHECK(hevc_chroma_offset(p, s, 0, 1, 0) == 127);
  // High precision 10-bit: half range 512.
  p.high_precision_offsets = true;
  p.bit_depth_chroma_minus8 = 2;
  s.delta_chroma_weight[0][1][0] = 0;
  s.delta_chroma_offset[0][1][0] = 300;
  CHECK(hevc_chroma_offset(p, s, 0, 1, 0) == 300);
  CHECK(hevc_chroma_offset(p, s, 2, 0, 0) == 0 && hevc_chroma_offset(p, s, 0, 15, 0) == 0 && hevc_chroma_offset(p, s, 0, 0, 2) == 0);
}

// The 256x128 CTB-16 picture of test_tile_state with its 3 x 2 tiles.
HevcPictureParams tiled_picture(bool wpp) {
  HevcPictureParams p = picture();
  p.width = 256;
  p.height = 128;
  p.log2_diff_max_min_luma_coding_block_size = 1;
  p.log2_diff_max_min_luma_transform_block_size = 2;
  p.tiles = true;
  p.num_tile_columns_minus1 = 2;
  p.num_tile_rows_minus1 = 1;
  p.uniform_spacing = false;
  p.column_width_minus1[0] = 4;
  p.column_width_minus1[1] = 5;
  p.row_height_minus1[0] = 3;
  p.entropy_coding_sync = wpp;
  return p;
}

void check_piece(const uint32_t* d, uint32_t x, uint32_t y, uint32_t nx, uint32_t ny, bool last, bool column, bool split, uint32_t header,
                 uint32_t offset, uint32_t bytes, int line) {
  const bool ok = d[0] == 0x7394000bu && d[1] == (x | (y << 16)) && d[2] == (nx | (ny << 16)) && ((d[3] >> 2) & 1u) == (last ? 1u : 0u) &&
                  ((d[3] >> 24) & 1u) == 1u && ((d[3] >> 25) & 1u) == (column ? 1u : 0u) && (d[7] & 1u) == (split ? 1u : 0u) &&
                  d[5] == header && d[11] == 0 && d[13] == 0x73a00001u && d[14] == bytes && d[15] == offset;
  if (!ok) printf("piece at line %d: %08x %08x %08x %08x %08x %08x | %08x %08x\n", line, d[1], d[2], d[3], d[5], d[7], d[11], d[14], d[15]);
  CHECK(ok);
}

void test_multi_tile_slice() {
  const XeHpgIdentity id = dg2();
  Rig rig(256, 128);
  const HevcPictureParams p = tiled_picture(false);
  HevcSliceParams s;
  s.slice_type = 2;
  s.data_offset = 0x40;
  s.data_bytes = 300;
  s.header_bytes = 12;
  s.header_emulation_bytes = 2;
  const uint32_t entries[5] = {9, 19, 29, 39, 49};
  s.entry_point_offsets_minus1 = ArrayView<const uint32_t>(entries, 5);
  static uint32_t space[kSpace];
  memset(space, 0, sizeof(space));
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok && emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  const ArrayView<const HevcSliceParams> slices(&s, 1);
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, slices) == XeHpgStatus::Ok);
  CHECK(w.count() - start == 6u * 16 && hevc_slice_dwords(p, rig.view(), rig.target, slices) == 6u * 16);
  const uint32_t* d = space + start;
  // One I slice over six tiles: (0,0) (5,0) (11,0) / (0,4) (5,4) (11,4); 14 + 10, 20, 30, 40, 50 bytes and the rest (136).
  check_piece(d + 0, 0, 0, 5, 0, false, false, false, 12, 0x50, 24, __LINE__);
  check_piece(d + 16, 5, 0, 11, 0, false, false, true, 0, 0x50 + 24, 20, __LINE__);
  check_piece(d + 32, 11, 0, 0, 4, false, false, true, 0, 0x50 + 44, 30, __LINE__);
  check_piece(d + 48, 0, 4, 5, 4, false, true, true, 0, 0x50 + 74, 40, __LINE__);
  check_piece(d + 64, 5, 4, 11, 4, false, true, true, 0, 0x50 + 114, 50, __LINE__);
  check_piece(d + 80, 11, 4, 0, 0, true, true, true, 0, 0x50 + 164, 136, __LINE__);

  // A wrong number of entry points, or entry points that leave the last tile no data: refused, nothing written.
  const uint64_t at = w.count();
  s.entry_point_offsets_minus1 = ArrayView<const uint32_t>(entries, 4);
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, slices) == XeHpgStatus::BadArgument && w.count() == at);
  CHECK(hevc_slice_dwords(p, rig.view(), rig.target, slices) == 0);
  const uint32_t big[5] = {9, 19, 29, 39, 185};   // 14 + 286 = all 300 bytes: the last tile would be empty
  s.entry_point_offsets_minus1 = ArrayView<const uint32_t>(big, 5);
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, slices) == XeHpgStatus::BadArgument && w.count() == at);

  // With wavefronts each tile has one substream per CTB row (4): 24 substreams, a tile's bytes are its four.
  const HevcPictureParams q = tiled_picture(true);
  uint32_t rows[23];
  for (uint32_t i = 0; i < 23; ++i) rows[i] = i;   // substream i has i + 1 bytes
  s.data_bytes = 600;
  s.entry_point_offsets_minus1 = ArrayView<const uint32_t>(rows, 23);
  XeHpgVideoFrame g(id, w, setup());
  CHECK(g.begin() == XeHpgStatus::Ok && emit_hevc_picture(g, w, q, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint32_t start2 = static_cast<uint32_t>(w.count());
  CHECK(emit_hevc_slices(g, w, q, rig.view(), rig.target, slices) == XeHpgStatus::Ok);
  d = space + start2;
  // Tile k holds substreams 4k..4k+3: 4 * (4k + 1) + 6 bytes; the first also the 14 header bytes; the last the rest.
  uint32_t offset = 0x50;
  for (uint32_t k = 0; k < 6; ++k) {
    uint32_t bytes = 0;
    for (uint32_t j = 0; j < 4; ++j) bytes += 4 * k + j + 1;
    if (k == 0) bytes += 14;
    if (k == 5) bytes = 600 - (offset - 0x50);
    const uint32_t tx = k % 3, ty = k / 3;
    const uint32_t cols[4] = {0, 5, 11, 16};
    const uint32_t nx = k == 5 ? 0u : cols[(k + 1) % 3], ny = k == 5 ? 0u : ((k + 1) / 3) * 4;
    check_piece(d + 16 * k, cols[tx], ty * 4, nx, ny, k == 5, ty == 1, k != 0, k == 0 ? 12u : 0u, offset, bytes, __LINE__);
    offset += bytes;
  }
  s.entry_point_offsets_minus1 = ArrayView<const uint32_t>(rows, 5);   // the tile count, not the row count
  const uint64_t at2 = w.count();
  CHECK(emit_hevc_slices(g, w, q, rig.view(), rig.target, slices) == XeHpgStatus::BadArgument && w.count() == at2);
}

void test_slices_in_tiles() {
  // Two slices per tile in the first tile, then one slice per remaining tile; a slice that starts inside a tile but runs on into the
  // next is refused.
  const XeHpgIdentity id = dg2();
  Rig rig(256, 128);
  const HevcPictureParams p = tiled_picture(false);
  HevcSliceParams s[7];
  const uint32_t addresses[7] = {0, 2 * 16, 5, 11, 64, 69, 75};   // (0,0), (0,2) still in tile 0, then tiles 1..5
  for (uint32_t i = 0; i < 7; ++i) {
    s[i].slice_type = 2;
    s[i].slice_segment_address = addresses[i];
    s[i].data_offset = 100 * i;
    s[i].data_bytes = 50;
    s[i].header_bytes = 5;
  }
  static uint32_t space[kSpace];
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok && emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, ArrayView<const HevcSliceParams>(s, 7)) == XeHpgStatus::Ok);
  const uint32_t* d = space + start;
  CHECK(w.count() - start == 7u * 16);
  CHECK(((d[3] >> 24) & 1u) == 0 && d[2] == (0u | (2u << 16)));          // the first slice is not the last of its tile
  CHECK(((d[16 + 3] >> 24) & 1u) == 1 && d[16 + 2] == 5u);                // the second ends tile 0; next starts at (5,0)
  CHECK(((d[6 * 16 + 3] >> 24) & 3u) == 3 && ((d[6 * 16 + 3] >> 2) & 1u) == 1);   // last of tile, of its column, of the picture
  CHECK(((d[4 * 16 + 3] >> 25) & 1u) == 1 && ((d[3 * 16 + 3] >> 25) & 1u) == 0);
  // Tile-scan order: (5,0) is in tile 1, which comes after tile 0's (0,2); (0,2) before (0,1) is out of order.
  s[1].slice_segment_address = 16;
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, ArrayView<const HevcSliceParams>(s, 7)) == XeHpgStatus::Ok);
  HevcSliceParams bad[3] = {s[0], s[2], s[1]};   // tile 1 before (0,1) of tile 0
  const uint64_t at = w.count();
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, ArrayView<const HevcSliceParams>(bad, 3)) == XeHpgStatus::BadArgument &&
        w.count() == at);
  // A segment from (0,2) over tiles 0 and 1 holds tile 0 only in part.
  HevcSliceParams partial[2] = {s[0], s[1]};
  partial[1].slice_segment_address = 32;
  HevcSliceParams partial3[3] = {partial[0], partial[1], s[3]};
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, ArrayView<const HevcSliceParams>(partial3, 3)) == XeHpgStatus::BadArgument &&
        w.count() == at);
}

void test_dependent_and_collocated() {
  const XeHpgIdentity id = dg2();
  Rig rig(128, 64);
  HevcPictureParams p = picture();
  p.weighted_pred = p.weighted_bipred = false;
  p.width = 128;   // 4 x 2 CTBs of 32
  HevcSliceParams s[4];
  // 0: P with TMVP from slot 2 (list 0 entry 1), low delay; 1: a dependent segment of it; 2: an I slice (repeats slot 2, from L0);
  // 3: a B slice without TMVP (repeats it too).
  s[0].slice_type = 1;
  s[0].temporal_mvp = true;
  s[0].num_ref_idx_l0_active_minus1 = 1;
  s[0].ref_list[0][0] = 0;
  s[0].ref_list[0][1] = 2;
  s[0].collocated_ref_idx = 1;
  s[0].collocated_from_l0 = false;   // ignored for P (inferred 1)
  s[1] = s[0];
  s[1].slice_segment_address = 2;
  s[1].dependent_slice_segment = true;
  s[2].slice_type = 2;
  s[2].slice_segment_address = 4;
  s[2].collocated_from_l0 = false;
  s[3].slice_type = 0;
  s[3].slice_segment_address = 6;
  s[3].ref_list[0][0] = 0;
  s[3].ref_list[1][0] = 0;
  s[3].collocated_from_l0 = false;
  for (uint32_t i = 0; i < 4; ++i) {
    s[i].data_offset = 64 * i;
    s[i].data_bytes = 60;
    s[i].header_bytes = 4;
  }
  static uint32_t space[kSpace];
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok && emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, ArrayView<const HevcSliceParams>(s, 4)) == XeHpgStatus::Ok);
  const uint32_t* d = space + start;
  const uint32_t p_len = 13 + 18 + 3, i_len = 16;
  CHECK(w.count() - start == 2 * p_len + i_len + 13 + 36 + 3);
  // Slice 0: low delay (POC 4 and 0 before 8), from L0, collocated index 2; positions (0,0) -> (2,0).
  CHECK(((d[4] >> 14) & 3u) == 3u && ((d[4] >> 26) & 7u) == 2u && d[2] == 2u && d[11] == 0 && ((d[3] >> 4) & 1u) == 0);
  // Slice 1: dependent, original start (0,0).
  const uint32_t* e = d + p_len;
  CHECK(((e[3] >> 4) & 1u) == 1u && e[1] == 2u && e[11] == 0 && e[2] == (0u | (1u << 16)));
  // Slice 2 (I): the first inter slice's choice, from L0, index 2; its own original start (0,1).
  const uint32_t* g = e + p_len;
  CHECK(((g[4] >> 15) & 1u) == 1u && ((g[4] >> 26) & 7u) == 2u && ((g[4] >> 14) & 1u) == 0 && g[11] == (0u | (1u << 16)));
  CHECK(g[13] == 0x73a00001u);   // no lists for I
  // Slice 3 (B without TMVP): repeats from L0 / 2, has both lists.
  const uint32_t* h = g + i_len;
  CHECK(((h[4] >> 15) & 1u) == 1u && ((h[4] >> 26) & 7u) == 2u && h[13] == 0x73920010u && h[31] == 0x73920010u && h[32] == 1u);
  CHECK(((h[3] >> 2) & 1u) == 1u && h[2] == 0);
}

struct Refusal {
  const char* what;
  void (*change)(HevcPictureParams&, HevcSliceParams&, Rig&);
  XeHpgStatus want;
};

const Refusal kPictureRefusals[] = {
    {"monochrome", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.chroma_format_idc = 0; }, XeHpgStatus::Unsupported},
    {"separate planes", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.separate_colour_plane = true; }, XeHpgStatus::Unsupported},
    {"extended precision", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.extended_precision_processing = true; }, XeHpgStatus::Unsupported},
    {"scc", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.scc_extension = true; }, XeHpgStatus::Unsupported},
    {"bit depth 13", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.bit_depth_chroma_minus8 = 5; }, XeHpgStatus::BadArgument},
    {"ctb 128", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.log2_diff_max_min_luma_coding_block_size = 4; }, XeHpgStatus::BadArgument},
    {"ctb 8", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.log2_diff_max_min_luma_coding_block_size = 0; }, XeHpgStatus::BadArgument},
    {"min tb = min cb", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.log2_min_luma_transform_block_size_minus2 = 1; }, XeHpgStatus::BadArgument},
    {"max tb 64", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.log2_diff_max_min_luma_transform_block_size = 4; }, XeHpgStatus::BadArgument},
    {"hierarchy depth", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.max_transform_hierarchy_depth_intra = 4; }, XeHpgStatus::BadArgument},
    {"width not min cb", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.width = 60; }, XeHpgStatus::BadArgument},
    {"width 0", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.width = 0; }, XeHpgStatus::BadArgument},
    {"height too big", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.height = 16392; }, XeHpgStatus::BadArgument},
    {"pcm size", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.pcm = true; p.log2_diff_max_min_pcm_luma_coding_block_size = 3; }, XeHpgStatus::BadArgument},
    {"pcm depth", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.pcm = true; p.pcm_sample_bit_depth_luma_minus1 = 8; }, XeHpgStatus::BadArgument},
    {"qp delta depth", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.diff_cu_qp_delta_depth = 3; }, XeHpgStatus::BadArgument},
    {"init qp", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.init_qp_minus26 = -27; }, XeHpgStatus::BadArgument},
    {"pps cb offset", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.pps_cb_qp_offset = 13; }, XeHpgStatus::BadArgument},
    {"merge level", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.log2_parallel_merge_level_minus2 = 4; }, XeHpgStatus::BadArgument},
    {"tile columns", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.tiles = true; p.num_tile_columns_minus1 = 2; }, XeHpgStatus::BadArgument},
    {"skip size", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.log2_max_transform_skip_block_size_minus2 = 4; }, XeHpgStatus::BadArgument},
    {"qp list length", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.chroma_qp_offset_list = true; p.chroma_qp_offset_list_len_minus1 = 6; }, XeHpgStatus::BadArgument},
    {"qp list value", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.chroma_qp_offset_list = true; p.cr_qp_offset_list[0] = -13; }, XeHpgStatus::BadArgument},
    {"sao scale 8-bit", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.log2_sao_offset_scale_luma = 1; }, XeHpgStatus::BadArgument},
    {"bottom frame", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.bottom_field = true; }, XeHpgStatus::BadArgument},
    {"zero dc", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.scaling_list = true; memset(&p.scaling, 16, sizeof(p.scaling)); p.scaling.dc32x32[1] = 0; }, XeHpgStatus::BadArgument},
    {"output unaligned", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.output.address += 32; }, XeHpgStatus::BadArgument},
    {"pitch", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.output.pitch = 63; }, XeHpgStatus::BadArgument},
    {"uv row", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.output.uv_row = 68; }, XeHpgStatus::BadArgument},
    {"uv row short", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.output.uv_row = 56; }, XeHpgStatus::BadArgument},
    {"mocs", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.mocs = 128; }, XeHpgStatus::BadArgument},
    {"sao line short", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.sao_line.bytes = 64; }, XeHpgStatus::BadArgument},
    {"mv short", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.mv_buffer.bytes = 255; }, XeHpgStatus::BadArgument},
    {"store missing", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.intra_left_recon_column.address = 0; }, XeHpgStatus::BadArgument},
    {"bitstream empty", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.bitstream.bytes = 0; }, XeHpgStatus::BadArgument},
    {"bitstream at top", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.bitstream = VideoBuffer{(1ull << 48) - 40, 50}; }, XeHpgStatus::BadArgument},
    {"bitstream 512 MiB", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.target.bitstream.bytes = 1u << 29; }, XeHpgStatus::BadArgument},
    {"ref is output", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.refs[1].surface = r.target.output.address; }, XeHpgStatus::BadArgument},
    {"ref unaligned", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.refs[2].mv_buffer += 8; }, XeHpgStatus::BadArgument},
    {"ref bottom frame", [](HevcPictureParams&, HevcSliceParams&, Rig& r) { r.refs[0].bottom_field = true; }, XeHpgStatus::BadArgument},
};

const Refusal kSliceRefusals[] = {
    {"slice type 3", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.slice_type = 3; }, XeHpgStatus::BadArgument},
    {"first not at 0", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.slice_segment_address = 1; }, XeHpgStatus::BadArgument},
    {"first dependent", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.dependent_slice_segment = true; }, XeHpgStatus::BadArgument},
    {"data empty", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.data_bytes = 0; }, XeHpgStatus::BadArgument},
    {"data past end", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.data_bytes = 1000 - 0x20 + 1; }, XeHpgStatus::BadArgument},
    {"header is all", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.header_bytes = 199; }, XeHpgStatus::BadArgument},
    {"qp 52", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.slice_qp_delta = 28; }, XeHpgStatus::BadArgument},
    {"qp -1 at 8 bit", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.slice_qp_delta = -25; }, XeHpgStatus::BadArgument},
    {"cb sum", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.slice_cb_qp_offset = 12; }, XeHpgStatus::BadArgument},
    {"cr", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.slice_cr_qp_offset = -13; }, XeHpgStatus::BadArgument},
    {"cu chroma without list", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.cu_chroma_qp_offset = true; }, XeHpgStatus::BadArgument},
    {"beta", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.beta_offset_div2 = 7; }, XeHpgStatus::BadArgument},
    {"tc", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.tc_offset_div2 = -7; }, XeHpgStatus::BadArgument},
    {"merge", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.five_minus_max_num_merge_cand = 5; }, XeHpgStatus::BadArgument},
    {"sao without sps", [](HevcPictureParams& p, HevcSliceParams&, Rig&) { p.sample_adaptive_offset = false; }, XeHpgStatus::BadArgument},
    {"16 refs", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.num_ref_idx_l0_active_minus1 = 15; }, XeHpgStatus::BadArgument},
    {"slot 8", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.ref_list[1][0] = 8; }, XeHpgStatus::BadArgument},
    {"empty slot", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.ref_list[0][1] = 5; }, XeHpgStatus::BadArgument},
    {"collocated index", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.collocated_ref_idx = 1; }, XeHpgStatus::BadArgument},
    {"luma denom", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.luma_log2_weight_denom = 8; }, XeHpgStatus::BadArgument},
    {"chroma denom", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.delta_chroma_log2_weight_denom = -4; }, XeHpgStatus::BadArgument},
    {"luma weight", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.delta_luma_weight[1][0] = 128; }, XeHpgStatus::BadArgument},
    {"luma offset", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.luma_offset[0][1] = 128; }, XeHpgStatus::BadArgument},
    {"chroma weight", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.delta_chroma_weight[0][0][1] = -129; }, XeHpgStatus::BadArgument},
    {"chroma offset", [](HevcPictureParams&, HevcSliceParams& s, Rig&) { s.delta_chroma_offset[1][0][0] = 512; }, XeHpgStatus::BadArgument},
};

void test_refusals() {
  const XeHpgIdentity id = dg2();
  static uint32_t space[kSpace];
  for (const Refusal& r : kPictureRefusals) {
    Rig rig;
    HevcPictureParams p = picture();
    HevcSliceParams s = b_slice();
    r.change(p, s, rig);
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
    XeHpgVideoFrame f(id, w, setup());
    CHECK(f.begin() == XeHpgStatus::Ok);
    const uint64_t at = w.count();
    const XeHpgStatus st = emit_hevc_picture(f, w, p, rig.view(), rig.target);
    if (st != r.want) printf("picture refusal '%s': %s\n", r.what, xehpg_status_name(st));
    CHECK(st == r.want && w.count() == at);
  }
  for (const Refusal& r : kSliceRefusals) {
    Rig rig;
    HevcPictureParams p = picture();
    HevcSliceParams s = b_slice();
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
    XeHpgVideoFrame f(id, w, setup());
    CHECK(f.begin() == XeHpgStatus::Ok && emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
    r.change(p, s, rig);
    const uint64_t at = w.count();
    const XeHpgStatus st = emit_hevc_slices(f, w, p, rig.view(), rig.target, ArrayView<const HevcSliceParams>(&s, 1));
    if (st != r.want) printf("slice refusal '%s': %s\n", r.what, xehpg_status_name(st));
    CHECK(st == r.want && w.count() == at);
    CHECK(hevc_slice_dwords(p, rig.view(), rig.target, ArrayView<const HevcSliceParams>(&s, 1)) == 0);
  }
  // Empty slice list, wrong reference count, single-command buffers of the wrong size.
  Rig rig;
  const HevcPictureParams p = picture();
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok && emit_hevc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  CHECK(emit_hevc_slices(f, w, p, rig.view(), rig.target, ArrayView<const HevcSliceParams>()) == XeHpgStatus::BadArgument);
  CHECK(emit_hevc_picture(f, w, p, ArrayView<const HevcReference>(rig.refs, 7), rig.target) == XeHpgStatus::BadArgument);
  uint32_t small[8] = {};
  CHECK(encode_hevc_pipe_mode_select(ArrayView<uint32_t>(small, 6)) == XeHpgStatus::BadArgument);
  CHECK(encode_hevc_pic_state(p, ArrayView<uint32_t>(small, 8)) == XeHpgStatus::BadArgument);
  uint32_t t[17];
  CHECK(encode_hevc_tile_state(p, ArrayView<uint32_t>(t, 17)) == XeHpgStatus::BadArgument);   // tiles off
}

void test_short_writers() {
  const XeHpgIdentity id = dg2();
  Rig rig(256, 128);
  const HevcPictureParams p = tiled_picture(false);
  static uint32_t space[kSpace];
  // The picture: room for everything but one dword.
  const uint32_t need = video_pipe_mode_dwords(VideoCodec::Hevc) + hevc_picture_dwords(p);
  {
    IntelMemCommandWriter probe(ArrayView<uint32_t>(space, kSpace));
    XeHpgVideoFrame f(id, probe, setup());
    CHECK(f.begin() == XeHpgStatus::Ok);
    const uint64_t begun = probe.count();
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, begun + need - 1));
    XeHpgVideoFrame g(id, w, setup());
    CHECK(g.begin() == XeHpgStatus::Ok);
    CHECK(emit_hevc_picture(g, w, p, rig.view(), rig.target) == XeHpgStatus::NoSpace && w.count() == begun);
    IntelMemCommandWriter w2(ArrayView<uint32_t>(space, begun + need));
    XeHpgVideoFrame h(id, w2, setup());
    CHECK(h.begin() == XeHpgStatus::Ok && emit_hevc_picture(h, w2, p, rig.view(), rig.target) == XeHpgStatus::Ok);
    CHECK(w2.count() == begun + need);
  }
  // The slices: one dword short of hevc_slice_dwords.
  HevcSliceParams s;
  s.slice_type = 2;
  s.data_bytes = 300;
  s.header_bytes = 8;
  const uint32_t entries[5] = {9, 19, 29, 39, 49};
  s.entry_point_offsets_minus1 = ArrayView<const uint32_t>(entries, 5);
  const ArrayView<const HevcSliceParams> slices(&s, 1);
  const uint64_t slice_need = hevc_slice_dwords(p, rig.view(), rig.target, slices);
  CHECK(slice_need == 6 * 16);
  IntelMemCommandWriter probe(ArrayView<uint32_t>(space, kSpace));
  XeHpgVideoFrame f(id, probe, setup());
  CHECK(f.begin() == XeHpgStatus::Ok && emit_hevc_picture(f, probe, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint64_t pictured = probe.count();
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, pictured + slice_need - 1));
  XeHpgVideoFrame g(id, w, setup());
  CHECK(g.begin() == XeHpgStatus::Ok && emit_hevc_picture(g, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  CHECK(emit_hevc_slices(g, w, p, rig.view(), rig.target, slices) == XeHpgStatus::NoSpace && w.count() == pictured);
}

uint32_t g_seed = 0x1234567u;
uint32_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 17;
  g_seed ^= g_seed << 5;
  return g_seed;
}

void test_fuzz() {
  const XeHpgIdentity id = dg2();
  static uint32_t space[kSpace * 4];
  uint32_t accepted = 0;
  for (uint32_t iter = 0; iter < 3000; ++iter) {
    Rig rig(256, 128);
    HevcPictureParams p = (iter & 1) ? tiled_picture((iter & 2) != 0) : picture();
    const uint32_t ctbs = (iter & 1) ? 128u : 4u;
    HevcSliceParams s[6];
    uint32_t entries[6][24];
    const uint32_t count = 1 + next_random() % 6;
    uint32_t address = 0;
    for (uint32_t i = 0; i < count; ++i) {
      HevcSliceParams& x = s[i];
      x.slice_type = static_cast<uint8_t>(next_random() % 4);
      x.slice_segment_address = address;
      address += 1 + next_random() % (ctbs / 2 + 1);
      x.dependent_slice_segment = i > 0 && (next_random() & 3) == 0;
      x.data_offset = next_random() % 700;
      x.data_bytes = 1 + next_random() % 300;
      x.header_bytes = static_cast<uint16_t>(next_random() % 20);
      x.header_emulation_bytes = static_cast<uint16_t>(next_random() % 3);
      x.slice_qp_delta = static_cast<int8_t>(static_cast<int32_t>(next_random() % 60) - 30);
      x.temporal_mvp = (next_random() & 1) != 0;
      x.collocated_from_l0 = (next_random() & 1) != 0;
      x.collocated_ref_idx = static_cast<uint8_t>(next_random() % 3);
      x.num_ref_idx_l0_active_minus1 = static_cast<uint8_t>((next_random() & 15) == 0 ? next_random() % 16 : next_random() % 3);
      x.num_ref_idx_l1_active_minus1 = static_cast<uint8_t>(next_random() % 3);
      for (uint32_t l = 0; l < 2; ++l)
        for (uint32_t e = 0; e < kHevcListEntries; ++e) x.ref_list[l][e] = static_cast<uint8_t>((next_random() & 31) == 0 ? 3u : next_random() % 3);
      x.luma_log2_weight_denom = static_cast<uint8_t>(next_random() % 8);
      x.delta_chroma_log2_weight_denom = static_cast<int8_t>(static_cast<int32_t>(next_random() % 9) - 4);
      for (uint32_t l = 0; l < 2; ++l)
        for (uint32_t e = 0; e < kHevcListEntries; ++e) {
          x.delta_luma_weight[l][e] = static_cast<int16_t>(static_cast<int32_t>(next_random() % 262) - 131);
          x.luma_offset[l][e] = static_cast<int16_t>(static_cast<int32_t>(next_random() % 262) - 131);
          for (uint32_t c = 0; c < 2; ++c) {
            x.delta_chroma_weight[l][e][c] = static_cast<int16_t>(static_cast<int32_t>(next_random() % 262) - 131);
            x.delta_chroma_offset[l][e][c] = static_cast<int16_t>(static_cast<int32_t>(next_random() % 1030) - 515);
          }
        }
      const uint32_t n_entries = next_random() % 24;
      for (uint32_t e = 0; e < n_entries; ++e) entries[i][e] = next_random() % 40;
      x.entry_point_offsets_minus1 = ArrayView<const uint32_t>(entries[i], n_entries);
    }
    // Tile-aligned starts now and then, so that multi-tile segments are reached.
    if ((iter & 1) && (next_random() & 1)) {
      const uint32_t starts[6] = {0, 5, 11, 64, 69, 75};
      for (uint32_t i = 0; i < count; ++i) s[i].slice_segment_address = starts[i];
    }
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, kSpace * 4));
    XeHpgVideoFrame f(id, w, setup());
    if (f.begin() != XeHpgStatus::Ok || emit_hevc_picture(f, w, p, rig.view(), rig.target) != XeHpgStatus::Ok) {
      CHECK(false);
      continue;
    }
    const ArrayView<const HevcSliceParams> list(s, count);
    const uint64_t at = w.count();
    const uint64_t want = hevc_slice_dwords(p, rig.view(), rig.target, list);
    const XeHpgStatus st = emit_hevc_slices(f, w, p, rig.view(), rig.target, list);
    if (st == XeHpgStatus::Ok) {
      ++accepted;
      CHECK(want != 0 && w.count() - at == want);
    } else {
      CHECK(want == 0 && w.count() == at);
    }
  }
  CHECK(accepted > 20);
  printf("fuzz: %u of 3000 slice lists accepted\n", accepted);
}

}  // namespace

int main() {
  test_scans_and_formats();
  test_picture();
  test_scaling_lists();
  test_range_extension_picture();
  test_tile_state();
  test_b_slice();
  test_chroma_offset_rules();
  test_multi_tile_slice();
  test_slices_in_tiles();
  test_dependent_and_collocated();
  test_refusals();
  test_short_writers();
  test_fuzz();
  if (g_failed != 0) {
    printf("IntelXeHpgVideoHevcTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgVideoHevcTest: all checks passed\n");
  return 0;
}
