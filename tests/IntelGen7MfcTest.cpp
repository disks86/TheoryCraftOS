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

// IntelGen7Mfc and IntelGen7AvcHeaders against the Video companion section 7 (steps 2 to 4) and the Gen6 encoder tables it shares:
// every encode command's dwords at the MediaCommands companion's bit positions in both buffer-address forms, with its rejections;
// the PAK object for intra and inter macroblocks on both generations; the insert objects' payload packing and the tails; the
// slice state; the two batches walked command by command, NoSpace at every smaller room of either writer with nothing written,
// randomly broken jobs; the coded size by end marker; and the packed SPS, PPS and slice headers escaped as the engine escapes them and
// read back by the CPU decoder's stream parser (every field, and the slice data's bit position), with every truncation refused.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7AvcHeaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mfc.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"

using namespace hardware;
using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { free(p); }
};

constexpr uint32_t kSentinel = 0xDEADBEEFu;

struct Buffer {
  std::vector<uint32_t> words;
  explicit Buffer(size_t n = 1u << 16) : words(n, kSentinel) {}
  IntelMemCommandWriter writer(size_t n) { return IntelMemCommandWriter(ArrayView<uint32_t>(words.data(), n)); }
  IntelMemCommandWriter writer() { return writer(words.size()); }
  bool untouched() const {
    for (uint32_t w : words)
      if (w != kSentinel) return false;
    return true;
  }
  void reset() { std::fill(words.begin(), words.end(), kSentinel); }
};

MfxSurface nv12(uint32_t address, uint32_t w, uint32_t h) {
  MfxSurface s;
  s.address = address;
  s.width = w;
  s.height = h;
  s.pitch = (w + 127u) & ~127u;
  s.cb_row = (h + 31u) & ~31u;
  return s;
}

const MfxForm kForms[] = {MfxForm::Gen7, MfxForm::Gen75Short, MfxForm::Gen75Long};

// ---------------------------------------------------------------------------------------------------------- common commands

void test_common() {
  Buffer b;
  {
    IntelMemCommandWriter w = b.writer();
    CHECK(mfc_pipe_mode_select(w, mfx::kStandardAvc) == MemStatus::Ok && w.count() == 5);
    // DW1: standard 2, encode bit 4, post-deblocking bit 9, stream-out bit 10.
    CHECK(b.words[0] == 0x70000003u && b.words[1] == (2u | 1u << 4 | 1u << 9 | 1u << 10));
    CHECK(b.words[2] == 0 && b.words[3] == 0 && b.words[4] == 0);
    CHECK(mfc_pipe_mode_select(w, mfx::kStandardMpeg2) == MemStatus::Ok && b.words[6] == (1u << 4 | 1u << 9 | 1u << 10));
    CHECK(mfc_pipe_mode_select(w, mfx::kStandardJpeg) == MemStatus::BadArgument);
    CHECK(mfc_pipe_mode_select(w, mfx::kStandardVc1) == MemStatus::BadArgument && w.count() == 10);
  }
  MfcPipeBuffers pb;
  pb.reconstructed = 0x100000;
  pb.source = 0x200000;
  pb.stream_out = 0x300040;
  pb.intra_row = 0x310000;
  pb.deblocking_row = 0x320000;
  pb.mb_status = 0x330000;
  for (uint32_t i = 0; i < 16; ++i) pb.reference[i] = 0x400000u + 0x10000u * i;
  {
    b.reset();
    IntelMemCommandWriter w = b.writer();
    CHECK(mfc_pipe_buf_addr_state(w, MfxForm::Gen7, pb) == MemStatus::Ok && w.count() == 24);
    CHECK(b.words[0] == 0x70020016u && b.words[1] == 0 && b.words[2] == pb.reconstructed && b.words[3] == pb.source);
    CHECK(b.words[4] == pb.stream_out && b.words[5] == pb.intra_row && b.words[6] == pb.deblocking_row && b.words[23] == pb.mb_status);
    for (uint32_t i = 0; i < 16; ++i) CHECK(b.words[7 + i] == pb.reference[i]);
    CHECK(mfc_pipe_buf_addr_state(w, MfxForm::Gen75Short, pb) == MemStatus::Ok && w.count() == 48);
    b.reset();
    w = b.writer();
    CHECK(mfc_pipe_buf_addr_state(w, MfxForm::Gen75Long, pb) == MemStatus::Ok && w.count() == 61);
    CHECK(b.words[0] == 0x7002003Bu && b.words[4] == pb.reconstructed && b.words[7] == pb.source && b.words[10] == pb.stream_out);
    CHECK(b.words[13] == pb.intra_row && b.words[16] == pb.deblocking_row && b.words[52] == pb.mb_status);
    for (uint32_t i = 0; i < 16; ++i) CHECK(b.words[19 + 2 * i] == pb.reference[i] && b.words[20 + 2 * i] == 0);
    for (uint32_t d : {1u, 2u, 3u, 5u, 6u, 8u, 9u, 11u, 51u, 53u, 54u, 55u, 58u, 60u}) CHECK(b.words[d] == 0);
  }
  for (int k = 0; k < 4; ++k) {
    MfcPipeBuffers bad = pb;
    if (k == 0) bad.reconstructed = 0;
    if (k == 1) bad.source = 0;
    if (k == 2) bad.mb_status = 0x330020;
    if (k == 3) bad.reference[9] |= 4;
    b.reset();
    IntelMemCommandWriter w = b.writer();
    CHECK(mfc_pipe_buf_addr_state(w, MfxForm::Gen7, bad) == MemStatus::BadArgument && b.untouched());
  }
  {
    b.reset();
    IntelMemCommandWriter w = b.writer();
    CHECK(mfc_ind_obj_base_addr_state(w, MfxForm::Gen7, 0x500000, 0x600000, 0x700000) == MemStatus::Ok && w.count() == 11);
    CHECK(b.words[0] == 0x70030009u && b.words[1] == 0 && b.words[2] == 0 && b.words[3] == 0x500000 && b.words[4] == 0x80000000u);
    CHECK(b.words[5] == 0 && b.words[8] == 0 && b.words[9] == 0x600000 && b.words[10] == 0x700000);
    // An intra picture without an MV object: no bound either.
    CHECK(mfc_ind_obj_base_addr_state(w, MfxForm::Gen75Short, 0, 0x600000, 0x700000) == MemStatus::Ok);
    CHECK(b.words[14] == 0 && b.words[15] == 0 && b.words[20] == 0x600000);
    b.reset();
    w = b.writer();
    CHECK(mfc_ind_obj_base_addr_state(w, MfxForm::Gen75Long, 0x500000, 0x600000, 0x700000) == MemStatus::Ok && w.count() == 26);
    CHECK(b.words[0] == 0x70030018u && b.words[1] == 0 && b.words[4] == 0 && b.words[6] == 0x500000 && b.words[9] == 0x80000000u);
    CHECK(b.words[21] == 0x600000 && b.words[24] == 0x700000 && b.words[22] == 0 && b.words[25] == 0);
    b.reset();
    w = b.writer();
    CHECK(mfc_ind_obj_base_addr_state(w, MfxForm::Gen7, 0x500800, 0x600000, 0x700000) == MemStatus::BadArgument);
    CHECK(mfc_ind_obj_base_addr_state(w, MfxForm::Gen7, 0, 0, 0x700000) == MemStatus::BadArgument);
    CHECK(mfc_ind_obj_base_addr_state(w, MfxForm::Gen7, 0, 0x600000, 0x600000) == MemStatus::BadArgument);
    CHECK(mfc_ind_obj_base_addr_state(w, MfxForm::Gen7, 0, 0x600000, 0x700100) == MemStatus::BadArgument && b.untouched());
  }
  {
    b.reset();
    IntelMemCommandWriter w = b.writer();
    CHECK(mfc_fqm_flat(w, mfx::kQmAvc4x4Inter) == MemStatus::Ok && w.count() == 34);
    CHECK(b.words[0] == 0x70080020u && b.words[1] == 1);
    for (uint32_t i = 2; i < 34; ++i) CHECK(b.words[i] == (i < 26 ? 0x10001000u : 0u));
    CHECK(mfc_fqm_flat(w, mfx::kQmAvc8x8Intra) == MemStatus::Ok && b.words[35] == 2);
    for (uint32_t i = 36; i < 68; ++i) CHECK(b.words[i] == 0x10001000u);
    CHECK(mfc_fqm_flat(w, 4) == MemStatus::BadArgument && w.count() == 68);
    CHECK(mfc_qm_flat(w, mfx::kQmAvc4x4Intra) == MemStatus::Ok && w.count() == 86);
    CHECK(b.words[68] == 0x70070010u && b.words[69] == 0);
    for (uint32_t i = 70; i < 86; ++i) CHECK(b.words[i] == (i < 82 ? 0x10101010u : 0u));
    CHECK(mfc_qm_flat(w, mfx::kQmAvc8x8Inter) == MemStatus::Ok && b.words[87] == 3);
    for (uint32_t i = 88; i < 104; ++i) CHECK(b.words[i] == 0x10101010u);
    CHECK(mfc_qm_flat(w, 7) == MemStatus::BadArgument);
  }
}

