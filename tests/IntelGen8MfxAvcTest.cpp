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

// AVC decode on the MFX engine (docs/Hardware/Intel/Gen8Broadwell.md 13.2, fields from Gen8Broadwell.VideoCommands.md), dword by
// dword: MFX_AVC_IMG_STATE (decode and the encode fields), the scaling lists, MFD_AVC_PICID_STATE, MFX_AVC_DIRECTMODE_STATE, the
// reference lists, the weight tables, the slice state with its positions (frame, field, MBAFF), MFD_AVC_BSD_OBJECT (CAVLC and
// CABAC), the phantom slice, and whole pictures: the command order, the output choice, the slot filling, and every refusal leaving
// the writer untouched.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxAvc.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Batch {
  explicit Batch(uint32_t dwords = 8192) : space(dwords, 0xdeadbeefu), w(ArrayView<uint32_t>(space.data(), space.size())) {}
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  uint32_t operator[](uint64_t i) const { return space[i]; }
  uint64_t count() const { return w.count(); }
};

Gen8AvcPicture hd_frame() {
  Gen8AvcPicture p;
  p.width_mbs = 120;
  p.height_mbs = 68;
  p.chroma_qp_offset = -2;
  p.second_chroma_qp_offset = 3;
  p.weighted_pred = true;
  p.weighted_bipred_idc = 1;
  p.cabac = true;
  p.reference = true;
  p.direct_8x8_inference = true;
  p.transform_8x8 = true;
  p.frame_mbs_only = true;
  return p;
}

