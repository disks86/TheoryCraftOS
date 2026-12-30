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

// The VP5 protocol builders of NvKeplerVp (docs/Hardware/Nvidia/NVE0Kepler.Video.md, status file L3), checked against values worked
// out by hand from the document's formulas and tables (not from the code): the buffer sizes of section 4 for H.264 1080p, MPEG-2 PAL
// and VC-1 720p, the bitstream growth, the intermediate split, the BSP and VP picture parameters at their byte offsets, the command
// words, the method bursts of 5.4, 6.3 and 8 decoded word by word, the output surfaces and the field-split block-linear read-back, the
// status area, and every refusal (sizes outside table 9, bad slice counts, misaligned addresses, a push segment that is too small: nothing
// written).
#include <stdio.h>
#include <string.h>
#include <utility>
#include <vector>
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVp.hpp"

using namespace hardware::nv_kepler;
namespace mf = hardware::nv_memfifo;
using S = NvKeplerStatus;

namespace {

mf::NvMemFifoChip memfifo() {
  mf::NvMemFifoChip m;
  CHECK(mf::nvmf_describe_chip(0xe4, &m));
  return m;
}

// (method, data) pairs of a push segment on subchannel 2.
std::vector<std::pair<uint32_t, uint32_t>> decode(ArrayView<const uint32_t> words) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  for (uint64_t i = 0; i < words.size();) {
    const uint32_t h = words[i++];
    const uint32_t type = h >> 29, count = (h >> 16) & 0x1fff, method = (h & 0xfff) << 2;
    CHECK(((h >> 13) & 7) == 2);
    if (type == 4) {
      out.emplace_back(method, count);
      continue;
    }
    CHECK(type == 1);
    for (uint32_t k = 0; k < count && i < words.size(); ++k) out.emplace_back(method + 4 * k, words[i++]);
  }
  return out;
}

uint32_t value_at(const std::vector<std::pair<uint32_t, uint32_t>>& m, uint32_t method) {
  for (const auto& p : m)
    if (p.first == method) return p.second;
  printf("  method 0x%x not written\n", method);
  ++nvktest::g_failed;
  return 0xdeadbeef;
}
bool written(const std::vector<std::pair<uint32_t, uint32_t>>& m, uint32_t method) {
  for (const auto& p : m)
    if (p.first == method) return true;
  return false;
}

uint32_t r32(const uint8_t* b, uint32_t at) { return b[at] | b[at + 1] << 8 | b[at + 2] << 16 | uint32_t(b[at + 3]) << 24; }
uint32_t r16(const uint8_t* b, uint32_t at) { return b[at] | b[at + 1] << 8; }

void test_layouts() {
  NvKeplerVpLayout l;
  // H.264 1920x1080 with 16 references.
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 1920, 1080, 16, &l) == S::Ok);
  CHECK(l.mb_width == 120 && l.mb_height == 68);
  CHECK(l.ref_stride == 3133440);   // 120 * 16 * (34 * 32 + 1088 / 2)
  CHECK(l.y2 == 4080 && l.cbcr == 8160 && l.cbcr2 == 10200);
  CHECK(l.tmp_stride == 1566720);   // 16 * 60 * 1088 * 3 / 2
  CHECK(l.tmp_offset == 3133440ull * 18 && l.tmp_bytes == 1566720ull * 17 && l.reference_bytes == l.tmp_offset + l.tmp_bytes);
  CHECK(l.bitstream_bytes == 0x100000 && l.intermediate_bytes == 0x400000 && l.bucket_units == 360 && !l.bitplane);
  CHECK(l.null_slot() == 17 && l.slot_offset(3) == 3 * 3133440ull);
  NvKeplerVpInterSizes s;
  CHECK(nvk_vp_inter_sizes(l, 4, &s) == S::Ok);
  CHECK(s.slice_units == 8 && s.bucket_units == 360 && s.ring_units == 16384 - 368);
  CHECK(s.bucket_offset() == 8 * 256 && s.ring_offset() == 368 * 256);
  CHECK(nvk_vp_inter_sizes(l, 0, &s) == S::BadArgument);
  CHECK(nvk_vp_inter_sizes(l, 8000, &s) == S::Ok && s.slice_units == 16000 && s.ring_units == 24);
  CHECK(nvk_vp_inter_sizes(l, 0x1fff, &s) == S::BadArgument);   // 16382 + 360 units: no ring left
  CHECK(nvk_vp_inter_sizes(l, 0x2000, &s) == S::BadArgument);
  // Enough slices to fill the whole intermediate buffer: no ring left.
  NvKeplerVpLayout tiny;
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 16, 16, 1, &tiny) == S::Ok);
  CHECK(tiny.intermediate_bytes == 0x400000 && tiny.tmp_bytes == tiny.tmp_stride * 2);
  CHECK(nvk_vp_inter_sizes(tiny, 8190, &s) == S::Ok && s.ring_units == 16384 - 16380 - 3);
  CHECK(nvk_vp_inter_sizes(tiny, 8191, &s) == S::BadArgument);

  // MPEG-2 720x576: no bucket, no temporary area, the bit-plane buffer; one slice record whatever the count.
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Mpeg2, 720, 576, 2, &l) == S::Ok);
  CHECK(l.ref_stride == 622080 && l.y2 == 810 && l.cbcr == 1620 && l.cbcr2 == 2025);
  CHECK(l.tmp_bytes == 0 && l.tmp_offset == 622080ull * 4 && l.bucket_units == 0 && l.bitplane && l.intermediate_bytes == 0x400000);
  CHECK(nvk_vp_inter_sizes(l, 36, &s) == S::Ok && s.slice_units == 2 && s.bucket_units == 0 && s.ring_units == 16382);
  CHECK(nvk_vp_inter_sizes(l, 0x1000, &s) == S::BadArgument);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Mpeg2, 721, 576, 2, &l) == S::BadArgument);   // not a multiple of 16
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Mpeg1, 4048, 16, 2, &l) == S::BadArgument);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Mpeg2, 720, 576, 3, &l) == S::BadArgument);

  // VC-1 1280x720.
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Vc1, 1280, 720, 2, &l) == S::Ok);
  CHECK(l.tmp_bytes == 45ull * 16 * 80 * 16 && l.bucket_units == 240 && l.bitplane);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Vc1, 2064, 64, 2, &l) == S::BadArgument);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Vc1, 2048, 2048, 2, &l) == S::BadArgument);   // 16384 macroblocks > 8190
  // Table 9's H.264 limits.
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 4032, 4080, 16, &l) == S::Ok);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 4048, 1080, 16, &l) == S::BadArgument);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 1920, 4096, 16, &l) == S::BadArgument);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 1920, 1080, 17, &l) == S::BadArgument);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 1920, 1080, 0, &l) == S::BadArgument);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 0, 1080, 4, &l) == S::BadArgument);
  CHECK(nvk_vp_layout(static_cast<NvKeplerVpCodec>(7), 64, 64, 1, &l) == S::BadArgument);
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 64, 64, 1, nullptr) == S::BadArgument);
  const NvKeplerVpLimits h = nvk_vp_limits(NvKeplerVpCodec::H264);
  CHECK(h.max_width == 4032 && h.max_height == 4080 && h.max_macroblocks == 65536 && h.max_references == 16);

  // The bitstream buffer grows in 1 MiB steps, the intermediate buffer with it to four times its size.
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 1920, 1080, 16, &l) == S::Ok);
  bool grown = true;
  CHECK(nvk_vp_fit_stream(l, 0x100000 - 0x700 - 256, &grown) == S::Ok && !grown && l.bitstream_bytes == 0x100000);
  CHECK(nvk_vp_fit_stream(l, 0x100000 - 0x700 - 255, &grown) == S::Ok && grown);
  CHECK(l.bitstream_bytes == 0x200000 && l.intermediate_bytes == 0x800000);
  CHECK(nvk_vp_fit_stream(l, 0x2a0000, &grown) == S::Ok && grown && l.bitstream_bytes == 0x300000 && l.intermediate_bytes == 0xc00000);
  CHECK(nvk_vp_fit_stream(l, 0x1000000, &grown) == S::BadArgument && l.bitstream_bytes == 0x300000);
  CHECK(nvk_vp_fit_stream(l, 0, &grown) == S::BadArgument);
}

