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

// AVC encoding on the Sandy Bridge video ring, PAK half (Gen6SandyBridge.Video.md section 5): the sizes and coded-buffer layout of
// 5.2, the exact dwords of every encode command (worked out by hand from the tables of 5.2 and 5.3), the CPU-built intra records and
// their mode decision (checked against pictures whose best mode is known, and against the 8.3.3 prediction formulas), the status
// reads and the status block (with truncated and bit-flipped blocks), the rate control of 5.6, the bitstream headers (parsed back by
// the repository's H.264 stream parser), and the two PAK batches (command order, every refusal, short buffers).
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6EncodeSyntax.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoStatusTables.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"

using namespace hardware;
using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
using drivertest::DmaArena;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

AvcEncodePicture picture_720x576() {
  AvcEncodePicture p;
  p.width_mbs = 45;
  p.height_mbs = 36;
  return p;
}

void test_sizes_and_layout() {
  MfxEncodeSizes s;
  CHECK(mfx_encode_sizes(45, 36, &s));
  CHECK(s.intra_row_store == 2880 && s.deblocking_row_store == 11520 && s.bsd_row_store == 5760);
  CHECK(s.direct_mv_per_field == 68u * 1620u && s.direct_mv_per_picture == 2u * 68u * 1620u);
  CHECK(s.mb_status == 16u * 1620u && s.vme_output_intra == 16u * 1620u && s.vme_output_inter == 160u * 1620u);
  CHECK(!mfx_encode_sizes(0, 1, &s) && !mfx_encode_sizes(129, 1, &s) && !mfx_encode_sizes(1, 129, &s) && mfx_encode_sizes(128, 128, &s));

  AvcCodedLayout l;
  CHECK(avc_coded_layout(0x100000, 0x10000 + 123, &l));
  CHECK(l.status == 0x100000 && l.bitstream == 0x101000 && l.bitstream_end == 0x110000 && l.capacity == 0xF000);
  CHECK(!avc_coded_layout(0, 0x10000, &l));               // no buffer
  CHECK(!avc_coded_layout(0x100800, 0x10000, &l));        // not 4 KiB aligned
  CHECK(!avc_coded_layout(0x100000, 0x1FFF, &l));         // smaller than header + one page
  CHECK(avc_coded_layout(0x100000, 0x2000, &l) && l.capacity == 0x1000);
  CHECK(!avc_coded_layout(0xFFFFF000u, 0x2000, &l));      // past 4 GiB
  CHECK(avc_coded_layout(0xFFFFE000u, 0x2000, &l));
}

void test_img_state() {
  // 5.2 with the driver's values: 1620 macroblocks, 45 x 36, bit 12; minimum 400, MV unpacked, 4:2:0, direct 8x8, frame MBs only;
  // reports, MB and frame rate control, force CBP; the conformance limits; the QP deltas and bitrate words.
  Buffer b;
  CHECK(emit_mfx_avc_img_state_encode(b.writer, picture_720x576()) == MemStatus::Ok);
  CHECK(same(b.written(), {0x7100000B, 0x00000654, 0x0024002D, 0x00001000, 0x01901414, 0x0001120F, 0x06000800, 0, 0x01020304,
                           0xFEFDFCFB, 0x80601004, 0x00800001, 0}));
  AvcEncodePicture p = picture_720x576();
  p.cabac = true;
  p.transform_8x8 = true;
  p.direct_8x8_inference = false;
  p.minimum_frame_size = 0;
  p.intra_mb_size_report = p.inter_mb_size_report = p.frame_max_report = p.frame_min_report = false;
  p.mb_rate_control = p.force_inter_cbp_zero = p.frame_size_rate_control = false;
  p.intra_mb_max_bits = 0xFFF;
  p.inter_mb_max_bits = 1;
  Buffer c;
  CHECK(emit_mfx_avc_img_state_encode(c.writer, p) == MemStatus::Ok);
  CHECK(c.space[4] == ((1u << 12) | (1u << 10) | (1u << 7) | (1u << 3) | (1u << 2)) && c.space[5] == 0 && c.space[6] == 0x00010FFFu);
  // 128 x 128 is 16384 macroblocks: the 16-bit mask keeps it.
  p.width_mbs = p.height_mbs = 128;
  Buffer d;
  CHECK(emit_mfx_avc_img_state_encode(d.writer, p) == MemStatus::Ok && d.space[1] == 16384 && d.space[2] == 0x00800080u);
  // Refusals.
  for (int i = 0; i < 5; ++i) {
    AvcEncodePicture bad = picture_720x576();
    if (i == 0) bad.width_mbs = 0;
    if (i == 1) bad.height_mbs = 129;
    if (i == 2) bad.minimum_frame_size = 0x10000;
    if (i == 3) bad.intra_mb_max_bits = 0x1000;
    if (i == 4) bad.inter_mb_max_bits = 0x1000;
    Buffer e;
    CHECK(emit_mfx_avc_img_state_encode(e.writer, bad) == MemStatus::BadArgument && e.untouched());
  }
  every_short_writer(13, [](IntelMemCommandWriter& w) { return emit_mfx_avc_img_state_encode(w, picture_720x576()); });
}

void test_matrices_and_direct_mode() {
  Buffer q;
  CHECK(emit_mfx_avc_qm_state_flat(q.writer) == MemStatus::Ok && q.writer.count() == 58);
  CHECK(q.space[0] == 0x71010038u && q.space[1] == 0xFFu);
  bool flat = true;
  for (uint32_t i = 2; i < 58; ++i) flat &= q.space[i] == 0x10101010u;
  CHECK(flat);
  every_short_writer(58, [](IntelMemCommandWriter& w) { return emit_mfx_avc_qm_state_flat(w); });

  Buffer f;
  CHECK(emit_mfc_avc_fqm_state_flat(f.writer) == MemStatus::Ok && f.writer.count() == 113 && f.space[0] == 0x7142006Fu);
  flat = true;
  for (uint32_t i = 1; i < 113; ++i) flat &= f.space[i] == 0x10001000u;
  CHECK(flat && f.space[0] == cmd::mfc_avc_fqm_state::kHeader);
  every_short_writer(113, [](IntelMemCommandWriter& w) { return emit_mfc_avc_fqm_state_flat(w); });

  AvcEncodeDirectMode d;
  d.mv[0] = 0x200000;
  d.mv[1] = 0x200040;
  d.mv[32] = 0x300000;
  d.mv[33] = 0x310000;
  Buffer m;
  CHECK(emit_mfx_avc_directmode_state_encode(m.writer, d) == MemStatus::Ok && m.writer.count() == 69);
  std::vector<uint32_t> want(69, 0);
  want[0] = 0x71020043;
  want[1] = 0x200000;
  want[2] = 0x200040;
  want[33] = 0x300000;
  want[34] = 0x310000;
  for (uint32_t i = 0; i < 32; ++i) want[35 + i] = i / 2;   // the order counts: half the index (5.2); the current picture's 0
  CHECK(same(m.written(), want));
  d.mv[5] = 0x200020;   // not 64-byte aligned
  Buffer bad;
  CHECK(emit_mfx_avc_directmode_state_encode(bad.writer, d) == MemStatus::BadArgument && bad.untouched());
  d.mv[5] = uint64_t{1} << 32;
  CHECK(emit_mfx_avc_directmode_state_encode(bad.writer, d) == MemStatus::BadArgument && bad.untouched());
}

AvcEncodeSlice slice_rows(uint32_t first_row, uint32_t rows, uint32_t width) {
  AvcEncodeSlice s;
  s.first_mb = first_row * width;
  s.mb_count = rows * width;
  return s;
}

