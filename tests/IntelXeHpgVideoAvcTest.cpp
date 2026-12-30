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

// Host test of the long-format AVC decode commands (IntelXeHpgVideoAvc.cpp, XeHPG.VideoProgramming.md section 3): every picture command
// of a P frame on DG2 worked out by hand from the field tables of XeHPG.CommandsVideo.md, the slice commands of a P, a B (weighted) and
// an I slice with the phantom slice in front, a field picture, MBAFF slice positions, the zig-zag scans, every argument rule (nothing
// written), a writer too short at both steps (nothing written), and the frame order rules.
#include <stdio.h>
#include <string.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAvc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMfxWait = 0x68000100u;

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

// A 64x32 progressive P frame (4 x 2 macroblocks), CAVLC, one reference in slot 3, flat scaling lists except two marked entries.
AvcPictureParams p_frame() {
  AvcPictureParams p;
  p.width_mbs = 4;
  p.height_mbs = 2;
  p.direct_8x8_inference = true;
  p.log2_max_frame_num_minus4 = 2;
  p.log2_max_pic_order_cnt_lsb_minus4 = 3;
  p.pic_init_qp_minus26 = -4;
  p.chroma_qp_index_offset = -2;
  p.second_chroma_qp_index_offset = 3;
  p.num_ref_idx_l0_default_active_minus1 = 0;
  p.deblocking_filter_control_present = true;
  p.frame_num = 5;
  p.top_poc = 10;
  p.bottom_poc = 11;
  memset(&p.scaling, 16, sizeof(p.scaling));
  p.scaling.list4x4[0][2] = 20;   // intra Y, bitstream position 2 = raster 4
  p.scaling.list4x4[4][15] = 30;  // inter Cb, position 15 = raster 15, matrix byte 16 + 15
  p.scaling.list8x8[1][3] = 40;   // inter 8x8, position 3 = raster 16
  return p;
}

