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

// VC-1, JPEG and VP8 decode on the MFX engine (docs/Hardware/Intel/Gen8Broadwell.md 13.3, fields from Gen8Broadwell.VideoCommands.md),
// dword by dword: every field of MFD_VC1_LONG_PIC_STATE, MFX_VC1_PRED_PIPE_STATE, MFX_VC1_DIRECTMODE_STATE, MFD_VC1_BSD_OBJECT, the
// bitplane packing and the emulation-byte count (with truncated and bit-flipped input), MFX_JPEG_PIC_STATE, MFX_JPEG_HUFF_TABLE_STATE,
// MFD_JPEG_BSD_OBJECT, MFX_VP8_PIC_STATE, MFD_VP8_BSD_OBJECT; whole pictures of each codec in their order; every refusal leaving the
// writer untouched.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxCodecs.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Batch {
  explicit Batch(uint32_t dwords = 4096) : space(dwords, 0xdeadbeefu), w(ArrayView<uint32_t>(space.data(), space.size())) {}
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  uint32_t operator[](uint64_t i) const { return space[i]; }
  uint64_t count() const { return w.count(); }
};

std::vector<uint32_t> headers(const Batch& b) {
  std::vector<uint32_t> out;
  for (uint64_t i = 0; i < b.count();) {
    out.push_back(b[i]);
    const bool mi = (b[i] >> 29) == 0;   // MI_FLUSH_DW: length in bits 5:0
    i += (b[i] & (mi ? 0x3fu : 0xfffu)) + 2;
  }
  return out;
}

constexpr uint32_t kFlush = 0x13000002u;

Gen8MfxSurface nv12(uint32_t width, uint32_t height) {
  Gen8MfxSurface s;
  s.width = width;
  s.height = height;
  s.pitch = (width + 127) & ~127u;
  s.cb_row_offset = (height + 31) & ~31u;
  return s;
}

// ---------------------------------------------------------------- VC-1

Gen8Vc1Picture vc1_picture() {
  Gen8Vc1Picture p;
  p.width_mbs = 45;
  p.height_mbs = 36;
  p.dmv_surface_valid = true;
  p.implicit_quantizer = true;
  p.interpolation_rounder = true;
  p.syncmarker = true;
  p.mv_mode = 9;
  p.range_reduction_scale = true;
  p.range_reduction = true;
  p.loop_filter = true;
  p.overlap_smoothing = true;
  p.second_field = true;
  p.advanced_profile = true;
  p.condover = 3;
  p.picture_type = 5;
  p.frame_coding_mode = 2;
  p.altpquant = 17;
  p.pquant = 31;
  p.bscale_factor = 0xa5;
  p.unified_mv_mode = 2;
  p.four_mv_switch = true;
  p.fast_uvmc = true;
  p.ref_field_polarity = true;
  p.two_references = true;
  p.backward_ref_distance = 9;
  p.forward_ref_distance = 6;
  p.extended_dmv_range = 3;
  p.extended_mv_range = 1;
  p.altpquant_edge_mask = 0xc;
  p.altpquant_config = 2;
  p.half_qp = true;
  p.pquant_uniform = true;
  p.bitplane_present = true;
  p.raw_coded = 0x55;
  p.mv_table = 6;
  p.four_mv_bp_table = 3;
  p.two_mv_bp_table = 2;
  p.transform_type = 1;
  p.transform_type_mb = true;
  p.mb_mode_table = 7;
  p.transform_ac_y = 2;
  p.transform_ac_uv = 1;
  p.transform_dc_table = true;
  p.cbp_table = 5;
  return p;
}