void test_slice_state() {
  const AvcEncodePicture pic = picture_720x576();
  // A middle slice: rows 10 to 19 at QP 30, deblocking offsets, its output at byte 0x1234 of the PAK-BSE buffer.
  AvcEncodeSlice s = slice_rows(10, 10, 45);
  s.qp = 30;
  s.slice_alpha_c0_offset_div2 = -2;
  s.slice_beta_offset_div2 = 3;
  s.bitstream_offset = 0x1234;
  Buffer b;
  CHECK(emit_mfx_avc_slice_state_encode(b.writer, pic, s) == MemStatus::Ok);
  // dword 3: alpha -2 = 0xE, beta 3 << 8, QP 30 << 16; dword 4: macroblock 450, x 0, y 10; dword 5: next at row 20; dword 6: reset,
  // tolerance 4, header, data, tail, emulation (not the last slice).
  const uint32_t d6 = (1u << 30) | (4u << 24) | (1u << 17) | (1u << 16) | (1u << 15) | (1u << 13);
  CHECK(same(b.written(), {0x71030009, 2, 0, 0x001E030E, 0x0A0001C2, 0x00140000, d6, 0x1234, 0, 0, 0}));

  // The last slice: the next position is (0, height), bit 19; rate control fields.
  AvcEncodeSlice last = slice_rows(20, 16, 45);
  last.qp = 51;
  last.disable_deblocking_filter_idc = 1;
  last.rate.counter_enable = true;
  last.rate.reset_counter = false;
  last.rate.trigger_mode = 2;
  last.rate.stable_tolerance = 15;
  last.rate.panic_enable = true;
  last.rate.panic_cbp = true;
  last.rate.max_qp_negative = 24;
  last.rate.max_qp_positive = 20;
  last.rate.shrink_resistance = 1;
  last.rate.shrink_init = 2;
  last.rate.grow_resistance = 3;
  last.rate.grow_init = 4;
  const uint8_t correct[6] = {1, 2, 3, 4, 5, 6};
  memcpy(last.rate.correct, correct, 6);
  last.header_inserted = last.data_present = last.tail_inserted = last.emulation_prevention = false;
  Buffer c;
  CHECK(emit_mfx_avc_slice_state_encode(c.writer, pic, last) == MemStatus::Ok);
  const uint32_t l6 = (1u << 31) | (2u << 28) | (15u << 24) | (1u << 23) | (1u << 22) | (1u << 19);
  CHECK(same(c.written(), {0x71030009, 2, 0, (1u << 27) | (51u << 16), 0x14000384, 0x00240000, l6, 0, 0x18141234, 0x00654321, 0}));

  // A P slice and a B slice carry their reference counts; a slice that starts mid-row gets its column.
  AvcEncodeSlice p;
  p.type = AvcSliceType::P;
  p.first_mb = 50;
  p.mb_count = 10;
  p.num_ref_idx_l0 = 2;
  p.num_ref_idx_l1 = 7;   // ignored for P
  p.cabac_init_idc = 2;
  p.direct_spatial_mv_pred = true;
  Buffer pb;
  CHECK(emit_mfx_avc_slice_state_encode(pb.writer, pic, p) == MemStatus::Ok);
  CHECK(pb.space[1] == 0 && pb.space[2] == (2u << 16) && pb.space[3] == ((1u << 29) | (2u << 24) | (26u << 16)));
  CHECK(pb.space[4] == ((1u << 24) | (5u << 16) | 50u) && pb.space[5] == ((1u << 16) | 15u));
  p.type = AvcSliceType::B;
  Buffer bb;
  CHECK(emit_mfx_avc_slice_state_encode(bb.writer, pic, p) == MemStatus::Ok && bb.space[1] == 1 && bb.space[2] == ((7u << 24) | (2u << 16)));

  // Refusals.
  for (int i = 0; i < 16; ++i) {
    AvcEncodeSlice bad = slice_rows(0, 36, 45);
    switch (i) {
      case 0: bad.mb_count = 0; break;
      case 1: bad.mb_count = 1621; break;
      case 2: bad.first_mb = 1620; bad.mb_count = 1; break;
      case 3: bad.qp = 52; break;
      case 4: bad.cabac_init_idc = 3; break;
      case 5: bad.disable_deblocking_filter_idc = 3; break;
      case 6: bad.slice_alpha_c0_offset_div2 = 7; break;
      case 7: bad.slice_beta_offset_div2 = -7; break;
      case 8: bad.bitstream_offset = 1u << 29; break;
      case 9: bad.type = AvcSliceType::P; bad.num_ref_idx_l0 = 0; break;
      case 10: bad.type = AvcSliceType::B; bad.num_ref_idx_l0 = 1; bad.num_ref_idx_l1 = 33; break;
      case 11: bad.rate.trigger_mode = 3; break;
      case 12: bad.rate.stable_tolerance = 16; break;
      case 13: bad.rate.correct[5] = 16; break;
      case 14: bad.rate.max_qp_positive = 256; break;
      case 15: bad.type = static_cast<AvcSliceType>(3); break;
    }
    Buffer e;
    CHECK(emit_mfx_avc_slice_state_encode(e.writer, pic, bad) == MemStatus::BadArgument && e.untouched());
  }
  every_short_writer(11, [&](IntelMemCommandWriter& w) { return emit_mfx_avc_slice_state_encode(w, pic, s); });
}

void test_insert_objects() {
  // 37 bits: two data dwords, 5 valid bits in the last; the bytes in order, the first lowest; the bits past 37 cleared.
  const uint8_t data[6] = {0x00, 0x00, 0x00, 0x01, 0x67, 0xFF};
  AvcInsert in;
  in.data = ConstByteView(data, 6);
  in.bits = 37;
  in.skip_emulation_bytes = 5;
  in.emulation = true;
  Buffer b;
  CHECK(emit_mfc_avc_insert_object(b.writer, in) == MemStatus::Ok);
  CHECK(same(b.written(), {0x71480002, (5u << 8) | (5u << 4) | (1u << 3), 0x01000000, 0x60}));
  // A whole last dword is 32 valid bits; the last-header and end-of-slice flags.
  in.bits = 32;
  in.emulation = false;
  in.last_header = true;
  in.end_of_slice = true;
  in.skip_emulation_bytes = 15;
  Buffer c;
  CHECK(emit_mfc_avc_insert_object(c.writer, in) == MemStatus::Ok);
  CHECK(same(c.written(), {0x71480001, (32u << 8) | (15u << 4) | 6u, 0x01000000}));
  CHECK(avc_insert_dwords(1) == 3 && avc_insert_dwords(32) == 3 && avc_insert_dwords(33) == 4);
  // Refusals: no bits, fewer bytes than bits, a skip count over 15, more than 4095 data dwords.
  for (int i = 0; i < 4; ++i) {
    AvcInsert bad = in;
    if (i == 0) bad.bits = 0;
    if (i == 1) bad.bits = 49;
    if (i == 2) bad.skip_emulation_bytes = 16;
    if (i == 3) bad.bits = 32u * 4096u;
    Buffer e;
    CHECK(emit_mfc_avc_insert_object(e.writer, bad) == MemStatus::BadArgument && e.untouched());
  }
  std::vector<uint8_t> big(4u * 4095u, 0x5A);
  AvcInsert large;
  large.data = ConstByteView(big.data(), big.size());
  large.bits = 32u * 4095u;
  Buffer l(5000);
  CHECK(emit_mfc_avc_insert_object(l.writer, large) == MemStatus::Ok && l.writer.count() == 4097 && l.space[0] == 0x71480FFFu);
  in.bits = 37;
  every_short_writer(4, [&](IntelMemCommandWriter& w) { return emit_mfc_avc_insert_object(w, in); });

  // The tails of 5.3.
  Buffer t1, t2;
  CHECK(emit_mfc_avc_slice_tail(t1.writer, true) == MemStatus::Ok);
  CHECK(same(t1.written(), {0x71480002, (8u << 8) | (2u << 4) | 6u, 0, 0}));
  CHECK(emit_mfc_avc_slice_tail(t2.writer, false) == MemStatus::Ok);
  CHECK(same(t2.written(), {0x71480001, (8u << 8) | (1u << 4) | 6u, 0}));
  every_short_writer(4, [](IntelMemCommandWriter& w) { return emit_mfc_avc_slice_tail(w, true); });
}