void test_img_state() {
  Batch b;
  const Gen8AvcPicture p = hd_frame();
  CHECK(gen8_mfx_avc_img_state(b.w, p, nullptr) == MemStatus::Ok && b.count() == 17);
  CHECK(b[0] == 0x7100000fu && b[1] == 120u * 68 - 1 && b[2] == ((67u << 16) | 119u));
  CHECK(b[3] == ((3u << 24) | (0x1eu << 16) | (1u << 12) | (1u << 10)));
  CHECK(b[4] == ((1u << 10) | (1u << 7) | (1u << 4) | (1u << 3) | (1u << 2)));
  for (uint32_t i = 5; i < 17; ++i) CHECK(b[i] == 0);

  // A bottom field of a 1920 x 1088 interlaced stream: 34 rows, field bit, structure 3, not a reference.
  Gen8AvcPicture f = p;
  f.frame_mbs_only = false;
  f.structure = Gen8AvcStructure::BottomField;
  f.reference = false;
  f.cabac = false;
  f.chroma_format_idc = 0;
  Batch fb;
  CHECK(gen8_mfx_avc_img_state(fb.w, f, nullptr) == MemStatus::Ok);
  CHECK(fb[1] == 120u * 34 - 1 && fb[2] == ((33u << 16) | 119u));
  CHECK((fb[3] & 0x300u) == 0x300u && fb[4] == ((1u << 6) | (1u << 4) | (1u << 3) | 1u));
  // An MBAFF frame: bit 1, frame rows.
  Gen8AvcPicture m = f;
  m.structure = Gen8AvcStructure::Frame;
  m.mb_adaptive_frame_field = true;
  Batch mb;
  CHECK(gen8_mfx_avc_img_state(mb.w, m, nullptr) == MemStatus::Ok && mb[1] == 120u * 68 - 1 && (mb[4] & 3u) == 2u && (mb[3] & 0x300u) == 0);
  // mb_adaptive_frame_field in a field picture is not an MBAFF frame.
  Gen8AvcPicture mf = f;
  mf.mb_adaptive_frame_field = true;
  Batch mfb;
  CHECK(gen8_mfx_avc_img_state(mfb.w, mf, nullptr) == MemStatus::Ok && (mfb[4] & 3u) == 1u);

  // The encode fields.
  Gen8AvcImgEncode e;
  e.min_frame_size = 0x1234;
  e.mb_stat_enabled = true;
  e.mv_unpacked = true;
  e.mb_mv_format_follow = true;
  e.trellis_quantization = true;
  e.trellis_rounding = 6;
  e.trellis_chroma_disable = true;
  e.non_first_pass = true;
  e.min_frame_size_units = 2;
  e.mb_rate_control = true;
  e.force_ipcm_mask = true;
  e.frame_size_under_mask = true;
  e.frame_size_over_mask = true;
  e.inter_mb_max_size = 0xabc;
  e.intra_mb_max_size = 0x123;
  e.top_mb_trans_8x8 = true;
  for (uint8_t i = 0; i < 4; ++i) {
    e.slice_delta_qp_max[i] = static_cast<uint8_t>(i + 1);
    e.slice_delta_qp_min[i] = static_cast<uint8_t>(0x10 + i);
  }
  e.frame_bitrate_max = 0x3fff;
  e.frame_bitrate_max_kilobytes = true;
  e.frame_bitrate_min = 5;
  e.frame_bitrate_min_new_mode = true;
  e.slice_stats_stream_out = true;
  e.frame_bitrate_max_delta = 0x7fff;
  e.frame_bitrate_min_delta = 7;
  e.mmco5 = true;
  e.num_ref_frames = 4;
  e.active_refs_l1 = 2;
  e.active_refs_l0 = 3;
  e.initial_qp = 26;
  e.log2_max_poc_lsb_minus4 = 2;
  e.log2_max_frame_num_minus4 = 1;
  e.deblocking_filter_control_present = true;
  e.pic_order_cnt_type = 2;
  e.frame_num = 9;
  e.current_view_id = 0x3ff;
  e.max_view_idx_l0 = 15;
  Batch eb;
  CHECK(gen8_mfx_avc_img_state(eb.w, p, &e) == MemStatus::Ok && eb.count() == 17);
  CHECK(eb[4] == ((0x1234u << 16) | (1u << 15) | (1u << 12) | (1u << 10) | (1u << 8) | (1u << 7) | (1u << 4) | (1u << 3) | (1u << 2)));
  CHECK(eb[5] == ((1u << 31) | (6u << 28) | (1u << 27) | (1u << 16) | (2u << 10) | (1u << 9) | (1u << 7) | (1u << 3) | (1u << 2)));
  CHECK(eb[6] == ((0xabcu << 16) | 0x123u) && eb[7] == 1u && eb[8] == 0x04030201u && eb[9] == 0x13121110u);
  CHECK(eb[10] == ((1u << 31) | (0x3fffu << 16) | (1u << 14) | 5u) && eb[11] == ((1u << 31) | (0x7fffu << 16) | 7u) && eb[12] == 0);
  CHECK(eb[13] == ((1u << 29) | (4u << 24) | (2u << 16) | (3u << 8) | 26u));
  CHECK(eb[14] == ((2u << 24) | (1u << 16) | (1u << 15) | (2u << 2)) && eb[15] == (9u << 16) && eb[16] == ((15u << 12) | 0x3ffu));

  // Refusals write nothing.
  Batch r;
  for (auto mutate : {+[](Gen8AvcPicture& x) { x.chroma_format_idc = 2; }, +[](Gen8AvcPicture& x) { x.chroma_qp_offset = 13; },
                      +[](Gen8AvcPicture& x) { x.second_chroma_qp_offset = -13; }, +[](Gen8AvcPicture& x) { x.weighted_bipred_idc = 3; },
                      +[](Gen8AvcPicture& x) { x.width_mbs = 257; }, +[](Gen8AvcPicture& x) { x.height_mbs = 0; },
                      +[](Gen8AvcPicture& x) { x.structure = static_cast<Gen8AvcStructure>(2); },
                      +[](Gen8AvcPicture& x) { x.structure = Gen8AvcStructure::TopField; },   // with frame_mbs_only
                      +[](Gen8AvcPicture& x) { x.mb_adaptive_frame_field = true; },             // with frame_mbs_only
                      +[](Gen8AvcPicture& x) { x.frame_mbs_only = false; x.height_mbs = 67; }}) {
    Gen8AvcPicture bad = p;
    mutate(bad);
    CHECK(gen8_mfx_avc_img_state(r.w, bad, nullptr) == MemStatus::BadArgument && r.count() == 0);
  }
  for (auto mutate : {+[](Gen8AvcImgEncode& x) { x.trellis_rounding = 7; }, +[](Gen8AvcImgEncode& x) { x.inter_mb_max_size = 0x1000; },
                      +[](Gen8AvcImgEncode& x) { x.frame_bitrate_min = 0x4000; }, +[](Gen8AvcImgEncode& x) { x.initial_qp = 52; },
                      +[](Gen8AvcImgEncode& x) { x.pic_order_cnt_type = 3; }, +[](Gen8AvcImgEncode& x) { x.current_view_id = 0x400; },
                      +[](Gen8AvcImgEncode& x) { x.num_ref_frames = 32; }, +[](Gen8AvcImgEncode& x) { x.log2_max_frame_num_minus4 = 13; }}) {
    Gen8AvcImgEncode bad = e;
    mutate(bad);
    CHECK(gen8_mfx_avc_img_state(r.w, p, &bad) == MemStatus::BadArgument && r.count() == 0);
  }
  Batch small(16);
  CHECK(gen8_mfx_avc_img_state(small.w, p, nullptr) == MemStatus::NoSpace && small.count() == 0);
}