// ---------------------------------------------------------------------------------------------------------- picture state

void test_img_state() {
  AvcEncodePicture p;
  p.width_mbs = 20;
  p.height_mbs = 15;
  p.cabac = true;
  p.transform_8x8 = true;
  p.chroma_qp_index_offset = -3;
  for (MfxForm form : kForms) {
    Buffer b;
    IntelMemCommandWriter w = b.writer();
    CHECK(avc_encode_img_state(w, form, p) == MemStatus::Ok);
    const uint32_t n = mfx_gen75(form) ? 17u : 16u;
    CHECK(w.count() == n && b.words[0] == (0x71000000u | (n - 2u)));
    CHECK(b.words[1] == 299u && b.words[2] == (14u << 16 | 19u));
    CHECK(b.words[3] == (0x1Du << 16 | 0x1Du << 24));   // both chroma offsets -3 in 5 bits; frame; no weighting
    // DW4: frame MBs only (2), 8x8 transform (3), direct 8x8 inference (4), CABAC (7), 4:2:0 (10), MV unpacked (12).
    CHECK(b.words[4] == (1u << 2 | 1u << 3 | 1u << 4 | 1u << 7 | 1u << 10 | 1u << 12));
    CHECK(b.words[5] == 0xFu && b.words[6] == (0x600u << 16 | 0x800u) && b.words[7] == 0);
    CHECK(b.words[8] == 0x01020304u && b.words[9] == 0xFEFDFCFBu && b.words[10] == 0x80601004u && b.words[11] == 0x00800001u);
    for (uint32_t d = 12; d < n; ++d) CHECK(b.words[d] == 0);
  }
  AvcEncodePicture q = p;
  q.cabac = false;
  q.transform_8x8 = false;
  q.direct_8x8_inference = false;
  q.reference = false;
  q.constrained_intra_pred = true;
  q.non_first_pass = true;
  q.mb_rate_control = true;
  q.minimum_frame_size = 400;
  q.intra_mb_max_bits = 0xFFF;
  q.inter_mb_max_bits = 1;
  {
    Buffer b;
    IntelMemCommandWriter w = b.writer();
    CHECK(avc_encode_img_state(w, MfxForm::Gen7, q) == MemStatus::Ok);
    CHECK(b.words[4] == (1u << 2 | 1u << 5 | 1u << 6 | 1u << 10 | 1u << 12 | 400u << 16));
    CHECK(b.words[5] == (0xFu | 1u << 9 | 1u << 16) && b.words[6] == (1u << 16 | 0xFFFu));
  }
  const auto bad = [&](auto mutate) {
    AvcEncodePicture r = p;
    mutate(r);
    Buffer b;
    IntelMemCommandWriter w = b.writer();
    CHECK(avc_encode_img_state(w, MfxForm::Gen7, r) == MemStatus::BadArgument && b.untouched());
  };
  bad([](AvcEncodePicture& r) { r.width_mbs = 0; });
  bad([](AvcEncodePicture& r) { r.width_mbs = 257; });
  bad([](AvcEncodePicture& r) { r.height_mbs = 256; });   // the last slice's next row (H) is an 8-bit field
  bad([](AvcEncodePicture& r) { r.chroma_qp_index_offset = 13; });
  bad([](AvcEncodePicture& r) { r.minimum_frame_size = 0x10000; });
  bad([](AvcEncodePicture& r) { r.intra_mb_max_bits = 0x1000; });
  Buffer b;
  IntelMemCommandWriter w = b.writer(15);
  CHECK(avc_encode_img_state(w, MfxForm::Gen7, p) == MemStatus::NoSpace && b.untouched());
}

// ---------------------------------------------------------------------------------------------------------- PAK objects