void test_vc1_commands() {
  Batch b;
  const Gen8Vc1Picture p = vc1_picture();
  CHECK(gen8_vc1_bitplane_pitch(45) == 23 && gen8_vc1_bitplane_pitch(44) == 22 && gen8_vc1_bitplane_pitch(1) == 1);
  CHECK(gen8_mfd_vc1_long_pic_state(b.w, p) == MemStatus::Ok && b.count() == 6);
  CHECK(b[0] == 0x72210004u && b[1] == ((35u << 16) | 44u));
  CHECK(b[2] == ((22u << 24) | (1u << 15) | (1u << 14) | (1u << 13) | (1u << 12) | (9u << 8) | (1u << 7) | (1u << 6) | (1u << 5) | (1u << 4) |
                 (1u << 3) | 1u));
  CHECK(b[3] == ((3u << 29) | (5u << 26) | (2u << 24) | (17u << 16) | (31u << 8) | 0xa5u));
  CHECK(b[4] == ((2u << 28) | (1u << 27) | (1u << 26) | (1u << 25) | (1u << 24) | (9u << 20) | (6u << 16) | (3u << 10) | (1u << 8) | (0xcu << 4) |
                 (2u << 2) | (1u << 1) | 1u));
  CHECK(b[5] == ((1u << 31) | (0x55u << 24) | (6u << 20) | (3u << 18) | (2u << 16) | (1u << 12) | (1u << 11) | (7u << 8) | (2u << 6) | (1u << 4) |
                 (1u << 3) | 5u));
  for (auto mutate : {+[](Gen8Vc1Picture& x) { x.mv_mode = 2; }, +[](Gen8Vc1Picture& x) { x.width_mbs = 0; },
                      +[](Gen8Vc1Picture& x) { x.height_mbs = 257; }, +[](Gen8Vc1Picture& x) { x.picture_type = 8; },
                      +[](Gen8Vc1Picture& x) { x.pquant = 32; }, +[](Gen8Vc1Picture& x) { x.raw_coded = 0x80; },
                      +[](Gen8Vc1Picture& x) { x.cbp_table = 8; }, +[](Gen8Vc1Picture& x) { x.forward_ref_distance = 16; },
                      +[](Gen8Vc1Picture& x) { x.condover = 4; }, +[](Gen8Vc1Picture& x) { x.mb_mode_table = 8; }}) {
    Gen8Vc1Picture bad = p;
    mutate(bad);
    CHECK(gen8_mfd_vc1_long_pic_state(b.w, bad) == MemStatus::BadArgument && b.count() == 6);
  }

  Gen8Vc1PredPipe pred;
  pred.double_forward = 3;
  pred.double_backward = 2;
  pred.single_forward = 1;
  pred.single_backward = 3;
  pred.boundary_replication = 0xa;
  pred.single_fwd = {1, 2, 3, 4};
  pred.double_fwd = {5, 6, 7, 8};
  pred.single_bwd = {63, 62, 61, 60};
  pred.double_bwd = {9, 10, 11, 12};
  Batch pp;
  CHECK(gen8_mfx_vc1_pred_pipe_state(pp.w, pred) == MemStatus::Ok && pp.count() == 6);
  CHECK(pp[0] == 0x72010004u && pp[1] == ((3u << 14) | (2u << 12) | (1u << 10) | (3u << 8) | (0xau << 4)));
  CHECK(pp[2] == 0x04030201u && pp[3] == 0x08070605u && pp[4] == 0x3c3d3e3fu && pp[5] == 0x0c0b0a09u);
  Gen8Vc1PredPipe bad_pred = pred;
  bad_pred.double_bwd.shift2 = 64;
  CHECK(gen8_mfx_vc1_pred_pipe_state(pp.w, bad_pred) == MemStatus::BadArgument);
  bad_pred = pred;
  bad_pred.boundary_replication = 16;
  CHECK(gen8_mfx_vc1_pred_pipe_state(pp.w, bad_pred) == MemStatus::BadArgument && pp.count() == 6);

  Batch dm;
  CHECK(gen8_mfx_vc1_directmode_state(dm.w, Gen8MfxAddress{0x1'2345'6780ull, 0x11}, Gen8MfxAddress{0x40, 0x7f}) == MemStatus::Ok);
  CHECK(dm.count() == 7 && dm[0] == 0x72020005u && dm[1] == 0x23456780u && dm[2] == 1 && dm[3] == 0x11 && dm[4] == 0x40 && dm[5] == 0 &&
        dm[6] == 0x7f);
  CHECK(gen8_mfx_vc1_directmode_state(dm.w, Gen8MfxAddress{0x41, 0}, Gen8MfxAddress{}) == MemStatus::BadArgument);
  CHECK(gen8_mfx_vc1_directmode_state(dm.w, Gen8MfxAddress{}, Gen8MfxAddress{0, 0x80}) == MemStatus::BadArgument && dm.count() == 7);

  Gen8Vc1Slice s;
  s.offset = 0x300;
  s.size = 500;
  s.macroblock_bits = 43;   // byte 5, bit 3
  s.start_row = 4;
  Batch bs;
  CHECK(gen8_mfd_vc1_bsd_object(bs.w, s, 9) == MemStatus::Ok && bs.count() == 5);
  CHECK(bs[0] == 0x72280003u && bs[1] == 495 && bs[2] == 0x305 && bs[3] == ((4u << 16) | 9u) && bs[4] == 3);
  CHECK(gen8_mfd_vc1_bsd_object(bs.w, s, 4) == MemStatus::BadArgument);    // the next slice starts after this one
  CHECK(gen8_mfd_vc1_bsd_object(bs.w, s, 257) == MemStatus::BadArgument);
  for (auto mutate : {+[](Gen8Vc1Slice& x) { x.size = 0; }, +[](Gen8Vc1Slice& x) { x.size = 1u << 24; },
                      +[](Gen8Vc1Slice& x) { x.macroblock_bits = 4000; }, +[](Gen8Vc1Slice& x) { x.offset = 1u << 29; },
                      +[](Gen8Vc1Slice& x) { x.start_row = 256; }}) {
    Gen8Vc1Slice bad = s;
    mutate(bad);
    CHECK(gen8_mfd_vc1_bsd_object(bs.w, bad, 300) == MemStatus::BadArgument);
  }
  CHECK(bs.count() == 5);
}