void test_qm_picid() {
  Gen8AvcScalingLists lists;
  for (uint32_t l = 0; l < 6; ++l)
    for (uint32_t i = 0; i < 16; ++i) lists.list4x4[l][i] = static_cast<uint8_t>(l * 16 + i);
  for (uint32_t l = 0; l < 2; ++l)
    for (uint32_t i = 0; i < 64; ++i) lists.list8x8[l][i] = static_cast<uint8_t>(0x80 + l * 64 + i);
  Batch b;
  CHECK(gen8_mfx_avc_qm(b.w, lists, false) == MemStatus::Ok && b.count() == 36);
  CHECK(b[0] == 0x70070010u && b[1] == 0 && b[2] == 0x03020100u && b[13] == 0x2f2e2d2cu && b[14] == 0 && b[17] == 0);
  CHECK(b[18] == 0x70070010u && b[19] == 1 && b[20] == 0x33323130u && b[31] == 0x5f5e5d5cu && b[32] == 0);
  Batch e;
  CHECK(gen8_mfx_avc_qm(e.w, lists, true) == MemStatus::Ok && e.count() == 72);
  CHECK(e[37] == 2 && e[38] == 0x83828180u && e[53] == 0xbfbebdbcu && e[55] == 3 && e[56] == 0xc3c2c1c0u && e[71] == 0xfffefdfcu);
  Gen8AvcScalingLists flat;
  gen8_avc_flat_scaling_lists(&flat);
  Batch fb;
  CHECK(gen8_mfx_avc_qm(fb.w, flat, true) == MemStatus::Ok && fb[2] == 0x10101010u && fb[13] == 0x10101010u && fb[14] == 0 &&
        fb[71] == 0x10101010u);
  Batch small(71);
  CHECK(gen8_mfx_avc_qm(small.w, lists, true) == MemStatus::NoSpace && small.count() == 0);

  uint16_t ids[16];
  for (uint16_t i = 0; i < 16; ++i) ids[i] = static_cast<uint16_t>(0x100 + i);
  Batch p;
  CHECK(gen8_mfd_avc_picid_state(p.w, true, ids) == MemStatus::Ok && gen8_mfd_avc_picid_state(p.w, false, ids) == MemStatus::Ok);
  CHECK(p[0] == 0x71250008u && p[1] == 0 && p[2] == 0x01010100u && p[9] == 0x010f010eu && p[11] == 1 && p.count() == 20);
  Batch ps(9);
  CHECK(gen8_mfd_avc_picid_state(ps.w, true, ids) == MemStatus::NoSpace && ps.count() == 0);
}

void test_direct_lists_weights() {
  Gen8AvcDirectMode d;
  for (uint32_t i = 0; i < 16; ++i) {
    d.references[i] = 0x1'0000'0000ull + i * 0x10000;
    d.poc[i][0] = static_cast<int32_t>(i) * 2;
    d.poc[i][1] = -static_cast<int32_t>(i) * 2 - 1;
  }
  d.references_mocs = 0x3;
  d.current = 0x2'0000'0040ull;
  d.current_mocs = 0x7f;
  d.current_poc[0] = 40;
  d.current_poc[1] = 41;
  Batch b;
  CHECK(gen8_mfx_avc_directmode_state(b.w, d) == MemStatus::Ok && b.count() == 71);
  CHECK(b[0] == 0x71020045u && b[1] == 0 && b[2] == 1 && b[3] == 0x10000u && b[4] == 1 && b[31] == 0xf0000u && b[32] == 1);
  CHECK(b[33] == 3 && b[34] == 0x40 && b[35] == 2 && b[36] == 0x7f);
  CHECK(b[37] == 0 && b[38] == 0xffffffffu && b[39] == 2 && b[40] == static_cast<uint32_t>(-3) && b[67] == 30u && b[69] == 40 && b[70] == 41);
  for (auto mutate : {+[](Gen8AvcDirectMode& x) { x.references[3] = 0x1020; }, +[](Gen8AvcDirectMode& x) { x.current = 1ull << 48; },
                      +[](Gen8AvcDirectMode& x) { x.current_mocs = 0x80; }, +[](Gen8AvcDirectMode& x) { x.references_mocs = 0xff; }}) {
    Gen8AvcDirectMode bad = d;
    mutate(bad);
    Batch r;
    CHECK(gen8_mfx_avc_directmode_state(r.w, bad) == MemStatus::BadArgument && r.count() == 0);
  }

  CHECK(gen8_avc_ref_entry(0, false, true, false) == 0x20 && gen8_avc_ref_entry(15, true, false, true) == 0x5f &&
        gen8_avc_ref_entry(3, false, false, false) == 0x06);
  uint8_t entries[32];
  for (uint32_t i = 0; i < 32; ++i) entries[i] = i < 3 ? gen8_avc_ref_entry(i, false, true, false) : kGen8AvcRefUnused;
  Batch l;
  CHECK(gen8_mfx_avc_ref_idx_state(l.w, 1, entries) == MemStatus::Ok && l.count() == 10);
  CHECK(l[0] == 0x71040008u && l[1] == 1 && l[2] == 0xff242220u && l[3] == 0xffffffffu && l[9] == 0xffffffffu);
  Batch lr;
  CHECK(gen8_mfx_avc_ref_idx_state(lr.w, 2, entries) == MemStatus::BadArgument);
  entries[7] = 0x80;
  CHECK(gen8_mfx_avc_ref_idx_state(lr.w, 0, entries) == MemStatus::BadArgument && lr.count() == 0);

  Gen8AvcWeightTable t;
  for (uint32_t i = 0; i < 32; ++i)
    for (uint32_t k = 0; k < 6; ++k) t.entries[i][k] = static_cast<int16_t>((k & 1) ? -static_cast<int>(i) - 1 : static_cast<int>(64 + i));
  Batch wt;
  CHECK(gen8_mfx_avc_weightoffset_state(wt.w, 0, t) == MemStatus::Ok && wt.count() == 98);
  CHECK(wt[0] == 0x71050060u && wt[1] == 0 && wt[2] == 0xffff0040u && wt[3] == 0xffff0040u && wt[4] == 0xffff0040u);
  CHECK(wt[5] == 0xfffe0041u && wt[97] == ((0xffe0u << 16) | 95u));
  Batch wr(97);
  CHECK(gen8_mfx_avc_weightoffset_state(wr.w, 2, t) == MemStatus::BadArgument && gen8_mfx_avc_weightoffset_state(wr.w, 1, t) == MemStatus::NoSpace &&
        wr.count() == 0);

  Gen8AvcSliceType type;
  const Gen8AvcSliceType expected[10] = {Gen8AvcSliceType::P, Gen8AvcSliceType::B, Gen8AvcSliceType::I, Gen8AvcSliceType::P, Gen8AvcSliceType::I,
                                         Gen8AvcSliceType::P, Gen8AvcSliceType::B, Gen8AvcSliceType::I, Gen8AvcSliceType::P, Gen8AvcSliceType::I};
  for (uint32_t i = 0; i < 10; ++i) CHECK(gen8_avc_slice_type(i, &type) && type == expected[i]);
  CHECK(!gen8_avc_slice_type(10, &type) && !gen8_avc_slice_type(0, nullptr));
}

