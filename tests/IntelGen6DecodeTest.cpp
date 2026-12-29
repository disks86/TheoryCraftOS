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

// Video decoding on the Sandy Bridge video ring (Gen6SandyBridge.Video.md sections 2 and 3): the headers of 2.1, the scratch sizes and
// the NV12 surface of 3.2, the frame-store table of 3.3, the exact dwords of every common command and of every AVC, MPEG-2 and VC-1
// command (values worked out by hand from the tables of 3.2 to 3.6), the AVC phantom slices, and the picture batches of 3.1 (command
// order, output selection, reference-slot rules, every refusal, short buffers).
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Decode.hpp"

using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

void test_headers() {
  // 2.1: (3 << 29) | (2 << 27) | (opcode << 24) | (A << 21) | (B << 16) | (dwords - 2), worked out by hand.
  CHECK(mfx::kPipeModeSelect == 0x70000002u);
  CHECK(mfx::kSurfaceState == 0x70010004u);
  CHECK(mfx::kPipeBufAddrState == 0x70020016u);
  CHECK(mfx::kIndObjBaseAddrState == 0x70030009u);
  CHECK(mfx::kBspBufBaseAddrState == 0x70040002u);
  CHECK(mfx::kAvcImgState == 0x7100000Bu);
  CHECK(mfx::kAvcQmState == 0x71010000u);
  CHECK(mfx::kAvcDirectModeState == 0x71020043u);
  CHECK(mfx::kAvcSliceState == 0x71030009u);          // 11 dwords as the driver writes it
  CHECK(mfx::kAvcRefIdxState == 0x71040008u);
  CHECK(mfx::kAvcWeightOffsetState == 0x71050060u);   // 98 dwords
  CHECK(mfx::kAvcBsdObject == 0x71280004u);
  CHECK(mfx::kAvcFqmState == 0x7142006Fu);
  CHECK(mfx::kAvcInsertObject == 0x71480000u);
  CHECK(mfx::kAvcPakObject == 0x71490009u);
  CHECK(mfx::kVc1PicState == 0x72000004u);
  CHECK(mfx::kVc1PredPipeState == 0x72010005u);       // 7 dwords
  CHECK(mfx::kVc1DirectModeState == 0x72020001u);
  CHECK(mfx::kVc1BsdObject == 0x72280002u);
  CHECK(mfx::kMpeg2PicState == 0x73000002u);          // 4 dwords
  CHECK(mfx::kMpeg2QmState == 0x73010010u);
  CHECK(mfx::kMpeg2BsdObject == 0x73280003u);
  // Where the generated (Mesa) table agrees with 2.1, the headers are the same.
  CHECK(mfx::kPipeModeSelect == cmd::mfx_pipe_mode_select::kHeader);
  CHECK(mfx::kPipeBufAddrState == cmd::mfx_pipe_buf_addr_state::kHeader);
  CHECK(mfx::kAvcImgState == cmd::mfx_avc_img_state::kHeader);
  CHECK(mfx::kAvcDirectModeState == cmd::mfx_avc_directmode_state::kHeader);
  CHECK(mfx::kAvcBsdObject == cmd::mfd_avc_bsd_object::kHeader);
  CHECK(mfx::kMpeg2QmState == cmd::mfx_mpeg2_qm_state::kHeader);
  CHECK(mfx::kVc1BsdObject == cmd::mfd_vc1_bsd_object::kHeader);
  CHECK(mfx::kAvcFqmState == cmd::mfc_avc_fqm_state::kHeader);
}

void test_sizes_and_surface() {
  MfxScratchSizes s;
  CHECK(mfx_decode_scratch_sizes(MfxCodec::Avc, 120, 68, &s));
  CHECK(s.intra_row_store == 7680 && s.deblocking_row_store == 30720 && s.bsd_mpc_row_store == 11520 && s.mpr_row_store == 7680);
  CHECK(s.direct_mv_per_field == 557056 && s.direct_mv_per_picture == 1114112 && s.bitplane == 0);
  CHECK(mfx_decode_scratch_sizes(MfxCodec::Vc1, 45, 36, &s));
  CHECK(s.intra_row_store == 0 && s.deblocking_row_store == 20160 && s.bsd_mpc_row_store == 4320 && s.mpr_row_store == 0);
  CHECK(s.direct_mv_per_field == 294912 && s.direct_mv_per_picture == 294912 && s.bitplane == 23u * 36u);
  CHECK(mfx_decode_scratch_sizes(MfxCodec::Mpeg2, 45, 36, &s));
  CHECK(s.bsd_mpc_row_store == 4320 && s.intra_row_store == 0 && s.deblocking_row_store == 0 && s.direct_mv_per_picture == 0);
  CHECK(!mfx_decode_scratch_sizes(MfxCodec::Avc, 0, 1, &s) && !mfx_decode_scratch_sizes(MfxCodec::Avc, 129, 1, &s) &&
        !mfx_decode_scratch_sizes(MfxCodec::Avc, 1, 129, &s));
  CHECK(mfx_decode_scratch_sizes(MfxCodec::Avc, 128, 128, &s));

  MfxSurfaceLayout l;
  CHECK(mfx_surface_layout(1920, 1080, &l) && l.pitch == 1920 && l.luma_rows == 1088 && l.chroma_rows == 544 && l.bytes == 1920u * 1632u);
  CHECK(mfx_surface_layout(720, 480, &l) && l.pitch == 768 && l.luma_rows == 480 && l.chroma_rows == 256 && l.bytes == 768u * 736u);
  CHECK(mfx_surface_layout(2048, 2048, &l) && l.pitch == 2048 && l.luma_rows == 2048 && l.chroma_rows == 1024);
  CHECK(!mfx_surface_layout(0, 16, &l) && !mfx_surface_layout(16, 0, &l) && !mfx_surface_layout(2049, 16, &l) &&
        !mfx_surface_layout(16, 2049, &l));

  MfxSurface surface{0x100000, 1920, 1080, 1920, 1088};
  Buffer b;
  CHECK(emit_mfx_surface_state(b.writer, surface) == MemStatus::Ok);
  CHECK(same(b.written(), {0x70010004u, 0, (1079u << 19) | (1919u << 6), (4u << 28) | (1u << 27) | (1919u << 3) | 2u | 1u, 1088u, 0}));
  every_short_writer(6, [&](IntelMemCommandWriter& w) { return emit_mfx_surface_state(w, surface); });
  const MfxSurface bad[] = {
      {0x100000, 1920, 1080, 1984, 1088},   // pitch not whole tiles... 1984 = 15.5 tiles
      {0x100000, 1920, 1080, 1792, 1088},   // pitch below the width
      {0x100000, 1920, 1080, 1920, 1072},   // chroma before the end of the luma rows
      {0x100000, 1920, 1080, 1920, 1100},   // chroma row not a tile row
      {0x100800, 1920, 1080, 1920, 1088},   // not page aligned
      {0, 1920, 1080, 1920, 1088},          // no surface
      {0x100000, 0, 1080, 1920, 1088},
      {0x100000, 2049, 1080, 2176, 1088},
      {uint64_t{1} << 32, 1920, 1080, 1920, 1088},
  };
  for (const MfxSurface& s2 : bad) {
    Buffer r;
    CHECK(emit_mfx_surface_state(r.writer, s2) == MemStatus::BadArgument && r.untouched());
  }
}

void test_frame_stores() {
  MfxFrameStores fs;
  const uint64_t ab[] = {0xA000, 0xB000, 0xA000};
  CHECK(fs.update(ArrayView<const uint64_t>(ab, 3)) && fs.used() == 2);
  CHECK(fs.slot_of(0xA000) && *fs.slot_of(0xA000) == 0 && *fs.slot_of(0xB000) == 1);
  // B stays in slot 1, A's slot is freed and C takes it.
  const uint64_t bc[] = {0xB000, 0xC000};
  CHECK(fs.update(ArrayView<const uint64_t>(bc, 2)) && fs.used() == 2);
  CHECK(*fs.slot_of(0xB000) == 1 && *fs.slot_of(0xC000) == 0 && !fs.slot_of(0xA000) && !fs.slot_of(0));
  // 17 distinct surfaces, or a zero key: refused, the table unchanged.
  uint64_t many[17];
  for (uint32_t i = 0; i < 17; ++i) many[i] = 0x10000u * (i + 1u);
  CHECK(!fs.update(ArrayView<const uint64_t>(many, 17)));
  const uint64_t zero[] = {0xB000, 0};
  CHECK(!fs.update(ArrayView<const uint64_t>(zero, 2)));
  CHECK(*fs.slot_of(0xB000) == 1 && *fs.slot_of(0xC000) == 0 && fs.used() == 2);
  // 16 fit; then an empty list frees everything.
  CHECK(fs.update(ArrayView<const uint64_t>(many, 16)) && fs.used() == 16 && fs.key(16) == 0);
  CHECK(fs.update(ArrayView<const uint64_t>()) && fs.used() == 0);
}