AvcPakMacroblock intra_mb(uint32_t x, uint32_t y) {
  AvcPakMacroblock mb;
  mb.x = x;
  mb.y = y;
  mb.intra = true;
  mb.mode = 0xABCD2000u | 0x0123u;   // the upper half must not reach DW3 of an intra object
  mb.intra_modes[0] = 0x11223344u;
  mb.intra_modes[1] = 0x55667788u;
  mb.intra_modes[2] = 0x99AABBFFu;
  mb.qp = 30;
  mb.target_size = 0x20;
  mb.max_size = 0x40;
  return mb;
}
AvcPakMacroblock inter_mb(uint32_t x, uint32_t y, uint32_t index) {
  AvcPakMacroblock mb;
  mb.x = x;
  mb.y = y;
  mb.intra = false;
  mb.mode = 0x00010003u;
  mb.inter_modes = 0x00000F0Fu;
  mb.ref_idx[0] = 0x00000000u;
  mb.ref_idx[1] = 0x01010101u;
  mb.mv_count = 32;
  mb.mv_offset = index * 160u;   // 160-byte records: 128 bytes of vectors first
  mb.qp = 28;
  return mb;
}

void test_pak_object() {
  for (MfxForm form : kForms) {
    const uint32_t n = mfx_gen75(form) ? 12u : 11u;
    Buffer b;
    IntelMemCommandWriter w = b.writer();
    CHECK(avc_pak_object(w, form, intra_mb(7, 3), false) == MemStatus::Ok && w.count() == n);
    CHECK(b.words[0] == (0x71490000u | (n - 2u)) && b.words[1] == 0 && b.words[2] == 0);
    CHECK(b.words[3] == (7u << 17 | 0x2123u));
    CHECK(b.words[4] == (0xFFFFu << 16 | 3u << 8 | 7u) && b.words[5] == 0x000F000Fu && b.words[6] == 30u);
    CHECK(b.words[7] == 0x11223344u && b.words[8] == 0x55667788u && b.words[9] == 0xFCu && b.words[10] == (0x40u << 24 | 0x20u << 16));
    if (n == 12) CHECK(b.words[11] == 0);
    CHECK(avc_pak_object(w, form, inter_mb(255, 254, 5), true) == MemStatus::Ok && w.count() == 2 * n);
    const uint32_t* o = &b.words[n];
    CHECK(o[1] == 32 && o[2] == 800 && o[3] == 0x00010003u && o[4] == (0xFFFF0000u | 254u << 8 | 255u));
    CHECK(o[5] == 0x000F000Fu && o[6] == (1u << 26 | 28u) && o[7] == 0x0F0Fu && o[8] == 0 && o[9] == 0x01010101u && o[10] == 0);
  }
  const auto bad = [](AvcPakMacroblock mb) {
    Buffer b;
    IntelMemCommandWriter w = b.writer();
    CHECK(avc_pak_object(w, MfxForm::Gen7, mb, false) == MemStatus::BadArgument && b.untouched());
  };
  AvcPakMacroblock m = inter_mb(1, 1, 0);
  m.mv_count = 0;
  bad(m);
  m.mv_count = 1024;
  bad(m);
  m = inter_mb(1, 1, 0);
  m.mv_offset = 1u << 29;
  bad(m);
  m = intra_mb(256, 0);
  bad(m);
  m = intra_mb(0, 0);
  m.qp = 52;
  bad(m);
  m.qp = 0;
  m.max_size = 256;
  bad(m);
  Buffer b;
  IntelMemCommandWriter w = b.writer(10);
  CHECK(avc_pak_object(w, MfxForm::Gen7, intra_mb(0, 0), false) == MemStatus::NoSpace && b.untouched());
  // The mode decision.
  CHECK(avc_pak_choose_intra(100, 100) && avc_pak_choose_intra(99, 100) && !avc_pak_choose_intra(100, 99));
}

// ---------------------------------------------------------------------------------------------------------- inserts

void test_inserts() {
  const uint8_t bytes[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1E, 0xAB};
  MfcInsert in;
  in.bytes = ConstByteView(bytes, sizeof bytes);
  in.bits = 8 * 8 + 3;   // 67 bits: the last byte's top three
  in.skip_bytes = 5;
  in.emulation = true;
  in.last_header = true;
  CHECK(mfc_insert_dwords(in) == 5);
  Buffer b;
  IntelMemCommandWriter w = b.writer();
  CHECK(mfc_insert_object(w, mfc::kAvcInsertObjectHeader, in) == MemStatus::Ok && w.count() == 5);
  CHECK(b.words[0] == 0x71480003u);
  CHECK(b.words[1] == (3u << 8 | 5u << 4 | 1u << 3 | 1u << 2));
  CHECK(b.words[2] == 0x01000000u && b.words[3] == 0x1EC04267u && b.words[4] == 0xABu);
  // A whole number of dwords: 32 valid bits in the last; the MPEG-2 form.
  in.bits = 64;
  in.emulation = false;
  in.last_header = false;
  in.end_of_slice = true;
  in.skip_bytes = 0;
  CHECK(mfc_insert_object(w, mfc::kMfxInsertObjectHeader, in) == MemStatus::Ok && w.count() == 9);
  CHECK(b.words[5] == 0x70480002u && b.words[6] == (32u << 8 | 1u << 1) && b.words[7] == 0x01000000u && b.words[8] == 0x1EC04267u);
  // Rejections.
  MfcInsert bad = in;
  bad.bits = 0;
  CHECK(mfc_insert_dwords(bad) == 0 && mfc_insert_object(w, mfc::kAvcInsertObjectHeader, bad) == MemStatus::BadArgument);
  bad.bits = 73;
  CHECK(mfc_insert_object(w, mfc::kAvcInsertObjectHeader, bad) == MemStatus::BadArgument);
  bad.bits = 8;
  bad.skip_bytes = 16;
  CHECK(mfc_insert_object(w, mfc::kAvcInsertObjectHeader, bad) == MemStatus::BadArgument);
  bad.skip_bytes = 0;
  CHECK(mfc_insert_object(w, 0x71490000u, bad) == MemStatus::BadArgument && w.count() == 9);
  // The tails of step 4.
  b.reset();
  w = b.writer();
  CHECK(avc_slice_tail(w, true) == MemStatus::Ok && w.count() == 4);
  CHECK(b.words[0] == 0x71480002u && b.words[1] == (8u << 8 | 1u << 2 | 1u << 1) && b.words[2] == 0 && b.words[3] == 0);
  CHECK(avc_slice_tail(w, false) == MemStatus::Ok && w.count() == 7);
  CHECK(b.words[4] == 0x71480001u && b.words[5] == (8u << 8 | 1u << 2 | 1u << 1) && b.words[6] == 0);
  b.reset();
  w = b.writer(3);
  CHECK(avc_slice_tail(w, true) == MemStatus::NoSpace && b.untouched());
}

// ---------------------------------------------------------------------------------------------------------- a whole job