struct Rig {
  AvcReference dpb[kAvcFrameStores];
  AvcDecodeTarget target;
  Rig() {
    dpb[3].present = true;
    dpb[3].surface = 0x40'0000;
    dpb[3].mv_buffer = 0x50'0000;
    dpb[3].top_used = dpb[3].bottom_used = true;
    dpb[3].top_poc = 6;
    dpb[3].bottom_poc = 7;
    dpb[5].present = true;
    dpb[5].surface = 0x41'0000;
    dpb[5].mv_buffer = 0x51'0000;
    dpb[5].long_term = true;
    dpb[5].top_used = dpb[5].bottom_used = true;
    dpb[5].top_poc = 2;
    dpb[5].bottom_poc = 3;
    target.output = AvcSurface{0x10'0000, 64, 64, 32, 32, false};
    target.mv_buffer = VideoBuffer{0x20'0000, 4096};
    target.bitstream = VideoBuffer{0x30'0010, 1000};
    target.deblocking_row_store = VideoBuffer{0x21'0000, 4096};
    target.intra_row_store = VideoBuffer{0x22'0000, 4096};
    target.bsd_mpc_row_store = VideoBuffer{0x23'0000, 4096};
    target.mpr_row_store = VideoBuffer{0x24'0000, 4096};
    target.mocs = 3;
  }
  ArrayView<const AvcReference> view() const { return ArrayView<const AvcReference>(dpb, kAvcFrameStores); }
};

VideoFrameSetup setup() {
  VideoFrameSetup s;
  s.codec = VideoCodec::Avc;
  s.status_slot = 0x1'0000'0000ull;
  return s;
}

void test_helpers() {
  CHECK(avc_mfx_slice_type(0) == 0 && avc_mfx_slice_type(1) == 1 && avc_mfx_slice_type(2) == 2);
  CHECK(avc_mfx_slice_type(3) == 0 && avc_mfx_slice_type(4) == 2);   // SP decodes as P, SI as I
  CHECK(avc_mfx_slice_type(5) == 0 && avc_mfx_slice_type(6) == 1 && avc_mfx_slice_type(7) == 2 && avc_mfx_slice_type(8) == 0 &&
        avc_mfx_slice_type(9) == 2);
  CHECK(avc_mfx_slice_type(10) == 0xff);
  CHECK(avc_ref_idx_entry(AvcRefPic{3, false, false}, false) == 0x06);
  CHECK(avc_ref_idx_entry(AvcRefPic{15, true, true}, true) == (1 | 30 | 32 | 64));
  // The zig-zag scans are permutations, with the first steps of 8.5.6 (Table 8-12 / 8-13 frame scans).
  bool seen4[16] = {}, seen8[64] = {};
  for (const uint8_t v : kAvcZigzag4x4) seen4[v] = true;
  for (const uint8_t v : kAvcZigzag8x8) seen8[v] = true;
  bool all = true;
  for (const bool b : seen4) all = all && b;
  for (const bool b : seen8) all = all && b;
  CHECK(all);
  CHECK(kAvcZigzag4x4[2] == 4 && kAvcZigzag4x4[3] == 8 && kAvcZigzag4x4[5] == 2);
  CHECK(kAvcZigzag8x8[3] == 16 && kAvcZigzag8x8[9] == 24 && kAvcZigzag8x8[63] == 63);
}

void test_picture() {
  const XeHpgIdentity id = dg2();
  Rig rig;
  const AvcPictureParams p = p_frame();
  uint32_t space[512] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 512));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(emit_avc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::NotReady);   // before begin
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  CHECK(emit_avc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  CHECK(w.count() - start == video_pipe_mode_dwords(VideoCodec::Avc) + kAvcPictureDwords);
  const uint32_t* d = space + start;
  // MFX_WAIT, MFX_PIPE_MODE_SELECT (AVC 2, decode, post-deblocking bit 9, VLD, long format bit 17), MFX_WAIT.
  CHECK(d[0] == kMfxWait && d[1] == 0x70000003u && d[2] == (2u | (1u << 9) | (1u << 17)) && d[3] == 0 && d[4] == 0 && d[5] == 0);
  CHECK(d[6] == kMfxWait);
  d += 7;
  // MFX_SURFACE_STATE: width-1 at 17:4, height-1 at 31:18; Y-major walk bit 0, pitch-1 at 19:3, interleave bit 27, format 4 at 31:28.
  CHECK(d[0] == 0x70010004u && d[1] == 0 && d[2] == ((63u << 4) | (31u << 18)));
  CHECK(d[3] == (1u | (63u << 3) | (1u << 27) | (4u << 28)) && d[4] == 32 && d[5] == 32);
  d += 6;
  // MFX_PIPE_BUF_ADDR_STATE: the post-deblocking destination at dword 4, attributes MOCS 3 at 6, intra row store 13 (15), deblocking
  // row store 16 (18), references from dword 19 (slot 3 and 5 their own, the empty ones slot 3's), reference attributes at 51.
  CHECK(d[0] == 0x7002003fu && d[1] == 0 && d[3] == 0);
  CHECK(d[4] == 0x10'0000 && d[5] == 0 && d[6] == 3);
  CHECK(d[13] == 0x22'0000 && d[15] == 3 && d[16] == 0x21'0000 && d[18] == 3);
  for (uint32_t i = 0; i < kAvcFrameStores; ++i) {
    const uint32_t want = i == 5 ? 0x41'0000u : 0x40'0000u;
    CHECK(d[19 + 2 * i] == want && d[20 + 2 * i] == 0);
  }
  CHECK(d[51] == 3 && d[52] == 0);
  d += 65;
  // MFX_IND_OBJ_BASE_ADDR_STATE: the bitstream base, MOCS, upper bound (base + bytes).
  CHECK(d[0] == 0x70030018u && d[1] == 0x30'0010 && d[2] == 0 && d[3] == 3 && d[4] == 0x30'0010 + 1000 && d[5] == 0);
  CHECK(d[6] == 0 && d[11] == 0);
  d += 26;
  // MFX_BSP_BUF_BASE_ADDR_STATE: BSD/MPC 1 (3), MPR 4 (6), no bit plane.
  CHECK(d[0] == 0x70040008u && d[1] == 0x23'0000 && d[3] == 3 && d[4] == 0x24'0000 && d[6] == 3 && d[7] == 0);
  d += 10;
  // MFD_AVC_PICID_STATE: remapping disabled.
  CHECK(d[0] == 0x71250008u && d[1] == 1 && d[2] == 0);
  d += 10;
  // MFX_AVC_IMG_STATE: frame size 8, width-1 3, height-1 1 at 23:16; chroma offsets -2 (5-bit 0x1e) at 20:16 and 3 at 28:24;
  // frame MB only bit 2, direct 8x8 bit 4, 4:2:0 at 11:10; trellis chroma disable 5.27; 2 reference frames.
  CHECK(d[0] == 0x71000013u && d[1] == 8 && d[2] == (3u | (1u << 16)));
  CHECK(d[3] == ((0x1eu << 16) | (3u << 24)));
  CHECK(d[4] == ((1u << 2) | (1u << 4) | (1u << 10)));
  CHECK(d[5] == (1u << 27));
  d += 21;
  // MFX_QM_STATE x4: select 0 to 3 in dword 1, the matrix bytes from dword 2 in raster order.
  for (uint32_t m = 0; m < 4; ++m) {
    const uint32_t* q = d + m * 18;
    CHECK(q[0] == 0x70070010u && q[1] == m);
    uint8_t bytes[64];
    for (uint32_t i = 0; i < 64; ++i) bytes[i] = static_cast<uint8_t>(q[2 + i / 4] >> (8 * (i % 4)));
    uint32_t marked = 0;
    for (uint32_t i = 0; i < (m < 2 ? 48u : 64u); ++i) marked += bytes[i] != 16;
    if (m < 2) for (uint32_t i = 48; i < 64; ++i) CHECK(bytes[i] == 0);
    if (m == 0) CHECK(marked == 1 && bytes[4] == 20);
    if (m == 1) CHECK(marked == 1 && bytes[16 + 15] == 30);
    if (m == 2) CHECK(marked == 0);
    if (m == 3) CHECK(marked == 1 && bytes[16] == 40);
  }
  d += 72;
  // MFX_AVC_DIRECTMODE_STATE: MV buffers from dword 1 (empty slots slot 3's), MOCS 33, write address 34 (MOCS 36), POCs from 37.
  CHECK(d[0] == 0x71020045u);
  for (uint32_t i = 0; i < kAvcFrameStores; ++i) CHECK(d[1 + 2 * i] == (i == 5 ? 0x51'0000u : 0x50'0000u) && d[2 + 2 * i] == 0);
  CHECK(d[33] == 3 && d[34] == 0x20'0000 && d[35] == 0 && d[36] == 3);
  CHECK(d[37 + 6] == 6 && d[37 + 7] == 7 && d[37 + 10] == 2 && d[37 + 11] == 3 && d[37 + 0] == 0 && d[37 + 1] == 0);
  CHECK(d[37 + 32] == 10 && d[37 + 33] == 11);
}

AvcSliceParams p_slice(uint32_t first_mb) {
  AvcSliceParams s;
  s.slice_type = 5;   // P (all slices P)
  s.first_mb_in_slice = first_mb;
  s.data_offset = 4;
  s.data_bytes = 100;
  s.header_bits = 21;
  s.slice_qp_delta = 2;
  s.slice_alpha_c0_offset_div2 = -1;
  s.slice_beta_offset_div2 = 2;
  s.ref_list[0][0] = AvcRefPic{3, false, false};
  return s;
}

constexpr uint32_t kRound = (5u << 24) | (1u << 27) | (2u << 28);

void test_p_slices_with_phantom() {
  const XeHpgIdentity id = dg2();
  Rig rig;
  const AvcPictureParams p = p_frame();
  uint32_t space[1024] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 1024));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok);
  const AvcSliceParams slice = p_slice(2);
  const ArrayView<const AvcSliceParams> slices(&slice, 1);
  CHECK(emit_avc_slices(f, w, p, rig.view(), rig.target, slices) == XeHpgStatus::NotReady);   // before the picture
  CHECK(emit_avc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint32_t start = static_cast<uint32_t>(w.count());
  CHECK(avc_slice_dwords(p, slices) == 2 * (10 + 10 + 7));
  CHECK(emit_avc_slices(f, w, p, rig.view(), rig.target, slices) == XeHpgStatus::Ok);
  CHECK(w.count() - start == 2 * (10 + 10 + 7));
  const uint32_t* d = space + start;
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const bool phantom = pass == 0;
    // MFX_AVC_REF_IDX_STATE list 0: slot 3 frame short term (0x06), the rest non-existing.
    CHECK(d[0] == 0x71040008u && d[1] == 0 && d[2] == 0x80808006u);
    for (uint32_t i = 3; i < 10; ++i) CHECK(d[i] == 0x80808080u);
    d += 10;
    // MFX_AVC_SLICE_STATE: P (0), one L0 reference, alpha -1, beta 2, QP 26 - 4 + 2, positions in macroblocks.
    CHECK(d[0] == 0x71030008u && d[1] == 0 && d[2] == (1u << 16));
    CHECK(d[3] == (0xfu | (2u << 8) | (24u << 16)));
    if (phantom) {
      CHECK(d[4] == 0 && d[5] == 2 && d[6] == 0);   // from macroblock 0 to the slice at (2, 0)
    } else {
      CHECK(d[4] == (2u | (2u << 16)) && d[5] == (2u << 16) && d[6] == (1u << 19));   // last: next row is the height
    }
    CHECK(d[7] == 0 && d[8] == 0 && d[9] == kRound);
    d += 10;
    // MFD_AVC_BSD_OBJECT.
    CHECK(d[0] == 0x71280005u && d[1] == (phantom ? 0u : 100u) && d[2] == 4 && d[3] == (1u << 29));
    CHECK(d[4] == (phantom ? (1u << 7) : (5u | (1u << 3) | (1u << 7) | (2u << 16))));
    CHECK(d[5] == (1u | 2u | (1u << 31)));
    d += 7;
  }
  CHECK(f.end() == XeHpgStatus::Ok);
}

void test_b_and_i_slices() {
  const XeHpgIdentity id = dg2();
  Rig rig;
  AvcPictureParams p = p_frame();
  p.weighted_bipred_idc = 1;
  p.entropy_coding_mode = true;
  p.reference = false;
  uint32_t space[1024] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 1024));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok);
  CHECK(emit_avc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  // The IMG_STATE of this picture: weighted bipred 1 at 11:10, CABAC (7) and non-reference (6).
  {
    uint32_t img[21];
    CHECK(encode_avc_img_state(p, rig.view(), ArrayView<uint32_t>(img, 21)) == XeHpgStatus::Ok);
    CHECK(img[3] == ((1u << 10) | (0x1eu << 16) | (3u << 24)) && (img[4] & ((1u << 6) | (1u << 7))) == ((1u << 6) | (1u << 7)));
  }
  AvcSliceParams s[2];
  s[0] = p_slice(0);
  s[0].slice_type = 1;   // B
  s[0].cabac_init_idc = 2;
  s[0].direct_spatial_mv_pred = true;
  s[0].num_ref_idx_l1_active_minus1 = 1;
  s[0].ref_list[1][0] = AvcRefPic{5, false, false};
  s[0].ref_list[1][1] = AvcRefPic{3, false, false};
  s[0].luma_log2_weight_denom = 6;
  s[0].chroma_log2_weight_denom = 4;
  s[0].weights[0][0][0][0] = 64;
  s[0].weights[0][0][0][1] = -3;
  s[0].weights[1][1][2][0] = -10;
  s[0].weights[1][1][2][1] = 7;
  s[1] = p_slice(5);
  s[1].slice_type = 7;   // I
  s[1].data_offset = 200;
  s[1].data_bytes = 50;
  s[1].header_bits = 8;
  const ArrayView<const AvcSliceParams> slices(s, 2);
  const uint64_t expected = 2 * 10 + 2 * 98 + 17 + 17;
  CHECK(avc_slice_dwords(p, slices) == expected);
  const uint32_t start = static_cast<uint32_t>(w.count());
  CHECK(emit_avc_slices(f, w, p, rig.view(), rig.target, slices) == XeHpgStatus::Ok);
  CHECK(w.count() - start == expected);
  const uint32_t* d = space + start;
  CHECK(d[0] == 0x71040008u && d[1] == 0 && d[2] == 0x80808006u);
  CHECK(d[10] == 0x71040008u && d[11] == 1 && d[12] == (0x8080u << 16 | 0x06u << 8 | 0x4au));   // slot 5 long term: 0x0a | 0x40
  d += 20;
  // MFX_AVC_WEIGHTOFFSET_STATE: three dwords per entry (Y, Cb, Cr), weight low 16, offset high 16.
  CHECK(d[0] == 0x71050060u && d[1] == 0 && d[2] == (64u | (0xfffdu << 16)) && d[3] == 0 && d[4] == 0 && d[5] == 0);
  CHECK(d[98] == 0x71050060u && d[99] == 1 && d[100 + 3 * 1 + 2] == (0xfff6u | (7u << 16)));
  d += 196;
  // B slice state: type 1, denominators 6 / 4, counts 1 / 2, cabac 2, direct spatial (29), indicator 1 (31:30).
  CHECK(d[1] == 1 && d[2] == (6u | (4u << 8) | (1u << 16) | (2u << 24)));
  CHECK(d[3] == (0xfu | (2u << 8) | (24u << 16) | (2u << 24) | (1u << 29) | (1u << 30)));
  CHECK(d[4] == 0 && d[5] == (1u | (1u << 16)) && d[6] == 0);   // next slice at macroblock 5 = (1, 1)
  CHECK(d[10] == 0x71280005u && d[11] == 100 && d[14] == (5u | (1u << 7) | (2u << 16)));   // not the last slice
  d += 17;
  // I slice: no lists, type 2, no counts, last.
  CHECK(d[0] == 0x71030008u && d[1] == 2 && d[2] == 0);
  CHECK(d[4] == (5u | (1u << 16) | (1u << 24)) && d[5] == (2u << 16) && d[6] == (1u << 19));
  CHECK(d[11] == 50 && d[12] == 200 && d[14] == ((1u << 3) | (1u << 7) | (1u << 16)));
  // Implicit B weights (bipred 2): no WEIGHTOFFSET, denominators 5 / 5, indicator 2.
  p.weighted_bipred_idc = 2;
  CHECK(avc_slice_dwords(p, ArrayView<const AvcSliceParams>(s, 1)) == 20 + 17);
  uint32_t state[10];
  CHECK(encode_avc_slice_state(p, s[0], 0, 5, false, ArrayView<uint32_t>(state, 10)) == XeHpgStatus::Ok);
  CHECK((state[2] & 0x707u) == (5u | (5u << 8)) && (state[3] >> 30) == 2);
}

void test_field_and_mbaff() {
  const XeHpgIdentity id = dg2();
  Rig rig;
  AvcPictureParams p = p_frame();
  p.frame_mbs_only = false;
  p.height_mbs = 4;   // 64x64 frame, 32-row fields
  p.structure = AvcPictureStructure::BottomField;
  rig.target.output.height = 64;
  rig.target.output.uv_row = 64;
  rig.target.mv_buffer.bytes = 8192;
  uint32_t img[21];
  CHECK(encode_avc_img_state(p, rig.view(), ArrayView<uint32_t>(img, 21)) == XeHpgStatus::Ok);
  CHECK(img[1] == 16 && img[2] == (3u | (3u << 16)) && ((img[3] >> 8) & 3) == 3 && (img[4] & 7) == 1);   // field, not frame-MB-only
  // Slices in a field: a field reference to the bottom field of slot 3, last slice ends at row 2 (the field's height).
  AvcSliceParams s = p_slice(0);
  s.ref_list[0][0] = AvcRefPic{3, true, true};
  uint32_t state[10];
  CHECK(encode_avc_slice_state(p, s, 0, 0, true, ArrayView<uint32_t>(state, 10)) == XeHpgStatus::Ok);
  CHECK(state[5] == (2u << 16));
  uint32_t space[1024] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 1024));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint32_t pic = static_cast<uint32_t>(w.count());
  CHECK(emit_avc_picture(f, w, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint32_t* direct = space + pic + 7 + kAvcPictureDwords - 71;
  CHECK(direct[0] == 0x71020045u && direct[37 + 32] == 0 && direct[37 + 33] == 11);   // bottom field: 0, bottom POC
  const uint32_t at = static_cast<uint32_t>(w.count());
  CHECK(emit_avc_slices(f, w, p, rig.view(), rig.target, ArrayView<const AvcSliceParams>(&s, 1)) == XeHpgStatus::Ok);
  CHECK((space[at + 2] & 0xff) == (1u | (3u << 1) | (1u << 5)));   // bottom | slot 3 | field
  // A frame reference in a field picture, or a field one in a frame, is refused.
  s.ref_list[0][0] = AvcRefPic{3, false, false};
  CHECK(emit_avc_slices(f, w, p, rig.view(), rig.target, ArrayView<const AvcSliceParams>(&s, 1)) == XeHpgStatus::BadArgument);
  // The second field of a frame references the first field of the same frame: the destination, with its motion buffer, as a frame
  // store with only the other field used. Both fields used, the wrong field, or another motion buffer is a picture predicting from
  // itself.
  {
    auto self_reference = [&](bool top_used, bool bottom_used, uint64_t mv) {
      Rig r2 = rig;
      r2.dpb[7].present = true;
      r2.dpb[7].surface = r2.target.output.address;
      r2.dpb[7].mv_buffer = mv;
      r2.dpb[7].top_used = top_used;
      r2.dpb[7].bottom_used = bottom_used;
      uint32_t scratch[1024] = {};
      IntelMemCommandWriter w3(ArrayView<uint32_t>(scratch, 1024));
      XeHpgVideoFrame f3(id, w3, setup());
      if (f3.begin() != XeHpgStatus::Ok) return XeHpgStatus::Invalid;
      return emit_avc_picture(f3, w3, p, r2.view(), r2.target);
    };
    const uint64_t own_mv = rig.target.mv_buffer.address;
    CHECK(self_reference(true, false, own_mv) == XeHpgStatus::Ok);             // bottom field after its top field
    CHECK(self_reference(false, true, own_mv) == XeHpgStatus::BadArgument);    // its own field
    CHECK(self_reference(true, true, own_mv) == XeHpgStatus::BadArgument);
    CHECK(self_reference(true, false, 0x52'0000) == XeHpgStatus::BadArgument);
  }
  // Top field: current POCs top, top.
  p.structure = AvcPictureStructure::TopField;
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 1024));
  XeHpgVideoFrame f2(id, w2, setup());
  CHECK(f2.begin() == XeHpgStatus::Ok);
  const uint32_t pic2 = static_cast<uint32_t>(w2.count());
  CHECK(emit_avc_picture(f2, w2, p, rig.view(), rig.target) == XeHpgStatus::Ok);
  const uint32_t* direct2 = space + pic2 + 7 + kAvcPictureDwords - 71;
  CHECK(direct2[37 + 32] == 10 && direct2[37 + 33] == 10);
  // MBAFF frame: first_mb_in_slice counts pairs; the start macroblock and vertical position double.
  p.structure = AvcPictureStructure::Frame;
  p.mb_adaptive_frame_field = true;
  CHECK(encode_avc_img_state(p, rig.view(), ArrayView<uint32_t>(img, 21)) == XeHpgStatus::Ok);
  CHECK((img[4] & 7) == 2);   // MBAFF, not field, not frame-MB-only
  s.ref_list[0][0] = AvcRefPic{3, false, false};
  CHECK(encode_avc_slice_state(p, s, 5, 7, false, ArrayView<uint32_t>(state, 10)) == XeHpgStatus::Ok);
  CHECK(state[4] == (10u | (1u << 16) | (2u << 24)) && state[5] == (3u | (2u << 16)));
  CHECK(encode_avc_slice_state(p, s, 5, 0, true, ArrayView<uint32_t>(state, 10)) == XeHpgStatus::Ok);
  CHECK(state[5] == (4u << 16));
  CHECK(encode_avc_slice_state(p, s, 5, 5, false, ArrayView<uint32_t>(state, 10)) == XeHpgStatus::BadArgument);   // next before
}

// Every refused input leaves the writer as it was.
void test_refusals() {
  const XeHpgIdentity id = dg2();
  uint32_t space[1024] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 1024));
  XeHpgVideoFrame f(id, w, setup());
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint64_t base = w.count();
  auto refuse_picture = [&](auto&& change) {
    Rig rig;
    AvcPictureParams p = p_frame();
    change(p, rig);
    const XeHpgStatus st = emit_avc_picture(f, w, p, rig.view(), rig.target);
    return st == XeHpgStatus::BadArgument && w.count() == base;
  };
  CHECK(refuse_picture([](AvcPictureParams& p, Rig&) { p.chroma_format_idc = 2; }));
  CHECK(refuse_picture([](AvcPictureParams& p, Rig&) { p.width_mbs = 0; }));
  CHECK(refuse_picture([](AvcPictureParams& p, Rig&) { p.structure = AvcPictureStructure::TopField; }));   // frame_mbs_only
  CHECK(refuse_picture([](AvcPictureParams& p, Rig&) { p.frame_num = 64; }));                              // 2^(2+4)
  CHECK(refuse_picture([](AvcPictureParams& p, Rig&) { p.pic_init_qp_minus26 = 26; }));
  CHECK(refuse_picture([](AvcPictureParams& p, Rig&) { p.chroma_qp_index_offset = 13; }));
  CHECK(refuse_picture([](AvcPictureParams& p, Rig&) { p.scaling.list8x8[0][7] = 0; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.target.output.width = 48; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.target.output.uv_row = 40; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.target.output.pitch = 32; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.target.output.address = 0x10'0020; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.target.mv_buffer.bytes = 64; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.target.mpr_row_store.address = 0; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.target.bitstream.bytes = 0; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.target.mocs = 128; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.dpb[3].mv_buffer = 0; }));
  CHECK(refuse_picture([](AvcPictureParams&, Rig& r) { r.dpb[3].surface = 0x10'0000; }));   // the destination as a reference
  {
    Rig rig;
    CHECK(emit_avc_picture(f, w, p_frame(), ArrayView<const AvcReference>(rig.dpb, 15), rig.target) == XeHpgStatus::BadArgument);
  }
  // Writer too short for the picture: NoSpace, nothing written, and the frame still at the pipe-mode step.
  {
    Rig rig;
    uint32_t small[64] = {};
    IntelMemCommandWriter ws(ArrayView<uint32_t>(small, 64));
    XeHpgVideoFrame fs(id, ws, setup());
    CHECK(fs.begin() == XeHpgStatus::Ok);
    const uint64_t at = ws.count();
    CHECK(emit_avc_picture(fs, ws, p_frame(), rig.view(), rig.target) == XeHpgStatus::NoSpace && ws.count() == at);
  }
  CHECK(emit_avc_picture(f, w, p_frame(), Rig().view(), Rig().target) == XeHpgStatus::Ok);
  const uint64_t after = w.count();
  auto refuse_slice = [&](auto&& change) {
    Rig rig;
    AvcPictureParams p = p_frame();
    AvcSliceParams s[2] = {p_slice(0), p_slice(4)};
    change(p, s[0], s[1]);
    const XeHpgStatus st = emit_avc_slices(f, w, p, rig.view(), rig.target, ArrayView<const AvcSliceParams>(s, 2));
    return st == XeHpgStatus::BadArgument && w.count() == after;
  };
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.slice_type = 10; }));
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams&, AvcSliceParams& b) { b.first_mb_in_slice = 8; }));   // past 4 x 2
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams&, AvcSliceParams& b) { b.first_mb_in_slice = 0; }));   // not increasing
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.data_bytes = 997; }));        // past the bitstream
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.data_bytes = 0; }));
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.header_bits = 800; }));       // header past the data
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.slice_qp_delta = 30; }));     // QP 52
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.cabac_init_idc = 3; }));
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.slice_beta_offset_div2 = 7; }));
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.ref_list[0][0].slot = 4; }));  // empty slot
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.ref_list[0][0].slot = 16; }));
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.num_ref_idx_l0_active_minus1 = 1; }));   // entry 1 slot 0
  CHECK(refuse_slice([](AvcPictureParams&, AvcSliceParams& a, AvcSliceParams&) { a.ref_list[0][0].field = true; }));  // field in a frame
  CHECK(refuse_slice([](AvcPictureParams& p, AvcSliceParams&, AvcSliceParams&) { p.deblocking = false; }));   // filter on, no post output
  CHECK(refuse_slice([](AvcPictureParams& p, AvcSliceParams& a, AvcSliceParams&) {
    p.weighted_pred = true;
    a.weights[0][0][1][0] = 200;
  }));
  CHECK(refuse_slice([](AvcPictureParams& p, AvcSliceParams& a, AvcSliceParams&) {
    p.weighted_pred = true;
    a.luma_log2_weight_denom = 8;
  }));
  {
    Rig rig;
    CHECK(emit_avc_slices(f, w, p_frame(), rig.view(), rig.target, ArrayView<const AvcSliceParams>()) == XeHpgStatus::BadArgument);
    // A reference whose fields are not both used is no frame reference.
    rig.dpb[3].bottom_used = false;
    const AvcSliceParams one = p_slice(0);
    CHECK(emit_avc_slices(f, w, p_frame(), rig.view(), rig.target, ArrayView<const AvcSliceParams>(&one, 1)) == XeHpgStatus::BadArgument);
    CHECK(w.count() == after);
  }
  // Writer too short for the slices: NoSpace, nothing written; then the same slices fit a fresh frame.
  {
    Rig rig;
    // Room for the begin step, the picture and one dword short of the slice's 27.
    uint32_t probe_space[32];
    IntelMemCommandWriter probe(ArrayView<uint32_t>(probe_space, 32));
    XeHpgVideoFrame pf(id, probe, setup());
    CHECK(pf.begin() == XeHpgStatus::Ok);
    uint32_t small[512] = {};
    IntelMemCommandWriter ws(ArrayView<uint32_t>(small, probe.count() + 7 + kAvcPictureDwords + 26));
    XeHpgVideoFrame fs(id, ws, setup());
    CHECK(fs.begin() == XeHpgStatus::Ok);
    CHECK(emit_avc_picture(fs, ws, p_frame(), rig.view(), rig.target) == XeHpgStatus::Ok);
    const uint64_t at = ws.count();
    const AvcSliceParams one = p_slice(0);
    CHECK(emit_avc_slices(fs, ws, p_frame(), rig.view(), rig.target, ArrayView<const AvcSliceParams>(&one, 1)) == XeHpgStatus::NoSpace);
    CHECK(ws.count() == at);
  }
  // Pre-deblocking output: dword 1 of the destination, the pipe mode's bit 8, slices must turn the filter off.
  {
    Rig rig;
    AvcPictureParams p = p_frame();
    p.deblocking = false;
    uint32_t mode[5];
    CHECK(encode_avc_pipe_mode_select(p, ArrayView<uint32_t>(mode, 5)) == XeHpgStatus::Ok && mode[1] == (2u | (1u << 8) | (1u << 17)));
    uint32_t pre[512] = {};
    IntelMemCommandWriter wp(ArrayView<uint32_t>(pre, 512));
    XeHpgVideoFrame fp(id, wp, setup());
    CHECK(fp.begin() == XeHpgStatus::Ok);
    const uint64_t at = wp.count();
    CHECK(emit_avc_picture(fp, wp, p, rig.view(), rig.target) == XeHpgStatus::Ok);
    const uint32_t* buf = pre + at + 7 + 6;
    CHECK(buf[1] == 0x10'0000 && buf[3] == 3 && buf[4] == 0 && buf[6] == 0);
    AvcSliceParams s = p_slice(0);
    s.disable_deblocking_filter_idc = 1;
    CHECK(emit_avc_slices(fp, wp, p, rig.view(), rig.target, ArrayView<const AvcSliceParams>(&s, 1)) == XeHpgStatus::Ok);
    CHECK(fp.end() == XeHpgStatus::Ok);
  }
  CHECK(encode_avc_pipe_mode_select(p_frame(), ArrayView<uint32_t>(space, 4)) == XeHpgStatus::BadArgument);
}