void test_bitstream_contents() {
  NvKeplerVpLayout l;
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 1920, 1080, 16, &l) == S::Ok);
  std::vector<uint8_t> buf(0x700, 0xcc);
  ByteView all(buf.data(), buf.size());

  // BSP H.264 (5.2).
  NvKeplerVpH264Picture p;
  p.chroma_format_idc = 1;
  p.log2_max_frame_num_minus4 = 5;
  p.pic_order_cnt_type = 2;
  p.log2_max_pic_order_cnt_lsb_minus4 = 3;
  p.delta_pic_order_always_zero = true;
  p.frame_mbs_only = false;
  p.mb_adaptive_frame_field = true;
  p.direct_8x8_inference = true;
  p.entropy_coding_mode = true;
  p.bottom_field_pic_order_in_frame_present = true;
  p.num_ref_idx_l0_active_minus1 = 3;
  p.num_ref_idx_l1_active_minus1 = 1;
  p.weighted_pred = true;
  p.weighted_bipred_idc = 2;
  p.pic_init_qp_minus26 = -3;
  p.chroma_qp_index_offset = -2;
  p.second_chroma_qp_index_offset = 4;
  p.deblocking_filter_control_present = true;
  p.redundant_pic_cnt_present = false;
  p.transform_8x8_mode = true;
  p.is_reference = true;
  p.frame_num = 7;
  p.target_slot = 5;
  p.top_poc = -4;
  p.bottom_poc = 12;
  for (int i = 0; i < 6; ++i)
    for (int k = 0; k < 16; ++k) p.scaling4x4[i][k] = static_cast<uint8_t>(16 + i * 16 + k);
  for (int i = 0; i < 2; ++i)
    for (int k = 0; k < 64; ++k) p.scaling8x8[i][k] = static_cast<uint8_t>(100 + i + k);
  CHECK(nvk_vp_bsp_h264(all.first(0x100), l, p) == S::Ok);
  const uint8_t* b = buf.data();
  const uint32_t expect_bsp[] = {1, 5, 2, 3, 1, 0, 1, 120, 68, 1, 1, 0, 0, 0, 3, 1, 1, 2, 0xfffffffdu, 1, 0, 1, 1};
  for (uint32_t i = 0; i < sizeof(expect_bsp) / 4; ++i) CHECK(r32(b, 4 * i) == expect_bsp[i]);
  CHECK(b[0x5c] == 0 && b[0x5d] == 0 && b[0x5e] == 0 && b[0xff] == 0 && b[0x100] == 0xcc);
  p.field_pic = true;
  p.bottom_field = true;
  CHECK(nvk_vp_bsp_h264(all.first(0x100), l, p) == S::Ok);
  CHECK(r32(b, 0x58) == 0 && b[0x5c] == 1 && b[0x5d] == 1);   // MBAFF forced off for a field
  p.field_pic = false;
  p.bottom_field = false;
  CHECK(nvk_vp_bsp_h264(all.first(0xff), l, p) == S::BadArgument);
  NvKeplerVpH264Picture bad = p;
  bad.pic_init_qp_minus26 = 26;
  CHECK(nvk_vp_bsp_h264(all.first(0x100), l, bad) == S::BadArgument);

  // Stream parameters and end sequence (5.1).
  CHECK(nvk_vp_stream_parameters(all.subview(0x100, 0x100), 0x12345) == S::Ok);
  CHECK(r32(b, 0x100) == 0x12345 && r32(b, 0x104) == 0 && r32(b, 0x110) == 1 && r32(b, 0x120) == 0 && r32(b, 0x124) == 0 && b[0x1ff] == 0);
  CHECK(nvk_vp_stream_parameters(all.subview(0x100, 0x100), 0x1000000) == S::BadArgument);
  CHECK(nvk_vp_stream_parameters(all.subview(0x100, 0x100), 0) == S::BadArgument);
  uint8_t end[16];
  CHECK(nvk_vp_end_sequence(ByteView(end, 16), NvKeplerVpCodec::H264) == S::Ok);
  const uint8_t expect_end[16] = {0, 0, 1, 0x0b, 0, 0, 0, 0, 0, 0, 1, 0x0b, 0, 0, 0, 0};
  CHECK(memcmp(end, expect_end, 16) == 0);
  CHECK(nvk_vp_end_marker(NvKeplerVpCodec::Mpeg1) == 0xb7010000u && nvk_vp_end_marker(NvKeplerVpCodec::Vc1) == 0x0a010000u);
  CHECK(nvk_vp_end_sequence(ByteView(end, 15), NvKeplerVpCodec::H264) == S::BadArgument);

  // VP H.264 (6.2).
  NvKeplerVpH264Reference refs[2];
  refs[0].slot = 3;
  refs[0].top_is_reference = refs[0].bottom_is_reference = true;
  refs[0].top_marking = refs[0].bottom_marking = 1;
  refs[0].top_poc = 8;
  refs[0].bottom_poc = 9;
  refs[0].frame_idx = 6;
  refs[1].slot = 4;
  refs[1].top_is_reference = true;   // decoded as fields: the bit stays clear
  refs[1].long_term = true;
  refs[1].field_coded = true;
  refs[1].top_marking = 2;
  refs[1].top_poc = -2;
  refs[1].bottom_poc = -1;
  refs[1].frame_idx = 1;
  p.references = ArrayView<const NvKeplerVpH264Reference>(refs, 2);
  NvKeplerVpInterSizes s;
  CHECK(nvk_vp_inter_sizes(l, 4, &s) == S::Ok);
  CHECK(nvk_vp_vp_h264(all.subview(0x200, 0x300), l, s, p) == S::Ok);
  const uint8_t* v = b + 0x200;
  CHECK(r16(v, 0) == 120 && r16(v, 2) == 68 && r32(v, 4) == 1920 && r32(v, 8) == 1920);
  CHECK(r32(v, 0x0c) == 0 && r32(v, 0x10) == 4080 && r32(v, 0x14) == 0 && r32(v, 0x18) == 8160 && r32(v, 0x1c) == 10200 && r32(v, 0x20) == 8160);
  CHECK(r32(v, 0x24) == 1566720 / 256 && r32(v, 0x28) == 360 && r32(v, 0x2c) == 16016);
  CHECK(r32(v, 0x30) == 0x27bd9517u);
  CHECK(r32(v, 0x34) == 0x1ca02u);
  CHECK(r32(v, 0x38) == 0xfffffffcu && r32(v, 0x3c) == 12);
  CHECK(r32(v, 0x40) == 0x223181u && r32(v, 0x44) == 8 && r32(v, 0x48) == 9 && r32(v, 0x4c) == 6);
  CHECK(r32(v, 0x50) == 0x54202u && r32(v, 0x54) == 0xfffffffeu && r32(v, 0x58) == 0xffffffffu && r32(v, 0x5c) == 1);
  CHECK(r32(v, 0x60) == 0 && r32(v, 0x13c) == 0);
  CHECK(v[0x140] == 16 && v[0x140 + 95] == 16 + 5 * 16 + 15 && v[0x1a0] == 100 && v[0x1a0 + 127] == 101 + 63);
  CHECK(r32(v, 0x220) == 0 && v[0x2ff] == 0);
  // Field picture, second field, bottom: bits 5, 6, 7 set, MBAFF clear.
  p.field_pic = p.bottom_field = p.second_field = true;
  CHECK(nvk_vp_vp_h264(all.subview(0x200, 0x300), l, s, p) == S::Ok);
  CHECK(r32(v, 0x30) == (0x27bd9517u & ~1u) + 0x20 + 0x40 + 0x80);
  p.field_pic = p.bottom_field = p.second_field = false;
  refs[1].slot = 17;   // the null slot is not a picture
  CHECK(nvk_vp_vp_h264(all.subview(0x200, 0x300), l, s, p) == S::BadArgument);
  refs[1].slot = 4;
  refs[1].bottom_marking = 3;
  CHECK(nvk_vp_vp_h264(all.subview(0x200, 0x300), l, s, p) == S::BadArgument);
  refs[1].bottom_marking = 0;
  p.frame_num = 0x10000;
  CHECK(nvk_vp_vp_h264(all.subview(0x200, 0x300), l, s, p) == S::BadArgument);
  p.frame_num = 7;
  CHECK(nvk_vp_vp_h264(all.subview(0x200, 0x2ff), l, s, p) == S::BadArgument);

  // MPEG-2: BSP (5.2) and VP (6.2).
  NvKeplerVpLayout m;
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Mpeg2, 720, 576, 2, &m) == S::Ok);
  NvKeplerVpMpeg12Picture mp;
  mp.picture_structure = 2;
  mp.picture_coding_type = 3;
  mp.intra_dc_precision = 2;
  mp.frame_pred_frame_dct = false;
  mp.concealment_motion_vectors = true;
  mp.intra_vlc_format = true;
  mp.alternate_scan = true;
  mp.q_scale_type = true;
  mp.top_field_first = false;
  mp.f_code[0][0] = 1;
  mp.f_code[0][1] = 2;
  mp.f_code[1][0] = 3;
  mp.f_code[1][1] = 4;
  for (int i = 0; i < 64; ++i) {
    mp.intra_matrix[i] = static_cast<uint8_t>(8 + i);
    mp.non_intra_matrix[i] = static_cast<uint8_t>(16 + i);
  }
  CHECK(nvk_vp_bsp_mpeg12(all.first(0x100), m, mp) == S::Ok);
  CHECK(r16(b, 0) == 720 && r16(b, 2) == 576 && b[4] == 2 && b[5] == 3 && b[6] == 2 && b[7] == 0 && b[8] == 1 && b[9] == 1);
  CHECK(r16(b, 0x0a) == 0 && b[0x0c] == 2 && b[0x0d] == 3 && b[0x0e] == 4 && b[0x0f] == 5 && b[0x10] == 0);
  CHECK(nvk_vp_inter_sizes(m, 36, &s) == S::Ok);
  CHECK(nvk_vp_vp_mpeg12(all.subview(0x200, 0x300), NvKeplerVpCodec::Mpeg2, m, s, mp) == S::Ok);
  CHECK(r16(v, 0) == 45 && r16(v, 2) == 36 && r32(v, 4) == 720 && r32(v, 8) == 720 && r32(v, 0x10) == 810 && r32(v, 0x1c) == 2025);
  CHECK(r32(v, 0x24) == 0 && r32(v, 0x28) == 16382 && r16(v, 0x2c) == 0 && r16(v, 0x2e) == 1);
  CHECK(r16(v, 0x30) == 1 && r16(v, 0x32) == 2 && r16(v, 0x3a) == 0);   // bottom field with top_field_first 0: 2 == 2 - 0
  CHECK(r32(v, 0x3c) == 2 && r32(v, 0x40) == 3 && r32(v, 0x44) == 4 && r32(v, 0x48) == 5);
  CHECK(r32(v, 0x4c) == 3 && r32(v, 0x50) == 2 && r32(v, 0x54) == 1 && r32(v, 0x58) == 0 && r32(v, 0x5c) == 0 && r32(v, 0x60) == 0);
  CHECK(v[0x64] == 8 && v[0x64 + 63] == 71 && v[0xa4] == 16 && v[0xa4 + 63] == 79 && v[0xe4] == 0);
  mp.picture_structure = 3;
  mp.picture_coding_type = 1;
  CHECK(nvk_vp_vp_mpeg12(all.subview(0x200, 0x300), NvKeplerVpCodec::Mpeg2, m, s, mp) == S::Ok);
  CHECK(r16(v, 0x30) == 0 && r16(v, 0x32) == 3 && r16(v, 0x3a) == 1);
  mp.f_code[1][1] = 16;
  CHECK(nvk_vp_bsp_mpeg12(all.first(0x100), m, mp) == S::BadArgument);
  CHECK(nvk_vp_vp_mpeg12(all.subview(0x200, 0x300), NvKeplerVpCodec::Mpeg1, m, s, mp) == S::BadArgument);   // the layout's codec

  // VC-1 (5.2, 6.2).
  NvKeplerVpLayout c;
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Vc1, 1280, 720, 2, &c) == S::Ok);
  NvKeplerVpVc1Picture vp;
  vp.profile = 2;
  vp.postprocflag = true;
  vp.interlace = true;
  vp.psf = true;
  vp.rangered = true;
  vp.maxbframes = 7;
  vp.dquant = 2;
  vp.quantizer = 3;
  vp.vstransform = true;
  vp.loopfilter = true;
  vp.fastuvmc = true;
  vp.overlap = true;
  CHECK(nvk_vp_bsp_vc1(all.first(0x100), c, vp) == S::Ok);
  CHECK(r16(b, 0) == 1280 && r16(b, 2) == 720 && b[4] == 2 && b[5] == 1 && b[6] == 0 && b[7] == 1 && b[0x0a] == 1 && b[0x0b] == 0);
  CHECK(b[0x0e] == 1 && b[0x0f] == 7 && b[0x10] == 2 && b[0x13] == 3 && b[0x16] == 1 && b[0x17] == 1 && b[0x18] == 0);
  CHECK(nvk_vp_inter_sizes(c, 1, &s) == S::Ok);
  CHECK(nvk_vp_vp_vc1(all.subview(0x200, 0x300), c, s, vp) == S::Ok);
  CHECK(r32(v, 0) == 240 && r32(v, 4) == 0 && r32(v, 8) == s.ring_units && r32(v, 0x0c) == 1280 && r32(v, 0x10) == 1280);
  CHECK(r32(v, 0x18) == c.y2 && r16(v, 0x2c) == 1280 && r16(v, 0x2e) == 720);
  CHECK(v[0x30] == 2 && v[0x31] == 1 && v[0x32] == 1 && v[0x33] == 2 && v[0x34] == 1 && v[0x35] == 3 && v[0x36] == 0 && v[0x37] == 0);
  vp.profile = 3;
  CHECK(nvk_vp_bsp_vc1(all.first(0x100), c, vp) == S::BadArgument);

  // Status area (7).
  std::vector<uint8_t> comm(0x200, 0);
  auto w32 = [&](uint32_t at, uint32_t value) {
    for (int k = 0; k < 4; ++k) comm[at + k] = static_cast<uint8_t>(value >> (8 * k));
  };
  w32(0x000, 21);
  w32(0x004, 0x4321);
  w32(0x008 + 4 * 5, 2);
  w32(0x100, 21);
  w32(0x108 + 4 * 5, 1);
  comm[0x148 + 2 * 5] = 67;
  w32(0x168, 0x12ff);
  NvKeplerVpFrameStatus st;
  CHECK(nvk_vp_read_status(ConstByteView(comm.data(), comm.size()), 21, &st) == S::Ok);
  CHECK(st.bsp_sequence == 21 && st.bsp_offset == 0x4321 && st.bsp_ok() && st.vp_sequence == 21 && st.vp_ok() && st.vp_row == 67 && st.vp_finished());
  CHECK(nvk_vp_read_status(ConstByteView(comm.data(), comm.size()), 22, &st) == S::Ok && !st.bsp_ok());
  CHECK(nvk_vp_read_status(ConstByteView(comm.data(), 0x1ff), 21, &st) == S::BadArgument);
}

