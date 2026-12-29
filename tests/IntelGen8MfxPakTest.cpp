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

// The AVC PAK of docs/Hardware/Intel/Gen8Broadwell.md 13.4, dword by dword: the FQM reciprocals and MFX_FQM_STATE,
// MFX_PAK_INSERT_OBJECT (bit counts, padding, every flag), MFC_AVC_PAK_OBJECT (intra, 8 and 32 vectors), the vector expansion per
// partition, the second-level batch start, the picture batch in 13.4's order with the status store, the slice batch (states, headers,
// macroblocks, tails, the last macroblock and slice flagged), and every refusal leaving the writer untouched.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxPak.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8VideoStatus.hpp"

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

void test_fqm() {
  Gen8AvcScalingLists lists;
  gen8_avc_flat_scaling_lists(&lists);
  lists.list4x4[0][1] = 32;    // intra Y, row 0 column 1: lands at the transposed position 4
  lists.list4x4[5][15] = 1;    // inter Cr, the last entry: 65536 saturates
  lists.list8x8[1][8] = 255;   // inter 8x8, row 1 column 0: lands at 1
  Gen8AvcFqm f;
  CHECK(gen8_avc_fqm(lists, &f));
  CHECK(f.table4x4[0][0] == 4096 && f.table4x4[0][1] == 4096 && f.table4x4[0][4] == 2048 && f.table4x4[1][47] == 0xffff);
  CHECK(f.table8x8[1][1] == 257 && f.table8x8[1][8] == 4096 && f.table8x8[0][63] == 4096);
  Batch b;
  CHECK(gen8_mfx_avc_fqm(b.w, f) == MemStatus::Ok && b.count() == 136);
  CHECK(b[0] == 0x70080020u && b[1] == 0 && b[2] == 0x10001000u && b[4] == 0x10000800u && b[25] == 0x10001000u && b[26] == 0 && b[33] == 0);
  CHECK(b[34] == 0x70080020u && b[35] == 1 && b[34 + 25] == 0xffff1000u && b[34 + 26] == 0);
  CHECK(b[69] == 2 && b[70] == 0x10001000u && b[101] == 0x10001000u && b[103] == 3 && b[104] == 0x01011000u);
  Batch small(135);
  CHECK(gen8_mfx_avc_fqm(small.w, f) == MemStatus::NoSpace && small.count() == 0);
  lists.list8x8[0][17] = 0;
  CHECK(!gen8_avc_fqm(lists, &f) && !gen8_avc_fqm(lists, nullptr));
}

void test_insert() {
  const uint8_t sps[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x1e, 0xab};
  Gen8PakInsert i;
  i.data = ConstByteView(sps, sizeof(sps));
  i.bits = 69;   // 8 bytes and 5 bits
  i.data_byte_offset = 2;
  i.header_length_excluded = true;
  i.slice_header = true;
  i.skip_emulation_bytes = 5;
  i.emulation = true;
  i.last_header = true;
  i.end_of_slice = true;
  i.bitstream_start_reset = true;
  CHECK(gen8_pak_insert_dwords(i) == 5);
  Batch b;
  CHECK(gen8_mfx_pak_insert_object(b.w, i) == MemStatus::Ok && b.count() == 5);
  CHECK(b[0] == (0x70480000u | 3u) && b[1] == ((2u << 16) | (1u << 15) | (1u << 14) | (5u << 8) | (5u << 4) | 0xfu));
  CHECK(b[2] == 0x01000000u && b[3] == 0x1ec04267u && b[4] == 0x000000abu);
  // A whole last dword: 32 bits in it.
  Gen8PakInsert whole;
  whole.data = ConstByteView(sps, 8);
  whole.bits = 64;
  Batch wb;
  CHECK(gen8_mfx_pak_insert_object(wb.w, whole) == MemStatus::Ok && wb.count() == 4 && wb[1] == (32u << 8));
  // Refusals.
  for (auto mutate : {+[](Gen8PakInsert& x) { x.bits = 0; }, +[](Gen8PakInsert& x) { x.bits = 73; },   // more bits than data
                      +[](Gen8PakInsert& x) { x.data_byte_offset = 4; }, +[](Gen8PakInsert& x) { x.skip_emulation_bytes = 16; }}) {
    Gen8PakInsert bad = i;
    mutate(bad);
    CHECK(gen8_pak_insert_dwords(bad) == 0 && gen8_mfx_pak_insert_object(b.w, bad) == MemStatus::BadArgument && b.count() == 5);
  }
  std::vector<uint8_t> big(4096 * 4, 0x11);
  Gen8PakInsert large;
  large.data = ConstByteView(big.data(), big.size());
  large.bits = 4095 * 32;
  CHECK(gen8_pak_insert_dwords(large) == 4097);
  large.bits = 4095 * 32 + 1;
  CHECK(gen8_pak_insert_dwords(large) == 0);
  Batch small(4);
  CHECK(gen8_mfx_pak_insert_object(small.w, i) == MemStatus::NoSpace && small.count() == 0);
}