struct JobData {
  std::vector<AvcPakMacroblock> mbs;
  std::vector<AvcEncodeSlice> slices;
  std::vector<uint8_t> header;
  MfcInsert inserts[3];
  AvcEncodeJob job;
};

// A W x H picture in `nslices` slices of rows; P slices (inter every third macroblock) unless intra.
void make_job(JobData& d, MfxForm form, uint32_t W, uint32_t H, uint32_t nslices, bool intra, bool b_slices = false) {
  d.mbs.clear();
  d.slices.clear();
  d.header.assign(16, 0x5A);
  d.inserts[0].bytes = ConstByteView(d.header.data(), 16);
  d.inserts[0].bits = 100;   // 4 dwords
  d.inserts[0].skip_bytes = 5;
  d.inserts[0].emulation = true;
  d.inserts[1] = d.inserts[0];
  d.inserts[1].bits = 40;    // 2 dwords
  d.inserts[1].last_header = true;
  for (uint32_t i = 0; i < W * H; ++i) {
    const bool is_intra = intra || i % 3 == 0;
    d.mbs.push_back(is_intra ? intra_mb(i % W, i / W) : inter_mb(i % W, i / W, i));
  }
  const uint32_t rows_per = (H + nslices - 1) / nslices;
  for (uint32_t first_row = 0, s = 0; first_row < H; first_row += rows_per, ++s) {
    AvcEncodeSlice sl;
    sl.type = intra ? 2u : b_slices ? 1u : 0u;
    sl.first_mb = first_row * W;
    sl.mb_count = (first_row + rows_per > H ? H - first_row : rows_per) * W;
    sl.num_ref_idx_l0 = intra ? 0 : 1;
    sl.num_ref_idx_l1 = b_slices ? 1 : 0;
    sl.qp = 26 + s;
    sl.headers = ArrayView<const MfcInsert>(s == 0 ? &d.inserts[0] : &d.inserts[1], s == 0 ? 2u : 1u);
    d.slices.push_back(sl);
  }
  for (AvcEncodeSlice& sl : d.slices) sl.macroblocks = ArrayView<const AvcPakMacroblock>(d.mbs.data() + sl.first_mb, sl.mb_count);
  AvcEncodeJob& j = d.job;
  j = AvcEncodeJob();
  j.form = form;
  j.picture.width_mbs = W;
  j.picture.height_mbs = H;
  j.source = nv12(0x1000000, W * 16 - 6, H * 16 - 8);
  j.buffers.source = j.source.address;
  j.buffers.reconstructed = 0x2000000;
  j.buffers.stream_out = 0x3000000;
  j.buffers.intra_row = 0x3100000;
  j.buffers.deblocking_row = 0x3200000;
  j.buffers.mb_status = 0x3300000;
  if (!intra) j.buffers.reference[0] = j.buffers.reference[1] = 0x4000000;
  j.bsd_mpc_row = 0x3400000;
  j.mv_object = intra ? 0 : 0x5000000;
  j.pak_start = 0x6000000;
  j.pak_end = 0x6400000;
  j.direct.slots[0].used = !intra;
  j.direct.slots[0].direct_mv_top = 0x7000000;
  j.direct.current_top = 0x7100000;
  for (auto& list : j.ref_list)
    for (uint8_t& e : list) e = mfx::kRefIdxUnused;
  j.ref_list[0][0] = 0x20;   // a frame in slot 0
  j.ref_list[1][0] = 0x20;
  j.slice_batch = 0x8000000;
  j.slices = ArrayView<const AvcEncodeSlice>(d.slices.data(), d.slices.size());
}

uint32_t length_of(uint32_t dw0) {
  if ((dw0 >> 29) == 3) return (dw0 & 0xFFFu) + 2u;
  if ((dw0 & 0xFFC00000u) == 0x13000000u) return (dw0 & 0x3Fu) + 2u;
  if ((dw0 & 0xFF800000u) == 0x18800000u) return 2;
  return 1;
}
std::vector<uint32_t> walk(const uint32_t* words, uint64_t count, bool* ok) {
  std::vector<uint32_t> headers;
  uint64_t i = 0;
  while (i < count) {
    headers.push_back(words[i] & 0xFFFF0000u);
    i += length_of(words[i]);
  }
  *ok = i == count;
  return headers;
}