void test_commands() {
  uint32_t w = 0;
  CHECK(nvk_vp_bsp_command(NvKeplerVpCodec::H264, 0x1234, &w) == S::Ok && w == 0x122343u);
  CHECK(nvk_vp_bsp_command(NvKeplerVpCodec::Mpeg2, 36, &w) == S::Ok && w == 0x20241u);
  CHECK(nvk_vp_bsp_command(NvKeplerVpCodec::Mpeg1, 1, &w) == S::Ok && w == 0x20010u);
  CHECK(nvk_vp_bsp_command(NvKeplerVpCodec::Vc1, 0xfff, &w) == S::Ok && w == 0x2fff2u);
  CHECK(nvk_vp_bsp_command(NvKeplerVpCodec::Vc1, 0x1000, &w) == S::BadArgument);
  CHECK(nvk_vp_bsp_command(NvKeplerVpCodec::H264, 0x2000, &w) == S::BadArgument);
  CHECK(nvk_vp_bsp_command(NvKeplerVpCodec::H264, 0, &w) == S::BadArgument);
  CHECK(nvk_vp_vp_command(NvKeplerVpCodec::Mpeg1, 0, &w) == S::Ok && w == 0x1010);
  CHECK(nvk_vp_vp_command(NvKeplerVpCodec::Mpeg2, 0, &w) == S::Ok && w == 0x1011);
  CHECK(nvk_vp_vp_command(NvKeplerVpCodec::Vc1, 1, &w) == S::Ok && w == 0x12);
  CHECK(nvk_vp_vp_command(NvKeplerVpCodec::Vc1, 0, &w) == S::Unsupported);
  CHECK(nvk_vp_vp_command(NvKeplerVpCodec::Vc1, 3, &w) == S::BadArgument);
  CHECK(nvk_vp_vp_command(NvKeplerVpCodec::H264, 0, &w) == S::Ok && w == 0x1113);
  CHECK(nvk_vp_ppp_mode(NvKeplerVpCodec::Mpeg1) == 0x1410 && nvk_vp_ppp_mode(NvKeplerVpCodec::H264) == 0x1413);
  CHECK(nvk_vp_codec_select(NvKeplerVpStage::Bsp, NvKeplerVpCodec::Mpeg2) == 1 && nvk_vp_codec_select(NvKeplerVpStage::Vp, NvKeplerVpCodec::Vc1) == 2);
  CHECK(nvk_vp_codec_select(NvKeplerVpStage::Vp, NvKeplerVpCodec::H264) == 3 && nvk_vp_codec_select(NvKeplerVpStage::Ppp, NvKeplerVpCodec::Mpeg1) == 3);
  CHECK(nvk_vp_codec_select(NvKeplerVpStage::Ppp, NvKeplerVpCodec::Vc1) == 2 && nvk_vp_codec_select(NvKeplerVpStage::Ppp, NvKeplerVpCodec::H264) == 3);
}