void test_pak_objects() {
  AvcIntraRecord r;
  r.msg[0] = 0xABCD2000u;   // the high half is not copied
  r.msg[1] = 0x00000003u;
  r.msg[2] = 0x12345678u;
  r.msg[3] = 0x0000007Fu;   // chroma mode bits cleared
  AvcPakPosition at;
  at.x = 44;
  at.y = 35;
  at.last_in_slice = true;
  at.qp = 51;
  at.max_bytes = 0xFF;
  at.target_bytes = 0x80;
  Buffer b;
  CHECK(emit_mfc_avc_pak_object_intra(b.writer, r, at) == MemStatus::Ok);
  CHECK(same(b.written(), {0x71490009, 0, 0, 0x000E2000, 0xFFFF232C, 0x000F000F, 0x04000033, 3, 0x12345678, 0x7C, 0xFF800000}));
  at.last_in_slice = false;
  at.qp = 0;
  at.max_bytes = at.target_bytes = 0;
  Buffer c;
  CHECK(emit_mfc_avc_pak_object_intra(c.writer, r, at) == MemStatus::Ok && c.space[6] == 0 && c.space[10] == 0);

  AvcInterRecord in;
  in.msg0 = 0x00012345u;
  in.msg1 = 0xCAFEF00Du;
  in.mv_count = 32;
  in.mv_offset = 160u * 7u;
  in.ref_index[0] = 0x01010000u;
  in.ref_index[1] = 0xFFFFFFFFu;
  at.x = 3;
  at.y = 2;
  at.qp = 28;
  Buffer d;
  CHECK(emit_mfc_avc_pak_object_inter(d.writer, in, at) == MemStatus::Ok);
  CHECK(same(d.written(), {0x71490009, 32, 1120, 0x00012345, 0xFFFF0203, 0x000F000F, 28, 0xCAFEF00D, 0x01010000, 0xFFFFFFFF, 0}));

  for (int i = 0; i < 9; ++i) {
    AvcPakPosition bad = at;
    AvcInterRecord badr = in;
    if (i == 0) bad.x = 128;
    if (i == 1) bad.y = 128;
    if (i == 2) bad.qp = 52;
    if (i == 3) bad.max_bytes = 256;
    if (i == 4) bad.target_bytes = 256;
    if (i == 5) badr.mv_count = 1024;
    if (i == 6) badr.mv_offset = 1u << 29;
    if (i == 7) badr.mv_offset = 16;
    Buffer e;
    if (i < 5) CHECK(emit_mfc_avc_pak_object_intra(e.writer, r, bad) == MemStatus::BadArgument && e.untouched());
    if (i != 8) CHECK(emit_mfc_avc_pak_object_inter(e.writer, badr, bad) == MemStatus::BadArgument && e.untouched());
  }
  every_short_writer(11, [&](IntelMemCommandWriter& w) { return emit_mfc_avc_pak_object_intra(w, r, at); });
  every_short_writer(11, [&](IntelMemCommandWriter& w) { return emit_mfc_avc_pak_object_inter(w, in, at); });
}

// ---------------------------------------------------------------- the intra decision

struct Plane {
  Plane(uint32_t w_mbs, uint32_t h_mbs, uint32_t extra_pitch = 0)
      : w(w_mbs), h(h_mbs), pitch(w_mbs * 16u + extra_pitch), samples(uint64_t{pitch} * h_mbs * 16u, 0) {}
  uint8_t& at(uint32_t x, uint32_t y) { return samples[uint64_t{y} * pitch + x]; }
  AvcLumaPlane view() const {
    AvcLumaPlane p;
    p.samples = ConstByteView(samples.data(), samples.size());
    p.pitch = pitch;
    p.width_mbs = w;
    p.height_mbs = h;
    return p;
  }
  uint32_t w, h, pitch;
  std::vector<uint8_t> samples;
};

// 8.3.3, written out independently from the clause's equations (all neighbours available).
void reference_prediction(Plane& p, uint32_t mx, uint32_t my, AvcIntra16Mode mode, uint8_t (&out)[256]) {
  auto top = [&](int i) { return int(p.at(mx * 16 + i, my * 16 - 1)); };
  auto left = [&](int i) { return int(p.at(mx * 16 - 1, my * 16 + i)); };
  const int corner = p.at(mx * 16 - 1, my * 16 - 1);
  int sum = 0;
  for (int i = 0; i < 16; ++i) sum += top(i) + left(i);
  int hh = 0, vv = 0;
  for (int i = 1; i <= 8; ++i) {
    hh += i * (top(7 + i) - (i == 8 ? corner : top(7 - i)));
    vv += i * (left(7 + i) - (i == 8 ? corner : left(7 - i)));
  }
  const int a = 16 * (left(15) + top(15)), b = (5 * hh + 32) >> 6, c = (5 * vv + 32) >> 6;
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 16; ++x) {
      int v = 0;
      if (mode == AvcIntra16Mode::Vertical) v = top(x);
      if (mode == AvcIntra16Mode::Horizontal) v = left(y);
      if (mode == AvcIntra16Mode::Dc) v = (sum + 16) >> 5;
      if (mode == AvcIntra16Mode::Plane) v = (a + b * (x - 7) + c * (y - 7) + 16) >> 5;
      out[y * 16 + x] = static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
    }
}

void test_availability() {
  // x 0, the slice's first row: nothing; the bits of the kernel (A/E 0x60, B 0x10, C 0x08, D 0x04).
  CHECK(avc_intra_availability(0, 0, 10, 0) == 0);
  CHECK(avc_intra_availability(3, 0, 10, 0) == 0x60);
  CHECK(avc_intra_availability(0, 1, 10, 0) == (0x10 | 0x08));
  CHECK(avc_intra_availability(3, 1, 10, 0) == (0x60 | 0x10 | 0x08 | 0x04));
  CHECK(avc_intra_availability(9, 1, 10, 0) == (0x60 | 0x10 | 0x04));   // no top-right at the last column
  CHECK(avc_intra_availability(3, 5, 10, 5) == 0x60);                    // first row of a later slice
  CHECK(avc_intra_availability(0, 0, 1, 0) == 0 && avc_intra_availability(0, 2, 1, 0) == 0x10);
}