void test_pak_object() {
  // Vector expansion: dword 2b is L0 and 2b + 1 L1 of 4x4 block b.
  uint32_t vme[32];
  const auto reset = [&] {
    for (uint32_t k = 0; k < 32; ++k) vme[k] = 0x100 + k;
  };
  reset();
  CHECK(gen8_avc_pak_expand_mvs(Gen8AvcInterShape::P8x8, ArrayView<uint32_t>(vme)) == 8);
  CHECK(vme[0] == 0x100 && vme[1] == 0x101 && vme[2] == 0x108 && vme[3] == 0x109 && vme[4] == 0x110 && vme[6] == 0x118 && vme[7] == 0x119);
  reset();
  CHECK(gen8_avc_pak_expand_mvs(Gen8AvcInterShape::P16x8, ArrayView<uint32_t>(vme)) == 8);
  CHECK(vme[2] == 0x100 && vme[3] == 0x101 && vme[4] == 0x110 && vme[5] == 0x111 && vme[6] == 0x110 && vme[7] == 0x111);
  reset();
  CHECK(gen8_avc_pak_expand_mvs(Gen8AvcInterShape::P8x16, ArrayView<uint32_t>(vme)) == 8);
  CHECK(vme[2] == 0x108 && vme[3] == 0x109 && vme[4] == 0x100 && vme[5] == 0x101 && vme[6] == 0x108 && vme[7] == 0x109);
  reset();
  CHECK(gen8_avc_pak_expand_mvs(Gen8AvcInterShape::P16x16, ArrayView<uint32_t>(vme)) == 8);
  CHECK(vme[2] == 0x100 && vme[5] == 0x101 && vme[6] == 0x100 && vme[8] == 0x108);   // only the first 8 dwords are rewritten
  reset();
  CHECK(gen8_avc_pak_expand_mvs(Gen8AvcInterShape::P8x8Sub, ArrayView<uint32_t>(vme)) == 32 && vme[2] == 0x102);
  CHECK(gen8_avc_pak_expand_mvs(Gen8AvcInterShape::P8x8, ArrayView<uint32_t>(vme, 31)) == 0);

  Gen8AvcPakMacroblock m;
  m.mv_count = 8;
  m.mv_offset = 0x4000;
  m.vme_type = 0x1f000001u;
  m.column = 7;
  m.row = 3;
  m.qp = 28;
  m.modes[0] = 0x11111111;
  m.modes[1] = 0x22222222;
  m.modes[2] = 0x33333333;
  m.max_size = 0x40;
  m.target_size = 0x20;
  Batch b;
  CHECK(gen8_mfc_avc_pak_object(b.w, m, false) == MemStatus::Ok && b.count() == 12);
  CHECK(b[0] == 0x7149000au && b[1] == 32 && b[2] == 0x4000 && b[3] == (0x1f000001u | (4u << 20) | (7u << 17)));
  CHECK(b[4] == ((0xffffu << 16) | (3u << 8) | 7u) && b[5] == 0x000f000fu && b[6] == 28 && b[7] == 0x11111111u && b[9] == 0x33333333u &&
        b[10] == 0x40200000u && b[11] == 0);
  m.mv_count = 32;
  m.force_dc_cb = false;
  CHECK(gen8_mfc_avc_pak_object(b.w, m, true) == MemStatus::Ok && b[13] == 128 && b[15] == (0x1f000001u | (6u << 20) | (5u << 17)) &&
        b[18] == ((1u << 26) | 28u));
  Gen8AvcPakMacroblock intra;
  intra.intra = true;
  intra.qp = 51;
  CHECK(gen8_mfc_avc_pak_object(b.w, intra, false) == MemStatus::Ok && b[25] == 0 && b[27] == ((7u << 17) | (1u << 13)) && b[30] == 51);
  for (auto mutate : {+[](Gen8AvcPakMacroblock& x) { x.mv_count = 16; }, +[](Gen8AvcPakMacroblock& x) { x.intra = true; },
                      +[](Gen8AvcPakMacroblock& x) { x.vme_type |= 1u << 13; }, +[](Gen8AvcPakMacroblock& x) { x.vme_type |= 1u << 21; },
                      +[](Gen8AvcPakMacroblock& x) { x.column = 256; }, +[](Gen8AvcPakMacroblock& x) { x.qp = 52; },
                      +[](Gen8AvcPakMacroblock& x) { x.mv_offset = 1u << 29; }}) {
    Gen8AvcPakMacroblock bad = m;
    mutate(bad);
    CHECK(gen8_mfc_avc_pak_object(b.w, bad, false) == MemStatus::BadArgument && b.count() == 36);
  }

  Batch s;
  CHECK(gen8_mi_batch_buffer_start_second_level(s.w, 0x1'2345'6788ull, true) == MemStatus::Ok);
  CHECK(s[0] == (0x18800001u | (1u << 22) | (1u << 8)) && s[1] == 0x23456788u && s[2] == 1);
  CHECK(gen8_mi_batch_buffer_start_second_level(s.w, 0x1000, false) == MemStatus::Ok && s[3] == (0x18800001u | (1u << 22)));
  CHECK(gen8_mi_batch_buffer_start_second_level(s.w, 0x1002, true) == MemStatus::BadArgument);
  CHECK(gen8_mi_batch_buffer_start_second_level(s.w, 0, true) == MemStatus::BadArgument);
  CHECK(gen8_mi_batch_buffer_start_second_level(s.w, 1ull << 48, true) == MemStatus::BadArgument && s.count() == 6);
}