void test_job() {
  for (MfxForm form : kForms) {
    for (int kind = 0; kind < 3; ++kind) {
      JobData d;
      make_job(d, form, 6, 5, kind == 0 ? 1 : 2, kind == 0, kind == 2);
      CHECK(avc_encode_job_ok(d.job));
      Buffer pic, sl;
      IntelMemCommandWriter pw = pic.writer(), sw = sl.writer();
      CHECK(build_avc_encode(pw, sw, d.job) == MemStatus::Ok);
      CHECK(pw.count() == avc_encode_picture_dwords(d.job) && sw.count() == avc_encode_slice_dwords(d.job));
      bool ok = false;
      const std::vector<uint32_t> h = walk(pic.words.data(), pw.count(), &ok);
      CHECK(ok);
      std::vector<uint32_t> want = {0x13000000u, 0x70000000u, 0x70010000u, 0x70020000u, 0x70030000u, 0x70040000u, 0x71000000u,
                                    0x70070000u, 0x70070000u, 0x70080000u, 0x70080000u, 0x71020000u};
      if (kind != 0) want.push_back(0x71040000u);
      if (kind == 2) want.push_back(0x71040000u);
      want.push_back(0x18800000u);
      CHECK(h == want);
      // The flush invalidates the video caches; the jump is a PPGTT user batch (Haswell: bit 13 too) to the slice batch.
      CHECK(pic.words[0] == (0x13000002u | 1u << 7));
      const uint32_t bbs = pic.words[pw.count() - 2];
      CHECK(bbs == (0x18800000u | 1u << 8 | (mfx_gen75(form) ? 1u << 13 : 0u)) && pic.words[pw.count() - 1] == 0x8000000u);
      // The slice batch: per slice SLICE_STATE, the inserts, the PAK objects, the tail; then MI_NOOP and MI_BATCH_BUFFER_END.
      const std::vector<uint32_t> s = walk(sl.words.data(), sw.count(), &ok);
      CHECK(ok);
      std::vector<uint32_t> ws;
      for (size_t k = 0; k < d.slices.size(); ++k) {
        ws.push_back(0x71030000u);
        for (size_t i = 0; i < d.slices[k].headers.size(); ++i) ws.push_back(0x71480000u);
        for (uint32_t i = 0; i < d.slices[k].mb_count; ++i) ws.push_back(0x71490000u);
        ws.push_back(0x71480000u);
      }
      ws.push_back(0);
      ws.push_back(0x05000000u);
      CHECK(s == ws);
      // The last PAK object of each slice has DW6 bit 26, the others not; the last slice's state has the last-slice bit and the next
      // row H; the tails of step 4.
      uint64_t i = 0;
      for (size_t k = 0; k < d.slices.size(); ++k) {
        const bool last = k + 1 == d.slices.size();
        const uint32_t* st = &sl.words[i];
        CHECK(((st[6] >> 19) & 1u) == (last ? 1u : 0u) && (st[6] & (1u << 30)) != 0 && ((st[6] >> 24) & 0xFu) == 4u);
        CHECK(((st[6] >> 13) & 1u) == 1u && ((st[6] >> 15) & 7u) == 7u);
        CHECK(((st[6] >> 4) & 0xFu) == k && ((st[3] >> 16) & 0x3Fu) == 26u + k && st[7] == 0);
        if (last) CHECK(((st[5] >> 16) & 0xFFu) == 5u && (st[5] & 0xFFu) == 0);
        i += 11;
        for (size_t n = 0; n < d.slices[k].headers.size(); ++n) i += length_of(sl.words[i]);
        for (uint32_t m = 0; m < d.slices[k].mb_count; ++m) {
          const uint32_t* o = &sl.words[i];
          CHECK(((o[6] >> 26) & 1u) == (m + 1 == d.slices[k].mb_count ? 1u : 0u));
          i += length_of(o[0]);
        }
        CHECK(sl.words[i] == (last ? 0x71480002u : 0x71480001u));
        i += length_of(sl.words[i]);
      }
      // Every smaller room of either writer: NoSpace, nothing written.
      for (uint64_t room = 0; room < pw.count(); room += 7) {
        Buffer p2, s2;
        IntelMemCommandWriter a = p2.writer(room), c = s2.writer();
        CHECK(build_avc_encode(a, c, d.job) == MemStatus::NoSpace && p2.untouched() && s2.untouched());
      }
      for (uint64_t room = 0; room < sw.count(); room += 11) {
        Buffer p2, s2;
        IntelMemCommandWriter a = p2.writer(), c = s2.writer(room);
        CHECK(build_avc_encode(a, c, d.job) == MemStatus::NoSpace && p2.untouched() && s2.untouched());
      }
    }
  }
  // Rejections, each with nothing written.
  const auto bad = [](auto mutate) {
    JobData d;
    make_job(d, MfxForm::Gen7, 6, 5, 2, false);
    mutate(d);
    Buffer p, s;
    IntelMemCommandWriter a = p.writer(), c = s.writer();
    CHECK(!avc_encode_job_ok(d.job) && build_avc_encode(a, c, d.job) == MemStatus::BadArgument && p.untouched() && s.untouched());
    CHECK(avc_encode_picture_dwords(d.job) == 0 && avc_encode_slice_dwords(d.job) == 0);
  };
  bad([](JobData& d) { d.job.mv_object = 0; });                       // inter macroblocks without vectors
  bad([](JobData& d) { d.job.buffers.source = 0x1001000; });          // not the source surface
  bad([](JobData& d) { d.job.source.width = 200; });                  // not the picture's width
  bad([](JobData& d) { d.job.pak_end = d.job.pak_start; });
  bad([](JobData& d) { d.job.slice_batch = 2; });
  bad([](JobData& d) { d.slices[1].first_mb += 6; });                 // a gap
  bad([](JobData& d) { d.slices[1].mb_count -= 1; });                 // short of the picture
  bad([](JobData& d) { d.slices[0].num_ref_idx_l0 = 0; });            // a P slice without references
  bad([](JobData& d) { d.slices[0].num_ref_idx_l1 = 1; });            // a list the P slice does not read
  bad([](JobData& d) { d.slices[0].type = 2; });                      // inter macroblocks in an I slice
  bad([](JobData& d) { d.slices[0].headers = ArrayView<const MfcInsert>(); });
  bad([](JobData& d) { d.mbs[4].x = 5; });                            // out of raster order
  bad([](JobData& d) { d.mbs[7].qp = 60; });
  bad([](JobData& d) { d.slices[1].slice_alpha_c0_offset_div2 = 7; });
  bad([](JobData& d) { d.job.direct.slots[3].used = true; });         // a slot without its buffer
  bad([](JobData& d) { d.job.buffers.reconstructed = 0x2000040; });   // a surface is 4 KiB aligned
  bad([](JobData& d) { d.job.slices = ArrayView<const AvcEncodeSlice>(); });

  // Randomly broken jobs: never a crash; either the predicted sizes or nothing at all.
  srand(7);
  for (int iter = 0; iter < 3000; ++iter) {
    JobData d;
    make_job(d, kForms[iter % 3], 1 + rand() % 8, 1 + rand() % 6, 1 + rand() % 3, rand() % 2 == 0);
    switch (rand() % 8) {
      case 0: d.mbs[rand() % d.mbs.size()].qp = rand() % 64; break;
      case 1: d.slices[rand() % d.slices.size()].mb_count += rand() % 3 - 1; break;
      case 2: d.job.picture.width_mbs += rand() % 3 - 1; break;
      case 3: d.job.mv_object = rand() % 2 ? 0 : 0x5000000; break;
      case 4: d.slices[rand() % d.slices.size()].type = rand() % 4; break;
      case 5: d.mbs[rand() % d.mbs.size()].mv_count = rand() % 1100; break;
      case 6: d.job.picture.chroma_qp_index_offset = rand() % 30 - 15; break;
      default: break;
    }
    Buffer p(4096), s(4096);
    IntelMemCommandWriter a = p.writer(), c = s.writer();
    const uint64_t pd = avc_encode_picture_dwords(d.job), sd = avc_encode_slice_dwords(d.job);
    const MemStatus st = build_avc_encode(a, c, d.job);
    if (st == MemStatus::Ok) CHECK(a.count() == pd && c.count() == sd && pd != 0);
    else CHECK(p.untouched() && s.untouched() && pd == 0);
  }
}