Gen8AvcSlice slice_at(uint32_t first, Gen8AvcSliceType type) {
  Gen8AvcSlice s;
  s.type = type;
  s.num_ref_idx_l0 = 2;
  s.num_ref_idx_l1 = 1;
  s.first_mb_in_slice = first;
  s.offset = 0x200 + first;
  s.size = 1000;
  s.header_bits = 37;
  s.qp = 30;
  for (auto& list : s.ref_list)
    for (uint8_t& e : list) e = kGen8AvcRefUnused;
  s.ref_list[0][0] = gen8_avc_ref_entry(0, false, true, false);
  s.ref_list[0][1] = gen8_avc_ref_entry(1, false, true, false);
  s.ref_list[1][0] = gen8_avc_ref_entry(2, false, true, false);
  return s;
}

void test_slice() {
  Gen8AvcPicture p = hd_frame();
  p.cabac = false;
  // Positions: frame, MBAFF (pairs, rows by two), field.
  Gen8AvcPosition pos = gen8_avc_slice_position(p, 245);
  CHECK(pos.column == 5 && pos.row == 2 && gen8_avc_picture_rows(p) == 68);
  Gen8AvcPicture m = p;
  m.frame_mbs_only = false;
  m.mb_adaptive_frame_field = true;
  pos = gen8_avc_slice_position(m, 245);
  CHECK(pos.column == 5 && pos.row == 4 && gen8_avc_picture_rows(m) == 68);
  Gen8AvcPicture f = m;
  f.structure = Gen8AvcStructure::TopField;
  pos = gen8_avc_slice_position(f, 245);
  CHECK(pos.column == 5 && pos.row == 2 && gen8_avc_picture_rows(f) == 34);

  Gen8AvcSlice s = slice_at(240, Gen8AvcSliceType::B);
  s.luma_log2_weight_denom = 5;
  s.chroma_log2_weight_denom = 6;
  s.direct_spatial_mv_pred = true;
  s.disable_deblocking_filter_idc = 2;
  s.cabac_init_idc = 1;
  s.alpha_c0_offset_div2 = -3;
  s.beta_offset_div2 = 2;
  Batch b;
  CHECK(gen8_mfx_avc_slice_state(b.w, p, s, Gen8AvcPosition{10, 3}, false) == MemStatus::Ok && b.count() == 11);
  CHECK(b[0] == 0x71030009u && b[1] == 1 && b[2] == ((1u << 24) | (2u << 16) | (6u << 8) | 5u));
  CHECK(b[3] == ((1u << 29) | (2u << 27) | (1u << 24) | (30u << 16) | (2u << 8) | 0xdu));
  CHECK(b[4] == ((2u << 24) | (0u << 16) | 240u) && b[5] == ((3u << 16) | 10u) && b[6] == 0);
  for (uint32_t i = 7; i < 11; ++i) CHECK(b[i] == 0);
  // Last slice: the picture end; I slices carry no list counts, P slices no list 1.
  Gen8AvcSlice i_slice = slice_at(0, Gen8AvcSliceType::I);
  CHECK(gen8_mfx_avc_slice_state(b.w, p, i_slice, Gen8AvcPosition{0, 68}, true) == MemStatus::Ok);
  CHECK(b[12] == 2 && b[13] == 0 && b[15] == 0 && b[16] == (68u << 16) && b[17] == (1u << 19));
  Gen8AvcSlice p_slice = slice_at(0, Gen8AvcSliceType::P);
  CHECK(gen8_mfx_avc_slice_state(b.w, p, p_slice, Gen8AvcPosition{0, 1}, false) == MemStatus::Ok && b[23] == 0 && b[24] == (2u << 16));
  const uint64_t used = b.count();
  // The next position must lie after the slice and inside the picture (or at its end).
  CHECK(gen8_mfx_avc_slice_state(b.w, p, s, Gen8AvcPosition{0, 2}, false) == MemStatus::BadArgument);
  CHECK(gen8_mfx_avc_slice_state(b.w, p, s, Gen8AvcPosition{1, 68}, true) == MemStatus::BadArgument);
  CHECK(gen8_mfx_avc_slice_state(b.w, p, s, Gen8AvcPosition{120, 3}, false) == MemStatus::BadArgument);
  for (auto mutate : {+[](Gen8AvcSlice& x) { x.qp = 52; }, +[](Gen8AvcSlice& x) { x.alpha_c0_offset_div2 = 7; },
                      +[](Gen8AvcSlice& x) { x.beta_offset_div2 = -7; }, +[](Gen8AvcSlice& x) { x.first_mb_in_slice = 120 * 68; },
                      +[](Gen8AvcSlice& x) { x.num_ref_idx_l0 = 0; }, +[](Gen8AvcSlice& x) { x.num_ref_idx_l1 = 33; },
                      +[](Gen8AvcSlice& x) { x.disable_deblocking_filter_idc = 3; }, +[](Gen8AvcSlice& x) { x.cabac_init_idc = 3; },
                      +[](Gen8AvcSlice& x) { x.luma_log2_weight_denom = 8; }, +[](Gen8AvcSlice& x) { x.type = static_cast<Gen8AvcSliceType>(3); },
                      +[](Gen8AvcSlice& x) { x.ref_list[1][5] = 0x90; }}) {
    Gen8AvcSlice bad = s;
    mutate(bad);
    CHECK(gen8_mfx_avc_slice_state(b.w, p, bad, Gen8AvcPosition{10, 3}, false) == MemStatus::BadArgument);
    CHECK(gen8_mfd_avc_bsd_object(b.w, p, bad, false) == MemStatus::BadArgument);
  }
  // The slice's data only matters to the BSD object (an encoder's slice state has none).
  for (auto mutate : {+[](Gen8AvcSlice& x) { x.size = 0; }, +[](Gen8AvcSlice& x) { x.offset = 1u << 29; },
                      +[](Gen8AvcSlice& x) { x.header_bits = 8009; }}) {
    Gen8AvcSlice bad = s;
    mutate(bad);
    CHECK(gen8_mfd_avc_bsd_object(b.w, p, bad, false) == MemStatus::BadArgument);
    Batch e;
    CHECK(gen8_mfx_avc_slice_state(e.w, p, bad, Gen8AvcPosition{10, 3}, false) == MemStatus::Ok && e.count() == 11);
  }
  // A P slice with an empty list 1 count is fine (list 1 is not used).
  Gen8AvcSlice p0 = slice_at(0, Gen8AvcSliceType::P);
  p0.num_ref_idx_l1 = 0;
  CHECK(gen8_mfd_avc_bsd_object(b.w, p, p0, false) == MemStatus::Ok);
  CHECK(b.count() == used + 6);
  // MBAFF: units are pairs (120 x 34).
  Gen8AvcSlice pair = slice_at(120 * 34, Gen8AvcSliceType::I);
  CHECK(gen8_mfx_avc_slice_state(b.w, m, pair, Gen8AvcPosition{0, 68}, true) == MemStatus::BadArgument);
  pair.first_mb_in_slice = 120 * 34 - 1;
  Batch mb;
  CHECK(gen8_mfx_avc_slice_state(mb.w, m, pair, Gen8AvcPosition{0, 68}, true) == MemStatus::Ok && mb[4] == ((66u << 24) | (119u << 16) | 4079u));

  // BSD objects: CAVLC keeps the bit offset, CABAC rounds the byte up.
  Batch o;
  CHECK(gen8_mfd_avc_bsd_object(o.w, p, s, false) == MemStatus::Ok && o.count() == 6);
  CHECK(o[0] == 0x71280004u && o[1] == 1000 && o[2] == 0x200u + 240 && o[3] == 0 && o[4] == ((4u << 16) | (1u << 7) | 5u) && o[5] == 0);
  Gen8AvcPicture c = hd_frame();
  CHECK(gen8_mfd_avc_bsd_object(o.w, c, s, true) == MemStatus::Ok && o[10] == ((5u << 16) | (1u << 7) | (1u << 3)));
  s.header_bits = 40;
  CHECK(gen8_mfd_avc_bsd_object(o.w, c, s, false) == MemStatus::Ok && o[16] == ((5u << 16) | (1u << 7)));
  Batch os(5);
  CHECK(gen8_mfd_avc_bsd_object(os.w, p, s, false) == MemStatus::NoSpace && os.count() == 0);

  // The phantom slice: macroblock 0 up to the first slice, a BSD object of no data.
  Batch ph;
  CHECK(gen8_mfx_avc_phantom_slice(ph.w, p, Gen8AvcPosition{7, 2}) == MemStatus::Ok && ph.count() == 17);
  CHECK(ph[0] == 0x71030009u && ph[1] == 0 && ph[2] == 0 && ph[3] == 0 && ph[4] == 0 && ph[5] == ((2u << 16) | 7u));
  for (uint32_t i = 6; i < 11; ++i) CHECK(ph[i] == 0);
  CHECK(ph[11] == 0x71280004u);
  for (uint32_t i = 12; i < 17; ++i) CHECK(ph[i] == 0);
  CHECK(gen8_mfx_avc_phantom_slice(ph.w, p, Gen8AvcPosition{0, 0}) == MemStatus::BadArgument);
  CHECK(gen8_mfx_avc_phantom_slice(ph.w, p, Gen8AvcPosition{0, 68}) == MemStatus::BadArgument);
  CHECK(gen8_mfx_avc_phantom_slice(ph.w, p, Gen8AvcPosition{120, 1}) == MemStatus::BadArgument && ph.count() == 17);

  // The encoder's fields of the slice state.
  Gen8AvcSliceEncode e;
  e.rate_control_counter = true;
  e.reset_rate_control_counter = true;
  e.rc_trigger_mode = 2;
  e.rc_stable_tolerance = 0xa;
  e.rc_panic = true;
  e.rc_panic_cbp = true;
  e.direct_conversion_disable = true;
  e.skip_conversion_disable = true;
  e.header_insertion = true;
  e.slice_data_insertion = true;
  e.tail_insertion = true;
  e.emulation_byte_insert = true;
  e.cabac_zero_word_insert = true;
  e.slice_id = 9;
  e.stream_id = 3;
  e.pak_bse_offset = 0x1234567;
  e.qp_max_negative = 0x81;
  e.qp_max_positive = 0x42;
  e.shrink_resistance = 1;
  e.shrink_init = 2;
  e.grow_resistance = 3;
  e.grow_init = 4;
  e.round_inter_enable = true;
  e.round_inter = 5;
  e.round_intra_enable = true;
  e.round_intra = 6;
  for (uint8_t i = 0; i < 6; ++i) e.correct[i] = static_cast<uint8_t>(i + 1);
  for (uint8_t i = 0; i < 8; ++i) e.clamp[i] = static_cast<uint8_t>(15 - i);
  Batch es;
  CHECK(gen8_mfx_avc_slice_state(es.w, p, i_slice, Gen8AvcPosition{0, 68}, true, &e) == MemStatus::Ok && es.count() == 11);
  CHECK(es[6] == ((1u << 31) | (1u << 30) | (2u << 28) | (0xau << 24) | (1u << 23) | (1u << 22) | (1u << 21) | (1u << 20) | (1u << 19) |
                  (1u << 17) | (1u << 16) | (1u << 15) | (1u << 13) | (1u << 12) | (9u << 4) | 3u));
  CHECK(es[7] == 0x1234567u && es[8] == 0x81421234u && es[9] == ((1u << 31) | (5u << 28) | (1u << 27) | (6u << 24) | 0x654321u) &&
        es[10] == 0x89abcdefu);
  for (auto mutate : {+[](Gen8AvcSliceEncode& x) { x.rc_trigger_mode = 3; }, +[](Gen8AvcSliceEncode& x) { x.slice_id = 16; },
                      +[](Gen8AvcSliceEncode& x) { x.pak_bse_offset = 1u << 29; }, +[](Gen8AvcSliceEncode& x) { x.correct[5] = 16; },
                      +[](Gen8AvcSliceEncode& x) { x.clamp[0] = 16; }, +[](Gen8AvcSliceEncode& x) { x.round_intra = 8; }}) {
    Gen8AvcSliceEncode bad = e;
    mutate(bad);
    CHECK(gen8_mfx_avc_slice_state(es.w, p, i_slice, Gen8AvcPosition{0, 68}, true, &bad) == MemStatus::BadArgument && es.count() == 11);
  }
}