Gen8AvcPicture small_frame() {
  Gen8AvcPicture p;
  p.width_mbs = 4;
  p.height_mbs = 2;
  p.cabac = true;
  p.transform_8x8 = true;
  return p;
}

Gen8AvcEncode encode_fixture() {
  Gen8AvcEncode e;
  e.picture = small_frame();
  e.img.initial_qp = 26;
  e.img.num_ref_frames = 1;
  e.input.surface_id = 4;
  e.input.width = 64;
  e.input.height = 32;
  e.input.pitch = 64;
  e.input.cb_row_offset = 32;
  e.input_address = 0x10'0000;
  e.reconstructed_address = 0x20'0000;
  e.references[0] = 0x30'0000;
  e.vme_output.address = 0x40'0000;
  e.vme_output_end = 0x41'0000;
  e.coded.address = 0x50'0000;
  e.coded_end = 0x60'0000;
  e.intra_row = 0x70'0000;
  e.deblocking_row = 0x70'1000;
  e.bsd_mpc_row = 0x70'2000;
  e.mpr_row = 0x70'3000;
  e.mb_status = 0x70'4000;
  e.direct.current = 0x71'0000;
  e.lists = 1;
  for (auto& list : e.ref_list)
    for (uint8_t& x : list) x = kGen8AvcRefUnused;
  e.ref_list[0][0] = gen8_avc_ref_entry(0, false, true, false);
  e.slice_batch = 0x80'0000;
  e.status_address = 0x90'0000;
  return e;
}