void test_prediction_and_decision() {
  // A noisy picture: the predictions match the clause for every mode.
  Plane noisy(4, 3, 7);
  uint32_t seed = 12345;
  for (uint8_t& v : noisy.samples) {
    seed = seed * 1103515245u + 12345u;
    v = static_cast<uint8_t>(seed >> 23);
  }
  for (AvcIntra16Mode mode : {AvcIntra16Mode::Vertical, AvcIntra16Mode::Horizontal, AvcIntra16Mode::Dc, AvcIntra16Mode::Plane}) {
    uint8_t got[256], want[256];
    CHECK(avc_intra16_predict(noisy.view(), 2, 1, avc_intra_availability(2, 1, 4, 0), mode, got));
    reference_prediction(noisy, 2, 1, mode, want);
    CHECK(memcmp(got, want, 256) == 0);
  }
  // DC with one side or none; modes whose neighbours are missing are refused.
  uint8_t pred[256];
  Plane flat(2, 2);
  for (uint32_t y = 0; y < 32; ++y) flat.at(15, y) = 60;    // the column left of macroblock column 1
  for (uint32_t x = 0; x < 32; ++x) flat.at(x, 15) = 100;   // the row above macroblock row 1 (also the column's last sample)
  CHECK(avc_intra16_predict(flat.view(), 0, 0, 0, AvcIntra16Mode::Dc, pred) && pred[0] == 128 && pred[255] == 128);
  CHECK(avc_intra16_predict(flat.view(), 0, 1, kAvcAvailTop, AvcIntra16Mode::Dc, pred) && pred[17] == 100);
  CHECK(avc_intra16_predict(flat.view(), 1, 0, kAvcAvailLeft, AvcIntra16Mode::Dc, pred) && pred[17] == 63);   // (15 * 60 + 100 + 8) >> 4
  CHECK(!avc_intra16_predict(flat.view(), 0, 0, 0, AvcIntra16Mode::Vertical, pred));
  CHECK(!avc_intra16_predict(flat.view(), 0, 0, 0, AvcIntra16Mode::Horizontal, pred));
  CHECK(!avc_intra16_predict(flat.view(), 1, 1, kAvcAvailLeft | kAvcAvailTop, AvcIntra16Mode::Plane, pred));
  CHECK(!avc_intra16_predict(flat.view(), 0, 0, kAvcAvailLeft, AvcIntra16Mode::Dc, pred));   // a left neighbour at x 0
  CHECK(!avc_intra16_predict(flat.view(), 0, 0, kAvcAvailTop, AvcIntra16Mode::Dc, pred));    // a top neighbour at y 0
  CHECK(!avc_intra16_predict(flat.view(), 2, 0, 0, AvcIntra16Mode::Dc, pred));               // outside the plane

  // Pictures whose best mode is known: columns constant (vertical), rows constant (horizontal), a ramp (plane), flat (DC).
  struct Case {
    const char* name;
    AvcIntra16Mode mode;
  };
  for (const Case& c : {Case{"columns", AvcIntra16Mode::Vertical}, Case{"rows", AvcIntra16Mode::Horizontal},
                        Case{"ramp", AvcIntra16Mode::Plane}, Case{"flat", AvcIntra16Mode::Dc}}) {
    Plane p(3, 3);
    for (uint32_t y = 0; y < 48; ++y)
      for (uint32_t x = 0; x < 48; ++x) {
        uint32_t v = 77;
        if (c.mode == AvcIntra16Mode::Vertical) v = (x * 37u) % 251u;
        if (c.mode == AvcIntra16Mode::Horizontal) v = (y * 53u) % 241u;
        if (c.mode == AvcIntra16Mode::Plane) v = 20u + 2u * x + 3u * y;
        p.at(x, y) = static_cast<uint8_t>(v);
      }
    AvcIntraRecord r;
    uint32_t sad = 1;
    CHECK(avc_intra_decide(p.view(), 1, 1, 0, &r, &sad));
    if (r.msg[1] != static_cast<uint32_t>(c.mode)) printf("  %s: mode %u\n", c.name, r.msg[1]);
    CHECK(r.msg[1] == static_cast<uint32_t>(c.mode) && sad == 0);
    CHECK(r.msg[0] == kAvcRecordIntraFlag && r.msg[2] == 0 && r.msg[3] == 0x7C);
    // At the top-left corner only DC is possible.
    CHECK(avc_intra_decide(p.view(), 0, 0, 0, &r, &sad) && r.msg[1] == 2 && r.msg[3] == 0);
  }
  AvcIntraRecord r;
  uint32_t sad = 0;
  CHECK(!avc_intra_decide(flat.view(), 0, 0, 1, &r, &sad));   // a slice that starts below the macroblock
  CHECK(!avc_intra_decide(flat.view(), 2, 0, 0, &r, &sad));
  AvcLumaPlane short_plane = flat.view();
  short_plane.samples = short_plane.samples.first(short_plane.samples.size() - 1);
  CHECK(!avc_intra_decide(short_plane, 1, 1, 0, &r, &sad));
  AvcLumaPlane narrow = flat.view();
  narrow.pitch = 31;
  CHECK(!avc_intra_decide(narrow, 0, 0, 0, &r, &sad));

  // Records for a picture in slices of two rows: the slice rows lose their top neighbours.
  Plane cols(3, 4);
  for (uint32_t y = 0; y < 64; ++y)
    for (uint32_t x = 0; x < 48; ++x) cols.at(x, y) = static_cast<uint8_t>(x * 5u);
  std::vector<uint8_t> records(3u * 4u * 16u, 0xEE);
  CHECK(avc_intra_records(cols.view(), 2, ArrayView<uint8_t>(records.data(), records.size())));
  auto msg = [&](uint32_t mb, uint32_t d) {
    const uint8_t* q = &records[mb * 16u + d * 4u];
    return uint32_t{q[0]} | (uint32_t{q[1]} << 8) | (uint32_t{q[2]} << 16) | (uint32_t{q[3]} << 24);
  };
  CHECK(msg(4, 1) == 0 && msg(4, 3) == 0x7C);     // row 1, column 1: vertical, every neighbour
  CHECK(msg(7, 1) == 2 && msg(7, 3) == 0x60);     // row 2 starts a slice: no top, DC/horizontal ties go to DC
  CHECK(msg(10, 1) == 0 && msg(10, 3) == 0x7C);
  CHECK(msg(11, 1) == 0 && msg(11, 3) == 0x74);   // last column: no top-right
  CHECK(msg(0, 0) == kAvcRecordIntraFlag && msg(0, 3) == 0);
  CHECK(!avc_intra_records(cols.view(), 0, ArrayView<uint8_t>(records.data(), records.size())));
  CHECK(!avc_intra_records(cols.view(), 2, ArrayView<uint8_t>(records.data(), records.size() - 1)));
}

// ---------------------------------------------------------------- status