void test_vc1_parsers() {
  uint32_t out = 0;
  // No emulation bytes: unchanged. Simple and main profile: unchanged whatever the bytes.
  const uint8_t plain[] = {0x12, 0x34, 0x56, 0x78, 0x9a};
  CHECK(gen8_vc1_macroblock_bit_offset(ConstByteView(plain, 5), 21, true, &out) && out == 21);
  const uint8_t epb[] = {0x00, 0x00, 0x03, 0x01, 0x55, 0x00, 0x00, 0x03, 0x00, 0x77, 0x88};
  CHECK(gen8_vc1_macroblock_bit_offset(ConstByteView(epb, sizeof(epb)), 30, false, &out) && out == 30);
  // Advanced profile: header of 30 bits = 4 payload bytes (00 00 01 55): one emulation byte inside, 38.
  CHECK(gen8_vc1_macroblock_bit_offset(ConstByteView(epb, sizeof(epb)), 30, true, &out) && out == 38);
  // 6 payload bytes (00 00 01 55 00 00): one inside; the second stands where the macroblocks start (whole bytes): 48 + 16.
  CHECK(gen8_vc1_macroblock_bit_offset(ConstByteView(epb, sizeof(epb)), 48, true, &out) && out == 64);
  // 7 payload bytes: both inside.
  CHECK(gen8_vc1_macroblock_bit_offset(ConstByteView(epb, sizeof(epb)), 51, true, &out) && out == 67);
  // 0x03 followed by a byte above 3 is data.
  const uint8_t not_epb[] = {0x00, 0x00, 0x03, 0x04, 0x00};
  CHECK(gen8_vc1_macroblock_bit_offset(ConstByteView(not_epb, 5), 32, true, &out) && out == 32);
  // An emulation byte at the very end of the data counts.
  const uint8_t tail[] = {0x11, 0x00, 0x00, 0x03};
  CHECK(gen8_vc1_macroblock_bit_offset(ConstByteView(tail, 4), 24, true, &out) && out == 32);
  // Truncation: a header longer than the data, and one that runs out after skipping emulation bytes.
  CHECK(!gen8_vc1_macroblock_bit_offset(ConstByteView(plain, 5), 41, true, &out));
  CHECK(!gen8_vc1_macroblock_bit_offset(ConstByteView(epb, sizeof(epb)), 85, true, &out));
  CHECK(!gen8_vc1_macroblock_bit_offset(ConstByteView(epb, 0), 1, true, &out));
  CHECK(gen8_vc1_macroblock_bit_offset(ConstByteView(epb, 0), 0, true, &out) && out == 0);
  CHECK(!gen8_vc1_macroblock_bit_offset(ConstByteView(epb, sizeof(epb)), 8, true, nullptr));
  // Every bit of every byte flipped and every truncation: never outside the data, the result never below the input.
  for (uint32_t byte = 0; byte < sizeof(epb); ++byte)
    for (uint32_t bit = 0; bit < 8; ++bit) {
      uint8_t flipped[sizeof(epb)];
      memcpy(flipped, epb, sizeof(epb));
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      for (uint32_t length = 0; length <= sizeof(epb); ++length)
        for (uint32_t bits = 0; bits <= length * 8; bits += 5)
          if (gen8_vc1_macroblock_bit_offset(ConstByteView(flipped, length), bits, true, &out)) CHECK(out >= bits && out <= length * 8 + 8);
    }

  // Bitplane: 3 x 2 macroblocks from VA-API's nibbles (high nibble first, raster over the picture).
  const uint8_t va[] = {0x12, 0x34, 0x56};   // MB values 1 2 3 / 4 5 6
  uint8_t dst[4];
  memset(dst, 0xee, sizeof(dst));
  CHECK(gen8_vc1_pack_bitplane(ConstByteView(va, 3), 3, 2, false, ByteView(dst, 4)));
  CHECK(dst[0] == 0x21 && dst[1] == 0x03 && dst[2] == 0x54 && dst[3] == 0x06);
  CHECK(gen8_vc1_pack_bitplane(ConstByteView(), 3, 2, true, ByteView(dst, 4)) && dst[0] == 0x22 && dst[1] == 0x02 && dst[2] == 0x22 &&
        dst[3] == 0x02);
  uint8_t even[2];
  const uint8_t va2[] = {0xab, 0xcd};   // 2 x 2: ab / cd
  CHECK(gen8_vc1_pack_bitplane(ConstByteView(va2, 2), 2, 2, false, ByteView(even, 2)) && even[0] == 0xba && even[1] == 0xdc);
  CHECK(!gen8_vc1_pack_bitplane(ConstByteView(va, 2), 3, 2, false, ByteView(dst, 4)));   // source short
  CHECK(!gen8_vc1_pack_bitplane(ConstByteView(va, 3), 3, 2, false, ByteView(dst, 3)));   // destination short
  CHECK(!gen8_vc1_pack_bitplane(ConstByteView(va, 3), 0, 2, false, ByteView(dst, 4)));
  CHECK(!gen8_vc1_pack_bitplane(ConstByteView(va, 3), 3, 257, true, ByteView(dst, 4)));
}