void test_bursts() {
  const mf::NvMemFifoChip chip = memfifo();
  std::vector<uint32_t> words(256, 0);
  mf::NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(words.data(), words.size()));
  NvKeplerVpLayout l;
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 1920, 1080, 16, &l) == S::Ok);

  // Bind and codec select (3).
  CHECK(nvk_vp_bind(push, 0x95b1) == S::Ok);
  CHECK(nvk_vp_select_codec(push, NvKeplerVpStage::Bsp, NvKeplerVpCodec::H264) == S::Ok);
  auto m = decode(push.words());
  CHECK(m.size() == 3 && m[0].first == 0 && m[0].second == 0x95b1 && value_at(m, 0x200) == 3 && value_at(m, 0x204) == 0);
  push.reset();
  NvKeplerVpSemaphore probe;
  probe.address = 0x1000;
  probe.payload = 1;
  CHECK(nvk_vp_release_only(push, probe) == S::Ok);
  m = decode(push.words());
  CHECK(m.size() == 4 && value_at(m, 0x240) == 0 && value_at(m, 0x244) == 0x1000 && value_at(m, 0x248) == 1 && value_at(m, 0x304) == 0);
  CHECK(!written(m, 0x300));
  push.reset();
  probe.address = 0;
  CHECK(nvk_vp_release_only(push, probe) == S::BadArgument && push.size() == 0);

  // BSP H.264 (5.4).
  NvKeplerVpBspJob b;
  b.codec = NvKeplerVpCodec::H264;
  b.layout = &l;
  b.bitstream = 0x100000;
  b.intermediate = 0x400000;
  b.slices = 4;
  b.sequence = 9;
  b.semaphore.address = 0x1234567890ull;
  b.semaphore.payload = 77;
  CHECK(nvk_vp_bsp_submit(push, b) == S::Ok);
  m = decode(push.words());
  CHECK(value_at(m, 0x700) == 0x20043 && value_at(m, 0x704) == 0x1001 && value_at(m, 0x708) == 0x1007 && value_at(m, 0x70c) == 0x1005);
  CHECK(value_at(m, 0x710) == 9);
  CHECK(value_at(m, 0x400) == 0x1000 && value_at(m, 0x404) == 0x4000 && value_at(m, 0x408) == 0x800 && value_at(m, 0x40c) == 0x4170);
  CHECK(value_at(m, 0x410) == 16016u << 8 && value_at(m, 0x414) == 0x4008 && value_at(m, 0x418) == 360u << 8 && value_at(m, 0x41c) == 0);
  CHECK(value_at(m, 0x240) == 0x12 && value_at(m, 0x244) == 0x34567890 && value_at(m, 0x248) == 77 && value_at(m, 0x300) == 1);
  CHECK(m.back().first == 0x300 && m.size() == 5 + 8 + 3 + 1);
  push.reset();
  // Refusals, nothing written.
  b.bitstream = 0x100080;
  CHECK(nvk_vp_bsp_submit(push, b) == S::BadArgument && push.size() == 0);
  b.bitstream = 0x100000;
  b.semaphore.address = 0x10000000000ull;
  CHECK(nvk_vp_bsp_submit(push, b) == S::BadArgument && push.size() == 0);
  b.semaphore.address = 0x1002;
  CHECK(nvk_vp_bsp_submit(push, b) == S::BadArgument && push.size() == 0);
  b.semaphore.address = 0;
  b.slices = 0;
  CHECK(nvk_vp_bsp_submit(push, b) == S::BadArgument && push.size() == 0);
  b.slices = 4;
  std::vector<uint32_t> few(10, 0);
  mf::NvMemFifoPushWriter small(chip, ArrayView<uint32_t>(few.data(), few.size()));
  CHECK(nvk_vp_bsp_submit(small, b) == S::OutOfMemory && small.size() == 0);
  CHECK(nvk_vp_bsp_submit(push, b) == S::Ok);
  m = decode(push.words());
  CHECK(value_at(m, 0x300) == 0 && !written(m, 0x240));
  push.reset();

  // BSP MPEG-2 with the bit-plane buffer.
  NvKeplerVpLayout mp;
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Mpeg2, 720, 576, 2, &mp) == S::Ok);
  NvKeplerVpBspJob bm;
  bm.codec = NvKeplerVpCodec::Mpeg2;
  bm.layout = &mp;
  bm.bitstream = 0x200000;
  bm.intermediate = 0x800000;
  bm.bitplane = 0x300000;
  bm.slices = 36;
  bm.sequence = 1;
  CHECK(nvk_vp_bsp_submit(push, bm) == S::Ok);
  m = decode(push.words());
  CHECK(value_at(m, 0x700) == 0x20241 && value_at(m, 0x400) == 0x2000 && value_at(m, 0x404) == 0x8000 && value_at(m, 0x408) == 0x8002);
  CHECK(value_at(m, 0x40c) == 16382u << 8 && value_at(m, 0x410) == 0x3000 && value_at(m, 0x414) == 0x400 && !written(m, 0x418));
  push.reset();
  bm.bitplane = 0x300010;
  CHECK(nvk_vp_bsp_submit(push, bm) == S::BadArgument && push.size() == 0);
  bm.layout = &l;   // a layout of another codec
  bm.bitplane = 0x300000;
  CHECK(nvk_vp_bsp_submit(push, bm) == S::BadArgument);

  // VP H.264 (6.3): two references given, the others repeat the last one.
  const uint8_t slots[2] = {3, 5};
  NvKeplerVpVpJob vj;
  vj.codec = NvKeplerVpCodec::H264;
  vj.layout = &l;
  vj.bitstream = 0x100000;
  vj.intermediate = 0x400000;
  vj.references = 0x2000000;
  vj.slices = 4;
  vj.sequence = 9;
  vj.target_slot = 2;
  vj.reference_slots = ArrayView<const uint8_t>(slots, 2);
  CHECK(nvk_vp_vp_submit(push, vj) == S::Ok);
  m = decode(push.words());
  const auto slot = [](uint32_t s) { return 0x20000u + 12240u * s; };
  CHECK(value_at(m, 0x700) == 0x1113 && value_at(m, 0x704) == 9 && value_at(m, 0x708) == 0 && value_at(m, 0x70c) == 0);
  CHECK(value_at(m, 0x710) == 0x1002 && value_at(m, 0x714) == 0x4000 && value_at(m, 0x718) == 0x4170);
  CHECK(value_at(m, 0x71c) == 0x20000u + 220320u && value_at(m, 0x720) == 0x4008);
  CHECK(value_at(m, 0x724) == 0x1005 && value_at(m, 0x728) == 0 && value_at(m, 0x72c) == slot(2) && value_at(m, 0x730) == slot(3));
  CHECK(value_at(m, 0x734) == slot(5));
  for (uint32_t r = 2; r < 16; ++r) CHECK(value_at(m, 0x400 + (r - 2) * 4) == slot(5));
  CHECK(!written(m, 0x438 + 4) && value_at(m, 0x438) == 4 && value_at(m, 0x300) == 0);
  CHECK(m.size() == 7 + 2 + 5 + 14 + 1 + 1);
  push.reset();
  // A missing first reference takes the null slot; later ones the last valid one.
  const uint8_t gap[3] = {17, 2, 17};
  vj.reference_slots = ArrayView<const uint8_t>(gap, 3);
  CHECK(nvk_vp_vp_submit(push, vj) == S::Ok);
  m = decode(push.words());
  CHECK(value_at(m, 0x730) == slot(17) && value_at(m, 0x734) == slot(2) && value_at(m, 0x400) == slot(2) && value_at(m, 0x434) == slot(2));
  push.reset();
  vj.target_slot = 17;
  CHECK(nvk_vp_vp_submit(push, vj) == S::BadArgument && push.size() == 0);
  vj.target_slot = 2;
  vj.references = 0x2000010;
  CHECK(nvk_vp_vp_submit(push, vj) == S::BadArgument && push.size() == 0);
  vj.references = 0x2000000;
  const uint8_t too_many[17] = {};
  vj.reference_slots = ArrayView<const uint8_t>(too_many, 17);
  CHECK(nvk_vp_vp_submit(push, vj) == S::BadArgument && push.size() == 0);

  // VP MPEG-2: no bucket, no temporary area, no slice count, the two anchors only.
  const uint8_t anchors[2] = {0, 1};
  NvKeplerVpVpJob vm;
  vm.codec = NvKeplerVpCodec::Mpeg2;
  vm.layout = &mp;
  vm.bitstream = 0x200000;
  vm.intermediate = 0x800000;
  vm.references = 0x4000000;
  vm.slices = 36;
  vm.sequence = 1;
  vm.target_slot = 2;
  vm.reference_slots = ArrayView<const uint8_t>(anchors, 2);
  vm.semaphore.address = 0x5000;
  vm.semaphore.payload = 1;
  CHECK(nvk_vp_vp_submit(push, vm) == S::Ok);
  m = decode(push.words());
  CHECK(value_at(m, 0x700) == 0x1011 && value_at(m, 0x718) == 0x8002 && !written(m, 0x71c) && !written(m, 0x438) && !written(m, 0x400));
  CHECK(value_at(m, 0x72c) == 0x40000u + 2 * 2430u && value_at(m, 0x730) == 0x40000u && value_at(m, 0x734) == 0x40000u + 2430u);
  CHECK(value_at(m, 0x240) == 0 && value_at(m, 0x244) == 0x5000 && value_at(m, 0x300) == 1);
  push.reset();
  // VC-1 simple profile is refused.
  NvKeplerVpLayout vc;
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Vc1, 1280, 720, 2, &vc) == S::Ok);
  vm.codec = NvKeplerVpCodec::Vc1;
  vm.layout = &vc;
  vm.vc1_profile = 0;
  CHECK(nvk_vp_vp_submit(push, vm) == S::Unsupported && push.size() == 0);
  vm.vc1_profile = 1;
  CHECK(nvk_vp_vp_submit(push, vm) == S::Ok);
  m = decode(push.words());
  CHECK(value_at(m, 0x700) == 0x12 && written(m, 0x71c) && value_at(m, 0x71c) == 0x40000u + static_cast<uint32_t>(vc.tmp_offset >> 8));
  push.reset();

  // PPP (8) into 1920x1088 output surfaces.
  NvKeplerVpOutput out;
  CHECK(nvk_vp_output(1920, 1088, &out) == S::Ok);
  CHECK(out.luma.pitch == 1920 && out.luma.rows == 544 && out.luma.row_bytes == 1920 && out.luma.layer_bytes == 1044480);
  CHECK(out.chroma.pitch == 1920 && out.chroma.rows == 272 && out.chroma.row_bytes == 1920 && out.chroma.layer_bytes == 522240);
  NvKeplerVpLayout coded;
  CHECK(nvk_vp_layout(NvKeplerVpCodec::H264, 1920, 1088, 16, &coded) == S::Ok);
  NvKeplerVpPppJob pj;
  pj.codec = NvKeplerVpCodec::H264;
  pj.layout = &coded;
  pj.output = &out;
  pj.references = 0x2000000;
  pj.slot = 2;
  pj.luma = 0x8000000;
  pj.chroma = 0x9000000;
  pj.sequence = 12;
  CHECK(nvk_vp_ppp_submit(push, pj) == S::Ok);
  m = decode(push.words());
  const uint32_t s2 = 0x20000u + static_cast<uint32_t>(coded.ref_stride * 2 / 256);
  CHECK(value_at(m, 0x700) == 0x78781413u && value_at(m, 0x704) == 0x78784478u);
  CHECK(value_at(m, 0x708) == s2 && value_at(m, 0x70c) == s2 + coded.y2 && value_at(m, 0x710) == s2 + coded.cbcr && value_at(m, 0x714) == s2 + coded.cbcr2);
  CHECK(value_at(m, 0x718) == 0x80000 && value_at(m, 0x71c) == 0x80ff0 && value_at(m, 0x720) == 0x90000 && value_at(m, 0x724) == 0x907f8);
  CHECK(!written(m, 0x400) && value_at(m, 0x734) == 12 && value_at(m, 0x738) == 0x10 && value_at(m, 0x300) == 0);
  push.reset();
  pj.codec = NvKeplerVpCodec::Vc1;
  NvKeplerVpLayout vc2;
  CHECK(nvk_vp_layout(NvKeplerVpCodec::Vc1, 1280, 720, 2, &vc2) == S::Ok);
  NvKeplerVpOutput out2;
  CHECK(nvk_vp_output(1280, 720, &out2) == S::Ok);
  pj.layout = &vc2;
  pj.output = &out2;
  pj.pquant = 5;
  CHECK(nvk_vp_ppp_submit(push, pj) == S::Ok);
  m = decode(push.words());
  CHECK(value_at(m, 0x700) == (80u << 24 | 80u << 16 | 0x1412) && value_at(m, 0x400) == 5u << 11);
  push.reset();
  pj.pquant = 32;
  CHECK(nvk_vp_ppp_submit(push, pj) == S::BadArgument && push.size() == 0);
  pj.pquant = 5;
  pj.luma = 0x8000004;
  CHECK(nvk_vp_ppp_submit(push, pj) == S::BadArgument && push.size() == 0);
  pj.luma = 0x8000000;
  pj.slot = 3;   // the null slot of a two-reference layout
  CHECK(nvk_vp_ppp_submit(push, pj) == S::BadArgument);
}