void test_status() {
  // The generated table: 5.5's eleven registers, consecutive from 0x12400.
  CHECK(video_status::kVideoStatusRegisterCount == 11 && video_status::kMfcVinAvdErrorFlags == 0x12400 &&
        video_status::kMfcBitstreamBytecountFrame == 0x12420 && video_status::kMfcAvcCabacBinCountFrame == 0x12428);
  Buffer b;
  CHECK(emit_avc_status_reads(b.writer, 0x5000) == MemStatus::Ok && b.writer.count() == kAvcStatusReadDwords);
  std::vector<uint32_t> want = {0x13000082, 0, 0, 0};
  for (uint32_t i = 0; i < 11; ++i) want.insert(want.end(), {0x12400001u, 0x12400u + 4u * i, 0x5000u + 4u * i});
  CHECK(same(b.written(), want));
  for (uint64_t bad : {uint64_t{0}, uint64_t{0x5010}, uint64_t{1} << 32}) {
    Buffer e;
    CHECK(emit_avc_status_reads(e.writer, bad) == MemStatus::BadArgument && e.untouched());
  }
  every_short_writer(kAvcStatusReadDwords, [](IntelMemCommandWriter& w) { return emit_avc_status_reads(w, 0x5000); });

  uint8_t block[kAvcStatusBytes];
  for (uint32_t i = 0; i < kAvcStatusDwords; ++i) {
    const uint32_t v = 0x01010101u * (i + 1u);
    for (uint32_t k = 0; k < 4; ++k) block[4 * i + k] = static_cast<uint8_t>(v >> (8 * k));
  }
  // MFC_IMAGE_STATUS_CONTROL: both violations and a suggested change of -3.
  const uint32_t control = 0x00FD0003u;
  for (uint32_t k = 0; k < 4; ++k) block[28 + k] = static_cast<uint8_t>(control >> (8 * k));
  AvcEncodeStatus s;
  CHECK(avc_parse_status(ConstByteView(block, sizeof(block)), &s));
  CHECK(s.error_flags == 0x01010101u && s.error_count == 0x202u && s.slice_bytes == 0x03030303u && s.slice_bits == 0x04040404u);
  CHECK(s.cabac_zero_words == 0x05050505u && s.padding_bytes == 0x06060606u && s.status_mask == 0x07070707u);
  CHECK(s.frame_bytes == 0x09090909u && s.frame_bits == 0x0A0A0A0Au && s.cabac_bins == 0x0B0B0B0Bu);
  CHECK(s.mb_conformance_exceeded() && s.frame_size_violated() && s.suggested_qp_change() == -3);
  // Truncated blocks are refused; bit flips change exactly the field they land in.
  for (uint32_t n = 0; n < kAvcStatusBytes; ++n) CHECK(!avc_parse_status(ConstByteView(block, n), &s));
  for (uint32_t bit = 0; bit < kAvcStatusBytes * 8u; ++bit) {
    uint8_t flipped[kAvcStatusBytes];
    memcpy(flipped, block, sizeof(block));
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AvcEncodeStatus f;
    CHECK(avc_parse_status(ConstByteView(flipped, sizeof(flipped)), &f));
    const uint32_t dword = bit / 32;
    CHECK((f.frame_bytes != 0x09090909u) == (dword == 8));
    CHECK((f.error_count != 0x202u) == (dword == 1 && bit % 32 < 12));
  }
}

// ---------------------------------------------------------------- rate control

void test_rate_control() {
  AvcRateConfig c;
  AvcRateState st;
  CHECK(avc_rate_start(c, &st) && st.qp == 26);
  CHECK(avc_rate_update(&st, 1u << 30, 10) == AvcRateVerdict::Accept && st.qp == 26);   // CQP: once, whatever the size

  // CBR at 1 Mbit/s, 25 fps: 40000 bits per picture, a one-second buffer half full.
  c.mode = AvcRateMode::Cbr;
  c.bitrate = 1000000;
  c.fps_numerator = 25;
  c.qp = 30;
  CHECK(avc_rate_start(c, &st) && st.per_picture == 40000 && st.buffer_bits == 1000000 && st.fullness == 500000);
  // A picture of the right size is kept and fills the buffer by the difference.
  CHECK(avc_rate_update(&st, 40000, 0) == AvcRateVerdict::Accept && st.fullness == 500000 && st.qp == 30 && st.attempt == 0);
  // Too large for the buffer: re-encode with a higher QP (6 per doubling: 4 times the buffer is 12 steps).
  CHECK(avc_rate_update(&st, 2000000, 0) == AvcRateVerdict::Reencode && st.qp == 42 && st.attempt == 1);
  // The hardware's suggestion is used when it gives one.
  CHECK(avc_rate_update(&st, 600000, -2) == AvcRateVerdict::Reencode && st.qp == 44 && st.attempt == 2);
  CHECK(avc_rate_update(&st, 300000, 0) == AvcRateVerdict::Accept && st.fullness == 240000 && st.attempt == 0);
  // Too small to keep the rate: with the buffer almost full, a lower QP.
  st.fullness = 990000;
  st.qp = 30;
  CHECK(avc_rate_update(&st, 1000, 0) == AvcRateVerdict::Reencode && st.qp < 30);
  // The QP at its limit: give up and keep the picture (the buffer empties).
  st.qp = c.max_qp;
  st.fullness = 1000;
  st.attempt = 0;
  CHECK(avc_rate_update(&st, 50000, 0) == AvcRateVerdict::GiveUp && st.fullness == 40000 && st.attempt == 0);
  // The attempts spent: give up.
  c.max_attempts = 2;
  CHECK(avc_rate_start(c, &st));
  st.fullness = 1000;
  CHECK(avc_rate_update(&st, 50000, 0) == AvcRateVerdict::Reencode);
  CHECK(avc_rate_update(&st, 50000, 0) == AvcRateVerdict::GiveUp);
  // At the minimum QP a small picture is kept.
  CHECK(avc_rate_start(c, &st));
  st.qp = c.min_qp;
  st.fullness = 999000;
  CHECK(avc_rate_update(&st, 10, 0) == AvcRateVerdict::GiveUp && st.fullness == 1000000);
  // A buffer below a quarter raises the next QP; above three quarters lowers it (CBR).
  CHECK(avc_rate_start(c, &st));
  st.fullness = 250000;
  CHECK(avc_rate_update(&st, 100000, 0) == AvcRateVerdict::Accept && st.qp == 31);
  st.fullness = 900000;
  CHECK(avc_rate_update(&st, 100000, 0) == AvcRateVerdict::Accept && st.qp == 30);

  // VBR: a small picture is never re-encoded; the buffer stops at full.
  c.mode = AvcRateMode::Vbr;
  CHECK(avc_rate_start(c, &st));
  st.fullness = 990000;
  CHECK(avc_rate_update(&st, 10, 0) == AvcRateVerdict::Accept && st.fullness == 1000000 && st.qp == 30);
  CHECK(avc_rate_update(&st, 2000000, 0) == AvcRateVerdict::Reencode && st.qp > 30);

  // Refused configurations.
  for (int i = 0; i < 9; ++i) {
    AvcRateConfig bad = c;
    if (i == 0) bad.min_qp = 40, bad.max_qp = 30;
    if (i == 1) bad.max_qp = 52;
    if (i == 2) bad.qp = 52;
    if (i == 3) bad.bitrate = 0;
    if (i == 4) bad.fps_numerator = 0;
    if (i == 5) bad.fps_denominator = 0;
    if (i == 6) bad.buffer_bits = 1000;   // smaller than one picture interval
    if (i == 7) bad.initial_fullness = 2000000;
    if (i == 8) bad.max_attempts = 0;
    CHECK(!avc_rate_start(bad, &st));
  }
  // The starting QP is clamped into the limits; an explicit fullness.
  c.qp = 5;
  c.initial_fullness = 123;
  CHECK(avc_rate_start(c, &st) && st.qp == c.min_qp && st.fullness == 123);
}

// ---------------------------------------------------------------- headers

std::vector<uint8_t> escaped_stream(DmaArena& arena, const std::vector<const AvcHeaderNal*>& nals, uint32_t pad_after_last) {
  std::vector<uint8_t> out;
  for (const AvcHeaderNal* n : nals) {
    ByteBuffer e(arena);
    ConstByteView body = n->bytes.view().subview(4);   // without the start code
    std::vector<uint8_t> raw(body.begin(), body.end());
    if (n == nals.back())
      for (uint32_t i = 0; i < pad_after_last; ++i) raw.push_back(0x80);   // stands in for slice data
    CHECK(avc_escape(ConstByteView(raw.data(), raw.size()), &e));
    out.insert(out.end(), {0, 0, 0, 1});
    out.insert(out.end(), e.view().begin(), e.view().end());
  }
  return out;
}

