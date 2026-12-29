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

// The MFX commands of docs/Hardware/Intel/Gen8Broadwell.md 13.1 and 13.3 (fields from Gen8Broadwell.VideoCommands.md), dword by
// dword: the scratch sizes of 13.1's table for every codec, MI_FLUSH_DW, MFX_PIPE_MODE_SELECT, MFX_SURFACE_STATE, the three buffer
// address commands with every slot at its dword, MFX_QM_STATE, MFX_MPEG2_PIC_STATE, MFD_MPEG2_BSD_OBJECT, the zig-zag conversion, a
// whole MPEG-2 picture (frame and field), and every refusal leaving the writer untouched.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Mfx.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Batch {
  explicit Batch(uint32_t dwords = 2048) : space(dwords, 0xdeadbeefu), w(ArrayView<uint32_t>(space.data(), space.size())) {}
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  uint32_t operator[](uint32_t i) const { return space[i]; }
  uint64_t count() const { return w.count(); }
};

void test_scratch() {
  Gen8MfxScratch s;
  // AVC, 1920 x 1088: W 120, H 68.
  CHECK(gen8_mfx_scratch(Gen8MfxStandard::Avc, 120, 68, false, &s) == MemStatus::Ok);
  CHECK(s.intra_row == 8192 && s.deblocking_row == 32768 && s.bsd_mpc_row == 16384 && s.mpr_row == 16384);
  CHECK(s.direct_mv == 120ull * 68 * 128 && s.direct_mv_count == 1 && s.bitplane == 0 && s.segmentation == 0);
  CHECK(gen8_mfx_scratch(Gen8MfxStandard::Mpeg2, 45, 36, false, &s) == MemStatus::Ok);
  CHECK(s.bsd_mpc_row == 8192 && s.intra_row == 0 && s.deblocking_row == 0 && s.mpr_row == 0 && s.direct_mv == 0);   // 45 x 96 = 4320
  CHECK(gen8_mfx_scratch(Gen8MfxStandard::Vc1, 45, 36, true, &s) == MemStatus::Ok);
  CHECK(s.intra_row == 4096 && s.deblocking_row == 20480 && s.bsd_mpc_row == 8192);   // 2880, 20160, 4320
  CHECK(s.direct_mv == 128ull * 36 * 64 && s.direct_mv_count == 2 && s.bitplane == 4096);   // ceil(45 / 2) x 36 = 828
  CHECK(gen8_mfx_scratch(Gen8MfxStandard::Vc1, 45, 36, false, &s) == MemStatus::Ok && s.direct_mv_count == 1);
  CHECK(gen8_mfx_scratch(Gen8MfxStandard::Jpeg, 256, 256, false, &s) == MemStatus::Ok);
  CHECK(s.intra_row == 0 && s.deblocking_row == 0 && s.bsd_mpc_row == 0 && s.mpr_row == 0);
  CHECK(gen8_mfx_scratch(Gen8MfxStandard::Vp8, 81, 45, false, &s) == MemStatus::Ok);
  CHECK(s.intra_row == 8192 && s.deblocking_row == 24576 && s.bsd_mpc_row == 12288 && s.mpr_row == 12288);   // 5184, 20736, 10368
  CHECK(s.segmentation == 61440 && s.direct_mv == 0);   // ceil(81 / 4) x 64 x 45 = 21 x 2880 = 60480
  // Refusals.
  CHECK(gen8_mfx_scratch(Gen8MfxStandard::Avc, 0, 1, false, &s) == MemStatus::BadArgument);
  CHECK(gen8_mfx_scratch(Gen8MfxStandard::Avc, 1, 257, false, &s) == MemStatus::BadArgument);
  CHECK(gen8_mfx_scratch(static_cast<Gen8MfxStandard>(4), 1, 1, false, &s) == MemStatus::BadArgument);
  CHECK(gen8_mfx_scratch(Gen8MfxStandard::Avc, 1, 1, false, nullptr) == MemStatus::BadArgument);
}