void test_slice_state() {
  AvcEncodePicture p;
  p.width_mbs = 10;
  p.height_mbs = 8;
  std::vector<AvcPakMacroblock> mbs;
  for (uint32_t i = 30; i < 80; ++i) mbs.push_back(intra_mb(i % 10, i / 10));
  MfcInsert h;
  const uint8_t bytes[4] = {0, 0, 0, 1};
  h.bytes = ConstByteView(bytes, 4);
  h.bits = 32;
  AvcEncodeSlice s;
  s.type = 1;
  s.first_mb = 30;
  s.mb_count = 50;
  s.num_ref_idx_l0 = 3;
  s.num_ref_idx_l1 = 2;
  s.qp = 33;
  s.cabac_init_idc = 2;
  s.disable_deblocking_filter_idc = 2;
  s.slice_alpha_c0_offset_div2 = -2;
  s.slice_beta_offset_div2 = 3;
  s.direct_spatial_mv_pred = true;
  s.headers = ArrayView<const MfcInsert>(&h, 1);
  s.macroblocks = ArrayView<const AvcPakMacroblock>(mbs.data(), mbs.size());
  Buffer b;
  IntelMemCommandWriter w = b.writer();
  CHECK(avc_encode_slice_state(w, p, s, 17, true) == MemStatus::Ok && w.count() == 11);
  CHECK(b.words[0] == 0x71030009u && b.words[1] == 1u && b.words[2] == (2u << 24 | 3u << 16));
  CHECK(b.words[3] == (0xEu | 3u << 8 | 33u << 16 | 2u << 24 | 2u << 27 | 1u << 29));
  CHECK(b.words[4] == (30u | 0u << 16 | 3u << 24) && b.words[5] == (8u << 16));
  CHECK(b.words[6] == (1u << 4 | 1u << 13 | 1u << 15 | 1u << 16 | 1u << 17 | 1u << 19 | 4u << 24 | 1u << 30));
  for (uint32_t d = 7; d < 11; ++d) CHECK(b.words[d] == 0);
  // Not the last slice: the next position is the following macroblock; `last` must agree with the coverage.
  s.mb_count = 25;
  s.macroblocks = ArrayView<const AvcPakMacroblock>(mbs.data(), 25);
  CHECK(avc_encode_slice_state(w, p, s, 1, false) == MemStatus::Ok && b.words[16] == (5u | 5u << 16));
  CHECK(avc_encode_slice_state(w, p, s, 1, true) == MemStatus::BadArgument && w.count() == 22);
}

void test_slicegroup() {
  Mpeg2SliceGroup g;
  g.slice_id = 3;
  g.intra = true;
  g.header_insertion = g.tail_insertion = g.data_insertion = true;
  g.last = true;
  g.first_x = 0;
  g.first_y = 7;
  g.next_x = 0;
  g.next_y = 8;
  g.qp = 12;
  g.pak_bse_offset = 0x123;
  Buffer b;
  IntelMemCommandWriter w = b.writer();
  CHECK(mpeg2_slicegroup_state(w, g) == MemStatus::Ok && w.count() == 8);
  CHECK(b.words[0] == 0x73430006u && b.words[1] == (3u << 4 | 1u << 12 | 1u << 13 | 1u << 15 | 1u << 16 | 1u << 17 | 1u << 19));
  CHECK(b.words[2] == (7u << 8 | 8u << 24) && b.words[3] == 12u && b.words[4] == 0x123u && b.words[5] == 0);
  g.qp = 0;
  CHECK(mpeg2_slicegroup_state(w, g) == MemStatus::BadArgument);
  g.qp = 1;
  g.slice_id = 16;
  CHECK(mpeg2_slicegroup_state(w, g) == MemStatus::BadArgument);
  g.slice_id = 0;
  g.next_y = 256;
  CHECK(mpeg2_slicegroup_state(w, g) == MemStatus::BadArgument && w.count() == 8);
}

// ---------------------------------------------------------------------------------------------------------- coded size

void test_coded_size() {
  // A stream escaped as the engine escapes it never holds five zero bytes, so the first run of them is the marker.
  srand(11);
  for (int iter = 0; iter < 500; ++iter) {
    std::vector<uint8_t> raw(200 + rand() % 500);
    for (uint8_t& v : raw) v = rand() % 4 == 0 ? 0 : uint8_t(rand());
    raw[raw.size() - 1] = 0x80;   // rbsp_stop_one_bit
    std::vector<uint8_t> coded(raw.size() * 2 + 16);
    uint32_t n = 0;
    CHECK(avc_escape(ConstByteView(raw.data(), raw.size()), 0, ByteView(coded.data(), coded.size()), &n));
    const uint32_t size = n;
    for (int k = 0; k < 5; ++k) coded[n++] = 0;
    uint32_t found = 0;
    CHECK(mfc_coded_size(MfxCodec::Avc, ConstByteView(coded.data(), n + 3), &found) == MfcCodedStatus::Ok && found == size);
    // Without the marker: overflowed.
    CHECK(mfc_coded_size(MfxCodec::Avc, ConstByteView(coded.data(), size + 4), &found) == MfcCodedStatus::Overflow);
  }
  const uint8_t mpeg2[] = {0, 0, 1, 0xB3, 0x14, 0, 0, 1, 0, 0x55, 0, 0, 0, 0, 0xB0, 0, 0, 0};
  uint32_t found = 0;
  CHECK(mfc_coded_size(MfxCodec::Mpeg2, ConstByteView(mpeg2, sizeof mpeg2), &found) == MfcCodedStatus::Ok && found == 10);
  CHECK(mfc_coded_size(MfxCodec::Mpeg2, ConstByteView(mpeg2, 14), &found) == MfcCodedStatus::Overflow);
  CHECK(mfc_coded_size(MfxCodec::Avc, ConstByteView(mpeg2, 4), &found) == MfcCodedStatus::Overflow);
  CHECK(mfc_coded_size(MfxCodec::Jpeg, ConstByteView(mpeg2, 18), &found) == MfcCodedStatus::BadArgument);
}

// ---------------------------------------------------------------------------------------------------------- headers

void test_bit_writer() {
  uint8_t buf[8] = {};
  AvcBitWriter w(ByteView(buf, 8));
  w.ue(0);    // 1
  w.ue(1);    // 010
  w.ue(4);    // 00101
  w.se(-2);   // ue(4): 00101
  w.se(3);    // ue(5): 00110
  w.trailing();
  CHECK(w.ok() && w.bit_count() == 24);
  // 1 010 00101 00101 00110 1 000 = 1010 0010 1001 0100 1101 0000
  CHECK(buf[0] == 0xA2 && buf[1] == 0x94 && buf[2] == 0xD0);
  AvcBitWriter big(ByteView(buf, 8));
  big.ue(0xFFFFFFFEu);   // 31 zeroes, then 32 bits
  CHECK(big.ok() && big.bit_count() == 63);
  big.bits(0, 2);
  CHECK(!big.ok());
  AvcBitWriter bad(ByteView(buf, 8));
  bad.ue(0xFFFFFFFFu);
  CHECK(!bad.ok());
  uint8_t esc[17];
  const uint8_t in[] = {0, 0, 0, 1, 0x65, 0, 0, 1, 0, 0, 0, 0, 0, 4};
  uint32_t n = 0;
  CHECK(avc_escape(ConstByteView(in, sizeof in), 5, ByteView(esc, 17), &n) && n == 17);
  const uint8_t want[] = {0, 0, 0, 1, 0x65, 0, 0, 3, 1, 0, 0, 3, 0, 0, 3, 0, 4};
  CHECK(memcmp(esc, want, 17) == 0);
  CHECK(!avc_escape(ConstByteView(in, sizeof in), 5, ByteView(esc, 16), &n));
  // Nothing is escaped inside the first `skip` bytes (the start code itself is 00 00 00 01).
  CHECK(avc_escape(ConstByteView(in, 5), 5, ByteView(esc, 5), &n) && n == 5);
}