void test_picture_batch() {
  Gen8AvcEncode e = encode_fixture();
  const uint64_t status = gen8_video_status_set(Gen8VideoStatusSet::AvcEncode).size() * 4;
  const uint64_t dwords = gen8_mfc_avc_picture_dwords(e);
  CHECK(dwords == 8 + 5 + 6 + 26 + 61 + 10 + 17 + 72 + 136 + 71 + 10 + 3 + status);
  Batch b;
  CHECK(gen8_mfc_avc_picture(b.w, e) == MemStatus::Ok && b.count() == dwords);
  // The order of 13.4.
  uint64_t at = 0;
  const auto expect = [&](uint32_t header, uint32_t length) {
    CHECK(b[at] == header);
    at += length;
  };
  expect(0x13000002u | (1u << 7), 4);
  expect(0x70000003u, 5);
  expect(0x70010004u, 6);
  expect(0x70030018u, 26);
  expect(0x7002003bu, 61);
  expect(0x70040008u, 10);
  expect(0x7100000fu, 17);
  for (int k = 0; k < 4; ++k) expect(0x70070010u, 18);
  for (int k = 0; k < 4; ++k) expect(0x70080020u, 34);
  expect(0x71020045u, 71);
  expect(0x71040008u, 10);
  expect(0x18800001u | (1u << 22) | (1u << 8), 3);
  expect(0x13000002u, 4);
  for (uint64_t k = 0; k < status / 4; ++k) expect(0x12000002u, 4);
  CHECK(at == dwords);
  // Encode, AVC, post-deblocking (the filter on).
  CHECK(b[5] == ((1u << 17) | (1u << 9) | (1u << 4) | 2u) && b[10] == 4);
  // Indirect: the MV object is the VME output, the PAK-BSE object the coded buffer with its end.
  const uint64_t ind = 15;
  CHECK(b[ind + 6] == 0x40'0000u && b[ind + 9] == 0x41'0000u && b[ind + 21] == 0x50'0000u && b[ind + 24] == 0x60'0000u);
  // Buffers: reconstructed at both outputs, the input at dwords 7-9, references filled, the macroblock status buffer.
  const uint64_t buf = ind + 26;
  CHECK(b[buf + 1] == 0x20'0000u && b[buf + 4] == 0x20'0000u && b[buf + 7] == 0x10'0000u && b[buf + 19] == 0x30'0000u &&
        b[buf + 49] == 0x30'0000u && b[buf + 52] == 0x70'4000u);
  // IMG carries the encode fields.
  const uint64_t img = buf + 61 + 10;
  CHECK(b[img + 13] == ((1u << 24) | 26u));
  // The status store reads the frame byte count first.
  const uint64_t store = dwords - status;
  CHECK(b[store + 1] == 0x128a0u - 0x12000u + 0x12000u && b[store + 2] == 0x90'0000u);
  // Deblocking off: pre-deblocking. No status address: no store.
  e.deblocking = false;
  e.status_address = 0;
  e.lists = 2;
  Batch n;
  CHECK(gen8_mfc_avc_picture(n.w, e) == MemStatus::Ok && n.count() == dwords - status + 10 && n[5] == ((1u << 17) | (1u << 8) | (1u << 4) | 2u));
  // Refusals.
  for (int k = 0; k < 12; ++k) {
    Gen8AvcEncode bad = encode_fixture();
    Gen8AvcScalingLists zero_lists;
    gen8_avc_flat_scaling_lists(&zero_lists);
    zero_lists.list4x4[2][3] = 0;
    switch (k) {
      case 0: bad.picture.frame_mbs_only = false; bad.picture.structure = Gen8AvcStructure::TopField; break;
      case 1: bad.picture.frame_mbs_only = false; bad.picture.mb_adaptive_frame_field = true; break;
      case 2: bad.input_address = 0; break;
      case 3: bad.coded_end = 0; break;
      case 4: bad.coded_end = bad.coded.address; break;
      case 5: bad.mb_status = 0; break;
      case 6: bad.lists = 3; break;
      case 7: bad.slice_batch = 0x80'0002; break;
      case 8: bad.scaling = &zero_lists; break;
      case 9: bad.engine = Gen8Engine::Rcs; break;   // the status registers are a video engine's
      case 10: bad.img.initial_qp = 52; break;
      case 11: bad.ref_list[0][3] = 0x80; break;
    }
    Batch r;
    CHECK(gen8_mfc_avc_picture(r.w, bad) == MemStatus::BadArgument && r.count() == 0 && gen8_mfc_avc_picture_dwords(bad) == 0);
  }
  Gen8AvcEncode full = encode_fixture();
  Batch small(static_cast<uint32_t>(dwords - 1));
  CHECK(gen8_mfc_avc_picture(small.w, full) == MemStatus::NoSpace && small.count() == 0);
}

void test_slice_batch() {
  const Gen8AvcPicture p = small_frame();   // 4 x 2 = 8 macroblocks
  const uint8_t header_bytes[] = {0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x00};
  Gen8PakInsert slice_header;
  slice_header.data = ConstByteView(header_bytes, sizeof(header_bytes));
  slice_header.bits = 60;
  slice_header.slice_header = true;
  slice_header.last_header = true;
  Gen8PakInsert tail;
  tail.data = ConstByteView(header_bytes, 1);
  tail.bits = 8;
  tail.end_of_slice = true;
  std::vector<Gen8AvcPakMacroblock> mbs(8);
  for (uint32_t k = 0; k < 8; ++k) {
    mbs[k].intra = true;
    mbs[k].column = k % 4;
    mbs[k].row = k / 4;
    mbs[k].qp = static_cast<uint8_t>(20 + k);
  }
  Gen8AvcPakSlice slices[2];
  slices[0].slice.type = Gen8AvcSliceType::I;
  slices[0].slice.first_mb_in_slice = 0;
  slices[0].encode.header_insertion = true;
  slices[0].headers = ArrayView<const Gen8PakInsert>(&slice_header, 1);
  slices[0].macroblocks = ArrayView<const Gen8AvcPakMacroblock>(mbs.data(), 5);
  slices[0].tail = tail;
  slices[1] = slices[0];
  slices[1].slice.first_mb_in_slice = 5;
  slices[1].encode.pak_bse_offset = 0x400;
  slices[1].macroblocks = ArrayView<const Gen8AvcPakMacroblock>(mbs.data() + 5, 3);
  slices[1].tail = Gen8PakInsert{};
  const ArrayView<const Gen8AvcPakSlice> view(slices, 2);
  const uint64_t dwords = gen8_mfc_avc_slices_dwords(p, view);
  CHECK(dwords == (11 + 4 + 5 * 12 + 3) + (11 + 4 + 3 * 12) + 1);
  Batch b;
  CHECK(gen8_mfc_avc_slices(b.w, p, view) == MemStatus::Ok && b.count() == dwords);
  // Slice 0: state (next slice at macroblock 5: column 1, row 1), header, five macroblocks (the fifth flagged), tail.
  CHECK(b[0] == 0x71030009u && b[1] == 2 && b[4] == 0 && b[5] == ((1u << 16) | 1u) && b[6] == (1u << 17));
  CHECK(b[11] == (0x70480000u | 2u) && b[12] == ((28u << 8) | (1u << 14) | (1u << 2)));
  CHECK(b[15] == 0x7149000au && b[15 + 6] == 20 && b[15 + 4 * 12] == 0x7149000au && b[15 + 4 * 12 + 6] == ((1u << 26) | 24u));
  CHECK(b[15 + 3 * 12 + 4] == ((0xffffu << 16) | (0u << 8) | 3u) && b[15 + 4 * 12 + 4] == ((0xffffu << 16) | (1u << 8) | 0u));
  const uint64_t t = 15 + 5 * 12;
  CHECK(b[t] == (0x70480000u | 1u) && b[t + 1] == ((8u << 8) | (1u << 1)) && b[t + 2] == 0);
  // Slice 1: the last slice (picture end, last bit), its BSE offset, no tail, then MI_BATCH_BUFFER_END.
  const uint64_t s1 = t + 3;
  CHECK(b[s1] == 0x71030009u && b[s1 + 4] == ((1u << 24) | (1u << 16) | 5u) && b[s1 + 5] == (2u << 16) && b[s1 + 6] == ((1u << 19) | (1u << 17)) &&
        b[s1 + 7] == 0x400);
  CHECK(b[s1 + 15 + 2 * 12 + 6] == ((1u << 26) | 27u) && b[dwords - 1] == 0x05000000u);

  // Refusals: gaps, a slice past the picture, an uncovered end, macroblocks out of place, bad inserts, field pictures.
  for (int k = 0; k < 8; ++k) {
    Gen8AvcPakSlice bad[2] = {slices[0], slices[1]};
    std::vector<Gen8AvcPakMacroblock> moved(mbs);
    Gen8PakInsert broken = slice_header;
    broken.bits = 65;
    Gen8AvcPicture picture = p;
    uint64_t count = 2;
    switch (k) {
      case 0: bad[1].slice.first_mb_in_slice = 6; break;
      case 1: bad[0].slice.first_mb_in_slice = 1; break;
      case 2: count = 1; break;   // macroblocks 5 to 7 not covered
      case 3: moved[6].column = 3; bad[1].macroblocks = ArrayView<const Gen8AvcPakMacroblock>(moved.data() + 5, 3); break;
      case 4: bad[0].headers = ArrayView<const Gen8PakInsert>(&broken, 1); break;
      case 5: bad[1].tail = broken; break;
      case 6: picture.frame_mbs_only = false; picture.structure = Gen8AvcStructure::BottomField; break;
      case 7: bad[1].encode.slice_id = 16; break;
    }
    Batch r;
    const ArrayView<const Gen8AvcPakSlice> v(bad, count);
    CHECK(gen8_mfc_avc_slices(r.w, picture, v) == MemStatus::BadArgument && r.count() == 0 && gen8_mfc_avc_slices_dwords(picture, v) == 0);
  }
  Batch r;
  CHECK(gen8_mfc_avc_slices(r.w, p, ArrayView<const Gen8AvcPakSlice>()) == MemStatus::BadArgument);
  Batch small(static_cast<uint32_t>(dwords - 1));
  CHECK(gen8_mfc_avc_slices(small.w, p, view) == MemStatus::NoSpace && small.count() == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_fqm();
  test_insert();
  test_pak_object();
  test_picture_batch();
  test_slice_batch();
  if (g_failed) {
    printf("IntelGen8MfxPakTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8MfxPakTest: all passed\n");
  return 0;
}