void test_common_commands() {
  Buffer f;
  CHECK(emit_mfx_flush(f.writer) == MemStatus::Ok && same(f.written(), {0x13000082u, 0, 0, 0}));
  every_short_writer(4, [](IntelMemCommandWriter& w) { return emit_mfx_flush(w); });

  MfxPipeMode m;
  m.post_deblocking_output = true;
  Buffer b;
  CHECK(emit_mfx_pipe_mode_select(b.writer, m) == MemStatus::Ok && same(b.written(), {0x70000002u, 2u | (1u << 9), 0x41u, 0}));
  m = MfxPipeMode{};
  m.codec = MfxCodec::Mpeg2;
  m.pre_deblocking_output = true;
  Buffer b2;
  CHECK(emit_mfx_pipe_mode_select(b2.writer, m) == MemStatus::Ok && same(b2.written(), {0x70000002u, 1u << 8, 0x41u, 0}));
  m.codec = MfxCodec::Vc1;
  Buffer b3;
  CHECK(emit_mfx_pipe_mode_select(b3.writer, m) == MemStatus::Ok && b3.space[1] == ((1u << 8) | 1u));
  MfxPipeMode enc;
  enc.encode = true;
  enc.post_deblocking_output = true;
  enc.stream_out = true;
  Buffer b4;
  CHECK(emit_mfx_pipe_mode_select(b4.writer, enc) == MemStatus::Ok && b4.space[1] == (2u | (1u << 4) | (1u << 9) | (1u << 10)));
  const MfxPipeMode refused[] = {
      {MfxCodec::Avc, false, true, true, false},     // two outputs
      {MfxCodec::Avc, false, false, false, false},   // none
      {MfxCodec::Avc, false, true, false, true},     // stream-out while decoding
      {MfxCodec::Mpeg2, true, false, true, true},    // encode is AVC only
      {static_cast<MfxCodec>(3), false, true, false, false},
  };
  for (const MfxPipeMode& r : refused) {
    Buffer rb;
    CHECK(emit_mfx_pipe_mode_select(rb.writer, r) == MemStatus::BadArgument && rb.untouched());
  }

  MfxPipeBuffers pb;
  pb.pre_deblocking = 0x10000;
  pb.intra_row_store = 0x20040;
  pb.deblocking_row_store = 0x30000;
  for (uint32_t i = 0; i < 16; ++i) pb.references[i] = 0x100000u * (i + 1u);
  Buffer p;
  CHECK(emit_mfx_pipe_buf_addr_state(p.writer, pb) == MemStatus::Ok);
  std::vector<uint32_t> want = {0x70020016u, 0x10000, 0, 0, 0, 0x20040, 0x30000};
  for (uint32_t i = 0; i < 16; ++i) want.push_back(0x100000u * (i + 1u));
  want.push_back(0);
  CHECK(same(p.written(), want));
  every_short_writer(24, [&](IntelMemCommandWriter& w) { return emit_mfx_pipe_buf_addr_state(w, pb); });
  MfxPipeBuffers unaligned = pb;
  unaligned.references[15] = 0x100020;
  Buffer pu;
  CHECK(emit_mfx_pipe_buf_addr_state(pu.writer, unaligned) == MemStatus::BadArgument && pu.untouched());

  Buffer bsp;
  CHECK(emit_mfx_bsp_buf_base_addr_state(bsp.writer, 0x40000, 0x50040, 0x60080) == MemStatus::Ok &&
        same(bsp.written(), {0x70040002u, 0x40000, 0x50040, 0x60080}));
  Buffer bspu;
  CHECK(emit_mfx_bsp_buf_base_addr_state(bspu.writer, 0x40004, 0, 0) == MemStatus::BadArgument && bspu.untouched());

  Buffer ind;
  CHECK(emit_mfx_ind_obj_base_decode(ind.writer, 0x7000000) == MemStatus::Ok &&
        same(ind.written(), {0x70030009u, 0x7000000, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
  for (uint64_t badbase : {uint64_t{0}, uint64_t{0x7000800}, uint64_t{1} << 32}) {
    Buffer r;
    CHECK(emit_mfx_ind_obj_base_decode(r.writer, badbase) == MemStatus::BadArgument && r.untouched());
  }
  Buffer enc_ind;
  CHECK(emit_mfx_ind_obj_base_encode(enc_ind.writer, 0x200000, 0x301000, 0x400000) == MemStatus::Ok &&
        same(enc_ind.written(), {0x70030009u, 0, 0, 0x200000, 0, 0, 0, 0, 0, 0x301000, 0x400000}));
  Buffer enc_bad;
  CHECK(emit_mfx_ind_obj_base_encode(enc_bad.writer, 0x200000, 0x400000, 0x400000) == MemStatus::BadArgument && enc_bad.untouched());
}

AvcPicture hd_picture() {
  AvcPicture p;
  p.width_mbs = 120;
  p.height_mbs = 68;
  return p;
}

void test_avc_picture_commands() {
  AvcPicture p = hd_picture();
  p.cabac = true;
  p.transform_8x8 = true;
  p.direct_8x8_inference = true;
  p.chroma_qp_index_offset = -2;
  p.second_chroma_qp_index_offset = 3;
  p.scaling_matrices = true;
  Buffer b;
  CHECK(emit_mfx_avc_img_state(b.writer, p) == MemStatus::Ok);
  CHECK(same(b.written(), {0x7100000Bu, 8160, (68u << 16) | 120u, 0x031E1410u, 0x49Cu, 0, 0, 0, 0, 0, 0, 0, 0}));
  every_short_writer(13, [&](IntelMemCommandWriter& w) { return emit_mfx_avc_img_state(w, p); });
  // A bottom field of a non-reference, constrained-intra, CAVLC picture.
  AvcPicture f = hd_picture();
  f.structure = AvcStructure::BottomField;
  f.frame_mbs_only = false;
  f.reference = false;
  f.constrained_intra_pred = true;
  Buffer fb;
  CHECK(emit_mfx_avc_img_state(fb.writer, f) == MemStatus::Ok);
  CHECK(fb.space[3] == (16u | (3u << 8) | (1u << 12)) && fb.space[4] == (1u | (1u << 5) | (1u << 6) | (1u << 10)));
  // MBAFF frame.
  AvcPicture mb = hd_picture();
  mb.frame_mbs_only = false;
  mb.mbaff = true;
  Buffer mbb;
  CHECK(emit_mfx_avc_img_state(mbb.writer, mb) == MemStatus::Ok && mbb.space[4] == ((1u << 1) | (1u << 10)));
  // A 128 x 128 picture: 16384 macroblocks, bit 15 clear.
  AvcPicture big = hd_picture();
  big.width_mbs = big.height_mbs = 128;
  Buffer bb;
  CHECK(emit_mfx_avc_img_state(bb.writer, big) == MemStatus::Ok && bb.space[1] == 16384u);
  // Refusals.
  AvcPicture bad[8];
  for (AvcPicture& x : bad) x = hd_picture();
  bad[0].width_mbs = 0;
  bad[1].height_mbs = 129;
  bad[2].structure = AvcStructure::TopField;               // a field with frame_mbs_only
  bad[3].mbaff = true;                                      // MBAFF with frame_mbs_only
  bad[4].chroma_format_idc = 2;                             // 4:2:2 is not decoded (1)
  bad[5].chroma_qp_index_offset = 13;
  bad[6].structure = static_cast<AvcStructure>(2);
  bad[7].structure = AvcStructure::TopField;
  bad[7].frame_mbs_only = false;
  bad[7].height_mbs = 67;                                   // odd frame height for a field picture
  for (const AvcPicture& x : bad) {
    Buffer r;
    CHECK(emit_mfx_avc_img_state(r.writer, x) == MemStatus::BadArgument && r.untouched());
  }

  // MFX_AVC_QM_STATE: 26 dwords with the six 4x4 lists, 58 with the 8x8 lists too.
  AvcScalingLists lists;
  for (uint32_t l = 0; l < 6; ++l)
    for (uint32_t i = 0; i < 16; ++i) lists.list4x4[l][i] = static_cast<uint8_t>(l * 16u + i);
  for (uint32_t l = 0; l < 2; ++l)
    for (uint32_t i = 0; i < 64; ++i) lists.list8x8[l][i] = static_cast<uint8_t>(0x80u + l * 64u + i);
  CHECK(avc_qm_dwords(false) == 26 && avc_qm_dwords(true) == 58);
  Buffer q;
  CHECK(emit_mfx_avc_qm_state(q.writer, lists, false) == MemStatus::Ok && q.writer.count() == 26);
  CHECK(q.space[0] == 0x71010018u && q.space[1] == 0x3Fu && q.space[2] == 0x03020100u && q.space[25] == 0x5F5E5D5Cu);
  Buffer q8;
  CHECK(emit_mfx_avc_qm_state(q8.writer, lists, true) == MemStatus::Ok && q8.writer.count() == 58);
  CHECK(q8.space[0] == 0x71010038u && q8.space[1] == 0xFFu && q8.space[26] == 0x83828180u && q8.space[57] == 0xFFFEFDFCu);
  every_short_writer(58, [&](IntelMemCommandWriter& w) { return emit_mfx_avc_qm_state(w, lists, true); });

  // MFX_AVC_DIRECTMODE_STATE.
  AvcDirectMode d;
  d.mv_top[0] = 0x1000;
  d.mv_bottom[0] = 0x2000;
  d.poc_top[0] = -4;
  d.poc_bottom[0] = -3;
  d.mv_top[15] = d.mv_bottom[15] = 0x9000;   // a frame given twice
  d.poc_top[15] = 30;
  d.poc_bottom[15] = 31;
  d.current_mv_top = 0x3000;
  d.current_mv_bottom = 0x4000;
  d.current_poc_top = 8;
  d.current_poc_bottom = 9;
  Buffer dm;
  CHECK(emit_mfx_avc_directmode_state(dm.writer, d) == MemStatus::Ok && dm.writer.count() == 69);
  CHECK(dm.space[0] == 0x71020043u && dm.space[1] == 0x1000 && dm.space[2] == 0x2000 && dm.space[3] == 0 && dm.space[31] == 0x9000 &&
        dm.space[32] == 0x9000 && dm.space[33] == 0x3000 && dm.space[34] == 0x4000 && dm.space[35] == 0xFFFFFFFCu &&
        dm.space[36] == 0xFFFFFFFDu && dm.space[65] == 30 && dm.space[66] == 31 && dm.space[67] == 8 && dm.space[68] == 9);
  every_short_writer(69, [&](IntelMemCommandWriter& w) { return emit_mfx_avc_directmode_state(w, d); });
  d.mv_bottom[3] = 0x1010;
  Buffer dmb;
  CHECK(emit_mfx_avc_directmode_state(dmb.writer, d) == MemStatus::BadArgument && dmb.untouched());
}

AvcRefEntry ref(Optional<uint32_t> slot, bool long_term = false, bool frame = true, bool bottom = false) {
  AvcRefEntry e;
  e.present = true;
  e.slot = slot;
  e.long_term = long_term;
  e.frame = frame;
  e.bottom = bottom;
  return e;
}

void test_avc_lists() {
  uint8_t byte = 0;
  CHECK(avc_ref_entry_byte(ref(3u, true), &byte) && byte == 0x66);
  CHECK(avc_ref_entry_byte(ref(2u, false, false, true), &byte) && byte == 0x05);
  CHECK(avc_ref_entry_byte(ref(2u, false, false, false), &byte) && byte == 0x04);
  CHECK(avc_ref_entry_byte(ref(Optional<uint32_t>()), &byte) && byte == 0xA0);
  CHECK(avc_ref_entry_byte(AvcRefEntry{}, &byte) && byte == 0xFF);
  CHECK(!avc_ref_entry_byte(ref(1u, false, true, true), &byte));   // a frame with a field parity
  CHECK(!avc_ref_entry_byte(ref(16u), &byte));

  uint8_t entries[32];
  for (uint32_t i = 0; i < 32; ++i) entries[i] = static_cast<uint8_t>(i);
  Buffer r;
  CHECK(emit_mfx_avc_ref_idx_state(r.writer, 1, entries) == MemStatus::Ok && r.writer.count() == 10);
  CHECK(r.space[0] == 0x71040008u && r.space[1] == 1 && r.space[2] == 0x03020100u && r.space[9] == 0x1F1E1D1Cu);
  Buffer rb;
  CHECK(emit_mfx_avc_ref_idx_state(rb.writer, 2, entries) == MemStatus::BadArgument && rb.untouched());
  every_short_writer(10, [&](IntelMemCommandWriter& w) { return emit_mfx_avc_ref_idx_state(w, 0, entries); });

  AvcWeightTable t;
  const int16_t first[6] = {1, -1, 2, -2, 3, -3};
  for (uint32_t k = 0; k < 6; ++k) t.entries[0][k] = first[k];
  t.entries[31][5] = 0x7FFF;
  Buffer wo;
  CHECK(emit_mfx_avc_weightoffset_state(wo.writer, 0, t) == MemStatus::Ok && wo.writer.count() == 98);
  CHECK(wo.space[0] == 0x71050060u && wo.space[1] == 0 && wo.space[2] == 0xFFFF0001u && wo.space[3] == 0xFFFE0002u &&
        wo.space[4] == 0xFFFD0003u && wo.space[5] == 0 && wo.space[97] == 0x7FFF0000u);
  every_short_writer(98, [&](IntelMemCommandWriter& w) { return emit_mfx_avc_weightoffset_state(w, 1, t); });
}

AvcSlice b_slice() {
  AvcSlice s;
  s.type = AvcSliceType::B;
  s.first_mb_in_slice = 240;
  s.num_ref_idx_l0 = 2;
  s.num_ref_idx_l1 = 1;
  s.luma_log2_weight_denom = 3;
  s.chroma_log2_weight_denom = 2;
  s.slice_alpha_c0_offset_div2 = -2;
  s.slice_beta_offset_div2 = 3;
  s.slice_qp = 30;
  s.cabac_init_idc = 1;
  s.direct_spatial_mv_pred = true;
  s.weighted_bipred_idc = 1;
  s.data_size = 1000;
  s.first_mb_bit_offset = 37;
  return s;
}

void test_avc_slices() {
  const AvcPicture pic = hd_picture();
  AvcSlice s = b_slice();
  AvcSlice next = b_slice();
  next.first_mb_in_slice = 480;
  Buffer b;
  CHECK(emit_mfx_avc_slice_state(b.writer, pic, s, &next, false) == MemStatus::Ok);
  CHECK(same(b.written(), {0x71030009u, 1, 0x01020203u, 0x611E030Eu, 0x020000F0u, 0x00040000u, 0, 0, 0, 0, 0}));
  every_short_writer(11, [&](IntelMemCommandWriter& w) { return emit_mfx_avc_slice_state(w, pic, s, &next, false); });
  // The last slice: next position (0, picture height), bit 19.
  Buffer last;
  CHECK(emit_mfx_avc_slice_state(last.writer, pic, s, nullptr, false) == MemStatus::Ok && last.space[5] == (68u << 16) &&
        last.space[6] == (1u << 19));
  // Implicit weighted bi-prediction: both denominators 5.
  AvcSlice implicit = s;
  implicit.weighted_bipred_idc = 2;
  Buffer imp;
  CHECK(emit_mfx_avc_slice_state(imp.writer, pic, implicit, nullptr, false) == MemStatus::Ok &&
        imp.space[2] == (5u | (5u << 8) | (2u << 16) | (1u << 24)) && (imp.space[3] >> 30) == 2u);
  // No reference bound: counts 0.
  Buffer zero;
  CHECK(emit_mfx_avc_slice_state(zero.writer, pic, s, nullptr, true) == MemStatus::Ok && zero.space[2] == 0x0203u);
  // A P slice writes no list-1 count, an I slice none; P uses weighted_pred_flag.
  AvcSlice p = s;
  p.type = AvcSliceType::P;
  p.weighted_pred_flag = true;
  Buffer pb;
  CHECK(emit_mfx_avc_slice_state(pb.writer, pic, p, nullptr, false) == MemStatus::Ok && pb.space[1] == 0 &&
        pb.space[2] == (3u | (2u << 8) | (2u << 16)) && (pb.space[3] >> 30) == 1u);
  AvcSlice i = s;
  i.type = AvcSliceType::I;
  Buffer ib;
  CHECK(emit_mfx_avc_slice_state(ib.writer, pic, i, nullptr, false) == MemStatus::Ok && ib.space[1] == 2 && ib.space[2] == 0x0203u &&
        (ib.space[3] >> 30) == 0u);
  // A field picture: the last slice's next row is the field height.
  AvcPicture field = hd_picture();
  field.frame_mbs_only = false;
  field.structure = AvcStructure::TopField;
  Buffer fb;
  CHECK(emit_mfx_avc_slice_state(fb.writer, field, i, nullptr, false) == MemStatus::Ok && fb.space[5] == (34u << 16));
  // MBAFF: the vertical position is in pairs times 2; the macroblock number is the syntax element's.
  AvcPicture mbaff = hd_picture();
  mbaff.frame_mbs_only = false;
  mbaff.mbaff = true;
  const AvcMbPosition pos = avc_mb_position(mbaff, 130);
  CHECK(pos.mb_number == 130 && pos.x == 10 && pos.y == 2);
  const AvcMbPosition plain = avc_mb_position(pic, 130);
  CHECK(plain.mb_number == 130 && plain.x == 10 && plain.y == 1);
  // Refusals.
  AvcSlice bad[7];
  for (AvcSlice& x : bad) x = s;
  bad[0].slice_qp = 52;
  bad[1].type = AvcSliceType::P;
  bad[1].num_ref_idx_l0 = 0;
  bad[2].num_ref_idx_l1 = 33;
  bad[3].slice_alpha_c0_offset_div2 = 7;
  bad[4].first_mb_in_slice = 8160;   // beyond the picture
  bad[5].disable_deblocking_filter_idc = 3;
  bad[6].luma_log2_weight_denom = 8;
  for (const AvcSlice& x : bad) {
    Buffer r;
    CHECK(emit_mfx_avc_slice_state(r.writer, pic, x, nullptr, false) == MemStatus::BadArgument && r.untouched());
  }
  AvcSlice before = s;
  before.first_mb_in_slice = 240;
  Buffer order;
  CHECK(emit_mfx_avc_slice_state(order.writer, pic, s, &before, false) == MemStatus::BadArgument && order.untouched());

  // MFD_AVC_BSD_OBJECT.
  Buffer bsd;
  CHECK(emit_mfd_avc_bsd_object(bsd.writer, s) == MemStatus::Ok && same(bsd.written(), {0x71280004u, 1000, 0, 0, 0x000400C2u, 0}));
  AvcSlice offset = s;
  offset.data_offset = 200;
  offset.first_mb_bit_offset = 40;   // byte aligned (CABAC)
  Buffer bo;
  CHECK(emit_mfd_avc_bsd_object(bo.writer, offset) == MemStatus::Ok && bo.space[1] == 800 && bo.space[2] == 200 &&
        bo.space[4] == ((5u << 16) | 0xC7u));
  AvcSlice past = s;
  past.data_offset = 1001;
  Buffer pr;
  CHECK(emit_mfd_avc_bsd_object(pr.writer, past) == MemStatus::BadArgument && pr.untouched());
  every_short_writer(6, [&](IntelMemCommandWriter& w) { return emit_mfd_avc_bsd_object(w, s); });

  // Phantom slices (3.4).
  Buffer ph;
  CHECK(emit_avc_phantom_slice_first(ph.writer, pic, s) == MemStatus::Ok);
  CHECK(same(ph.written(), {0x71030009u, 0, 0, 0, 0, 0x00020000u, 0, 0, 0, 0, 0, 0x71280004u, 0, 0, 0, 0, 0}));
  Buffer pl;
  CHECK(emit_avc_phantom_slice_last(pl.writer, pic) == MemStatus::Ok);
  CHECK(same(pl.written(), {0x71030009u, 0, 0, 0, (68u << 24) | 8160u, 0, 0, 0, 0, 0, 0, 0x71280004u, 0, 0, 0, 0, 0}));
  Buffer plf;
  CHECK(emit_avc_phantom_slice_last(plf.writer, field) == MemStatus::Ok && plf.space[4] == ((34u << 24) | 4080u));
  every_short_writer(kAvcPhantomDwords, [&](IntelMemCommandWriter& w) { return emit_avc_phantom_slice_last(w, pic); });
  every_short_writer(kAvcPhantomDwords, [&](IntelMemCommandWriter& w) { return emit_avc_phantom_slice_first(w, pic, s); });
  AvcSlice at_zero = s;
  at_zero.first_mb_in_slice = 0;
  Buffer pz;
  CHECK(emit_avc_phantom_slice_first(pz.writer, pic, at_zero) == MemStatus::BadArgument && pz.untouched());
}

Mpeg2Picture sd_mpeg2() {
  Mpeg2Picture p;
  p.width_mbs = 45;
  p.height_mbs = 36;
  return p;
}

void test_mpeg2() {
  Mpeg2Picture p = sd_mpeg2();
  p.f_code[0][0] = 1;
  p.f_code[0][1] = 2;
  p.f_code[1][0] = 3;
  p.f_code[1][1] = 4;
  p.intra_dc_precision = 2;
  p.top_field_first = true;
  p.alternate_scan = p.intra_vlc_format = p.q_scale_type = p.concealment_motion_vectors = p.frame_pred_frame_dct = true;
  Buffer b;
  CHECK(emit_mfx_mpeg2_pic_state(b.writer, p) == MemStatus::Ok && same(b.written(), {0x73000002u, 0x4321BFC0u, 0x200u, 0x0024002Du}));
  every_short_writer(4, [&](IntelMemCommandWriter& w) { return emit_mfx_mpeg2_pic_state(w, p); });
  // Field pictures: the height of the field, and the top-field-first bit from the field order.
  Mpeg2Picture f = sd_mpeg2();
  f.picture_coding_type = 3;
  f.picture_structure = 2;   // bottom field first
  f.first_field = true;
  CHECK(!f.top_field_first_bit());
  Buffer fb;
  CHECK(emit_mfx_mpeg2_pic_state(fb.writer, f) == MemStatus::Ok && fb.space[1] == ((2u << 12) | 0xFFFF0000u) && fb.space[2] == (3u << 9) &&
        fb.space[3] == ((18u << 16) | 45u));
  f.first_field = false;
  CHECK(f.top_field_first_bit());   // the second field is the bottom one: the top came first
  f.picture_structure = 1;
  CHECK(!f.top_field_first_bit());
  f.first_field = true;
  CHECK(f.top_field_first_bit());
  Mpeg2Picture bad[4];
  for (Mpeg2Picture& x : bad) x = sd_mpeg2();
  bad[0].picture_coding_type = 4;
  bad[1].picture_structure = 0;
  bad[2].f_code[1][1] = 16;
  bad[3].intra_dc_precision = 4;
  for (const Mpeg2Picture& x : bad) {
    Buffer r;
    CHECK(emit_mfx_mpeg2_pic_state(r.writer, x) == MemStatus::BadArgument && r.untouched());
  }

  // MFX_MPEG2_QM_STATE: zig-zag in, raster out.
  uint8_t m[64];
  for (uint32_t i = 0; i < 64; ++i) m[i] = static_cast<uint8_t>(i);
  Buffer q;
  CHECK(emit_mfx_mpeg2_qm_state(q.writer, 1, m) == MemStatus::Ok && q.writer.count() == 18);
  // raster 0..3 = coefficients 0, 1, 5, 6; raster 8..11 = 2, 4, 7, 13; raster 60..63 = 57, 58, 62, 63.
  CHECK(q.space[0] == 0x73010010u && q.space[1] == 1 && q.space[2] == 0x06050100u && q.space[4] == 0x0D070402u &&
        q.space[17] == 0x3F3E3A39u);
  Buffer qb;
  CHECK(emit_mfx_mpeg2_qm_state(qb.writer, 2, m) == MemStatus::BadArgument && qb.untouched());
  // The zig-zag table is a permutation.
  bool seen[64] = {};
  for (uint8_t z : kMpeg2ZigZag) seen[z] = true;
  bool all = true;
  for (bool s : seen) all &= s;
  CHECK(all);

  // MFD_MPEG2_BSD_OBJECT.
  Mpeg2Slice s{100, 500, 38, 3, 0, 8};
  Mpeg2Slice n{600, 400, 38, 4, 0, 8};
  Buffer bsd;
  CHECK(emit_mfd_mpeg2_bsd_object(bsd.writer, sd_mpeg2(), s, &n) == MemStatus::Ok &&
        same(bsd.written(), {0x73280003u, 496, 104, 0x00032D06u, 8u << 24}));
  Mpeg2Slice last{100, 500, 0, 35, 5, 31};
  Buffer lb;
  CHECK(emit_mfd_mpeg2_bsd_object(lb.writer, sd_mpeg2(), last, nullptr) == MemStatus::Ok &&
        lb.space[3] == ((5u << 24) | (35u << 16) | (40u << 8) | (1u << 5) | (1u << 3)) && lb.space[4] == (31u << 24));
  every_short_writer(5, [&](IntelMemCommandWriter& w) { return emit_mfd_mpeg2_bsd_object(w, sd_mpeg2(), s, &n); });
  const Mpeg2Slice refused[] = {
      {100, 4, 38, 3, 0, 8},    // bit offset past the data
      {100, 500, 0, 36, 0, 8},  // row beyond the picture
      {100, 500, 0, 3, 45, 8},  // column beyond
      {100, 500, 0, 3, 0, 0},   // quantiser 0
      {100, 500, 0, 3, 0, 32},
  };
  for (const Mpeg2Slice& r : refused) {
    Buffer rb;
    CHECK(emit_mfd_mpeg2_bsd_object(rb.writer, sd_mpeg2(), r, nullptr) == MemStatus::BadArgument && rb.untouched());
  }
  Mpeg2Slice backwards{0, 10, 0, 2, 0, 8};
  Buffer bw;
  CHECK(emit_mfd_mpeg2_bsd_object(bw.writer, sd_mpeg2(), s, &backwards) == MemStatus::BadArgument && bw.untouched());

  // 3.5: field positions given in frame rows are halved, all of them.
  Mpeg2Picture field = sd_mpeg2();
  field.picture_structure = 1;
  Mpeg2Slice rows[2] = {{0, 10, 0, 4, 0, 8}, {10, 10, 0, 20, 0, 8}};
  mpeg2_fix_positions(field, ArrayView<Mpeg2Slice>(rows, 2));
  CHECK(rows[0].vertical_position == 2 && rows[1].vertical_position == 10);
  Mpeg2Slice fine[2] = {{0, 10, 0, 4, 0, 8}, {10, 10, 0, 17, 0, 8}};
  mpeg2_fix_positions(field, ArrayView<Mpeg2Slice>(fine, 2));
  CHECK(fine[0].vertical_position == 4 && fine[1].vertical_position == 17);
  mpeg2_fix_positions(sd_mpeg2(), ArrayView<Mpeg2Slice>(rows, 2));   // frames: unchanged
  CHECK(rows[1].vertical_position == 10);
}

Vc1Picture p_picture() {
  Vc1Picture p;
  p.width_mbs = 45;
  p.height_mbs = 36;
  p.profile = Vc1Profile::Main;
  p.type = Vc1PictureType::P;
  p.pic_quantizer_type = true;
  p.dq_profile = 1;
  p.dq_edge_mask = 5;
  p.pquant = 10;
  p.overlap_flag = true;
  p.loop_filter = true;
  p.alt_pquant = 7;
  p.sync_marker = true;
  p.mv_mode = 1;
  p.fast_uvmc = true;
  p.extended_mv_range = 1;
  p.extended_dmv_range = 2;
  p.raw_bitplanes = 0x15;
  p.bitplane_present = true;
  p.cbp_table = 3;
  p.intra_transform_dc_table = 1;
  p.ac_coding_set_idx1 = 2;
  p.ac_coding_set_idx2 = 1;
  p.mb_mode_table = 5;
  p.mb_level_transform_type = true;
  p.frame_level_transform_type = 2;
  p.two_mv_block_pattern_table = 1;
  p.four_mv_block_pattern_table = 3;
  p.mv_table = 4;
  return p;
}

void test_vc1() {
  Vc1Picture p = p_picture();
  Buffer b;
  CHECK(emit_mfx_vc1_pic_state(b.writer, p) == MemStatus::Ok);
  CHECK(same(b.written(), {0x72000004u, 0x0024002Du, 0xA7CA5504u, 0x00959500u, 0x004D2DABu, 0x16u}));
  every_short_writer(6, [&](IntelMemCommandWriter& w) { return emit_mfx_vc1_pic_state(w, p); });
  // A B picture: the scale factor, the backward distance and the direct-MV flag; the luma AC set of intra pictures is idx2.
  Vc1Picture bp = p_picture();
  bp.type = Vc1PictureType::B;
  bp.bfraction = 3;   // 64
  bp.reference_distance = 5;
  bp.backward_reference_is_p = true;
  CHECK(vc1_backward_reference_distance(bp) == 3);
  Buffer bb;
  CHECK(emit_mfx_vc1_pic_state(bb.writer, bp) == MemStatus::Ok && (bb.space[4] >> 24) == 64u && bb.space[5] == (0x16u | (3u << 8) | (1u << 13)) &&
        ((bb.space[2] >> 2) & 7u) == 2u && (bb.space[3] & 0x1Fu) == 5u && ((bb.space[2] >> 22) & 1u) == 0u);
  bp.reference_distance = 0;   // (0 - 0 - 1) clamps to 0
  CHECK(vc1_backward_reference_distance(bp) == 0);
  Vc1Picture ip = p_picture();
  ip.type = Vc1PictureType::I;
  Buffer ib;
  CHECK(emit_mfx_vc1_pic_state(ib.writer, ip) == MemStatus::Ok && ((ib.space[4] >> 6) & 3u) == 1u && ((ib.space[4] >> 4) & 3u) == 2u);
  // A skipped picture is a P picture with the bit plane present and no raw flags.
  Vc1Picture sk = p_picture();
  sk.type = Vc1PictureType::Skipped;
  sk.bitplane_present = false;
  Buffer sb;
  CHECK(emit_mfx_vc1_pic_state(sb.writer, sk) == MemStatus::Ok && ((sb.space[2] >> 2) & 7u) == 1u && ((sb.space[3] >> 16) & 0xFFu) == 0x80u);
  // Overlap smoothing rules.
  Vc1Picture o = p_picture();
  CHECK(vc1_overlap_smoothing(o));
  o.pquant = 8;
  CHECK(!vc1_overlap_smoothing(o));
  o.pquant = 9;
  o.type = Vc1PictureType::B;
  CHECK(!vc1_overlap_smoothing(o));
  o.overlap_flag = false;
  o.type = Vc1PictureType::I;
  CHECK(!vc1_overlap_smoothing(o));
  Vc1Picture adv = p_picture();
  adv.profile = Vc1Profile::Advanced;
  adv.type = Vc1PictureType::I;
  adv.pquant = 4;
  CHECK(!vc1_overlap_smoothing(adv));
  adv.conditional_overlap = 2;
  CHECK(vc1_overlap_smoothing(adv));
  adv.type = Vc1PictureType::BI;
  adv.conditional_overlap = 3;
  CHECK(vc1_overlap_smoothing(adv));
  adv.type = Vc1PictureType::P;
  CHECK(!vc1_overlap_smoothing(adv));
  adv.pquant = 9;
  CHECK(vc1_overlap_smoothing(adv));
  // Interlaced pictures are not decoded; refused fields.
  Vc1Picture il = p_picture();
  il.frame_coding_mode = 2;
  Buffer ilb;
  CHECK(emit_mfx_vc1_pic_state(ilb.writer, il) == MemStatus::Unsupported && ilb.untouched());
  Vc1Picture bad[5];
  for (Vc1Picture& x : bad) x = p_picture();
  bad[0].conditional_overlap = 1;
  bad[1].pquant = 0;
  bad[2].bfraction = 21;
  bad[3].raw_bitplanes = 0x80;
  bad[4].width_mbs = 129;
  for (const Vc1Picture& x : bad) {
    Buffer r;
    CHECK(emit_mfx_vc1_pic_state(r.writer, x) == MemStatus::BadArgument && r.untouched());
  }

  // MFX_VC1_PRED_PIPE_STATE.
  Vc1Picture pp = p_picture();
  pp.rounding_control = true;
  pp.intensity_compensation = true;
  pp.luma_scale = 32;
  pp.luma_shift = 5;
  pp.interpolation = 1;
  Buffer pr;
  CHECK(emit_mfx_vc1_pred_pipe_state(pr.writer, pp) == MemStatus::Ok &&
        same(pr.written(), {0x72010005u, 0x14u, 0x50020u, 0, 0, 0, 0xC0004u}));
  pp.intensity_compensation = false;
  pp.range_reduction_frame = true;
  pp.profile = Vc1Profile::Advanced;
  Buffer pr2;
  CHECK(emit_mfx_vc1_pred_pipe_state(pr2.writer, pp) == MemStatus::Ok && pr2.space[1] == 0x18u && pr2.space[2] == 0 &&
        pr2.space[6] == ((1u << 16) | (1u << 18) | (1u << 19)));
  every_short_writer(7, [&](IntelMemCommandWriter& w) { return emit_mfx_vc1_pred_pipe_state(w, pp); });

  Buffer dm;
  CHECK(emit_mfx_vc1_directmode_state(dm.writer, 0x80000, 0x90040) == MemStatus::Ok && same(dm.written(), {0x72020001u, 0x80000, 0x90040}));
  Buffer dmb;
  CHECK(emit_mfx_vc1_directmode_state(dmb.writer, 0x80008, 0) == MemStatus::BadArgument && dmb.untouched());

  // Bit planes: even macroblock low nibble, odd high, rows of (w + 1) / 2 bytes.
  CHECK(vc1_bitplane_bytes(3, 2) == 4 && vc1_bitplane_bytes(4, 2) == 4);
  const uint8_t values[6] = {1, 2, 3, 4, 5, 6};
  uint8_t packed[4] = {0xEE, 0xEE, 0xEE, 0xEE};
  CHECK(vc1_pack_bitplane(3, 2, ArrayView<const uint8_t>(values, 6), ArrayView<uint8_t>(packed, 4)));
  CHECK(packed[0] == 0x21 && packed[1] == 0x03 && packed[2] == 0x54 && packed[3] == 0x06);
  CHECK(!vc1_pack_bitplane(3, 2, ArrayView<const uint8_t>(values, 5), ArrayView<uint8_t>(packed, 4)));   // short input
  CHECK(!vc1_pack_bitplane(3, 2, ArrayView<const uint8_t>(values, 6), ArrayView<uint8_t>(packed, 3)));   // short output
  const uint8_t wide[6] = {1, 2, 3, 16, 5, 6};
  CHECK(!vc1_pack_bitplane(3, 2, ArrayView<const uint8_t>(wide, 6), ArrayView<uint8_t>(packed, 4)));
  uint8_t skipped[4] = {};
  CHECK(vc1_skipped_bitplane(3, 2, ArrayView<uint8_t>(skipped, 4)) && skipped[0] == 0x22 && skipped[1] == 0x02 && skipped[3] == 0x02);
  CHECK(!vc1_skipped_bitplane(3, 2, ArrayView<uint8_t>(skipped, 3)));

  // MFD_VC1_BSD_OBJECT.
  Vc1Slice s{64, 300, 19, 0};
  Buffer bsd;
  CHECK(emit_mfd_vc1_bsd_object(bsd.writer, s, 18) == MemStatus::Ok && same(bsd.written(), {0x72280002u, 298, 66, 3u | (18u << 16)}));
  Vc1Slice second{400, 300, 0, 18};
  Buffer b2;
  CHECK(emit_mfd_vc1_bsd_object(b2.writer, second, 36) == MemStatus::Ok && b2.space[3] == ((36u << 16) | (18u << 24)));
  Buffer b3;
  CHECK(emit_mfd_vc1_bsd_object(b3.writer, second, 18) == MemStatus::BadArgument && b3.untouched());
  every_short_writer(4, [&](IntelMemCommandWriter& w) { return emit_mfd_vc1_bsd_object(w, s, 18); });
}

// ---------------------------------------------------------------- batches

MfxDecodeTarget target(uint32_t width, uint32_t height) {
  MfxDecodeTarget t;
  t.surface = MfxSurface{0x1000000, width, height, (width + 127u) & ~127u, (height + 31u) & ~31u};
  t.intra_row_store = 0x200000;
  t.deblocking_row_store = 0x210000;
  t.bsd_mpc_row_store = 0x220000;
  t.mpr_row_store = 0x230000;
  return t;
}

std::vector<uint32_t> opcodes(const std::vector<uint32_t>& batch) {
  const Decoded d = decode(batch);
  std::vector<uint32_t> ops;
  for (const Command& c : d.commands) ops.push_back(opcode(c.header));
  if (!d.ok) ops.push_back(0xDEAD);
  return ops;
}

void test_avc_batch() {
  AvcSlice s0 = b_slice();
  s0.type = AvcSliceType::P;
  s0.first_mb_in_slice = 120;   // the picture's first slice starts at row 1: a phantom slice first
  s0.num_ref_idx_l0 = 3;
  s0.weighted_pred_flag = true;
  s0.disable_deblocking_filter_idc = 1;
  s0.ref_list[0][0] = ref(0u);
  s0.ref_list[0][1] = ref(5u);                    // slot 5 is empty: written with bit 7
  s0.ref_list[0][2] = ref(Optional<uint32_t>());
  s0.ref_list[0][3] = ref(0u);                    // beyond the count: unused
  AvcSlice s1 = s0;
  s1.first_mb_in_slice = 2400;
  s1.type = AvcSliceType::I;
  AvcSlice s2 = s0;
  s2.first_mb_in_slice = 6000;
  s2.disable_deblocking_filter_idc = 0;   // turns the post-deblocking output on
  const AvcSlice first_buffer[2] = {s0, s1};
  const AvcSlice second_buffer[1] = {s2};
  const AvcSliceBuffer buffers[3] = {
      {0x5000000, ArrayView<const AvcSlice>(first_buffer, 2)},
      {0x6000000, ArrayView<const AvcSlice>()},   // an empty buffer is skipped
      {0x7000000, ArrayView<const AvcSlice>(second_buffer, 1)},
  };
  AvcDecodeJob job;
  job.picture = hd_picture();
  job.target = target(1920, 1080);
  job.target.references[0] = 0x3000000;
  job.direct.current_mv_top = 0x400000;
  job.direct.current_mv_bottom = 0x400000;
  job.buffers = ArrayView<const AvcSliceBuffer>(buffers, 3);
  CHECK(avc_post_deblocking(job));

  std::vector<uint32_t> space(4096, kFill);
  uint32_t dwords = 0;
  CHECK(build_avc_decode_batch(job, ArrayView<uint32_t>(space.data(), 4096), &dwords) == MemStatus::Ok);
  const std::vector<uint32_t> batch(space.begin(), space.begin() + dwords);
  const std::vector<uint32_t> want_ops = {
      0x1300, 0x7000, 0x7001, 0x7002, 0x7004, 0x7100, 0x7102,   // head, IMG, DIRECTMODE (no QM)
      0x7003,                                                   // first buffer
      0x7103, 0x7128,                                           // phantom before macroblock 120
      0x7104, 0x7105, 0x7103, 0x7128,                           // P slice: list 0, weights, slice, BSD
      0x7103, 0x7128,                                           // I slice
      0x7003,                                                   // third buffer
      0x7104, 0x7105, 0x7103, 0x7128,                           // P slice
      0x7103, 0x7128,                                           // the last phantom
      0x0500,                                                   // MI_BATCH_BUFFER_END (+ MI_NOOP pad)
  };
  std::vector<uint32_t> ops = opcodes(batch);
  if (!ops.empty() && ops.back() == 0) ops.pop_back();   // the qword pad
  CHECK(ops == want_ops);
  CHECK((dwords & 1u) == 0);
  const Decoded d = decode(batch);
  // Post-deblocking output and address, the reference slot, the slice-data bases.
  CHECK(batch[d.commands[1].offset + 1] == (2u | (1u << 9)));
  CHECK(batch[d.commands[3].offset + 1] == 0 && batch[d.commands[3].offset + 2] == 0x1000000 && batch[d.commands[3].offset + 7] == 0x3000000);
  CHECK(batch[d.commands[7].offset + 1] == 0x5000000 && batch[d.commands[16].offset + 1] == 0x7000000);
  // The list of the first P slice: slot 0, slot 5 moved to "in no slot", no slot, then unused.
  const uint32_t list = d.commands[10].offset;
  CHECK(batch[list + 1] == 0 && batch[list + 2] == (0xFFu << 24 | 0xA0u << 16 | 0xA0u << 8 | 0x20u) && batch[list + 3] == 0xFFFFFFFFu);
  // The first slice's next position is the I slice's (row 20), the I slice's the third's (row 50), the last real slice's the bottom.
  CHECK(batch[d.commands[12].offset + 5] == (20u << 16) && batch[d.commands[14].offset + 5] == (50u << 16));
  CHECK(batch[d.commands[19].offset + 5] == (68u << 16) && batch[d.commands[19].offset + 6] == (1u << 19));
  CHECK(batch[d.commands[14].offset + 6] == 0);

  // Every short buffer: NoSpace and no batch.
  for (uint32_t size = 0; size < dwords; size += 7) {
    std::vector<uint32_t> small(size + 1u);
    uint32_t n = 99;
    CHECK(build_avc_decode_batch(job, ArrayView<uint32_t>(small.data(), size), &n) == MemStatus::NoSpace && n == 0);
  }
  uint32_t exact = 0;
  std::vector<uint32_t> fit(dwords);
  CHECK(build_avc_decode_batch(job, ArrayView<uint32_t>(fit.data(), dwords), &exact) == MemStatus::Ok && exact == dwords);

  // No reference surface bound (3.3): counts 0, no lists, no weights.
  AvcDecodeJob intra = job;
  intra.target.references[0] = 0;
  uint32_t n2 = 0;
  std::vector<uint32_t> s2v(4096);
  CHECK(build_avc_decode_batch(intra, ArrayView<uint32_t>(s2v.data(), 4096), &n2) == MemStatus::Ok);
  const std::vector<uint32_t> intra_batch(s2v.begin(), s2v.begin() + n2);
  const Decoded di = decode(intra_batch);
  CHECK(find(di, 0x7104) < 0 && find(di, 0x7105) < 0);
  const int first_slice = find(di, 0x7103, find(di, 0x7128) + 1);
  CHECK(first_slice > 0 && (intra_batch[di.commands[static_cast<size_t>(first_slice)].offset + 2] & 0x3F3F0000u) == 0);

  // Every slice deblocking off: pre-deblocking output; scaling matrices sent with the 8x8 lists.
  AvcSlice q0 = s0, q1 = s1;
  q0.first_mb_in_slice = 0;
  q1.disable_deblocking_filter_idc = 1;
  const AvcSlice qs[2] = {q0, q1};
  const AvcSliceBuffer qb[1] = {{0x5000000, ArrayView<const AvcSlice>(qs, 2)}};
  AvcScalingLists lists;
  AvcDecodeJob q = job;
  q.buffers = ArrayView<const AvcSliceBuffer>(qb, 1);
  q.picture.scaling_matrices = true;
  q.picture.transform_8x8 = true;
  q.scaling = &lists;
  CHECK(!avc_post_deblocking(q));
  uint32_t n3 = 0;
  std::vector<uint32_t> s3v(4096);
  CHECK(build_avc_decode_batch(q, ArrayView<uint32_t>(s3v.data(), 4096), &n3) == MemStatus::Ok);
  const std::vector<uint32_t> qbatch(s3v.begin(), s3v.begin() + n3);
  const Decoded dq = decode(qbatch);
  CHECK(qbatch[dq.commands[1].offset + 1] == (2u | (1u << 8)));
  CHECK(qbatch[dq.commands[3].offset + 1] == 0x1000000 && qbatch[dq.commands[3].offset + 2] == 0);
  const int qm = find(dq, 0x7101);
  CHECK(qm == 6 && dq.commands[static_cast<size_t>(qm)].length == 58);
  // No phantom before a slice at macroblock 0: the slice state follows the base directly.
  CHECK(opcode(dq.commands[9].header) == 0x7104);

  // Refusals: nothing usable.
  AvcDecodeJob bad[6];
  for (AvcDecodeJob& x : bad) x = job;
  bad[0].buffers = ArrayView<const AvcSliceBuffer>();
  bad[1].target.mpr_row_store = 0;
  bad[2].picture.scaling_matrices = true;    // without the lists
  bad[3].target.surface.width = 1936;        // wider than the picture
  bad[3].target.surface.pitch = 2048;
  bad[4].picture.width_mbs = 0;
  bad[5].direct.current_mv_top = 0x400010;   // found while building: the batch is dropped
  for (const AvcDecodeJob& x : bad) {
    uint32_t n = 99;
    std::vector<uint32_t> sp(4096);
    CHECK(build_avc_decode_batch(x, ArrayView<uint32_t>(sp.data(), 4096), &n) == MemStatus::BadArgument && n == 0);
  }
}

void test_mpeg2_batch() {
  // A 720 x 48 picture (45 x 3 macroblocks), one slice per row.
  const Mpeg2Slice slices[3] = {{0, 300, 32, 0, 0, 8}, {300, 300, 32, 1, 0, 8}, {600, 300, 32, 2, 0, 8}};
  const Mpeg2SliceBuffer buffers[1] = {{0x5000000, ArrayView<const Mpeg2Slice>(slices, 3)}};
  uint8_t intra[64] = {};
  Mpeg2DecodeJob job;
  job.picture = sd_mpeg2();
  job.picture.height_mbs = 3;
  job.picture.picture_coding_type = 2;
  job.target = target(720, 48);
  job.target.references[0] = 0x3000000;
  job.intra_matrix = &intra;
  job.buffers = ArrayView<const Mpeg2SliceBuffer>(buffers, 1);
  std::vector<uint32_t> space(1024);
  uint32_t n = 0;
  CHECK(build_mpeg2_decode_batch(job, ArrayView<uint32_t>(space.data(), 1024), &n) == MemStatus::Ok);
  const std::vector<uint32_t> batch(space.begin(), space.begin() + n);
  std::vector<uint32_t> ops = opcodes(batch);
  if (!ops.empty() && ops.back() == 0) ops.pop_back();
  CHECK(ops == (std::vector<uint32_t>{0x1300, 0x7000, 0x7001, 0x7002, 0x7004, 0x7300, 0x7301, 0x7003, 0x7328, 0x7328, 0x7328, 0x0500}));
  const Decoded d = decode(batch);
  // Pre-deblocking only; no intra or deblocking row store; the BSD/MPC row store and no MPR.
  CHECK(batch[d.commands[1].offset + 1] == (1u << 8));
  CHECK(batch[d.commands[3].offset + 1] == 0x1000000 && batch[d.commands[3].offset + 5] == 0 && batch[d.commands[3].offset + 6] == 0 &&
        batch[d.commands[3].offset + 7] == 0x3000000);
  CHECK(batch[d.commands[4].offset + 1] == 0x220000 && batch[d.commands[4].offset + 2] == 0);
  CHECK(batch[d.commands[5].offset + 3] == ((3u << 16) | 45u));
  // One row each; the last slice carries the two last-slice bits.
  CHECK(((batch[d.commands[8].offset + 3] >> 8) & 0xFFu) == 45u && (batch[d.commands[8].offset + 3] & 0x28u) == 0);
  CHECK(((batch[d.commands[10].offset + 3] >> 8) & 0xFFu) == 45u && (batch[d.commands[10].offset + 3] & 0x28u) == 0x28u);

  // A field picture (4 rows, 2 per field) whose slice rows are frame rows: halved.
  const Mpeg2Slice frame_rows[2] = {{0, 300, 32, 0, 0, 8}, {300, 300, 32, 2, 0, 8}};
  const Mpeg2SliceBuffer fb[1] = {{0x5000000, ArrayView<const Mpeg2Slice>(frame_rows, 2)}};
  Mpeg2DecodeJob field = job;
  field.picture.height_mbs = 4;
  field.picture.picture_structure = 1;
  field.target = target(720, 64);
  field.intra_matrix = nullptr;
  field.buffers = ArrayView<const Mpeg2SliceBuffer>(fb, 1);
  CHECK(build_mpeg2_decode_batch(field, ArrayView<uint32_t>(space.data(), 1024), &n) == MemStatus::Ok);
  const std::vector<uint32_t> fbatch(space.begin(), space.begin() + n);
  const Decoded df = decode(fbatch);
  CHECK(find(df, 0x7301) < 0);
  const int first = find(df, 0x7328);
  const int second = find(df, 0x7328, first + 1);
  CHECK(first > 0 && ((fbatch[df.commands[static_cast<size_t>(first)].offset + 3] >> 8) & 0xFFu) == 45u);
  CHECK(second > 0 && ((fbatch[df.commands[static_cast<size_t>(second)].offset + 3] >> 16) & 0xFFu) == 1u);

  for (uint32_t size = 0; size < 90; size += 3) {
    std::vector<uint32_t> small(size + 1u);
    uint32_t m = 99;
    CHECK(build_mpeg2_decode_batch(job, ArrayView<uint32_t>(small.data(), size), &m) == MemStatus::NoSpace && m == 0);
  }
  Mpeg2DecodeJob nobsd = job;
  nobsd.target.bsd_mpc_row_store = 0;
  CHECK(build_mpeg2_decode_batch(nobsd, ArrayView<uint32_t>(space.data(), 1024), &n) == MemStatus::BadArgument && n == 0);
  // A slice of more than 255 macroblocks (two rows of a 2048-wide picture) does not fit the count.
  const Mpeg2Slice overlong[2] = {{0, 300, 32, 0, 0, 8}, {300, 300, 32, 2, 0, 8}};
  const Mpeg2SliceBuffer ob[1] = {{0x5000000, ArrayView<const Mpeg2Slice>(overlong, 2)}};
  Mpeg2DecodeJob too_many = job;
  too_many.picture.width_mbs = 128;
  too_many.target = target(2048, 48);
  too_many.buffers = ArrayView<const Mpeg2SliceBuffer>(ob, 1);
  CHECK(build_mpeg2_decode_batch(too_many, ArrayView<uint32_t>(space.data(), 1024), &n) == MemStatus::BadArgument && n == 0);
}

void test_vc1_batch() {
  const Vc1Slice slices[2] = {{0, 300, 19, 0}, {300, 300, 7, 18}};
  const Vc1SliceBuffer buffers[1] = {{0x5000000, ArrayView<const Vc1Slice>(slices, 2)}};
  Vc1DecodeJob job;
  job.picture = p_picture();
  job.target = target(720, 576);
  job.target.references[0] = 0x3000000;
  job.bitplane = 0x240000;
  job.direct_mv_write = 0x250000;
  job.direct_mv_read = 0x260000;   // not read by a P picture
  job.buffers = ArrayView<const Vc1SliceBuffer>(buffers, 1);
  std::vector<uint32_t> space(1024);
  uint32_t n = 0;
  CHECK(build_vc1_decode_batch(job, ArrayView<uint32_t>(space.data(), 1024), &n) == MemStatus::Ok);
  const std::vector<uint32_t> batch(space.begin(), space.begin() + n);
  std::vector<uint32_t> ops = opcodes(batch);
  if (!ops.empty() && ops.back() == 0) ops.pop_back();
  CHECK(ops == (std::vector<uint32_t>{0x1300, 0x7000, 0x7001, 0x7002, 0x7004, 0x7200, 0x7201, 0x7202, 0x7003, 0x7228, 0x7228, 0x0500}));
  const Decoded d = decode(batch);
  CHECK(batch[d.commands[1].offset + 1] == (1u | (1u << 9)));   // loop filter: post-deblocking
  CHECK(batch[d.commands[3].offset + 2] == 0x1000000 && batch[d.commands[3].offset + 5] == 0 && batch[d.commands[3].offset + 6] == 0x210000);
  CHECK(batch[d.commands[4].offset + 1] == 0x220000 && batch[d.commands[4].offset + 3] == 0x240000);
  CHECK(batch[d.commands[7].offset + 1] == 0x250000 && batch[d.commands[7].offset + 2] == 0);
  CHECK(batch[d.commands[9].offset + 3] == (3u | (18u << 16)) && batch[d.commands[10].offset + 3] == (7u | (36u << 16) | (18u << 24)));

  // A B picture reads the backward reference's buffer and writes none; without the loop filter: pre-deblocking.
  Vc1DecodeJob b = job;
  b.picture.type = Vc1PictureType::B;
  b.picture.backward_reference_is_p = true;
  b.picture.loop_filter = false;
  b.picture.bitplane_present = false;
  CHECK(build_vc1_decode_batch(b, ArrayView<uint32_t>(space.data(), 1024), &n) == MemStatus::Ok);
  const std::vector<uint32_t> bb(space.begin(), space.begin() + n);
  const Decoded db = decode(bb);
  CHECK(bb[db.commands[1].offset + 1] == (1u | (1u << 8)) && bb[db.commands[4].offset + 3] == 0);
  CHECK(bb[db.commands[7].offset + 1] == 0 && bb[db.commands[7].offset + 2] == 0x260000);

  // Refusals.
  Vc1DecodeJob bad[4];
  for (Vc1DecodeJob& x : bad) x = job;
  bad[0].bitplane = 0;               // the bit plane is present
  bad[1].direct_mv_write = 0;        // a P picture writes its motion vectors
  bad[2].picture.loop_filter = true;
  bad[2].target.deblocking_row_store = 0;
  bad[3].buffers = ArrayView<const Vc1SliceBuffer>();
  for (const Vc1DecodeJob& x : bad) {
    uint32_t m = 99;
    CHECK(build_vc1_decode_batch(x, ArrayView<uint32_t>(space.data(), 1024), &m) == MemStatus::BadArgument && m == 0);
  }
  Vc1DecodeJob skipped = job;
  skipped.picture.type = Vc1PictureType::Skipped;
  skipped.picture.bitplane_present = false;
  skipped.bitplane = 0;
  CHECK(build_vc1_decode_batch(skipped, ArrayView<uint32_t>(space.data(), 1024), &n) == MemStatus::BadArgument && n == 0);
  Vc1DecodeJob interlaced = job;
  interlaced.picture.frame_coding_mode = 1;
  CHECK(build_vc1_decode_batch(interlaced, ArrayView<uint32_t>(space.data(), 1024), &n) == MemStatus::Unsupported && n == 0);
  const Vc1Slice beyond[1] = {{0, 300, 0, 36}};
  const Vc1SliceBuffer beyond_buffer[1] = {{0x5000000, ArrayView<const Vc1Slice>(beyond, 1)}};
  Vc1DecodeJob past = job;
  past.buffers = ArrayView<const Vc1SliceBuffer>(beyond_buffer, 1);
  CHECK(build_vc1_decode_batch(past, ArrayView<uint32_t>(space.data(), 1024), &n) == MemStatus::BadArgument && n == 0);
  for (uint32_t size = 0; size < 70; size += 5) {
    std::vector<uint32_t> small(size + 1u);
    uint32_t m = 99;
    CHECK(build_vc1_decode_batch(job, ArrayView<uint32_t>(small.data(), size), &m) == MemStatus::NoSpace && m == 0);
  }
}

}  // namespace

int main() {
  test_headers();
  test_sizes_and_surface();
  test_frame_stores();
  test_common_commands();
  test_avc_picture_commands();
  test_avc_lists();
  test_avc_slices();
  test_mpeg2();
  test_vc1();
  test_avc_batch();
  test_mpeg2_batch();
  test_vc1_batch();
  if (g_failed) {
    printf("IntelGen6DecodeTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6DecodeTest: all passed\n");
  return 0;
}