struct Stream {
  std::vector<uint8_t> raw;
  void add(const uint8_t* bytes, const AvcPackedHeader& h, bool slice) {
    std::vector<uint8_t> nal(bytes, bytes + h.bytes);
    if (slice) {
      // The slice data: the rbsp stop bit right after the header (the parser reads only the header).
      const uint64_t bit = h.bits;
      nal.resize((bit + 8) / 8, 0);
      nal[bit / 8] = uint8_t((nal[bit / 8] & ~(0xFFu >> (bit % 8))) | (0x80u >> (bit % 8)));
    }
    std::vector<uint8_t> esc(nal.size() * 2 + 8);
    uint32_t n = 0;
    CHECK(avc_escape(ConstByteView(nal.data(), nal.size()), kAvcNalPrefixBytes, ByteView(esc.data(), esc.size()), &n));
    raw.insert(raw.end(), esc.begin(), esc.begin() + n);
  }
};

void test_headers() {
  TestAllocator allocator;
  struct Case {
    uint32_t w, h, profile;
    bool cabac, t8x8, deblock_present;
    AvcEncodeSliceType type;
    bool idr, reference;
    uint32_t l0, l1;
  };
  const Case cases[] = {
      {176, 144, 66, false, false, true, AvcEncodeSliceType::I, true, true, 1, 1},
      {1920, 1080, 100, true, true, true, AvcEncodeSliceType::P, false, true, 3, 1},
      {642, 362, 77, true, false, false, AvcEncodeSliceType::B, false, false, 2, 2},
      {4096, 2304, 100, false, true, true, AvcEncodeSliceType::P, false, true, 1, 1},   // the CPU parser's largest picture
      {16, 16, 77, false, false, true, AvcEncodeSliceType::B, false, true, 1, 3},
  };
  int index = 0;
  for (const Case& c : cases) {
    AvcEncodeSequence s;
    s.width = c.w;
    s.height = c.h;
    s.profile_idc = c.profile;
    s.cabac = c.cabac;
    s.transform_8x8 = c.t8x8;
    s.deblocking_filter_control_present = c.deblock_present;
    s.log2_max_frame_num = 5 + index;
    s.log2_max_poc_lsb = 6 + index;
    s.max_num_ref_frames = 4;
    s.num_ref_idx_default_l0 = 1;
    s.num_ref_idx_default_l1 = 2;
    s.pic_init_qp = 30;
    s.chroma_qp_index_offset = -2;
    s.constrained_intra_pred = index == 2;
    s.sps_id = index;
    s.pps_id = 10 + index;
    AvcEncodeSliceHeader h;
    h.idr = c.idr;
    h.reference = c.reference;
    h.type = c.type;
    h.first_mb = index == 1 ? 120 : 0;
    h.frame_num = c.idr ? 0 : 3;
    h.idr_pic_id = 7;
    h.poc_lsb = 6;
    h.num_ref_idx_l0 = c.l0;
    h.num_ref_idx_l1 = c.l1;
    h.cabac_init_idc = index == 1 ? 2 : 0;
    h.slice_qp = 24 + index;
    h.direct_spatial_mv_pred = index != 4;
    if (c.deblock_present) {
      h.disable_deblocking_filter_idc = index == 3 ? 1 : 0;
      h.slice_alpha_c0_offset_div2 = -3;
      h.slice_beta_offset_div2 = 2;
    }
    uint8_t sps[kAvcPackedHeaderMaxBytes], pps[kAvcPackedHeaderMaxBytes], sh[kAvcPackedHeaderMaxBytes];
    AvcPackedHeader hs, hp, hh;
    CHECK(avc_write_sps(s, ByteView(sps, sizeof sps), &hs) && hs.bits == hs.bytes * 8u);
    CHECK(avc_write_pps(s, ByteView(pps, sizeof pps), &hp) && hp.bits == hp.bytes * 8u);
    CHECK(avc_write_slice_header(s, h, ByteView(sh, sizeof sh), &hh));
    CHECK(sps[0] == 0 && sps[1] == 0 && sps[2] == 0 && sps[3] == 1 && sps[4] == 0x67 && pps[4] == 0x68);
    CHECK(sh[4] == (c.idr ? 0x65 : c.reference ? 0x61 : 0x01));
    // Every truncation is refused, with the header untouched.
    for (uint32_t n = 0; n < hh.bytes; ++n) {
      AvcPackedHeader t{99, 99};
      CHECK(!avc_write_slice_header(s, h, ByteView(sh, n), &t) && t.bytes == 99);
    }
    for (uint32_t n = 0; n < hs.bytes; ++n) {
      AvcPackedHeader t{99, 99};
      CHECK(!avc_write_sps(s, ByteView(sps, n), &t) && t.bytes == 99);
    }
    CHECK(avc_write_sps(s, ByteView(sps, sizeof sps), &hs) && avc_write_slice_header(s, h, ByteView(sh, sizeof sh), &hh));

    Stream st;
    st.add(sps, hs, false);
    st.add(pps, hp, false);
    st.add(sh, hh, true);
    H264StreamParser parser(allocator);
    List<H264Slice> slices(allocator);
    CHECK(parser.parse(ConstByteView(st.raw.data(), st.raw.size()), &slices));
    CHECK(slices.count() == 1);
    if (slices.count() == 1) {
      const H264Slice& out = slices[0];
      const h264::SliceHeader& ph = out.header;
      const h264::Sps* ps = parser.sps_for(ph);
      const h264::Pps* pp = parser.pps_for(ph);
      CHECK(ps != nullptr && pp != nullptr);
      if (ps != nullptr && pp != nullptr) {
        CHECK(ps->profile_idc == int(c.profile) && ps->level_idc == 40 && ps->id == index && ps->chroma_format_idc == 1);
        CHECK(ps->log2_max_frame_num == int(s.log2_max_frame_num) && ps->poc_type == 0 && ps->log2_max_poc_lsb == int(s.log2_max_poc_lsb));
        CHECK(ps->max_num_ref_frames == 4 && ps->frame_mbs_only && ps->direct_8x8_inference);
        CHECK(ps->mb_w == int(s.width_mbs()) && ps->mb_h == int(s.height_mbs()));
        CHECK(ps->crop_l == 0 && ps->crop_t == 0 && ps->crop_r == int(s.width_mbs() * 16 - c.w) &&
              ps->crop_b == int(s.height_mbs() * 16 - c.h));
        CHECK(pp->id == 10 + index && pp->sps_id == index && pp->cabac == c.cabac && pp->num_slice_groups == 1);
        CHECK(pp->num_ref_idx_default[0] == 1 && pp->num_ref_idx_default[1] == 2 && pp->pic_init_qp == 30);
        CHECK(pp->chroma_qp_offset[0] == -2 && pp->chroma_qp_offset[1] == -2 && pp->transform_8x8 == c.t8x8);
        CHECK(pp->deblocking_control == c.deblock_present && pp->constrained_intra_pred == s.constrained_intra_pred);
        CHECK(!pp->weighted_pred && pp->weighted_bipred_idc == 0);
      }
      CHECK(ph.nal_unit_type == (c.idr ? 5 : 1) && (ph.nal_ref_idc != 0) == c.reference);
      CHECK(ph.first_mb == int(h.first_mb) && ph.type == int(c.type) && ph.pps_id == 10 + index);
      CHECK(ph.frame_num == int(h.frame_num) && ph.poc_lsb == 6 && ph.slice_qp == h.slice_qp);
      if (c.idr) CHECK(ph.idr_pic_id == 7 && !ph.no_output_of_prior_pics && !ph.long_term_reference);
      if (!c.idr && c.reference) CHECK(!ph.adaptive_marking);
      if (c.type != AvcEncodeSliceType::I) CHECK(ph.num_ref_idx[0] == int(c.l0) && ph.num_mod[0] == 0);
      if (c.type == AvcEncodeSliceType::B) CHECK(ph.num_ref_idx[1] == int(c.l1) && ph.direct_spatial_mv_pred == h.direct_spatial_mv_pred);
      if (c.cabac && c.type != AvcEncodeSliceType::I) CHECK(ph.cabac_init_idc == int(h.cabac_init_idc));
      CHECK(ph.disable_deblocking == int(h.disable_deblocking_filter_idc));
      if (c.deblock_present && h.disable_deblocking_filter_idc != 1) CHECK(ph.alpha_off == -6 && ph.beta_off == 4);
      // The slice data starts where the packed header's bits end (the start code is not counted by the parser).
      CHECK(out.header_bits == hh.bits - 32u);
    }
    ++index;
  }
  // The engine's largest picture (beyond what the CPU parser reads) and the largest slice header fit the bound.
  AvcEncodeSequence s;
  s.width = 4096;
  s.height = 4096;
  s.profile_idc = 100;
  s.cabac = true;
  s.log2_max_frame_num = 16;
  s.log2_max_poc_lsb = 16;
  s.num_ref_idx_default_l0 = 1;
  s.num_ref_idx_default_l1 = 1;
  uint8_t out[kAvcPackedHeaderMaxBytes];
  AvcPackedHeader h;
  CHECK(avc_write_sps(s, ByteView(out, sizeof out), &h) && avc_write_pps(s, ByteView(out, sizeof out), &h));
  {
    AvcEncodeSliceHeader big;
    big.type = AvcEncodeSliceType::B;
    big.reference = true;
    big.first_mb = 65535;
    big.frame_num = 65535;
    big.poc_lsb = 65535;
    big.num_ref_idx_l0 = big.num_ref_idx_l1 = 32;
    big.cabac_init_idc = 2;
    big.slice_qp = 0;
    big.disable_deblocking_filter_idc = 2;
    big.slice_alpha_c0_offset_div2 = -6;
    big.slice_beta_offset_div2 = -6;
    s.pic_init_qp = 51;
    CHECK(avc_write_slice_header(s, big, ByteView(out, sizeof out), &h) && h.bytes < 64);
  }
  // Refusals.
  s = AvcEncodeSequence();
  s.width = 320;
  s.height = 240;
  const auto refused = [&](AvcEncodeSequence t) { CHECK(!avc_write_sps(t, ByteView(out, sizeof out), &h) && !avc_write_pps(t, ByteView(out, sizeof out), &h)); };
  AvcEncodeSequence t = s;
  t.width = 321;
  refused(t);
  t = s;
  t.height = 4098;
  refused(t);
  t = s;
  t.profile_idc = 66;
  t.cabac = true;
  refused(t);
  t = s;
  t.transform_8x8 = true;   // Main
  refused(t);
  t = s;
  t.log2_max_frame_num = 17;
  refused(t);
  t = s;
  t.pic_init_qp = 52;
  refused(t);
  t = s;
  t.num_ref_idx_default_l0 = 0;
  refused(t);
  AvcEncodeSliceHeader sh;
  sh.idr = true;
  sh.frame_num = 1;
  CHECK(!avc_write_slice_header(s, sh, ByteView(out, sizeof out), &h));
  sh.frame_num = 0;
  sh.type = AvcEncodeSliceType::P;
  CHECK(!avc_write_slice_header(s, sh, ByteView(out, sizeof out), &h));
  sh.idr = false;
  sh.poc_lsb = 16;
  CHECK(!avc_write_slice_header(s, sh, ByteView(out, sizeof out), &h));
  sh.poc_lsb = 0;
  sh.first_mb = 300;
  CHECK(!avc_write_slice_header(s, sh, ByteView(out, sizeof out), &h));
  sh.first_mb = 0;
  sh.slice_beta_offset_div2 = 7;
  CHECK(!avc_write_slice_header(s, sh, ByteView(out, sizeof out), &h));
  sh.slice_beta_offset_div2 = 0;
  s.deblocking_filter_control_present = false;
  sh.disable_deblocking_filter_idc = 1;
  CHECK(!avc_write_slice_header(s, sh, ByteView(out, sizeof out), &h));
  s.profile_idc = 66;
  sh.disable_deblocking_filter_idc = 0;
  sh.type = AvcEncodeSliceType::B;
  CHECK(!avc_write_slice_header(s, sh, ByteView(out, sizeof out), &h));
  sh.type = AvcEncodeSliceType::P;
  CHECK(avc_write_slice_header(s, sh, ByteView(out, sizeof out), &h));
}

}  // namespace

int main() {
  test_common();
  test_img_state();
  test_pak_object();
  test_inserts();
  test_slice_state();
  test_job();
  test_slicegroup();
  test_coded_size();
  test_bit_writer();
  test_headers();
  if (g_failed != 0) {
    printf("IntelGen7MfcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7MfcTest: all passed\n");
  return 0;
}