// Random inputs: never a sanitizer report, and every accepted slice list writes exactly avc_slice_dwords.
void test_fuzz() {
  const XeHpgIdentity id = dg2();
  uint64_t seed = 0x1234'5678'9abcull;
  auto next = [&]() {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<uint32_t>(seed >> 33);
  };
  uint32_t accepted = 0;
  for (uint32_t round = 0; round < 3000; ++round) {
    Rig rig;
    AvcPictureParams p = p_frame();
    AvcSliceParams s[3] = {p_slice(0), p_slice(3), p_slice(6)};
    for (AvcSliceParams& x : s) {
      x.slice_type = static_cast<uint8_t>(next() % 11);
      x.num_ref_idx_l0_active_minus1 = static_cast<uint8_t>(next() % 3);
      x.num_ref_idx_l1_active_minus1 = static_cast<uint8_t>(next() % 3);
      for (auto& list : x.ref_list)
        for (AvcRefPic& r : list) r.slot = (next() & 1) ? 3 : 5;
      x.first_mb_in_slice = next() % 9;
      x.data_offset = next() % 1100;
      x.data_bytes = next() % 400;
      x.header_bits = next() % 4000;
      x.luma_log2_weight_denom = static_cast<uint8_t>(next() % 9);
    }
    p.weighted_pred = next() & 1;
    p.weighted_bipred_idc = static_cast<uint8_t>(next() % 3);
    uint32_t space[2048];
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 7 + 15 + kAvcPictureDwords + next() % 900));
    XeHpgVideoFrame f(id, w, setup());
    if (f.begin() != XeHpgStatus::Ok || emit_avc_picture(f, w, p, rig.view(), rig.target) != XeHpgStatus::Ok) continue;
    const uint64_t at = w.count();
    const ArrayView<const AvcSliceParams> slices(s, 1 + next() % 3);
    const XeHpgStatus st = emit_avc_slices(f, w, p, rig.view(), rig.target, slices);
    if (st == XeHpgStatus::Ok) {
      ++accepted;
      CHECK(w.count() - at == avc_slice_dwords(p, slices));
    } else {
      CHECK(w.count() == at);
    }
  }
  CHECK(accepted > 0);
}

}  // namespace

int main() {
  test_helpers();
  test_picture();
  test_p_slices_with_phantom();
  test_b_and_i_slices();
  test_field_and_mbaff();
  test_refusals();
  test_fuzz();
  if (g_failed != 0) {
    printf("IntelXeHpgVideoAvcTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgVideoAvcTest: all checks passed\n");
  return 0;
}