void test_vc1_picture() {
  Gen8Vc1Slice slices[2];
  slices[0].offset = 0x10;
  slices[0].size = 800;
  slices[0].macroblock_bits = 70;
  slices[0].start_row = 0;
  slices[1] = slices[0];
  slices[1].offset = 0x400;
  slices[1].start_row = 18;
  Gen8Vc1Decode d;
  d.picture = vc1_picture();
  d.output = nv12(720, 576);
  d.output_address = 0x100'0000;
  d.references[1] = 0x200'0000;
  d.bitstream.address = 0x4000;
  d.intra_row = 0x10000;
  d.deblocking_row = 0x11000;
  d.bsd_mpc_row = 0x16000;
  d.bitplane = 0x18000;
  d.direct_mv_write.address = 0x20000;
  d.direct_mv_read.address = 0x60000;
  d.slices = ArrayView<const Gen8Vc1Slice>(slices, 2);
  Batch b;
  const uint64_t dwords = gen8_mfx_vc1_picture_dwords(d);
  CHECK(dwords == 8 + 5 + 6 + 61 + 26 + 10 + 6 + 6 + 7 + 10);
  CHECK(gen8_mfx_vc1_picture(b.w, d) == MemStatus::Ok && b.count() == dwords);
  const std::vector<uint32_t> want = {kFlush | (1u << 7), 0x70000003u, 0x70010004u, 0x7002003bu, 0x70030018u, 0x70040008u,
                                      0x72210004u,        0x72010004u, 0x72020005u, 0x72280003u, 0x72280003u, kFlush};
  CHECK(headers(b) == want);
  CHECK(b[5] == ((1u << 17) | (1u << 9) | 1u));   // loop filter: post-deblocking
  const uint64_t buf = 15;
  CHECK(b[buf + 19] == 0x200'0000u && b[buf + 21] == 0x200'0000u && b[buf + 49] == 0x200'0000u);   // slot 0 empty: the backward one
  const uint64_t bsp = buf + 61 + 26;
  CHECK(b[bsp + 1] == 0x16000u && b[bsp + 7] == 0x18000u);
  const uint64_t slice0 = bsp + 10 + 6 + 6 + 7;
  CHECK(b[slice0 + 3] == 18u && b[slice0 + 5 + 3] == ((18u << 16) | 36u) && b[slice0 + 1] == 800u - 8 && b[slice0 + 2] == 0x10u + 8 &&
        b[slice0 + 4] == 6);
  // Skipped: pre-deblocking. No references at all: the output.
  d.skipped = true;
  d.references[1] = 0;
  Batch s;
  CHECK(gen8_mfx_vc1_picture(s.w, d) == MemStatus::Ok && s[5] == ((1u << 17) | (1u << 8) | 1u) && s[buf + 19] == 0x100'0000u);
  d.skipped = false;
  // Refusals.
  for (int k = 0; k < 7; ++k) {
    Gen8Vc1Decode bad = d;
    Gen8Vc1Slice reordered[2] = {slices[1], slices[0]};
    Gen8Vc1Slice outside[1] = {slices[0]};
    outside[0].start_row = 36;
    switch (k) {
      case 0: bad.slices = ArrayView<const Gen8Vc1Slice>(); break;
      case 1: bad.slices = ArrayView<const Gen8Vc1Slice>(reordered, 2); break;
      case 2: bad.slices = ArrayView<const Gen8Vc1Slice>(outside, 1); break;
      case 3: bad.bitplane = 0; break;   // bitplane_present without a buffer
      case 4: bad.direct_mv_write.address = 0x20020; break;
      case 5: bad.output_address = 0; break;
      case 6: bad.pred.boundary_replication = 16; break;
    }
    Batch r;
    CHECK(gen8_mfx_vc1_picture(r.w, bad) == MemStatus::BadArgument && r.count() == 0 && gen8_mfx_vc1_picture_dwords(bad) == 0);
  }
  Batch small(static_cast<uint32_t>(dwords - 1));
  CHECK(gen8_mfx_vc1_picture(small.w, d) == MemStatus::NoSpace && small.count() == 0);
}

// ---------------------------------------------------------------- JPEG

void test_jpeg() {
  Gen8JpegPicture p;
  p.input_format = 5;
  p.rotation = 2;
  p.output_format = 3;
  p.vertical_up_sampling = true;
  p.average_down_sampling = true;
  p.width_blocks = 240;
  p.height_blocks = 135;
  Batch b;
  CHECK(gen8_mfx_jpeg_pic_state(b.w, p) == MemStatus::Ok && b.count() == 3);
  CHECK(b[0] == 0x77000001u && b[1] == ((1u << 20) | (1u << 16) | (3u << 8) | (2u << 4) | 5u) && b[2] == ((134u << 16) | 239u));
  for (auto mutate : {+[](Gen8JpegPicture& x) { x.input_format = 8; }, +[](Gen8JpegPicture& x) { x.rotation = 4; },
                      +[](Gen8JpegPicture& x) { x.output_format = 16; }, +[](Gen8JpegPicture& x) { x.width_blocks = 8193; },
                      +[](Gen8JpegPicture& x) { x.height_blocks = 0; }}) {
    Gen8JpegPicture bad = p;
    mutate(bad);
    CHECK(gen8_mfx_jpeg_pic_state(b.w, bad) == MemStatus::BadArgument && b.count() == 3);
  }

  Gen8JpegHuffman h;
  h.id = 1;
  for (uint32_t i = 0; i < 12; ++i) {
    h.dc_bits[i] = i == 1 ? 1 : i == 2 ? 5 : i < 9 && i > 2 ? 1 : 0;   // 1 + 5 + 6 = 12 values
    h.dc_values[i] = static_cast<uint8_t>(i);
  }
  h.ac_bits[1] = 2;
  h.ac_bits[15] = 125;   // 127 values
  for (uint32_t i = 0; i < 162; ++i) h.ac_values[i] = static_cast<uint8_t>(i + 1);
  Batch t;
  CHECK(gen8_mfx_jpeg_huff_table_state(t.w, h) == MemStatus::Ok && t.count() == 53);
  CHECK(t[0] == 0x77020033u && t[1] == 1 && t[2] == 0x01050100u && t[5] == 0x03020100u && t[7] == 0x0b0a0908u);
  CHECK(t[8] == 0x00000200u && t[11] == 0x7d000000u && t[12] == 0x04030201u && t[51] == 0xa09f9e9du && t[52] == 0x0000a2a1u);
  Gen8JpegHuffman bad_h = h;
  bad_h.dc_bits[11] = 1;   // 13 DC values
  CHECK(gen8_mfx_jpeg_huff_table_state(t.w, bad_h) == MemStatus::BadArgument);
  bad_h = h;
  bad_h.ac_bits[0] = 36;   // 163 AC values
  CHECK(gen8_mfx_jpeg_huff_table_state(t.w, bad_h) == MemStatus::BadArgument);
  bad_h = h;
  bad_h.id = 2;
  CHECK(gen8_mfx_jpeg_huff_table_state(t.w, bad_h) == MemStatus::BadArgument && t.count() == 53);

  Gen8JpegScan s;
  s.offset = 0x260;
  s.size = 0x12345;
  s.mcu_column = 0x1fff;
  s.mcu_row = 3;
  s.interleaved = true;
  s.components = 7;
  s.mcu_count = (1u << 26) - 1;
  s.restart_interval = 0xbeef;
  Batch o;
  CHECK(gen8_mfd_jpeg_bsd_object(o.w, s) == MemStatus::Ok && o.count() == 6);
  CHECK(o[0] == 0x77280004u && o[1] == 0x12345u && o[2] == 0x260u && o[3] == ((0x1fffu << 16) | 3u) &&
        o[4] == ((1u << 30) | (7u << 27) | ((1u << 26) - 1)) && o[5] == 0xbeefu);
  for (auto mutate : {+[](Gen8JpegScan& x) { x.size = 0; }, +[](Gen8JpegScan& x) { x.offset = 1u << 29; },
                      +[](Gen8JpegScan& x) { x.mcu_column = 8192; }, +[](Gen8JpegScan& x) { x.components = 0; },
                      +[](Gen8JpegScan& x) { x.components = 8; }, +[](Gen8JpegScan& x) { x.mcu_count = 0; },
                      +[](Gen8JpegScan& x) { x.mcu_count = 1u << 26; }}) {
    Gen8JpegScan bad = s;
    mutate(bad);
    CHECK(gen8_mfd_jpeg_bsd_object(o.w, bad) == MemStatus::BadArgument && o.count() == 6);
  }

  // A whole image: two tables, three quantiser tables, two scans, in the PRM order.
  Gen8JpegHuffman tables[2] = {h, h};
  tables[0].id = 0;
  Gen8JpegQuant quant[3];
  for (uint8_t q = 0; q < 3; ++q) {
    quant[q].type = q;
    for (uint32_t i = 0; i < 64; ++i) quant[q].raster[i] = static_cast<uint8_t>(q * 64 + i);
  }
  Gen8JpegScan scans[2] = {s, s};
  scans[1].mcu_row = 70;
  Gen8JpegDecode d;
  d.picture = p;
  d.output = nv12(1920, 1080);
  d.output.interleaved_chroma = false;
  d.output.cr_row_offset = 1088 + 544;
  d.output_address = 0x80'0000;
  d.bitstream.address = 0x1000;
  d.huffman = ArrayView<const Gen8JpegHuffman>(tables, 2);
  d.quant = ArrayView<const Gen8JpegQuant>(quant, 3);
  d.scans = ArrayView<const Gen8JpegScan>(scans, 2);
  const uint64_t dwords = gen8_mfx_jpeg_picture_dwords(d);
  CHECK(dwords == 8 + 5 + 6 + 26 + 61 + 3 + 2 * 53 + 3 * 18 + 2 * 6);
  Batch j;
  CHECK(gen8_mfx_jpeg_picture(j.w, d) == MemStatus::Ok && j.count() == dwords);
  const std::vector<uint32_t> want = {kFlush | (1u << 7), 0x70000003u, 0x70010004u, 0x70030018u, 0x7002003bu, 0x77000001u, 0x77020033u,
                                      0x77020033u,        0x70070010u, 0x70070010u, 0x70070010u, 0x77280004u, 0x77280004u, kFlush};
  CHECK(headers(j) == want);
  CHECK(j[5] == ((1u << 17) | (1u << 8) | 3u) && (j[4 + 5 + 3] & (1u << 27)) == 0 && j[4 + 5 + 5] == 1088u + 544);
  const uint64_t qm = 4 + 5 + 6 + 26 + 61 + 3 + 106;
  CHECK(j[qm + 1] == 0 && j[qm + 2] == 0x03020100u && j[qm + 18 + 1] == 1 && j[qm + 36 + 17] == 0xbfbebdbcu);
  for (int k = 0; k < 8; ++k) {
    Gen8JpegDecode bad = d;
    Gen8JpegHuffman same[2] = {h, h};
    Gen8JpegQuant twice[2] = {quant[1], quant[1]};
    Gen8JpegQuant five[5];
    switch (k) {
      case 0: bad.scans = ArrayView<const Gen8JpegScan>(); break;
      case 1: bad.huffman = ArrayView<const Gen8JpegHuffman>(same, 2); break;
      case 2: bad.quant = ArrayView<const Gen8JpegQuant>(twice, 2); break;
      case 3: bad.quant = ArrayView<const Gen8JpegQuant>(five, 5); break;
      case 4: bad.output.interleaved_chroma = true; break;
      case 5: bad.output_address = 0; break;
      case 6: bad.huffman = ArrayView<const Gen8JpegHuffman>(); break;
      case 7: bad.bitstream.address = 0x1040; break;
    }
    Batch r;
    CHECK(gen8_mfx_jpeg_picture(r.w, bad) == MemStatus::BadArgument && r.count() == 0 && gen8_mfx_jpeg_picture_dwords(bad) == 0);
  }
  Batch small(static_cast<uint32_t>(dwords - 1));
  CHECK(gen8_mfx_jpeg_picture(small.w, d) == MemStatus::NoSpace && small.count() == 0);
}

// ---------------------------------------------------------------- VP8

Gen8Vp8Picture vp8_picture() {
  Gen8Vp8Picture p;
  p.width_mbs = 80;
  p.height_mbs = 45;
  p.log2_partitions = 2;
  p.sharpness = 5;
  p.altref_sign_bias = true;
  p.golden_sign_bias = true;
  p.mode_ref_lf_delta = true;
  p.mb_no_coeff_skip = true;
  p.update_mb_segment_map = true;
  p.segmentation = true;
  p.segment_stream_in = true;
  p.segment_stream_out = true;
  p.key_frame = true;
  p.simple_filter = true;
  p.chroma_full_pixel = true;
  p.bilinear_mc = true;
  p.filter_level[0] = 63;
  p.filter_level[1] = 1;
  p.filter_level[2] = 32;
  p.filter_level[3] = 7;
  for (uint32_t s = 0; s < 4; ++s)
    for (uint32_t k = 0; k < 6; ++k) p.quant[s][k] = static_cast<uint16_t>(s * 100 + k * 10 + (s == 3 && k == 5 ? 111 : 0));
  p.coeff_probs = Gen8MfxAddress{0x9'8765'4300ull, 0x22};
  p.segment_tree_probs[0] = 0x10;
  p.segment_tree_probs[1] = 0x20;
  p.segment_tree_probs[2] = 0x30;
  p.prob_skip_false = 0xf1;
  p.prob_intra = 0xf2;
  p.prob_last = 0xf3;
  p.prob_golden = 0xf4;
  for (uint8_t i = 0; i < 4; ++i) p.y_mode_probs[i] = static_cast<uint8_t>(0xa0 + i);
  for (uint8_t i = 0; i < 3; ++i) p.uv_mode_probs[i] = static_cast<uint8_t>(0xb0 + i);
  for (uint8_t c = 0; c < 2; ++c)
    for (uint8_t i = 0; i < 19; ++i) p.mv_probs[c][i] = static_cast<uint8_t>(c * 0x40 + i);
  p.ref_lf_delta[0] = -63;
  p.ref_lf_delta[1] = 63;
  p.ref_lf_delta[2] = -1;
  p.ref_lf_delta[3] = 2;
  p.mode_lf_delta[0] = 4;
  p.mode_lf_delta[1] = -2;
  p.segmentation_map = Gen8MfxAddress{0x5000'0000ull, 0x05};
  return p;
}

void test_vp8_commands() {
  const Gen8Vp8Picture p = vp8_picture();
  Batch b;
  CHECK(gen8_mfx_vp8_pic_state(b.w, p) == MemStatus::Ok && b.count() == 38);
  CHECK(b[0] == 0x74000024u && b[1] == ((44u << 16) | 79u));
  CHECK(b[2] == ((2u << 24) | (5u << 16) | (1u << 13) | (1u << 12) | (1u << 11) | (1u << 10) | (1u << 9) | (1u << 8) | (1u << 7) | (1u << 6) |
                 (1u << 5) | (1u << 4) | (1u << 1) | 1u));
  CHECK(b[3] == ((7u << 24) | (32u << 16) | (1u << 8) | 63u));
  CHECK(b[4] == ((10u << 16) | 0u) && b[5] == ((30u << 16) | 20u) && b[6] == ((50u << 16) | 40u));
  CHECK(b[7] == ((110u << 16) | 100u) && b[15] == ((461u << 16) | 340u));
  CHECK(b[16] == 0x87654300u && b[17] == 9 && b[18] == 0x22);
  CHECK(b[19] == 0x00302010u && b[20] == 0xf1f2f3f4u && b[21] == 0xa3a2a1a0u && b[22] == 0x00b2b1b0u);
  CHECK(b[23] == 0x03020100u && b[26] == 0x0f0e0d0cu && b[27] == 0x00121110u && b[28] == 0x43424140u && b[32] == 0x00525150u);
  CHECK(b[33] == ((0x02u << 24) | (0x7fu << 16) | (0x3fu << 8) | 0x41u) && b[34] == ((0x7eu << 8) | 0x04u));
  CHECK(b[35] == 0x50000000u && b[36] == 0 && b[37] == 0x05);
  for (auto mutate : {+[](Gen8Vp8Picture& x) { x.width_mbs = 0; }, +[](Gen8Vp8Picture& x) { x.log2_partitions = 4; },
                      +[](Gen8Vp8Picture& x) { x.sharpness = 8; }, +[](Gen8Vp8Picture& x) { x.filter_level[2] = 64; },
                      +[](Gen8Vp8Picture& x) { x.quant[1][4] = 512; }, +[](Gen8Vp8Picture& x) { x.ref_lf_delta[3] = -64; },
                      +[](Gen8Vp8Picture& x) { x.mode_lf_delta[0] = 64; }, +[](Gen8Vp8Picture& x) { x.coeff_probs.address = 0; },
                      +[](Gen8Vp8Picture& x) { x.coeff_probs.address = 0x1010; }, +[](Gen8Vp8Picture& x) { x.segmentation_map.mocs = 0x80; }}) {
    Gen8Vp8Picture bad = p;
    mutate(bad);
    CHECK(gen8_mfx_vp8_pic_state(b.w, bad) == MemStatus::BadArgument && b.count() == 38);
  }

  Gen8Vp8Partitions t;
  t.bool_count = 0x1f;
  t.bool_range = 0xfe;
  t.bool_value = 0x9c;
  t.first_mb_bit = 6;
  for (uint32_t i = 0; i < 9; ++i) {
    t.offset[i] = 0x100 * (i + 1);
    t.size[i] = 0x10 + i;
  }
  Batch o;
  CHECK(gen8_mfd_vp8_bsd_object(o.w, p, t) == MemStatus::Ok && o.count() == 22);
  CHECK(o[0] == 0x74280014u && o[1] == ((0x1fu << 16) | (0xfeu << 8) | (2u << 4) | 6u) && o[2] == 0x9c000000u);
  CHECK(o[3] == 0x10 && o[4] == 0x100 && o[11] == 0x14 && o[12] == 0x500);   // partition 0 and the four token partitions
  for (uint32_t i = 13; i < 22; ++i) CHECK(o[i] == 0);
  Gen8Vp8Partitions bad_t = t;
  bad_t.size[4] = 0;   // a used token partition without data
  CHECK(gen8_mfd_vp8_bsd_object(o.w, p, bad_t) == MemStatus::BadArgument);
  bad_t = t;
  bad_t.size[0] = 1u << 24;
  CHECK(gen8_mfd_vp8_bsd_object(o.w, p, bad_t) == MemStatus::BadArgument);
  bad_t = t;
  bad_t.bool_count = 32;
  CHECK(gen8_mfd_vp8_bsd_object(o.w, p, bad_t) == MemStatus::BadArgument);
  bad_t = t;
  bad_t.first_mb_bit = 8;
  CHECK(gen8_mfd_vp8_bsd_object(o.w, p, bad_t) == MemStatus::BadArgument && o.count() == 22);
  bad_t = t;
  bad_t.size[5] = 0;   // past the used partitions: not read
  CHECK(gen8_mfd_vp8_bsd_object(o.w, p, bad_t) == MemStatus::Ok);
}

void test_vp8_picture() {
  Gen8Vp8Decode d;
  d.picture = vp8_picture();
  d.output = nv12(1280, 720);
  d.output_address = 0x40'0000;
  d.references[1] = 0x50'0000;
  d.references[2] = 0x60'0000;
  d.bitstream.address = 0x2000;
  d.bitstream_end = 0x8000;
  d.intra_row = 0x10'0000;
  d.deblocking_row = 0x10'4000;
  d.bsd_mpc_row = 0x10'a000;
  d.mpr_row = 0x10'e000;
  d.partitions.size[0] = 100;
  for (uint32_t i = 1; i < 5; ++i) d.partitions.size[i] = 10;
  const uint64_t dwords = gen8_mfx_vp8_picture_dwords(d);
  CHECK(dwords == 8 + 5 + 6 + 61 + 26 + 10 + 38 + 22);
  Batch b;
  CHECK(gen8_mfx_vp8_picture(b.w, d) == MemStatus::Ok && b.count() == dwords);
  const std::vector<uint32_t> want = {kFlush | (1u << 7), 0x70000003u, 0x70010004u, 0x7002003bu, 0x70030018u,
                                      0x70040008u,        0x74000024u, 0x74280014u, kFlush};
  CHECK(headers(b) == want);
  CHECK(b[5] == ((1u << 17) | (1u << 9) | 5u));   // filtered: post-deblocking
  const uint64_t buf = 15;
  CHECK(b[buf + 13] == 0x10'0000u && b[buf + 16] == 0x10'4000u);
  CHECK(b[buf + 19] == 0x50'0000u && b[buf + 21] == 0x50'0000u && b[buf + 23] == 0x60'0000u && b[buf + 25] == 0x50'0000u);
  const uint64_t ind = buf + 61;
  CHECK(b[ind + 1] == 0x2000u && b[ind + 4] == 0x8000u);
  // No filter in any segment in use: pre-deblocking. Without segmentation only segment 0's level counts.
  d.picture.filter_level[0] = 0;
  Batch n;
  CHECK(gen8_mfx_vp8_picture(n.w, d) == MemStatus::Ok && n[5] == ((1u << 17) | (1u << 9) | 5u));
  d.picture.segmentation = false;
  Batch u;
  CHECK(gen8_mfx_vp8_picture(u.w, d) == MemStatus::Ok && u[5] == ((1u << 17) | (1u << 8) | 5u));
  // Key frame without references: every slot is the output.
  for (uint64_t& r : d.references) r = 0;
  Batch k;
  CHECK(gen8_mfx_vp8_picture(k.w, d) == MemStatus::Ok && k[buf + 19] == 0x40'0000u && k[buf + 49] == 0x40'0000u);
  for (int c = 0; c < 4; ++c) {
    Gen8Vp8Decode bad = d;
    switch (c) {
      case 0: bad.output_address = 0; break;
      case 1: bad.partitions.size[0] = 0; break;
      case 2: bad.mpr_row = 0x10'e010; break;
      case 3: bad.picture.sharpness = 9; break;
    }
    Batch r;
    CHECK(gen8_mfx_vp8_picture(r.w, bad) == MemStatus::BadArgument && r.count() == 0 && gen8_mfx_vp8_picture_dwords(bad) == 0);
  }
  Batch small(static_cast<uint32_t>(dwords - 1));
  CHECK(gen8_mfx_vp8_picture(small.w, d) == MemStatus::NoSpace && small.count() == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_vc1_commands();
  test_vc1_parsers();
  test_vc1_picture();
  test_jpeg();
  test_vp8_commands();
  test_vp8_picture();
  if (g_failed) {
    printf("IntelGen8MfxCodecsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8MfxCodecsTest: all passed\n");
  return 0;
}