// Walks a stream by its headers (every MFX command and MI_FLUSH_DW has length field = dwords - 2).
std::vector<uint32_t> headers(const Batch& b) {
  std::vector<uint32_t> out;
  for (uint64_t i = 0; i < b.count();) {
    out.push_back(b[i]);
    const bool mi = (b[i] >> 29) == 0;   // MI_FLUSH_DW: length in bits 5:0 (bit 7 is the video cache invalidate)
    i += (b[i] & (mi ? 0x3fu : 0xfffu)) + 2;
  }
  return out;
}

struct AvcFixture {
  Gen8AvcDecode d;
  Gen8AvcSlice slices[3];
  Gen8AvcWeightTable l0, l1;
  AvcFixture() {
    d.picture = hd_frame();
    d.output.width = 1920;
    d.output.height = 1088;
    d.output.pitch = 2048;
    d.output.cb_row_offset = 1088;
    d.output_address = 0x40'0000;
    d.references[2] = 0x80'0000;
    d.references[5] = 0xc0'0000;
    d.bitstream.address = 0x10'0000;
    d.bitstream_end = 0x20'0000;
    d.intra_row = 0x30'0000;
    d.deblocking_row = 0x30'2000;
    d.bsd_mpc_row = 0x30'a000;
    d.mpr_row = 0x30'e000;
    d.direct.current = 0x50'0000;
    d.direct.references[2] = 0x58'0000;
    for (uint16_t i = 0; i < 16; ++i) d.picture_ids[i] = i;
    slices[0] = slice_at(120, Gen8AvcSliceType::P);   // row 1: the phantom slice covers row 0
    slices[0].weights[0] = &l0;
    slices[0].disable_deblocking_filter_idc = 1;
    slices[1] = slice_at(1200, Gen8AvcSliceType::B);
    slices[1].weights[0] = &l0;
    slices[1].weights[1] = &l1;
    slices[1].disable_deblocking_filter_idc = 1;
    slices[2] = slice_at(4000, Gen8AvcSliceType::I);
    slices[2].disable_deblocking_filter_idc = 1;
    d.slices = ArrayView<const Gen8AvcSlice>(slices, 3);
  }
};