void test_headers() {
  DmaArena arena(16u << 20);
  AvcStreamConfig c;
  c.width = 1280;
  c.height = 720;
  c.fps_numerator = 30;
  c.fps_denominator = 1;
  CHECK(avc_level_for(c) && *avc_level_for(c) == 31);
  c.bitrate = 20000000;
  CHECK(*avc_level_for(c) == 32);
  c.bitrate = 0;

  for (bool cabac : {false, true}) {
    c.cabac = cabac;
    AvcHeaderNal sps(arena), pps(arena), slice(arena);
    CHECK(avc_write_sps(c, &sps) && avc_write_pps(c, &pps));
    CHECK(sps.bits % 8 == 0 && pps.bits % 8 == 0 && sps.bits == sps.bytes.size() * 8);
    AvcSliceHeaderInfo info;
    info.idr = true;
    info.idr_pic_id = 3;
    info.first_mb = 80 * 9;
    info.qp = 31;
    info.slice_alpha_c0_offset_div2 = -1;
    info.slice_beta_offset_div2 = 2;
    CHECK(avc_write_slice_header(c, info, &slice));
    CHECK(slice.bytes.view()[4] == 0x65);   // nal_ref_idc 3, IDR
    CHECK(!cabac || slice.bits % 8 == 0);

    H264StreamParser parser(arena);
    List<H264Slice> slices(arena);
    std::vector<uint8_t> au = escaped_stream(arena, {&sps, &pps, &slice}, 0);
    // The slice header is not a whole NAL unit: finish it as an rbsp would end, so the parser sees a complete unit.
    au.push_back(0x80);
    CHECK(parser.parse(ConstByteView(au.data(), au.size()), &slices) && slices.count() == 1);
    if (slices.count() != 1) continue;
    const H264Slice& s = slices[0];
    const h264::Sps* ps = parser.sps_for(s.header);
    const h264::Pps* pp = parser.pps_for(s.header);
    CHECK(ps != nullptr && pp != nullptr);
    if (ps == nullptr || pp == nullptr) continue;
    CHECK(ps->profile_idc == (cabac ? 77 : 66) && ps->level_idc == 31 && ps->mb_w == 80 && ps->mb_h == 45 && ps->poc_type == 2);
    CHECK(ps->log2_max_frame_num == 4 && ps->max_num_ref_frames == 1 && ps->frame_mbs_only && ps->direct_8x8_inference);
    CHECK(ps->crop_r == 0 && ps->crop_b == 0 && ps->chroma_format_idc == 1);
    CHECK(pp->cabac == cabac && pp->pic_init_qp == 26 && pp->deblocking_control && pp->num_slice_groups == 1 && !pp->transform_8x8);
    CHECK(s.header.idr() && s.header.nal_ref_idc == 3 && s.header.first_mb == 720 && s.header.type == h264::kSliceI);
    CHECK(s.header.idr_pic_id == 3 && s.header.frame_num == 0 && s.header.slice_qp == 31 && s.header.disable_deblocking == 0);
    CHECK(s.header.alpha_off == -2 && s.header.beta_off == 4);
    // Where the parser finds slice_data() is where the header the PAK is given ends (the start code is not counted).
    // (with CABAC the parser stops before the cabac_alignment_one_bits, which the written header includes: they are ones)
    auto header_end = [&](uint64_t parsed) { return cabac ? (parsed + 7u) & ~uint64_t{7} : parsed; };
    CHECK(header_end(s.header_bits) == slice.bits - 32u);
    if (cabac && s.header_bits % 8 != 0) {
      const uint8_t last = slice.bytes.view()[slice.bytes.size() - 1];
      const uint32_t ones = 8u - static_cast<uint32_t>(s.header_bits % 8);
      CHECK((last & ((1u << ones) - 1u)) == (1u << ones) - 1u);
    }

    // A non-IDR picture with frame_num 17 (modulo 16), no deblocking, QP 0.
    AvcSliceHeaderInfo next;
    next.idr = false;
    next.frame_num = 17;
    next.qp = 0;
    next.disable_deblocking_filter_idc = 1;
    AvcHeaderNal second(arena);
    CHECK(avc_write_slice_header(c, next, &second) && second.bytes.view()[4] == 0x61);
    std::vector<uint8_t> au2 = escaped_stream(arena, {&second}, 0);
    au2.push_back(0x80);
    List<H264Slice> slices2(arena);
    CHECK(parser.parse(ConstByteView(au2.data(), au2.size()), &slices2) && slices2.count() == 1);
    if (slices2.count() == 1) {
      CHECK(!slices2[0].header.idr() && slices2[0].header.frame_num == 1 && slices2[0].header.slice_qp == 0 &&
            slices2[0].header.disable_deblocking == 1 && header_end(slices2[0].header_bits) == second.bits - 32u);
    }

    // The insert object for the slice header carries its bytes as written.
    Buffer b;
    CHECK(emit_mfc_avc_insert_object(b.writer, slice.insert(true)) == MemStatus::Ok);
    const uint32_t data_dwords = (slice.bits + 31u) / 32u;
    CHECK(b.writer.count() == 2u + data_dwords && (b.space[1] & 0xFu) == (1u << 3 | 1u << 2) && ((b.space[1] >> 4) & 0xFu) == 5);
    CHECK(((b.space[1] >> 8) & 0x3Fu) == slice.bits - 32u * (data_dwords - 1u));
    for (uint32_t i = 0; i < slice.bytes.size(); ++i) CHECK(((b.space[2 + i / 4] >> (8 * (i % 4))) & 0xFFu) == slice.bytes.view()[i]);
  }

  // Cropping and timing: 1918 x 1078 at 24000/1001; no VUI without a frame rate.
  AvcStreamConfig odd;
  odd.width = 1918;
  odd.height = 1078;
  odd.fps_numerator = 24000;
  odd.fps_denominator = 1001;
  AvcHeaderNal sps(arena), pps(arena), slice(arena);
  CHECK(avc_write_sps(odd, &sps) && avc_write_pps(odd, &pps) && avc_write_slice_header(odd, AvcSliceHeaderInfo{}, &slice));
  H264StreamParser parser(arena);
  List<H264Slice> slices(arena);
  std::vector<uint8_t> au = escaped_stream(arena, {&sps, &pps, &slice}, 0);
  au.push_back(0x80);
  CHECK(parser.parse(ConstByteView(au.data(), au.size()), &slices) && slices.count() == 1);
  if (slices.count() == 1) {
    const h264::Sps* ps = parser.sps_for(slices[0].header);
    CHECK(ps != nullptr && ps->mb_w == 120 && ps->mb_h == 68 && ps->crop_r == 2 && ps->crop_b == 10 && ps->level_idc == 40);
  }
  odd.fps_numerator = odd.fps_denominator = 0;
  AvcHeaderNal plain(arena);
  CHECK(avc_write_sps(odd, &plain) && plain.bits < sps.bits);

  // Refusals.
  AvcStreamConfig bad = c;
  bad.width = 1281;
  CHECK(!avc_write_sps(bad, &plain) && !avc_write_pps(bad, &plain) && !avc_write_slice_header(bad, AvcSliceHeaderInfo{}, &plain));
  bad = c;
  bad.height = 2050;
  CHECK(!avc_write_sps(bad, &plain) && !avc_level_for(bad));
  bad = c;
  bad.fps_denominator = 0;
  CHECK(!avc_write_sps(bad, &plain));
  bad = c;
  bad.width = bad.height = 2048;
  bad.fps_numerator = 1000;
  bad.fps_denominator = 1;
  CHECK(!avc_level_for(bad) && !avc_write_sps(bad, &plain));   // beyond level 5.1's macroblock rate
  bad.level_idc = 52;
  CHECK(avc_write_sps(bad, &plain));                          // an explicit level is the caller's
  for (int i = 0; i < 6; ++i) {
    AvcSliceHeaderInfo s;
    if (i == 0) s.first_mb = 3600;
    if (i == 1) s.qp = 52;
    if (i == 2) s.disable_deblocking_filter_idc = 3;
    if (i == 3) s.idr_pic_id = 65536;
    if (i == 4) s.slice_alpha_c0_offset_div2 = 7;
    if (i == 5) s.slice_beta_offset_div2 = -7;
    CHECK(!avc_write_slice_header(c, s, &plain));
  }

  // Emulation prevention.
  const uint8_t raw[] = {0x67, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x04, 0x00, 0x00, 0x02, 0x00};
  ByteBuffer e(arena);
  CHECK(avc_escape(ConstByteView(raw, sizeof(raw)), &e));
  const std::vector<uint8_t> want = {0x67, 0, 0, 3, 0, 0, 3, 0, 1, 0, 0, 4, 0, 0, 3, 2, 0, 3};
  CHECK(std::vector<uint8_t>(e.view().begin(), e.view().end()) == want);
}