void test_surfaces() {
  NvKeplerVpOutput o;
  CHECK(nvk_vp_output(100, 40, &o) == S::Ok);
  CHECK(o.luma.pitch == 128 && o.luma.rows == 20 && o.luma.layer_bytes == 4096 && o.luma.row_bytes == 100);
  CHECK(o.chroma.row_bytes == 100 && o.chroma.pitch == 128 && o.chroma.rows == 10 && o.chroma.layer_bytes == 2048);
  CHECK(nvk_vp_tiled_offset(o.luma, 70, 17) == 2048 + 1024 + 0 + 64 + 6);
  CHECK(nvk_vp_tiled_offset(o.luma, 5, 9) == 512 + 64 + 5);
  CHECK(nvk_vp_output(0, 4, &o) == S::BadArgument && nvk_vp_output(4097, 4, &o) == S::BadArgument);
  CHECK(nvk_vp_output(100, 40, &o) == S::Ok);
  // A luma surface with a value per field, column and row at the place 9.8 puts it; read back as a frame.
  std::vector<uint8_t> surface(o.luma.bytes(), 0);
  for (uint32_t layer = 0; layer < 2; ++layer)
    for (uint32_t y = 0; y < o.luma.rows; ++y)
      for (uint32_t x = 0; x < o.luma.row_bytes; ++x)
        surface[layer * o.luma.layer_bytes + nvk_vp_tiled_offset(o.luma, x, y)] = static_cast<uint8_t>(x * 7 + y * 3 + layer * 101);
  std::vector<uint8_t> frame(100 * 40, 0);
  CHECK(nvk_vp_read_fields(ConstByteView(surface.data(), surface.size()), o.luma, 0, 0, 100, 40, ByteView(frame.data(), frame.size()), 100) == S::Ok);
  bool same = true;
  for (uint32_t y = 0; y < 40; ++y)
    for (uint32_t x = 0; x < 100; ++x) same = same && frame[y * 100 + x] == static_cast<uint8_t>(x * 7 + (y >> 1) * 3 + (y & 1) * 101);
  CHECK(same);
  // A cropped window: bytes 30..89 (across the GOB edge at 64), rows 5..20, into a wider stride.
  std::vector<uint8_t> crop(16 * 80, 0xee);
  CHECK(nvk_vp_read_fields(ConstByteView(surface.data(), surface.size()), o.luma, 30, 5, 60, 16, ByteView(crop.data(), crop.size()), 80) == S::Ok);
  same = true;
  for (uint32_t j = 0; j < 16; ++j) {
    const uint32_t y = 5 + j;
    for (uint32_t x = 0; x < 60; ++x) same = same && crop[j * 80 + x] == static_cast<uint8_t>((30 + x) * 7 + (y >> 1) * 3 + (y & 1) * 101);
    same = same && crop[j * 80 + 60] == 0xee;
  }
  CHECK(same);
  const ConstByteView sv(surface.data(), surface.size());
  CHECK(nvk_vp_read_fields(sv, o.luma, 50, 0, 51, 1, ByteView(frame.data(), frame.size()), 100) == S::BadArgument);
  CHECK(nvk_vp_read_fields(sv, o.luma, 0, 39, 100, 2, ByteView(frame.data(), frame.size()), 100) == S::BadArgument);
  CHECK(nvk_vp_read_fields(sv, o.luma, 0, 0, 100, 40, ByteView(frame.data(), 100 * 40 - 1), 100) == S::BadArgument);
  CHECK(nvk_vp_read_fields(sv, o.luma, 0, 0, 100, 2, ByteView(frame.data(), frame.size()), 99) == S::BadArgument);
  CHECK(nvk_vp_read_fields(sv.first(sv.size() - 1), o.luma, 0, 0, 100, 2, ByteView(frame.data(), frame.size()), 100) == S::BadArgument);
  CHECK(nvk_vp_read_fields(sv, o.luma, 0, 0, 0, 2, ByteView(frame.data(), frame.size()), 100) == S::Ok);
}

}  // namespace

int main() {
  test_layouts();
  test_bitstream_contents();
  test_commands();
  test_bursts();
  test_surfaces();
  return nvktest::report("NvKeplerVpTest");
}