void test_picture() {
  AvcFixture fx;
  Gen8AvcDecode& d = fx.d;
  Batch b;
  const uint64_t expected = gen8_mfx_avc_picture_dwords(d);
  CHECK(gen8_mfx_avc_picture(b.w, d) == MemStatus::Ok && b.count() == expected);
  const std::vector<uint32_t> order = headers(b);
  const uint32_t flush = 0x13000002u;
  const std::vector<uint32_t> want = {flush | (1u << 7), 0x70000003u, 0x70010004u, 0x7002003bu, 0x70030018u, 0x70040008u,
                                      0x70070010u, 0x70070010u, 0x70070010u, 0x70070010u, 0x71250008u, 0x7100000fu,
                                      // phantom
                                      0x71030009u, 0x71280004u,
                                      // P: direct, list 0, weights l0, slice, BSD
                                      0x71020045u, 0x71040008u, 0x71050060u, 0x71030009u, 0x71280004u,
                                      // B: direct, lists 0 and 1, weights l0 and l1, slice, BSD
                                      0x71020045u, 0x71040008u, 0x71040008u, 0x71050060u, 0x71050060u, 0x71030009u, 0x71280004u,
                                      // I: direct, slice, BSD
                                      0x71020045u, 0x71030009u, 0x71280004u, flush};
  CHECK(order == want);
  CHECK(expected == 8 + 5 + 6 + 61 + 26 + 10 + 4 * 18 + 10 + 17 + 17 + (71 + 10 + 98 + 17) + (71 + 20 + 196 + 17) + (71 + 17));
  // Every slice has deblocking off (idc 1): the pre-deblocking output.
  CHECK(b[5] == ((1u << 17) | (1u << 8) | 2u));
  // Buffers: both outputs at the picture, row stores, empty reference slots filled with the first one in use.
  const uint64_t buf = 4 + 5 + 6;
  CHECK(b[buf + 1] == 0x40'0000u && b[buf + 4] == 0x40'0000u && b[buf + 13] == 0x30'0000u && b[buf + 16] == 0x30'2000u);
  CHECK(b[buf + 19] == 0x80'0000u && b[buf + 19 + 2 * 2] == 0x80'0000u && b[buf + 19 + 2 * 5] == 0xc0'0000u && b[buf + 19 + 2 * 15] == 0x80'0000u);
  const uint64_t bsp = buf + 61 + 26;
  CHECK(b[bsp + 1] == 0x30'a000u && b[bsp + 4] == 0x30'e000u && b[bsp + 7] == 0);
  // Flat lists (no scaling given), the 8x8 lists sent with transform_8x8.
  CHECK(b[bsp + 10 + 2] == 0x10101010u && b[bsp + 10 + 3 * 18 + 1] == 3);
  // The phantom slice ends at the first slice (row 1, column 0); the slices' next positions; the last ends at the picture.
  const uint64_t phantom = bsp + 10 + 72 + 10 + 17;
  CHECK(b[phantom + 5] == (1u << 16));
  const uint64_t direct0 = phantom + 17;
  CHECK(b[direct0 + 1] == 0x50'0000u && b[direct0 + 1 + 4] == 0x58'0000u && b[direct0 + 34] == 0x50'0000u);
  const uint64_t slice0 = direct0 + 71 + 10 + 98;
  CHECK(b[slice0 + 4] == ((1u << 24) | 120u) && b[slice0 + 5] == ((10u << 16) | 0u) && b[slice0 + 6] == 0);
  const uint64_t slice1 = slice0 + 17 + 71 + 20 + 196;
  CHECK(b[slice1 + 5] == ((33u << 16) | 40u) && b[slice1 + 6] == 0);
  const uint64_t slice2 = slice1 + 17 + 71;
  CHECK(b[slice2 + 1] == 2 && b[slice2 + 5] == (68u << 16) && b[slice2 + 6] == (1u << 19) && (b[slice2 + 11 + 4] & (1u << 3)) != 0);

  // A slice with deblocking on selects the post-deblocking output; a first slice at 0 has no phantom.
  fx.slices[0].first_mb_in_slice = 0;
  fx.slices[2].disable_deblocking_filter_idc = 0;
  Batch c;
  CHECK(gen8_mfx_avc_picture(c.w, d) == MemStatus::Ok && c.count() == expected - 17 && c[5] == ((1u << 17) | (1u << 9) | 2u));
  CHECK(headers(c)[12] == 0x71020045u);
  // No reference at all: every slot points at the output picture.
  for (uint64_t& r : d.references) r = 0;
  Batch n;
  CHECK(gen8_mfx_avc_picture(n.w, d) == MemStatus::Ok && n[buf + 19] == 0x40'0000u && n[buf + 19 + 30] == 0x40'0000u);

  // Refusals write nothing.
  for (int k = 0; k < 9; ++k) {
    AvcFixture bad;
    Gen8AvcSlice reordered[2] = {bad.slices[1], bad.slices[0]};
    switch (k) {
      case 0: bad.d.slices = ArrayView<const Gen8AvcSlice>(); break;
      case 1: bad.d.slices = ArrayView<const Gen8AvcSlice>(reordered, 2); break;
      case 2: bad.d.output_address = 0; break;
      case 3: bad.d.direct.current = 0; break;
      case 4: bad.slices[1].weights[1] = nullptr; break;   // explicit bipred needs both tables
      case 5: bad.slices[0].weights[0] = nullptr; break;   // weighted_pred needs list 0's
      case 6: bad.d.bitstream.address = 0x10'0040; break;
      case 7: bad.d.output.pitch = 0; break;
      case 8: bad.d.intra_row = 0x30'0020; break;
    }
    Batch r;
    CHECK(gen8_mfx_avc_picture(r.w, bad.d) == MemStatus::BadArgument && r.count() == 0 && gen8_mfx_avc_picture_dwords(bad.d) == 0);
  }
  // Implicit bipred and no weighted_pred need no tables.
  AvcFixture implicit;
  implicit.d.picture.weighted_pred = false;
  implicit.d.picture.weighted_bipred_idc = 2;
  implicit.slices[0].weights[0] = nullptr;
  implicit.slices[1].weights[0] = implicit.slices[1].weights[1] = nullptr;
  Batch ib;
  CHECK(gen8_mfx_avc_picture(ib.w, implicit.d) == MemStatus::Ok && ib.count() == expected - 3 * 98);
  AvcFixture full;
  Batch small(static_cast<uint32_t>(expected - 1));
  CHECK(gen8_mfx_avc_picture(small.w, full.d) == MemStatus::NoSpace && small.count() == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_img_state();
  test_qm_picid();
  test_direct_lists_weights();
  test_slice();
  test_picture();
  if (g_failed) {
    printf("IntelGen8MfxAvcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8MfxAvcTest: all passed\n");
  return 0;
}