// ---------------------------------------------------------------- batches

MfxSurface surface(uint64_t address) {
  MfxSurfaceLayout l;
  (void)mfx_surface_layout(64, 48, &l);
  MfxSurface s;
  s.address = address;
  s.width = 64;
  s.height = 48;
  s.pitch = l.pitch;
  s.chroma_row = l.luma_rows;
  return s;
}

AvcPakJob pak_job() {
  AvcPakJob j;
  j.picture.width_mbs = 4;
  j.picture.height_mbs = 3;
  j.target.reconstructed = surface(0x100000);
  j.target.source = surface(0x200000);
  j.target.stream_out = 0x300000;
  j.target.intra_row_store = 0x310000;
  j.target.deblocking_row_store = 0x320000;
  j.target.bsd_row_store = 0x330000;
  j.target.mb_status = 0x340000;
  j.target.vme_output = 0x350000;
  (void)avc_coded_layout(0x400000, 0x40000, &j.target.coded);
  j.target.direct.mv[32] = 0x360000;
  j.target.direct.mv[33] = 0x370000;
  j.slice_batch = 0x500000;
  return j;
}

std::vector<uint32_t> headers_of(const std::vector<uint32_t>& stream) {
  // Video commands: type 3 lengths are bits 11:0 + 2; MI commands as the render walker knows them.
  std::vector<uint32_t> out;
  size_t i = 0;
  while (i < stream.size()) {
    const uint32_t h = stream[i];
    out.push_back(h);
    uint32_t len = 1;
    if ((h >> 29) == 3) len = (h & 0xFFFu) + 2u;
    else if ((h >> 23) == 0x26 || (h >> 23) == 0x24 || (h >> 23) == 0x31) len = (h & 0x3Fu) + 2u;   // MI_FLUSH_DW, SRM, BB_START
    i += len;
  }
  return out;
}

void test_pak_batch() {
  const AvcPakJob job = pak_job();
  std::vector<uint32_t> space(1024, kFill);
  uint32_t dwords = 0;
  CHECK(build_avc_pak_batch(job, ArrayView<uint32_t>(space.data(), 1024), &dwords) == MemStatus::Ok);
  std::vector<uint32_t> got(space.begin(), space.begin() + dwords);
  // 5.2 order, then the jump and the end.
  const std::vector<uint32_t> heads = headers_of(got);
  const std::vector<uint32_t> want = {0x13000082, 0x70000002, 0x70010004, 0x70020016, 0x70030009, 0x70040002, 0x7100000B, 0x71010038,
                                      0x7142006F, 0x71020043, 0x18800100, 0x05000000, 0};
  CHECK(same(heads, want));
  // Pipe mode: encode, AVC, post-deblocking, stream-out.
  CHECK(got[5] == (2u | (1u << 4) | (1u << 9) | (1u << 10)));
  // Buffers: reconstructed in dword 2, source 3, stream-out 4, row stores 5 and 6, mb status 23.
  const uint32_t buf = 4 + 4 + 6;
  CHECK(got[buf + 2] == 0x100000 && got[buf + 3] == 0x200000 && got[buf + 4] == 0x300000 && got[buf + 5] == 0x310000 &&
        got[buf + 6] == 0x320000 && got[buf + 23] == 0x340000 && got[buf + 1] == 0);
  // Indirect objects: VME output dword 3, bitstream dwords 9 and 10.
  const uint32_t ind = buf + 24;
  CHECK(got[ind + 3] == 0x350000 && got[ind + 9] == 0x401000 && got[ind + 10] == 0x440000 && got[ind + 1] == 0);
  CHECK(got[ind + 11 + 1] == 0x330000 && got[ind + 11 + 2] == 0 && got[ind + 11 + 3] == 0);
  CHECK(got[dwords - 4] == 0x18800100 && got[dwords - 3] == 0x500000);

  // A bound reference adds MFX_AVC_REF_IDX_STATE for list 0 (slot 3 as entry 0, the rest unused).
  AvcPakJob ref = job;
  ref.target.references[3] = 0x600000;
  CHECK(build_avc_pak_batch(ref, ArrayView<uint32_t>(space.data(), 1024), &dwords) == MemStatus::Ok);
  got.assign(space.begin(), space.begin() + dwords);
  const std::vector<uint32_t> heads2 = headers_of(got);
  CHECK(heads2.size() == want.size() + 1 && heads2[10] == 0x71040008);
  const uint32_t ref_at = dwords - 4 - 10;
  CHECK(got[ref_at] == 0x71040008 && got[ref_at + 1] == 0 && got[ref_at + 2] == 0xFFFFFF26u && got[ref_at + 9] == 0xFFFFFFFFu);

  // Refusals.
  for (int i = 0; i < 12; ++i) {
    AvcPakJob bad = job;
    switch (i) {
      case 0: bad.picture.width_mbs = 0; break;
      case 1: bad.target.reconstructed.pitch = 100; break;
      case 2: bad.target.source.chroma_row += 32; break;   // the two pictures must share one surface state
      case 3: bad.picture.width_mbs = 3; break;            // the surface is wider than the picture
      case 4: bad.target.intra_row_store = 0; break;
      case 5: bad.target.deblocking_row_store = 0; break;
      case 6: bad.target.bsd_row_store = 0; break;
      case 7: bad.target.mb_status = 0; break;
      case 8: bad.target.vme_output = 0; break;
      case 9: bad.target.coded = AvcCodedLayout{}; break;
      case 10: bad.slice_batch = 0x500004; break;
      case 11: bad.target.stream_out = 0x300010; break;
    }
    std::vector<uint32_t> s2(1024, kFill);
    uint32_t n = 7;
    CHECK(build_avc_pak_batch(bad, ArrayView<uint32_t>(s2.data(), 1024), &n) == MemStatus::BadArgument && n == 0);
  }
  // Every short buffer fails with NoSpace and no dword count.
  CHECK(build_avc_pak_batch(job, ArrayView<uint32_t>(space.data(), 1024), &dwords) == MemStatus::Ok);
  for (uint32_t size = 0; size < dwords; ++size) {
    std::vector<uint32_t> s2(size + 1, kFill);
    uint32_t n = 7;
    CHECK(build_avc_pak_batch(job, ArrayView<uint32_t>(s2.data(), size), &n) == MemStatus::NoSpace && n == 0);
  }
}