void test_common() {
  Batch b;
  CHECK(gen8_mfx_flush(b.w, true) == MemStatus::Ok && gen8_mfx_flush(b.w, false) == MemStatus::Ok);
  CHECK(b[0] == (0x13000002u | (1u << 7)) && b[1] == 0 && b[2] == 0 && b[3] == 0 && b[4] == 0x13000002u && b.count() == 8);

  Batch m;
  Gen8MfxPipeMode mode;
  mode.standard = Gen8MfxStandard::Avc;
  mode.post_deblocking_output = true;
  CHECK(gen8_mfx_pipe_mode_select(m.w, mode) == MemStatus::Ok);
  CHECK(m[0] == 0x70000003u && m[1] == ((1u << 17) | (1u << 9) | 2u) && m[2] == 0 && m[3] == 0 && m[4] == 0 && m.count() == 5);
  mode.standard = Gen8MfxStandard::Vp8;
  mode.encode = true;
  mode.post_deblocking_output = false;
  mode.pre_deblocking_output = true;
  mode.error_status_report = true;
  mode.error_report_id = 0x1234;
  CHECK(gen8_mfx_pipe_mode_select(m.w, mode) == MemStatus::Ok);
  CHECK(m[6] == ((1u << 17) | (1u << 11) | (1u << 8) | (1u << 4) | 5u) && m[8] == 0x1234);
  // Both or neither output, a standard that does not exist: refused, nothing written.
  const uint64_t before = m.count();
  mode.post_deblocking_output = true;
  CHECK(gen8_mfx_pipe_mode_select(m.w, mode) == MemStatus::BadArgument);
  mode.post_deblocking_output = mode.pre_deblocking_output = false;
  CHECK(gen8_mfx_pipe_mode_select(m.w, mode) == MemStatus::BadArgument);
  mode.pre_deblocking_output = true;
  mode.standard = static_cast<Gen8MfxStandard>(4);
  CHECK(gen8_mfx_pipe_mode_select(m.w, mode) == MemStatus::BadArgument && m.count() == before);

  // MFX_SURFACE_STATE: 1920 x 1080 NV12, pitch 2048, Cb at row 1088.
  Batch s;
  Gen8MfxSurface surface;
  surface.width = 1920;
  surface.height = 1080;
  surface.pitch = 2048;
  surface.cb_row_offset = 1088;
  CHECK(gen8_mfx_surface_state(s.w, surface) == MemStatus::Ok);
  CHECK(s[0] == 0x70010004u && s[1] == 0 && s[2] == ((1079u << 18) | (1919u << 4)));
  CHECK(s[3] == ((4u << 28) | (1u << 27) | (2047u << 3) | 3u) && s[4] == 1088 && s[5] == 0);
  // JPEG: three planes, monochrome format code, Cr row offset.
  surface.format = Gen8MfxSurfaceFormat::Monochrome;
  surface.interleaved_chroma = false;
  surface.cr_row_offset = 1632;
  CHECK(gen8_mfx_surface_state(s.w, surface) == MemStatus::Ok && s[9] == ((12u << 28) | (2047u << 3) | 3u) && s[11] == 1632);
  for (auto mutate : {+[](Gen8MfxSurface& x) { x.width = 0; }, +[](Gen8MfxSurface& x) { x.height = 16385; },
                      +[](Gen8MfxSurface& x) { x.pitch = (1u << 17) + 1; }, +[](Gen8MfxSurface& x) { x.cb_row_offset = 1u << 15; },
                      +[](Gen8MfxSurface& x) { x.format = static_cast<Gen8MfxSurfaceFormat>(5); },
                      +[](Gen8MfxSurface& x) { x.surface_id = 16; }}) {
    Gen8MfxSurface bad = surface;
    mutate(bad);
    const uint64_t n = s.count();
    CHECK(gen8_mfx_surface_state(s.w, bad) == MemStatus::BadArgument && s.count() == n);
  }

  // MFX_PIPE_BUF_ADDR_STATE: each slot at the dword of 13.1's table.
  Batch p;
  Gen8MfxPipeBuffers buffers;
  buffers.pre_deblocking = {0x1'2345'6780ull, 0};
  buffers.post_deblocking = {0x1000, 3};
  buffers.original = {0x2000, 0};
  buffers.stream_out = {0x3000, 0};
  buffers.intra_row = {0x4000, 0};
  buffers.deblocking_row = {0x5000, 0};
  for (uint32_t r = 0; r < 16; ++r) buffers.references[r] = 0x10000ull * (r + 1) + (uint64_t{r} << 32);
  buffers.references_mocs = 5;
  buffers.status = {0x6000, 0};
  buffers.ildb_stream_out = {0x7000, 0};
  buffers.ildb_stream_out2 = {0xffff'ffff'ffc0ull, 0x7f};
  CHECK(gen8_mfx_pipe_buf_addr_state(p.w, buffers) == MemStatus::Ok && p.count() == 61);
  CHECK(p[0] == 0x7002003bu && p[1] == 0x23456780u && p[2] == 1 && p[3] == 0 && p[4] == 0x1000 && p[6] == 3);
  CHECK(p[7] == 0x2000 && p[10] == 0x3000 && p[13] == 0x4000 && p[16] == 0x5000);
  CHECK(p[19] == 0x10000 && p[20] == 0 && p[21] == 0x20000 && p[22] == 1 && p[49] == 0x100000 && p[50] == 15 && p[51] == 5);
  CHECK(p[52] == 0x6000 && p[55] == 0x7000 && p[58] == 0xffffffc0u && p[59] == 0xffff && p[60] == 0x7f);
  for (auto mutate : {+[](Gen8MfxPipeBuffers& x) { x.original.address = 0x2020; }, +[](Gen8MfxPipeBuffers& x) { x.references[7] = 1ull << 48; },
                      +[](Gen8MfxPipeBuffers& x) { x.status.mocs = 0x80; }, +[](Gen8MfxPipeBuffers& x) { x.references_mocs = 0x80; }}) {
    Gen8MfxPipeBuffers bad = buffers;
    mutate(bad);
    CHECK(gen8_mfx_pipe_buf_addr_state(p.w, bad) == MemStatus::BadArgument && p.count() == 61);
  }

  // MFX_IND_OBJ_BASE_ADDR_STATE: five objects of base, MOCS and bound.
  Batch i;
  Gen8MfxIndirect indirect;
  indirect.bitstream = {0x10'0000, 1};
  indirect.bitstream_end = 0x20'0000;
  indirect.mv = {0x30'0000, 0};
  indirect.pak_bse = {0x2'0000'0000ull, 2};
  indirect.pak_bse_end = 0x2'0010'0000ull;
  CHECK(gen8_mfx_ind_obj_base_addr_state(i.w, indirect) == MemStatus::Ok && i.count() == 26);
  CHECK(i[0] == 0x70030018u && i[1] == 0x100000 && i[2] == 0 && i[3] == 1 && i[4] == 0x200000 && i[5] == 0);
  CHECK(i[6] == 0x300000 && i[9] == 0 && i[11] == 0 && i[16] == 0);
  CHECK(i[21] == 0 && i[22] == 2 && i[23] == 2 && i[24] == 0x00100000 && i[25] == 2);
  indirect.bitstream_end = 0x10'0000;   // a bound at or below its base
  CHECK(gen8_mfx_ind_obj_base_addr_state(i.w, indirect) == MemStatus::BadArgument);
  indirect.bitstream_end = 0x20'0000;
  indirect.mv.address = 0x30'0040;      // not 4 KiB aligned
  CHECK(gen8_mfx_ind_obj_base_addr_state(i.w, indirect) == MemStatus::BadArgument && i.count() == 26);

  Batch bsp;
  Gen8MfxBspBuffers rows;
  rows.bsd_mpc_row = {0x8000, 0};
  rows.mpr_row = {0x9000, 1};
  rows.bitplane = {0xa040, 0};
  CHECK(gen8_mfx_bsp_buf_base_addr_state(bsp.w, rows) == MemStatus::Ok && bsp.count() == 10);
  CHECK(bsp[0] == 0x70040008u && bsp[1] == 0x8000 && bsp[4] == 0x9000 && bsp[6] == 1 && bsp[7] == 0xa040);
  rows.bitplane.address = 0xa001;
  CHECK(gen8_mfx_bsp_buf_base_addr_state(bsp.w, rows) == MemStatus::BadArgument && bsp.count() == 10);

  // MFX_QM_STATE: 48 bytes of a 4x4 list (the rest zero), 64 bytes of an 8x8 list; too long or a bad type refused.
  Batch q;
  uint8_t matrix[65];
  for (uint32_t k = 0; k < 65; ++k) matrix[k] = static_cast<uint8_t>(k + 1);
  CHECK(gen8_mfx_qm_state(q.w, 1, ConstByteView(matrix, 48)) == MemStatus::Ok);
  CHECK(q[0] == 0x70070010u && q[1] == 1 && q[2] == 0x04030201u && q[13] == 0x302f2e2du && q[14] == 0 && q[17] == 0);
  CHECK(gen8_mfx_qm_state(q.w, 3, ConstByteView(matrix, 64)) == MemStatus::Ok && q[19] == 3 && q[35] == 0x403f3e3du);
  CHECK(gen8_mfx_qm_state(q.w, 4, ConstByteView(matrix, 64)) == MemStatus::BadArgument);
  CHECK(gen8_mfx_qm_state(q.w, 0, ConstByteView(matrix, 65)) == MemStatus::BadArgument && q.count() == 36);

  // A full writer: NoSpace, nothing written.
  std::vector<uint32_t> small(4);
  IntelMemCommandWriter tiny(ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(gen8_mfx_surface_state(tiny, Gen8MfxSurface{0, 16, 16, 64}) == MemStatus::NoSpace && tiny.count() == 0);
  CHECK(gen8_mfx_flush(tiny, false) == MemStatus::Ok && gen8_mfx_flush(tiny, false) == MemStatus::NoSpace);
}

void test_mpeg2_commands() {
  Batch b;
  Gen8Mpeg2Picture pic;
  pic.f_code[0][0] = 1;
  pic.f_code[0][1] = 2;
  pic.f_code[1][0] = 3;
  pic.f_code[1][1] = 4;
  pic.intra_dc_precision = 2;
  pic.picture_structure = 3;
  pic.top_field_first = true;
  pic.frame_pred_frame_dct = true;
  pic.concealment_motion_vectors = false;
  pic.q_scale_type = true;
  pic.intra_vlc_format = true;
  pic.alternate_scan = true;
  pic.picture_coding_type = 3;
  pic.width_mbs = 45;
  pic.height_mbs = 36;
  pic.slice_concealment_disable = true;
  CHECK(gen8_mfx_mpeg2_pic_state(b.w, pic) == MemStatus::Ok && b.count() == 13);
  CHECK(b[0] == 0x7300000bu);
  CHECK(b[1] == ((4u << 28) | (3u << 24) | (2u << 20) | (1u << 16) | (2u << 14) | (3u << 12) | (1u << 11) | (1u << 10) | (1u << 8) |
                 (1u << 7) | (1u << 6)));
  CHECK(b[2] == (3u << 9) && b[3] == ((1u << 31) | (35u << 16) | 44u));
  for (uint32_t i = 4; i < 13; ++i) CHECK(b[i] == 0);
  for (auto mutate : {+[](Gen8Mpeg2Picture& x) { x.f_code[1][0] = 16; }, +[](Gen8Mpeg2Picture& x) { x.picture_structure = 0; },
                      +[](Gen8Mpeg2Picture& x) { x.picture_coding_type = 4; }, +[](Gen8Mpeg2Picture& x) { x.width_mbs = 257; },
                      +[](Gen8Mpeg2Picture& x) { x.height_mbs = 0; }, +[](Gen8Mpeg2Picture& x) { x.intra_dc_precision = 4; }}) {
    Gen8Mpeg2Picture bad = pic;
    mutate(bad);
    CHECK(gen8_mfx_mpeg2_pic_state(b.w, bad) == MemStatus::BadArgument && b.count() == 13);
  }

  Batch s;
  Gen8Mpeg2Slice slice;
  slice.offset = 0x1000;
  slice.size = 300;
  slice.macroblock_byte = 5;
  slice.macroblock_bit = 3;
  slice.column = 0;
  slice.row = 7;
  slice.macroblocks = 45;
  slice.quantiser_scale_code = 9;
  CHECK(gen8_mfx_mpeg2_bsd_object(s.w, slice, 0, 8, false) == MemStatus::Ok);
  CHECK(s[0] == 0x73280003u && s[1] == 295 && s[2] == 0x1005 && s[3] == ((7u << 16) | (45u << 8) | 3u) && s[4] == ((9u << 24) | (8u << 8)));
  CHECK(gen8_mfx_mpeg2_bsd_object(s.w, slice, 0, 36, true) == MemStatus::Ok && s[8] == ((7u << 16) | (45u << 8) | (1u << 5) | (1u << 3) | 3u));
  for (auto mutate : {+[](Gen8Mpeg2Slice& x) { x.macroblock_byte = 300; }, +[](Gen8Mpeg2Slice& x) { x.macroblock_bit = 8; },
                      +[](Gen8Mpeg2Slice& x) { x.macroblocks = 0; }, +[](Gen8Mpeg2Slice& x) { x.macroblocks = 256; },
                      +[](Gen8Mpeg2Slice& x) { x.quantiser_scale_code = 32; }, +[](Gen8Mpeg2Slice& x) { x.size = 0; },
                      +[](Gen8Mpeg2Slice& x) { x.offset = 1u << 29; }, +[](Gen8Mpeg2Slice& x) { x.column = 256; }}) {
    Gen8Mpeg2Slice bad = slice;
    mutate(bad);
    CHECK(gen8_mfx_mpeg2_bsd_object(s.w, bad, 0, 8, false) == MemStatus::BadArgument && s.count() == 10);
  }

  // Zig-zag to raster: the scan's first entries land at raster 0, 1, 8, 16, 9; the last at 63.
  uint8_t zigzag[64], raster[64];
  for (uint32_t i = 0; i < 64; ++i) zigzag[i] = static_cast<uint8_t>(i);
  gen8_mpeg2_raster_from_zigzag(zigzag, raster);
  CHECK(raster[0] == 0 && raster[1] == 1 && raster[8] == 2 && raster[16] == 3 && raster[9] == 4 && raster[2] == 5 && raster[63] == 63);
  CHECK(raster[56] == 35 && raster[7] == 28);
  bool permutation = true;
  bool seen[64] = {};
  for (uint8_t v : raster) {
    permutation &= !seen[v];
    seen[v] = true;
  }
  CHECK(permutation);
}

void test_mpeg2_picture() {
  uint8_t intra[64], non_intra[64];
  for (uint32_t i = 0; i < 64; ++i) {
    intra[i] = static_cast<uint8_t>(8 + i);
    non_intra[i] = 16;
  }
  Gen8Mpeg2Slice slices[2];
  slices[0] = Gen8Mpeg2Slice{0, 200, 4, 2, 0, 0, 45, 10};
  slices[1] = Gen8Mpeg2Slice{200, 180, 4, 6, 0, 1, 45, 12};
  Gen8Mpeg2Decode d;
  d.picture.width_mbs = 45;
  d.picture.height_mbs = 2;
  d.picture.picture_coding_type = 2;
  d.output = Gen8MfxSurface{0, 720, 32, 768, Gen8MfxSurfaceFormat::Planar420, true, 32, 0};
  d.output_address = 0x40000;
  d.references[0] = 0x80000;
  d.bitstream = {0x100000, 0};
  d.bitstream_end = 0x200000;
  d.bsd_row_store = 0x300000;
  d.intra_matrix = ConstByteView(intra, 64);
  d.non_intra_matrix = ConstByteView(non_intra, 64);
  d.slices = ArrayView<const Gen8Mpeg2Slice>(slices);
  Batch b;
  CHECK(gen8_mfx_mpeg2_picture(b.w, d) == MemStatus::Ok);
  // 4 + 5 + 6 + 61 + 26 + 10 + 13 + 2 x 18 + 2 x 5 + 4.
  CHECK(b.count() == 175);
  uint32_t at = 0;
  CHECK(b[at] == (0x13000002u | (1u << 7)));
  at += 4;
  CHECK(b[at] == 0x70000003u && b[at + 1] == ((1u << 17) | (1u << 8) | 0u));   // MPEG-2, pre-deblocking only
  at += 5;
  CHECK(b[at] == 0x70010004u && b[at + 2] == ((31u << 18) | (719u << 4)));
  at += 6;
  CHECK(b[at] == 0x7002003bu && b[at + 1] == 0x40000 && b[at + 4] == 0x40000);   // both outputs at the picture
  CHECK(b[at + 19] == 0x80000 && b[at + 21] == 0x80000 && b[at + 49] == 0x80000);   // the forward reference repeated into every slot
  at += 61;
  CHECK(b[at] == 0x70030018u && b[at + 1] == 0x100000 && b[at + 4] == 0x200000);
  at += 26;
  CHECK(b[at] == 0x70040008u && b[at + 1] == 0x300000 && b[at + 4] == 0 && b[at + 7] == 0);
  at += 10;
  CHECK(b[at] == 0x7300000bu && b[at + 2] == (2u << 9) && b[at + 3] == ((1u << 16) | 44u));
  at += 13;
  CHECK(b[at] == 0x70070010u && b[at + 1] == 0 && b[at + 2] == 0x0b0a0908u);
  at += 18;
  CHECK(b[at] == 0x70070010u && b[at + 1] == 1 && b[at + 2] == 0x10101010u);
  at += 18;
  CHECK(b[at] == 0x73280003u && b[at + 1] == 196 && b[at + 2] == 4 && b[at + 3] == ((45u << 8) | 2u) && b[at + 4] == ((10u << 24) | (1u << 8)));
  at += 5;
  CHECK(b[at + 1] == 176 && b[at + 2] == 204 && b[at + 3] == ((1u << 16) | (45u << 8) | (1u << 5) | (1u << 3) | 6u));
  CHECK(b[at + 4] == ((12u << 24) | (2u << 8)));   // the last slice: next position = the picture end
  at += 5;
  CHECK(b[at] == 0x13000002u && at + 4 == 175);

  // A bottom field whose slices give frame rows: the positions halved, the end at the field's last row.
  Gen8Mpeg2Decode f = d;
  f.picture.picture_structure = 2;
  f.picture.height_mbs = 4;
  Gen8Mpeg2Slice field_slices[2] = {slices[0], slices[1]};
  field_slices[1].row = 2;
  f.slices = ArrayView<const Gen8Mpeg2Slice>(field_slices);
  f.positions_in_frame_rows = true;
  f.intra_matrix = ConstByteView();
  f.non_intra_matrix = ConstByteView();
  Batch fb;
  CHECK(gen8_mfx_mpeg2_picture(fb.w, f) == MemStatus::Ok && fb.count() == 175 - 36);
  const uint32_t s0 = 4 + 5 + 6 + 61 + 26 + 10 + 13;
  CHECK(fb[s0 + 4] == ((10u << 24) | (1u << 8)) && fb[s0 + 5 + 3] == ((1u << 16) | (45u << 8) | (1u << 5) | (1u << 3) | 6u));
  CHECK(fb[s0 + 5 + 4] == ((12u << 24) | (2u << 8)));

  // Refusals, each leaving the writer empty: no slices, slices out of order, a slice outside the picture, no output, a bad matrix,
  // a bad address, and a writer too small.
  for (int k = 0; k < 7; ++k) {
    Gen8Mpeg2Decode bad = d;
    Gen8Mpeg2Slice reordered[2] = {slices[1], slices[0]};
    Gen8Mpeg2Slice outside[1] = {slices[0]};
    outside[0].row = 2;
    switch (k) {
      case 0: bad.slices = ArrayView<const Gen8Mpeg2Slice>(); break;
      case 1: bad.slices = ArrayView<const Gen8Mpeg2Slice>(reordered); break;
      case 2: bad.slices = ArrayView<const Gen8Mpeg2Slice>(outside); break;
      case 3: bad.output_address = 0; break;
      case 4: bad.intra_matrix = ConstByteView(intra, 63); break;
      case 5: bad.bitstream.address = 0x100040; break;
      case 6: bad.output.pitch = 0; break;
    }
    Batch r;
    CHECK(gen8_mfx_mpeg2_picture(r.w, bad) == MemStatus::BadArgument && r.count() == 0);
  }
  Batch small(174);
  CHECK(gen8_mfx_mpeg2_picture(small.w, d) == MemStatus::NoSpace && small.count() == 0);

  // Four reference slots (a picture that predicts by field): slots 0 to 3 as given, an empty slot and slots 4 to 15 repeat the last
  // one given before them.
  Gen8Mpeg2Decode four = d;
  four.references[0] = 0x80000;
  four.references[1] = 0x90000;
  four.references[2] = 0;
  four.references[3] = 0xa0000;
  Batch fr;
  CHECK(gen8_mfx_mpeg2_picture(fr.w, four) == MemStatus::Ok);
  const uint32_t refs = 4 + 5 + 6 + 19;
  CHECK(fr[refs] == 0x80000 && fr[refs + 2] == 0x90000 && fr[refs + 4] == 0x90000 && fr[refs + 6] == 0xa0000);
  for (uint32_t r = 4; r < 16; ++r) CHECK(fr[refs + 2 * r] == 0xa0000 && fr[refs + 2 * r + 1] == 0);
  // No forward reference but a backward one: slot 0 stays empty (nothing before it to repeat).
  Gen8Mpeg2Decode backward = d;
  backward.references[0] = 0;
  backward.references[1] = 0x90000;
  Batch br;
  CHECK(gen8_mfx_mpeg2_picture(br.w, backward) == MemStatus::Ok && br[refs] == 0 && br[refs + 2] == 0x90000 && br[refs + 30] == 0x90000);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_scratch();
  test_common();
  test_mpeg2_commands();
  test_mpeg2_picture();
  if (g_failed) {
    printf("IntelGen8MfxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8MfxTest: all passed\n");
  return 0;
}