void test_slice_batch() {
  DmaArena arena(16u << 20);
  AvcEncodePicture pic;
  pic.width_mbs = 4;
  pic.height_mbs = 3;
  // Records: macroblock n has msg[1] = n (as if its mode), msg[3] = 0x7F.
  std::vector<uint8_t> records(12u * 16u, 0);
  for (uint32_t n = 0; n < 12; ++n) {
    records[n * 16 + 1] = 0x20;   // msg[0] = 0x2000
    records[n * 16 + 4] = static_cast<uint8_t>(n);
    records[n * 16 + 12] = 0x7F;
  }
  AvcStreamConfig cfg;
  cfg.width = 64;
  cfg.height = 48;
  AvcHeaderNal sps(arena), pps(arena), h0(arena), h1(arena);
  CHECK(avc_write_sps(cfg, &sps) && avc_write_pps(cfg, &pps));
  AvcSliceHeaderInfo i0, i1;
  i0.qp = 30;
  i1.first_mb = 8;
  i1.qp = 32;
  CHECK(avc_write_slice_header(cfg, i0, &h0) && avc_write_slice_header(cfg, i1, &h1));
  const AvcInsert first_headers[3] = {sps.insert(false), pps.insert(false), h0.insert(true)};
  const AvcInsert second_headers[1] = {h1.insert(true)};
  AvcPakSlice slices[2];
  slices[0].state.first_mb = 0;
  slices[0].state.mb_count = 8;
  slices[0].state.qp = 30;
  slices[0].headers = ArrayView<const AvcInsert>(first_headers, 3);
  slices[1].state.first_mb = 8;
  slices[1].state.mb_count = 4;
  slices[1].state.qp = 32;
  slices[1].headers = ArrayView<const AvcInsert>(second_headers, 1);
  const ArrayView<const AvcPakSlice> view(slices, 2);
  const ConstByteView rec(records.data(), records.size());

  const uint64_t need = avc_slice_batch_dwords(pic, view);
  std::vector<uint32_t> space(need + 8, kFill);
  uint32_t dwords = 0;
  CHECK(build_avc_slice_batch(pic, view, rec, 0x5000, ArrayView<uint32_t>(space.data(), space.size()), &dwords) == MemStatus::Ok);
  CHECK(dwords <= need && dwords % 2 == 0);
  std::vector<uint32_t> got(space.begin(), space.begin() + dwords);
  std::vector<uint32_t> heads = headers_of(got);
  // Slice 0: state, three headers, 8 PAK objects, the middle tail; slice 1: state, header, 4 objects, the last tail; the status reads,
  // the zero dword, the end.
  std::vector<uint32_t> want = {0x71030009};
  for (const AvcInsert& h : first_headers) want.push_back(0x71480000u | ((h.bits + 31u) / 32u));
  for (int i = 0; i < 8; ++i) want.push_back(0x71490009);
  want.push_back(0x71480001);
  want.push_back(0x71030009);
  want.push_back(0x71480000u | ((second_headers[0].bits + 31u) / 32u));
  for (int i = 0; i < 4; ++i) want.push_back(0x71490009);
  want.push_back(0x71480002);
  want.push_back(0x13000082);
  for (int i = 0; i < 11; ++i) want.push_back(0x12400001);
  want.push_back(0);
  want.push_back(0x05000000);
  if (heads.size() > want.size()) want.push_back(0);   // the pad of the end
  CHECK(same(heads, want));
  // The PAK objects: position, last-in-slice and QP from the slice, the record's dwords.
  size_t at = 0;
  uint32_t objects = 0;
  for (size_t i = 0; i < got.size();) {
    const uint32_t h = got[i];
    if (h == 0x71490009) {
      const uint32_t mb = objects++;
      const uint32_t x = mb % 4, y = mb / 4;
      const bool last = mb == 7 || mb == 11;
      CHECK(got[i + 3] == 0x000E2000u && got[i + 4] == (0xFFFF0000u | (y << 8) | x) && got[i + 7] == mb && got[i + 9] == 0x7C);
      CHECK(got[i + 6] == ((last ? 1u << 26 : 0u) | (mb < 8 ? 30u : 32u)));
      at = i;
    }
    i += (h >> 29) == 3 ? (h & 0xFFFu) + 2u : (h >> 23) == 0x26 || (h >> 23) == 0x24 ? (h & 0x3Fu) + 2u : 1u;
  }
  CHECK(objects == 12 && at != 0);
  // The second slice state: macroblock 8 at row 2, the last slice.
  size_t second_state = 0;
  for (size_t i = 1; i < got.size(); ++i)
    if (got[i] == 0x71030009) {
      second_state = i;
      break;
    }
  CHECK(second_state != 0 && got[second_state + 4] == ((2u << 24) | 8u) && got[second_state + 5] == (3u << 16) &&
        (got[second_state + 6] & (1u << 19)) != 0 && got[second_state + 3] == (32u << 16));

  // Refusals: gaps, overlap, short coverage, a P slice, short records, a bad status block.
  for (int i = 0; i < 7; ++i) {
    AvcPakSlice bad[2] = {slices[0], slices[1]};
    ConstByteView r = rec;
    uint64_t block = 0x5000;
    if (i == 0) bad[1].state.first_mb = 9, bad[1].state.mb_count = 3;
    if (i == 1) bad[1].state.first_mb = 7, bad[1].state.mb_count = 5;
    if (i == 2) bad[1].state.mb_count = 3;
    if (i == 3) bad[0].state.type = AvcSliceType::P, bad[0].state.num_ref_idx_l0 = 1;
    if (i == 4) r = rec.first(rec.size() - 1);
    if (i == 5) block = 0x5004;
    if (i == 6) bad[0].state.first_mb = 1;
    std::vector<uint32_t> s2(need + 8, kFill);
    uint32_t n = 7;
    CHECK(build_avc_slice_batch(pic, ArrayView<const AvcPakSlice>(bad, 2), r, block, ArrayView<uint32_t>(s2.data(), s2.size()), &n) ==
              MemStatus::BadArgument &&
          n == 0);
  }
  uint32_t n = 7;
  CHECK(build_avc_slice_batch(pic, ArrayView<const AvcPakSlice>(), rec, 0x5000, ArrayView<uint32_t>(space.data(), space.size()), &n) ==
            MemStatus::BadArgument &&
        n == 0);
  for (uint32_t size = 0; size < dwords; ++size) {
    std::vector<uint32_t> s2(size + 1, kFill);
    n = 7;
    CHECK(build_avc_slice_batch(pic, view, rec, 0x5000, ArrayView<uint32_t>(s2.data(), size), &n) == MemStatus::NoSpace && n == 0);
  }
}

}  // namespace

int main() {
  test_sizes_and_layout();
  test_img_state();
  test_matrices_and_direct_mode();
  test_slice_state();
  test_insert_objects();
  test_pak_objects();
  test_availability();
  test_prediction_and_decision();
  test_status();
  test_rate_control();
  test_headers();
  test_pak_batch();
  test_slice_batch();
  if (g_failed != 0) {
    printf("IntelGen6EncodeTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6EncodeTest: all passed\n");
  return 0;
}
