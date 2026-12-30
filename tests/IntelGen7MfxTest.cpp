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

// IntelGen7Mfx against the Video companion sections 1 to 4 and 6: the command form of each chip and stepping; the scratch sizes
// of section 2; every common command's exact dwords in both buffer-address forms and its rejections; the zigzag scans; the AVC
// picture, direct-mode, reference, weight, slice and bitstream commands (dword by dword, MBAFF and field positions, rule 8, CABAC
// rounding), the phantom slices and the whole picture batch walked command by command; MPEG-2's picture state, reference slots,
// field-row workaround, the two slice-length rules and the batch; the JPEG workaround picture, the block counts, the Huffman
// layout and the batch; VC-1's picture, prediction, direct-mode and unit commands, what the engine is given of each unit (rule 5), the
// bit plane packing of step 2, the surface records of step 4 and the batch. Every builder is run at every smaller room size (nothing written, NoSpace) and on randomly broken jobs
// (no crash, either the predicted size or nothing written).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mfx.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kSentinel = 0xDEADBEEFu;

Gen7Variant variant(uint16_t device, uint8_t revision = 0) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  v.revision = revision;
  return v;
}
const Gen7Variant kIvb = variant(0x0162), kByt = variant(0x0f31), kHswA = variant(0x0412, 1), kHsw = variant(0x0412, 2);

struct Buffer {
  std::vector<uint32_t> words;
  explicit Buffer(size_t n = 8192) : words(n, kSentinel) {}
  IntelMemCommandWriter writer(size_t n) { return IntelMemCommandWriter(ArrayView<uint32_t>(words.data(), n)); }
  IntelMemCommandWriter writer() { return writer(words.size()); }
  bool untouched() const {
    for (uint32_t w : words)
      if (w != kSentinel) return false;
    return true;
  }
};

uint32_t opcode(uint32_t dw0) { return dw0 & 0xFFFF0000u; }

// Walks a batch: the MFX commands by their length field, MI_FLUSH_DW, MI_BATCH_BUFFER_END and MI_NOOP. Returns the headers.
std::vector<uint32_t> walk(const uint32_t* words, uint64_t count, bool* ok) {
  std::vector<uint32_t> headers;
  *ok = true;
  uint64_t i = 0;
  while (i < count) {
    const uint32_t dw0 = words[i];
    uint64_t length = 0;
    if ((dw0 >> 29) == 3) length = (dw0 & 0xFFFu) + 2u;
    else if ((dw0 & 0xFFC00000u) == 0x13000000u) length = (dw0 & 0x3Fu) + 2u;
    else if (dw0 == 0x05000000u || dw0 == 0) length = 1;
    else {
      *ok = false;
      return headers;
    }
    headers.push_back(dw0 == 0x05000000u || dw0 == 0 ? dw0 : opcode(dw0) | (dw0 & 0xFFC00000u));
    i += length;
  }
  *ok = i == count;
  return headers;
}

constexpr uint32_t kFlush = 0x13000000u;
constexpr uint32_t kPms = 0x70000000u, kSurf = 0x70010000u, kPipeBuf = 0x70020000u, kIndObj = 0x70030000u, kBsp = 0x70040000u,
                   kQm = 0x70070000u, kImg = 0x71000000u, kDirect = 0x71020000u, kSlice = 0x71030000u, kRefIdx = 0x71040000u,
                   kWeight = 0x71050000u, kAvcBsd = 0x71280000u, kMpeg2Pic = 0x73000000u, kMpeg2Bsd = 0x73280000u,
                   kJpegPic = 0x77000000u, kHuff = 0x77020000u, kJpegBsd = 0x77280000u, kEnd = 0x05000000u;

MfxSurface nv12(uint32_t address, uint32_t w, uint32_t h) {
  MfxSurface s;
  s.address = address;
  s.width = w;
  s.height = h;
  s.pitch = (w + 127u) & ~127u;
  s.format = mfx::kFormatPlanar420;
  s.interleave_chroma = true;
  s.cb_row = (h + 31u) & ~31u;
  return s;
}

// ---------------------------------------------------------------------------------------------------------- forms, sizes

void test_forms_and_sizes() {
  CHECK(mfx_form(kIvb) == MfxForm::Gen7);
  CHECK(mfx_form(kByt) == MfxForm::Gen7);
  CHECK(mfx_form(kHswA) == MfxForm::Gen75Short);
  CHECK(mfx_form(variant(0x0412, 0)) == MfxForm::Gen75Short);
  CHECK(mfx_form(kHsw) == MfxForm::Gen75Long);
  CHECK(mfx_form(variant(0x0412, 6)) == MfxForm::Gen75Long);

  MfxScratchSizes s;
  // 1920 x 1088: W = 120, H = 68.
  CHECK(mfx_scratch_sizes(MfxCodec::Avc, kIvb, 120, 68, false, &s));
  CHECK(s.intra_row == 8192 && s.deblocking_row == 32768 && s.bsd_mpc_row == 16384 && s.mpr_row == 16384);
  CHECK(s.direct_mv == ((120u * 69u * 64u + 4095u) & ~4095u) && s.direct_mv_bottom == s.direct_mv && s.bitplane == 0);
  CHECK(mfx_scratch_sizes(MfxCodec::Avc, kHsw, 120, 68, false, &s));
  CHECK(s.direct_mv == ((120u * 68u * 128u + 4095u) & ~4095u) && s.direct_mv_bottom == 0);
  CHECK(mfx_scratch_sizes(MfxCodec::Mpeg2, kIvb, 45, 36, false, &s));
  CHECK(s.bsd_mpc_row == 8192 && s.intra_row == 0 && s.deblocking_row == 0 && s.mpr_row == 0 && s.direct_mv == 0);
  CHECK(mfx_scratch_sizes(MfxCodec::Vc1, kHsw, 45, 36, true, &s));
  CHECK(s.intra_row == 4096 && s.deblocking_row == ((45u * 448u + 4095u) & ~4095u) && s.bsd_mpc_row == 8192);
  CHECK(s.bitplane == 4096 && s.direct_mv == 8192u * 36u && s.direct_mv_bottom == 8192u * 18u);
  CHECK(mfx_scratch_sizes(MfxCodec::Vc1, kHsw, 45, 35, false, &s) && s.direct_mv_bottom == 0 && s.bitplane == 4096);
  CHECK(mfx_scratch_sizes(MfxCodec::Jpeg, kIvb, 10, 10, false, &s));
  CHECK(s.intra_row == 0 && s.bsd_mpc_row == 0 && s.direct_mv == 0);
  CHECK(!mfx_scratch_sizes(MfxCodec::Avc, kIvb, 0, 10, false, &s));
  CHECK(!mfx_scratch_sizes(MfxCodec::Avc, kIvb, 257, 10, false, &s));
  CHECK(!mfx_scratch_sizes(MfxCodec::Avc, kIvb, 10, 257, false, &s));
  CHECK(mfx_scratch_sizes(MfxCodec::Avc, kIvb, 256, 256, false, &s));
}

// ---------------------------------------------------------------------------------------------------------- common commands

void test_common() {
  {
    Buffer b;
    auto w = b.writer();
    CHECK(mfx_flush(w) == MemStatus::Ok && w.count() == 4);
    CHECK(b.words[0] == (0x13000002u | (1u << 7)) && b.words[1] == 0 && b.words[2] == 0 && b.words[3] == 0);
    CHECK(mfx_batch_end(w) == MemStatus::Ok && w.count() == 6 && b.words[4] == kEnd && b.words[5] == 0);
    CHECK(mfx_batch_end(w) == MemStatus::Ok && w.count() == 8);
    Buffer c;
    auto w1 = c.writer();
    CHECK(w1.emit(1u));
    CHECK(mfx_batch_end(w1) == MemStatus::Ok && w1.count() == 2 && c.words[1] == kEnd && c.words[2] == kSentinel);
    Buffer d;
    auto w3 = d.writer(3);
    CHECK(mfx_flush(w3) == MemStatus::NoSpace && w3.count() == 0 && d.untouched());
  }
  {
    Buffer b;
    auto w = b.writer();
    CHECK(mfx_pipe_mode_select(w, mfx::kStandardAvc, true, false) == MemStatus::Ok && w.count() == 5);
    CHECK(b.words[0] == 0x70000003u && b.words[1] == ((1u << 17) | (1u << 9) | 2u) && b.words[2] == 0 && b.words[3] == 0 &&
          b.words[4] == 0);
    CHECK(mfx_pipe_mode_select(w, mfx::kStandardJpeg, false, true) == MemStatus::Ok && b.words[6] == ((1u << 17) | (1u << 8) | 3u));
    CHECK(mfx_pipe_mode_select(w, 4, false, true) == MemStatus::BadArgument);
    CHECK(mfx_pipe_mode_select(w, 0, true, true) == MemStatus::BadArgument);
    CHECK(mfx_pipe_mode_select(w, 0, false, false) == MemStatus::BadArgument);
    CHECK(w.count() == 10);
  }
  {
    Buffer b;
    auto w = b.writer();
    MfxSurface s = nv12(0x100000, 1920, 1080);
    s.cb_row = 1088;
    s.pitch = 2048;
    CHECK(mfx_surface_state(w, s) == MemStatus::Ok && w.count() == 6);
    CHECK(b.words[0] == 0x70010004u && b.words[1] == 0 && b.words[2] == ((1079u << 18) | (1919u << 4)));
    CHECK(b.words[3] == ((4u << 28) | (1u << 27) | (2047u << 3) | 3u) && b.words[4] == 1088 && b.words[5] == 0);
    // JPEG's three planes.
    MfxSurface j = s;
    j.interleave_chroma = false;
    j.format = mfx::kFormatPlanar422;
    j.cr_row = 1088 * 2;
    CHECK(mfx_surface_state(w, j) == MemStatus::Ok && b.words[9] == ((6u << 28) | (2047u << 3) | 3u) && b.words[10] == 1088 &&
          b.words[11] == 2176);
    MfxSurface bad = s;
    bad.address += 64;
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    bad = s;
    bad.pitch = 1984;
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    bad = s;
    bad.pitch = 1792;   // narrower than a row
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    bad = s;
    bad.cb_row = 1000;
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    bad = s;
    bad.cr_row = 4;
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    bad = s;
    bad.format = mfx::kFormatPlanar411;   // interleaved chroma is NV12 only
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    bad = j;
    bad.cr_row = 1088 + 500;   // overlaps the Cb plane
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    bad = s;
    bad.format = 7;
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    bad = s;
    bad.width = 4097;
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    bad = s;
    bad.address = 0xFFE00000u;   // runs past 4 GiB
    CHECK(check_mfx_surface(bad) == MemStatus::BadArgument);
    MfxSurface mono = s;
    mono.format = mfx::kFormatMonochrome;
    mono.interleave_chroma = false;
    mono.cb_row = 0;
    CHECK(check_mfx_surface(mono) == MemStatus::Ok);
    mono.cb_row = 1088;
    CHECK(check_mfx_surface(mono) == MemStatus::BadArgument);
    MfxSurface rgba = mono;
    rgba.cb_row = 0;
    rgba.format = mfx::kFormatR8g8b8a8;
    CHECK(check_mfx_surface(rgba) == MemStatus::BadArgument);   // 4 bytes per pixel do not fit a 2048-byte pitch
    rgba.pitch = 7680;
    CHECK(check_mfx_surface(rgba) == MemStatus::Ok);
  }
  for (MfxForm form : {MfxForm::Gen7, MfxForm::Gen75Short, MfxForm::Gen75Long}) {
    const bool lng = form == MfxForm::Gen75Long;
    Buffer b;
    auto w = b.writer();
    MfxPipeBuffers p;
    p.pre_deblocking = 0x100000;
    p.post_deblocking = 0x100000;
    p.intra_row = 0x200040;
    p.deblocking_row = 0x300000;
    for (uint32_t i = 0; i < 16; ++i) p.reference[i] = i == 3 ? 0 : 0x1000000u + i * 0x100000u;
    CHECK(mfx_pipe_buf_addr_state(w, form, p) == MemStatus::Ok);
    const uint32_t n = lng ? 61u : 24u;
    CHECK(w.count() == n && b.words[0] == (0x70020000u | (n - 2u)));
    std::vector<uint32_t> expect(n, 0);
    expect[0] = b.words[0];
    if (lng) {
      expect[1] = 0x100000;
      expect[4] = 0x100000;
      expect[13] = 0x200040;
      expect[16] = 0x300000;
      for (uint32_t i = 0; i < 16; ++i) expect[19 + 2 * i] = p.reference[i];
    } else {
      expect[1] = 0x100000;
      expect[2] = 0x100000;
      expect[5] = 0x200040;
      expect[6] = 0x300000;
      for (uint32_t i = 0; i < 16; ++i) expect[7 + i] = p.reference[i];
    }
    CHECK(memcmp(expect.data(), b.words.data(), n * 4u) == 0);
    p.reference[5] += 0x20;
    CHECK(mfx_pipe_buf_addr_state(w, form, p) == MemStatus::BadArgument && w.count() == n);

    CHECK(mfx_ind_obj_base_addr_state(w, form, 0x400000) == MemStatus::Ok);
    const uint32_t ni = lng ? 26u : 11u;
    CHECK(w.count() == n + ni && b.words[n] == (0x70030000u | (ni - 2u)) && b.words[n + 1] == 0x400000);
    for (uint32_t i = 2; i < ni; ++i) CHECK(b.words[n + i] == (i == (lng ? 4u : 2u) ? 0x80000000u : 0u));
    CHECK(mfx_ind_obj_base_addr_state(w, form, 0x400040) == MemStatus::BadArgument);
    CHECK(mfx_ind_obj_base_addr_state(w, form, 0) == MemStatus::BadArgument);

    const uint64_t at = w.count();
    CHECK(mfx_bsp_buf_base_addr_state(w, form, 0x500000, 0x600000, 0x700000) == MemStatus::Ok);
    const uint32_t nb = lng ? 10u : 4u;
    CHECK(w.count() == at + nb && b.words[at] == (0x70040000u | (nb - 2u)));
    if (lng) {
      CHECK(b.words[at + 1] == 0x500000 && b.words[at + 4] == 0x600000 && b.words[at + 7] == 0x700000);
      CHECK(b.words[at + 2] == 0 && b.words[at + 3] == 0 && b.words[at + 5] == 0 && b.words[at + 9] == 0);
    } else {
      CHECK(b.words[at + 1] == 0x500000 && b.words[at + 2] == 0x600000 && b.words[at + 3] == 0x700000);
    }
    CHECK(mfx_bsp_buf_base_addr_state(w, form, 0x500001, 0, 0) == MemStatus::BadArgument);
  }
  {
    Buffer b;
    auto w = b.writer();
    uint8_t m[64];
    for (uint32_t i = 0; i < 64; ++i) m[i] = uint8_t(i + 1);
    CHECK(mfx_qm_state(w, 3, ArrayView<const uint8_t>(m, 64)) == MemStatus::Ok && w.count() == 18);
    CHECK(b.words[0] == 0x70070010u && b.words[1] == 3 && b.words[2] == 0x04030201u && b.words[17] == 0x403F3E3Du);
    CHECK(mfx_qm_state(w, 0, ArrayView<const uint8_t>(m, 48)) == MemStatus::Ok && b.words[18 + 13] == 0x302F2E2Du &&
          b.words[18 + 14] == 0 && b.words[18 + 17] == 0);
    uint8_t big[65] = {};
    CHECK(mfx_qm_state(w, 0, ArrayView<const uint8_t>(big, 65)) == MemStatus::BadArgument);
    CHECK(mfx_qm_state(w, 4, ArrayView<const uint8_t>(m, 64)) == MemStatus::BadArgument);
  }
}

void test_zigzag() {
  const uint8_t first8[16] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5};
  CHECK(memcmp(kZigzag8x8, first8, 16) == 0);
  CHECK(kZigzag8x8[62] == 62 && kZigzag8x8[63] == 63 && kZigzag8x8[61] == 55 && kZigzag8x8[31] == 28 && kZigzag8x8[35] == 56);
  const uint8_t z4[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
  CHECK(memcmp(kZigzag4x4, z4, 16) == 0);
  bool seen[64] = {};
  for (uint8_t v : kZigzag8x8) seen[v] = true;
  for (bool s : seen) CHECK(s);
  uint8_t in[64], out[64];
  for (uint32_t i = 0; i < 64; ++i) in[i] = uint8_t(i);
  zigzag_to_raster_8x8(in, out);
  CHECK(out[0] == 0 && out[1] == 1 && out[8] == 2 && out[16] == 3 && out[9] == 4 && out[63] == 63);
  uint8_t in4[16], out4[16];
  for (uint32_t i = 0; i < 16; ++i) in4[i] = uint8_t(100 + i);
  zigzag_to_raster_4x4(in4, out4);
  CHECK(out4[4] == 102 && out4[8] == 103 && out4[15] == 115);
}

// ---------------------------------------------------------------------------------------------------------- AVC

AvcPicture hd_picture() {
  AvcPicture p;
  p.width_mbs = 120;
  p.height_mbs = 68;
  p.chroma_qp_index_offset = -2;
  p.second_chroma_qp_index_offset = 3;
  p.weighted_pred = true;
  p.weighted_bipred_idc = 1;
  p.cabac = true;
  p.reference = false;
  p.direct_8x8_inference = true;
  p.transform_8x8_mode = true;
  return p;
}

void test_avc_commands() {
  for (MfxForm form : {MfxForm::Gen7, MfxForm::Gen75Short, MfxForm::Gen75Long}) {
    Buffer b;
    auto w = b.writer();
    AvcPicture p = hd_picture();
    CHECK(avc_img_state(w, form, p) == MemStatus::Ok);
    const uint32_t n = form == MfxForm::Gen7 ? 16u : 17u;
    CHECK(w.count() == n && b.words[0] == (0x71000000u | (n - 2u)));
    CHECK(b.words[1] == 120u * 68u - 1u && b.words[2] == ((67u << 16) | 119u));
    CHECK(b.words[3] == ((3u << 24) | (0x1Eu << 16) | (1u << 12) | (1u << 10)));
    CHECK(b.words[4] == ((1u << 10) | (1u << 7) | (1u << 6) | (1u << 4) | (1u << 3) | (1u << 2)));
    for (uint32_t i = 5; i < n; ++i) CHECK(b.words[i] == 0);
  }
  {
    Buffer b;
    auto w = b.writer();
    AvcPicture p = hd_picture();
    p.frame_mbs_only = false;
    p.structure = AvcStructure::BottomField;
    CHECK(avc_img_state(w, MfxForm::Gen7, p) == MemStatus::Ok && ((b.words[3] >> 8) & 3u) == 3u && (b.words[4] & 7u) == 1u);
    p.structure = AvcStructure::Frame;
    p.mbaff = true;
    CHECK(avc_img_state(w, MfxForm::Gen7, p) == MemStatus::Ok && (b.words[16 + 3] >> 8 & 3u) == 0 && (b.words[16 + 4] & 7u) == 2u);
    AvcPicture bad = hd_picture();
    bad.structure = AvcStructure::TopField;   // fields need frame_mbs_only off
    CHECK(avc_img_state(w, MfxForm::Gen7, bad) == MemStatus::BadArgument);
    bad = hd_picture();
    bad.chroma_qp_index_offset = 13;
    CHECK(avc_img_state(w, MfxForm::Gen7, bad) == MemStatus::BadArgument);
    bad = hd_picture();
    bad.chroma_format_idc = 2;
    CHECK(avc_img_state(w, MfxForm::Gen7, bad) == MemStatus::BadArgument);
    bad = hd_picture();
    bad.width_mbs = 257;
    CHECK(avc_img_state(w, MfxForm::Gen7, bad) == MemStatus::BadArgument);
    bad = hd_picture();
    bad.frame_mbs_only = false;
    bad.height_mbs = 67;
    bad.mbaff = true;   // odd frame rows
    CHECK(avc_img_state(w, MfxForm::Gen7, bad) == MemStatus::BadArgument);
    CHECK(w.count() == 32);
  }
  // AVC_DIRECTMODE_STATE in both forms.
  AvcDirectMode d;
  d.slots[0] = {true, 0x2000000, 0x2100000, 10, 11};
  d.slots[5] = {true, 0x2200000, 0, -4, -3};
  d.current_top = 0x2300000;
  d.current_poc_top = 20;
  d.current_poc_bottom = 21;
  {
    Buffer b;
    auto w = b.writer();
    CHECK(avc_directmode_state(w, MfxForm::Gen7, d) == MemStatus::Ok && w.count() == 69 && b.words[0] == 0x71020043u);
    CHECK(b.words[1] == 0x2000000 && b.words[2] == 0x2100000 && b.words[11] == 0x2200000 && b.words[12] == 0x2200000);
    CHECK(b.words[3] == 0 && b.words[4] == 0 && b.words[33] == 0x2300000 && b.words[34] == 0x2300000);
    CHECK(b.words[35] == 10 && b.words[36] == 11 && b.words[45] == uint32_t(-4) && b.words[46] == uint32_t(-3) && b.words[37] == 0);
    CHECK(b.words[67] == 20 && b.words[68] == 21);
    CHECK(avc_directmode_state(w, MfxForm::Gen75Short, d) == MemStatus::Ok && w.count() == 138);
    CHECK(memcmp(&b.words[0], &b.words[69], 69 * 4) == 0);
  }
  {
    Buffer b;
    auto w = b.writer();
    CHECK(avc_directmode_state(w, MfxForm::Gen75Long, d) == MemStatus::Ok && w.count() == 71 && b.words[0] == 0x71020045u);
    CHECK(b.words[1] == 0x2000000 && b.words[2] == 0 && b.words[11] == 0x2200000 && b.words[12] == 0 && b.words[3] == 0);
    CHECK(b.words[33] == 0 && b.words[34] == 0x2300000 && b.words[35] == 0 && b.words[36] == 0);
    CHECK(b.words[37] == 10 && b.words[38] == 11 && b.words[47] == uint32_t(-4) && b.words[48] == uint32_t(-3));
    CHECK(b.words[69] == 20 && b.words[70] == 21);
    AvcDirectMode bad = d;
    bad.slots[2].used = true;   // a used slot without a buffer
    CHECK(avc_directmode_state(w, MfxForm::Gen75Long, bad) == MemStatus::BadArgument);
    bad = d;
    bad.current_top += 8;
    CHECK(avc_directmode_state(w, MfxForm::Gen7, bad) == MemStatus::BadArgument);
    const AvcDirectMode none;
    CHECK(avc_directmode_state(w, MfxForm::Gen7, none) == MemStatus::Ok);
    for (uint32_t i = 72; i < 71 + 69; ++i) CHECK(b.words[i] == 0);
  }
  // Reference entries and AVC_REF_IDX_STATE.
  {
    uint8_t e = 0;
    CHECK(avc_ref_idx_entry({3, false, true, false}, &e) && e == 0x26);
    CHECK(avc_ref_idx_entry({15, true, true, false}, &e) && e == 0x7E);
    CHECK(avc_ref_idx_entry({2, false, false, true}, &e) && e == 0x05);
    CHECK(avc_ref_idx_entry({2, true, false, false}, &e) && e == 0x44);
    CHECK(!avc_ref_idx_entry({16, false, true, false}, &e));
    CHECK(!avc_ref_idx_entry({1, false, true, true}, &e));
    CHECK(avc_ref_idx_missing() == 0x80);
    Buffer b;
    auto w = b.writer();
    uint8_t list[32];
    memset(list, 0xFF, sizeof list);
    list[0] = 0x26;
    list[1] = 0x80;
    list[5] = 0x7E;
    CHECK(avc_ref_idx_state(w, 1, list) == MemStatus::Ok && w.count() == 10 && b.words[0] == 0x71040008u && b.words[1] == 1);
    CHECK(b.words[2] == 0xFFFF8026u && b.words[3] == 0xFFFF7EFFu && b.words[9] == 0xFFFFFFFFu);
    CHECK(avc_ref_idx_state(w, 2, list) == MemStatus::BadArgument);
  }
  {
    Buffer b;
    auto w = b.writer();
    AvcWeightTable t;
    t.entry[0][0] = 64;
    t.entry[0][1] = -5;
    t.entry[0][2] = -128;
    t.entry[0][3] = 127;
    t.entry[0][4] = 1;
    t.entry[0][5] = -1;
    t.entry[31][5] = 7;
    CHECK(avc_weightoffset_state(w, 0, t) == MemStatus::Ok && w.count() == 98 && b.words[0] == 0x71050060u && b.words[1] == 0);
    CHECK(b.words[2] == 0xFFFB0040u && b.words[3] == 0x007FFF80u && b.words[4] == 0xFFFF0001u && b.words[97] == 0x00070000u);
    CHECK(b.words[5] == 0);
  }
  // AVC_SLICE_STATE and MFD_AVC_BSD_OBJECT.
  {
    Buffer b;
    auto w = b.writer();
    AvcPicture p = hd_picture();
    AvcSlice s;
    s.slice_type = 5;   // P (all slices of the picture P)
    s.first_mb = 250;   // row 2, column 10
    s.num_ref_idx_l0 = 3;
    s.num_ref_idx_l1 = 2;   // ignored for P
    s.luma_log2_weight_denom = 5;
    s.chroma_log2_weight_denom = 4;
    s.direct_spatial_mv_pred = true;
    s.disable_deblocking_filter_idc = 2;
    s.cabac_init_idc = 1;
    s.pic_init_qp = 30;
    s.slice_qp_delta = -3;
    s.slice_alpha_c0_offset_div2 = -2;
    s.slice_beta_offset_div2 = 3;
    s.data_offset = 0x1234;
    s.data_size = 500;
    s.header_bit_offset = 37;
    AvcSlice next = s;
    next.first_mb = 1000;   // row 8, column 40
    CHECK(avc_slice_state(w, p, s, &next, true) == MemStatus::Ok && w.count() == 11 && b.words[0] == 0x71030009u);
    CHECK(b.words[1] == 0 && b.words[2] == ((3u << 16) | (4u << 8) | 5u));
    CHECK(b.words[3] == ((1u << 29) | (2u << 27) | (1u << 24) | (27u << 16) | (3u << 8) | 0xEu));
    CHECK(b.words[4] == ((2u << 24) | (10u << 16) | 250u) && b.words[5] == ((8u << 16) | 40u) && b.words[6] == 0);
    for (uint32_t i = 7; i < 11; ++i) CHECK(b.words[i] == 0);
    // B slice, last: both counts, next row H, last flag; no reference bound forces both counts to 0.
    s.slice_type = 1;
    CHECK(avc_slice_state(w, p, s, nullptr, true) == MemStatus::Ok);
    CHECK(b.words[11 + 1] == 1 && b.words[11 + 2] == ((2u << 24) | (3u << 16) | (4u << 8) | 5u));
    CHECK(b.words[11 + 5] == (68u << 16) && b.words[11 + 6] == (1u << 19));
    CHECK(avc_slice_state(w, p, s, nullptr, false) == MemStatus::Ok && (b.words[22 + 2] >> 16) == 0);
    // SI counts as I: no references.
    s.slice_type = 4;
    CHECK(avc_slice_state(w, p, s, nullptr, true) == MemStatus::Ok && b.words[33 + 1] == 2 && (b.words[33 + 2] >> 16) == 0);
    // MBAFF: the vertical position doubled; field: the last slice's next row H / 2.
    AvcPicture mbaff = p;
    mbaff.frame_mbs_only = false;
    mbaff.mbaff = true;
    s.first_mb = 250;
    CHECK(avc_slice_state(w, mbaff, s, nullptr, true) == MemStatus::Ok && b.words[44 + 4] == ((4u << 24) | (10u << 16) | 250u));
    AvcPicture field = p;
    field.frame_mbs_only = false;
    field.structure = AvcStructure::TopField;
    CHECK(avc_slice_state(w, field, s, nullptr, true) == MemStatus::Ok && b.words[55 + 5] == (34u << 16));
    // Rejections: QP out of range, a slice outside the picture, the next slice not after it, a bad deblocking idc.
    AvcSlice bad = s;
    bad.slice_qp_delta = 30;
    CHECK(avc_slice_state(w, p, bad, nullptr, true) == MemStatus::BadArgument);
    bad = s;
    bad.first_mb = 120 * 68;
    CHECK(avc_slice_state(w, p, bad, nullptr, true) == MemStatus::BadArgument);
    bad = s;
    bad.first_mb = 120 * 34;   // inside the frame, outside the MBAFF pair range
    CHECK(avc_slice_state(w, mbaff, bad, nullptr, true) == MemStatus::BadArgument);
    CHECK(avc_slice_state(w, p, s, &s, true) == MemStatus::BadArgument);
    bad = s;
    bad.disable_deblocking_filter_idc = 3;
    CHECK(avc_slice_state(w, p, bad, nullptr, true) == MemStatus::BadArgument);
    bad = s;
    bad.slice_alpha_c0_offset_div2 = 7;
    CHECK(avc_slice_state(w, p, bad, nullptr, true) == MemStatus::BadArgument);
    bad = s;
    bad.num_ref_idx_l0 = 33;
    CHECK(avc_slice_state(w, p, bad, nullptr, true) == MemStatus::BadArgument);
    CHECK(w.count() == 66);

    // The bitstream object: CABAC rounds 37 up to 40; CAVLC keeps the bit.
    const uint64_t at = w.count();
    CHECK(avc_bsd_object(w, p, s, true) == MemStatus::Ok && w.count() == at + 6 && b.words[at] == 0x71280004u);
    CHECK(b.words[at + 1] == 500 && b.words[at + 2] == 0x1234 && b.words[at + 3] == 0);
    CHECK(b.words[at + 4] == ((5u << 16) | (1u << 7) | (1u << 3) | 0u) && b.words[at + 5] == 0);
    AvcPicture cavlc = p;
    cavlc.cabac = false;
    CHECK(avc_bsd_object(w, cavlc, s, false) == MemStatus::Ok && b.words[at + 6 + 4] == ((4u << 16) | (1u << 7) | 5u));
    bad = s;
    bad.data_size = 4;   // ends inside the header
    CHECK(avc_bsd_object(w, cavlc, bad, false) == MemStatus::BadArgument);
    bad = s;
    bad.data_offset = 1u << 29;
    CHECK(avc_bsd_object(w, cavlc, bad, false) == MemStatus::BadArgument);
  }
  // Phantom slices.
  {
    Buffer b;
    auto w = b.writer();
    AvcPicture p = hd_picture();
    CHECK(avc_phantom_head(w, p, 250) == MemStatus::Ok && w.count() == 17);
    CHECK(b.words[0] == 0x71030009u && b.words[5] == ((2u << 16) | 10u));
    for (uint32_t i = 1; i < 11; ++i) CHECK(i == 5 || b.words[i] == 0);
    CHECK(b.words[11] == 0x71280004u);
    for (uint32_t i = 12; i < 17; ++i) CHECK(b.words[i] == 0);
    CHECK(avc_phantom_head(w, p, 0) == MemStatus::BadArgument);
    CHECK(avc_phantom_head(w, p, 120 * 68) == MemStatus::BadArgument);
    CHECK(avc_phantom_tail(w, p) == MemStatus::Ok && w.count() == 34);
    CHECK(b.words[17 + 4] == ((68u << 24) | (120u * 68u)) && b.words[17 + 5] == 0 && b.words[17 + 6] == 0);
    AvcPicture field = p;
    field.frame_mbs_only = false;
    field.structure = AvcStructure::BottomField;
    CHECK(avc_phantom_tail(w, field) == MemStatus::Ok && b.words[34 + 4] == ((34u << 24) | (120u * 34u)));
    AvcPicture huge = p;
    huge.width_mbs = 256;
    huge.height_mbs = 200;   // 51200 macroblocks do not fit the 15-bit number
    CHECK(avc_phantom_tail(w, huge) == MemStatus::BadArgument);
    Buffer c;
    auto small = c.writer(16);
    CHECK(avc_phantom_head(small, p, 250) == MemStatus::NoSpace && small.count() == 0 && c.untouched());
  }
}

struct AvcFixture {
  AvcDecodeJob job;
  std::vector<AvcSlice> slices;
  AvcMatrices matrices;
};

AvcFixture avc_fixture(MfxForm form, uint32_t first_mb, bool deblock, uint32_t slice_type) {
  AvcFixture f;
  f.job.form = form;
  f.job.picture = hd_picture();
  f.job.output = nv12(0x01000000, 1920, 1080);
  f.job.bitstream = 0x02000000;
  f.job.intra_row = 0x02100000;
  f.job.deblocking_row = 0x02200000;
  f.job.bsd_mpc_row = 0x02300000;
  f.job.mpr_row = 0x02400000;
  f.job.reference[0] = 0x03000000;
  f.job.reference[1] = 0x04000000;
  f.job.direct.slots[0] = {true, 0x05000000, 0, 0, 1};
  f.job.direct.slots[1] = {true, 0x05100000, 0, 4, 5};
  f.job.direct.current_top = 0x05200000;
  for (uint32_t i = 0; i < 3; ++i) {
    AvcSlice s;
    s.slice_type = slice_type;
    s.first_mb = first_mb + i * 2000;
    s.num_ref_idx_l0 = 2;
    s.num_ref_idx_l1 = 1;
    s.disable_deblocking_filter_idc = deblock ? 0 : 1;
    s.data_offset = 100 + i * 1000;
    s.data_size = 900;
    s.header_bit_offset = 30 + i;
    memset(s.ref_list, 0xFF, sizeof s.ref_list);
    s.ref_list[0][0] = 0x20;
    s.ref_list[0][1] = 0x22;
    s.ref_list[1][0] = 0x22;
    f.slices.push_back(s);
  }
  for (uint32_t l = 0; l < 6; ++l)
    for (uint32_t i = 0; i < 16; ++i) f.matrices.list4x4[l][i] = uint8_t(l * 16 + i);
  for (uint32_t l = 0; l < 2; ++l)
    for (uint32_t i = 0; i < 64; ++i) f.matrices.list8x8[l][i] = uint8_t(100 + l * 64 + i);
  f.job.matrices = &f.matrices;
  f.job.slices = ArrayView<const AvcSlice>(f.slices.data(), f.slices.size());
  return f;
}

void test_avc_batch() {
  for (MfxForm form : {MfxForm::Gen7, MfxForm::Gen75Short, MfxForm::Gen75Long}) {
    for (uint32_t type : {0u, 1u, 2u}) {
      for (bool deblock : {false, true}) {
        for (uint32_t first : {0u, 250u}) {
          AvcFixture f = avc_fixture(form, first, deblock, type);
          const uint64_t body = avc_decode_dwords(f.job);
          CHECK(body != 0);
          Buffer b;
          auto w = b.writer();
          CHECK(build_avc_decode(w, f.job) == MemStatus::Ok);
          CHECK(w.count() == body + 1 || w.count() == body + 2);
          CHECK(w.count() % 2 == 0);
          bool ok = false;
          const std::vector<uint32_t> h = walk(b.words.data(), w.count(), &ok);
          CHECK(ok);
          std::vector<uint32_t> expect = {kFlush, kPms, kSurf, kPipeBuf, kBsp, kQm, kQm, kQm, kQm, kImg, kIndObj};
          if (first != 0) {
            expect.push_back(kSlice);
            expect.push_back(kAvcBsd);
          }
          for (uint32_t i = 0; i < 3; ++i) {
            expect.push_back(kDirect);
            if (type != 2) expect.push_back(kRefIdx);
            if (type == 1) expect.push_back(kRefIdx);
            if (type == 0 || type == 1) expect.push_back(kWeight);   // weighted_pred, weighted_bipred_idc 1
            if (type == 1) expect.push_back(kWeight);
            expect.push_back(kSlice);
            expect.push_back(kAvcBsd);
          }
          expect.push_back(kEnd);
          if (w.count() == body + 2) expect.push_back(0);
          CHECK(h == expect);
          // Step 1: the output the deblocking choice enables, and the pipe buffers name the surface twice.
          CHECK(((b.words[5] >> 9) & 1u) == (deblock ? 1u : 0u) && ((b.words[5] >> 8) & 1u) == (deblock ? 0u : 1u));
          CHECK(b.words[4 + 5 + 6 + 1] == 0x01000000u);
          // The matrices: 4x4 intra Y Cb Cr, then inter; DW2 of the first is list 0's first four entries.
          const uint32_t qm = 4 + 5 + 6 + (form == MfxForm::Gen75Long ? 61u : 24u) + (form == MfxForm::Gen75Long ? 10u : 4u);
          CHECK(b.words[qm] == 0x70070010u && b.words[qm + 1] == 0 && b.words[qm + 2] == 0x03020100u && b.words[qm + 13] == 0x2F2E2D2Cu);
          CHECK(b.words[qm + 18 + 1] == 1 && b.words[qm + 18 + 2] == 0x33323130u);
          CHECK(b.words[qm + 36 + 1] == 2 && b.words[qm + 36 + 2] == 0x67666564u && b.words[qm + 54 + 1] == 3);
          // NoSpace at every smaller room, with nothing written.
          for (uint64_t room = 0; room < w.count(); room += (room < 40 ? 1 : 37)) {
            Buffer c;
            auto small = c.writer(room);
            CHECK(build_avc_decode(small, f.job) == MemStatus::NoSpace && small.count() == 0 && c.untouched());
          }
          Buffer c;
          auto exact = c.writer(w.count());
          CHECK(build_avc_decode(exact, f.job) == MemStatus::Ok && memcmp(c.words.data(), b.words.data(), w.count() * 4) == 0);
        }
      }
    }
  }
  // No reference bound (an IDR after a reset): rule 8 forces the counts of a P slice to 0.
  {
    AvcFixture f = avc_fixture(MfxForm::Gen7, 0, true, 0);
    for (uint32_t& r : f.job.reference) r = 0;
    Buffer b;
    auto w = b.writer();
    CHECK(build_avc_decode(w, f.job) == MemStatus::Ok);
    bool ok = false;
    walk(b.words.data(), w.count(), &ok);
    CHECK(ok);
    for (uint64_t i = 0; i < w.count(); ++i)
      if (b.words[i] == 0x71030009u) CHECK((b.words[i + 2] >> 16) == 0);
  }
  // Without matrices and without the 8x8 transform: two flat QM states.
  {
    AvcFixture f = avc_fixture(MfxForm::Gen7, 0, true, 2);
    f.job.matrices = nullptr;
    f.job.picture.transform_8x8_mode = false;
    Buffer b;
    auto w = b.writer();
    CHECK(build_avc_decode(w, f.job) == MemStatus::Ok);
    const uint32_t qm = 4 + 5 + 6 + 24 + 4;
    CHECK(b.words[qm] == 0x70070010u && b.words[qm + 2] == 0x10101010u && b.words[qm + 13] == 0x10101010u && b.words[qm + 14] == 0);
    CHECK(b.words[qm + 18] == 0x70070010u && b.words[qm + 36] == 0x71000000u + 14u);
  }
  // The tail phantom follows the last slice.
  {
    AvcFixture f = avc_fixture(MfxForm::Gen75Long, 0, true, 2);
    f.job.tail_missing = true;
    Buffer b;
    auto w = b.writer();
    CHECK(build_avc_decode(w, f.job) == MemStatus::Ok);
    bool ok = false;
    const std::vector<uint32_t> h = walk(b.words.data(), w.count(), &ok);
    CHECK(ok && h.size() >= 4 && h[h.size() - (h.back() == 0 ? 3 : 2)] == kAvcBsd);
  }
  // Invalid jobs: nothing written.
  {
    AvcFixture base = avc_fixture(MfxForm::Gen7, 0, true, 1);
    std::vector<AvcFixture> bad(12, base);
    for (AvcFixture& f : bad) f.job.slices = ArrayView<const AvcSlice>(f.slices.data(), f.slices.size());
    bad[0].job.bitstream += 64;
    bad[1].job.intra_row = 0;
    bad[2].job.output.width = 1904;   // a whole macroblock column short
    bad[3].job.output.format = mfx::kFormatPlanar422;
    bad[4].job.direct.current_top = 0;
    bad[5].job.direct.slots[7].used = true;
    bad[6].slices[1].first_mb = bad[6].slices[0].first_mb;
    bad[7].slices[2].slice_type = 10;
    bad[8].job.slices = ArrayView<const AvcSlice>();
    bad[9].job.reference[4] = 0x100010;
    bad[10].job.picture.width_mbs = 0;
    bad[11].job.picture.height_mbs = 256;   // the last slice's next row (256) does not fit its 8-bit field
    bad[11].job.output = nv12(0x01000000, 1920, 4096);
    for (const AvcFixture& f : bad) {
      Buffer b;
      auto w = b.writer();
      CHECK(build_avc_decode(w, f.job) == MemStatus::BadArgument && w.count() == 0 && b.untouched());
    }
  }
  // Randomly broken slices: never a crash, either Ok with the predicted size or nothing written.
  srand(7);
  for (int round = 0; round < 3000; ++round) {
    AvcFixture f = avc_fixture(round % 3 == 0 ? MfxForm::Gen7 : round % 3 == 1 ? MfxForm::Gen75Short : MfxForm::Gen75Long, 0, true,
                               uint32_t(round % 3));
    AvcSlice& s = f.slices[size_t(rand() % 3)];
    switch (rand() % 8) {
      case 0: s.first_mb = uint32_t(rand()) % 9000; break;
      case 1: s.slice_qp_delta = rand() % 80 - 40; break;
      case 2: s.data_size = uint32_t(rand()) % 16; break;
      case 3: s.header_bit_offset = uint32_t(rand()) % 200; break;
      case 4: s.num_ref_idx_l0 = uint32_t(rand()) % 40; break;
      case 5: s.slice_type = uint32_t(rand()) % 12; break;
      case 6: f.job.picture.height_mbs = uint32_t(rand()) % 300; break;
      default: s.data_offset = uint32_t(rand()) << 8; break;
    }
    const uint64_t body = avc_decode_dwords(f.job);
    Buffer b;
    auto w = b.writer();
    const MemStatus st = build_avc_decode(w, f.job);
    if (st == MemStatus::Ok) {
      bool ok = false;
      walk(b.words.data(), w.count(), &ok);
      CHECK(ok && body != 0 && (w.count() == body + 1 || w.count() == body + 2));
    } else {
      CHECK(st == MemStatus::BadArgument && w.count() == 0 && b.untouched());
    }
  }
}

// ---------------------------------------------------------------------------------------------------------- MPEG-2

void test_mpeg2_commands() {
  Mpeg2Picture p;
  p.width_mbs = 45;
  p.height_mbs = 36;
  p.picture_coding_type = 3;
  p.f_code[0][0] = 2;
  p.f_code[0][1] = 3;
  p.f_code[1][0] = 4;
  p.f_code[1][1] = 5;
  p.intra_dc_precision = 2;
  p.top_field_first = true;
  p.frame_pred_frame_dct = true;
  p.concealment_motion_vectors = true;
  p.q_scale_type = true;
  p.intra_vlc_format = true;
  p.alternate_scan = true;
  for (const Gen7Variant* v : {&kIvb, &kHsw}) {
    Buffer b;
    auto w = b.writer();
    CHECK(mpeg2_pic_state(w, *v, p) == MemStatus::Ok && w.count() == 13 && b.words[0] == 0x7300000Bu);
    CHECK(b.words[1] == ((5u << 28) | (4u << 24) | (3u << 20) | (2u << 16) | (2u << 14) | (3u << 12) | (1u << 11) | (1u << 10) |
                         (1u << 9) | (1u << 8) | (1u << 7) | (1u << 6)));
    CHECK(b.words[2] == (3u << 9));
    CHECK(b.words[3] == ((v->hsw() ? 1u << 31 : 0u) | (35u << 16) | 44u));
    for (uint32_t i = 4; i < 13; ++i) CHECK(b.words[i] == 0);
    Mpeg2Picture bad = p;
    bad.f_code[1][0] = 0;
    CHECK(mpeg2_pic_state(w, *v, bad) == MemStatus::BadArgument);
    bad = p;
    bad.picture_structure = 0;
    CHECK(mpeg2_pic_state(w, *v, bad) == MemStatus::BadArgument);
    bad = p;
    bad.second_field = true;   // only a field picture has a second field
    CHECK(mpeg2_pic_state(w, *v, bad) == MemStatus::BadArgument);
  }
  // Reference slots.
  uint32_t r[16];
  constexpr uint32_t F = 0x100000, B = 0x200000, C = 0x300000;
  Mpeg2Picture q = p;
  q.picture_coding_type = 1;
  CHECK(mpeg2_reference_slots(q, 0, 0, C, r));
  for (uint32_t x : r) CHECK(x == 0);
  q.picture_coding_type = 2;
  CHECK(mpeg2_reference_slots(q, F, 0, C, r) && r[0] == F && r[1] == F && r[2] == 0 && r[3] == 0 && r[4] == 0);
  CHECK(!mpeg2_reference_slots(q, 0, 0, C, r));
  q.frame_pred_frame_dct = false;
  CHECK(mpeg2_reference_slots(q, F, 0, C, r) && r[2] == F && r[3] == F);
  q.picture_coding_type = 3;
  CHECK(mpeg2_reference_slots(q, F, B, C, r) && r[0] == F && r[1] == B && r[2] == F && r[3] == B && r[15] == 0);
  CHECK(!mpeg2_reference_slots(q, F, 0, C, r));
  // The second field of a P field pair: the current picture first in the opposite parity's pair.
  q.picture_coding_type = 2;
  q.picture_structure = 2;
  q.second_field = true;
  CHECK(mpeg2_reference_slots(q, F, 0, C, r) && r[0] == C && r[1] == F && r[2] == F && r[3] == F);
  q.picture_structure = 1;
  CHECK(mpeg2_reference_slots(q, F, 0, C, r) && r[0] == F && r[1] == F && r[2] == C && r[3] == F);
  CHECK(!mpeg2_reference_slots(q, F + 4, 0, C, r));

  // Field rows given in frame units.
  Mpeg2Picture field = p;
  field.picture_structure = 1;
  field.frame_pred_frame_dct = false;
  std::vector<Mpeg2Slice> s(3);
  s[0].vertical_position = 0;
  s[1].vertical_position = 1;
  s[2].vertical_position = 2;
  CHECK(!mpeg2_rows_in_frame_units(field, ArrayView<const Mpeg2Slice>(s.data(), 3)));
  CHECK(!mpeg2_rows_in_frame_units(p, ArrayView<const Mpeg2Slice>(s.data(), 3)));
  s[1].vertical_position = 2;
  s[2].vertical_position = 4;
  CHECK(mpeg2_rows_in_frame_units(field, ArrayView<const Mpeg2Slice>(s.data(), 3)));
  s[0].vertical_position = 5;
  s[1].vertical_position = 5;
  s[2].vertical_position = 18;   // the field has 18 rows
  CHECK(mpeg2_rows_in_frame_units(field, ArrayView<const Mpeg2Slice>(s.data(), 3)));
  s[2].vertical_position = 6;
  CHECK(!mpeg2_rows_in_frame_units(field, ArrayView<const Mpeg2Slice>(s.data(), 3)));

  // Slice length: Ivy Bridge stops at the next start code, Haswell does not.
  uint8_t bytes[64] = {};
  for (uint32_t i = 0; i < 64; ++i) bytes[i] = uint8_t(0x40 + i);
  bytes[30] = 0;
  bytes[31] = 0;
  bytes[32] = 1;
  Mpeg2Slice one;
  one.data_offset = 4;
  one.data_size = 50;
  one.mb_bit_offset = 13;   // first macroblock in byte 5 (data_offset + 1)
  uint32_t length = 0;
  const ConstByteView view(bytes, 64);
  CHECK(mpeg2_slice_length(kIvb, view, one, &length) && length == 30 - 5);
  CHECK(mpeg2_slice_length(kByt, view, one, &length) && length == 25);
  CHECK(mpeg2_slice_length(kHsw, view, one, &length) && length == 49);
  bytes[31] = 2;
  CHECK(mpeg2_slice_length(kIvb, view, one, &length) && length == 49);
  one.data_size = 61;   // past the buffer
  CHECK(!mpeg2_slice_length(kHsw, view, one, &length));
  one.data_size = 1;
  CHECK(!mpeg2_slice_length(kHsw, view, one, &length));   // ends before the first macroblock
}

struct Mpeg2Fixture {
  Mpeg2DecodeJob job;
  std::vector<Mpeg2Slice> slices;
  std::vector<uint8_t> bytes;
  uint8_t intra[64], non_intra[64];
};

Mpeg2Fixture mpeg2_fixture(const Gen7Variant& v, uint32_t type) {
  Mpeg2Fixture f;
  f.job.variant = &v;
  Mpeg2Picture& p = f.job.picture;
  p.width_mbs = 45;
  p.height_mbs = 36;
  p.picture_coding_type = type;
  f.job.output = nv12(0x01000000, 720, 576);
  f.job.bitstream = 0x02000000;
  f.job.bsd_mpc_row = 0x02100000;
  f.job.forward = 0x03000000;
  f.job.backward = 0x04000000;
  f.bytes.assign(36 * 100, 0x55);
  for (uint32_t row = 0; row < 36; ++row) {
    Mpeg2Slice s;
    s.data_offset = row * 100;
    s.data_size = 100;
    s.mb_bit_offset = 9 + row % 8;
    s.vertical_position = row;
    s.horizontal_position = row == 3 ? 10 : 0;   // row 2 runs into row 3's first 10 macroblocks
    s.quantiser_scale_code = 1 + row % 31;
    f.slices.push_back(s);
  }
  for (uint32_t i = 0; i < 64; ++i) {
    f.intra[i] = uint8_t(8 + i);
    f.non_intra[i] = uint8_t(16 + i);
  }
  f.job.intra_matrix = f.intra;
  f.job.non_intra_matrix = f.non_intra;
  f.job.bitstream_bytes = ConstByteView(f.bytes.data(), f.bytes.size());
  f.job.slices = ArrayView<const Mpeg2Slice>(f.slices.data(), f.slices.size());
  return f;
}

void test_mpeg2_batch() {
  for (const Gen7Variant* v : {&kIvb, &kByt, &kHswA, &kHsw}) {
    for (uint32_t type : {1u, 2u, 3u}) {
      Mpeg2Fixture f = mpeg2_fixture(*v, type);
      const uint64_t body = mpeg2_decode_dwords(f.job);
      CHECK(body != 0);
      Buffer b;
      auto w = b.writer();
      CHECK(build_mpeg2_decode(w, f.job) == MemStatus::Ok);
      CHECK((w.count() == body + 1 || w.count() == body + 2) && w.count() % 2 == 0);
      bool ok = false;
      const std::vector<uint32_t> h = walk(b.words.data(), w.count(), &ok);
      CHECK(ok);
      std::vector<uint32_t> expect = {kFlush, kPms, kSurf, kPipeBuf, kBsp, kMpeg2Pic, kQm, kQm, kIndObj};
      for (uint32_t i = 0; i < 36; ++i) expect.push_back(kMpeg2Bsd);
      expect.push_back(kEnd);
      if (w.count() == body + 2) expect.push_back(0);
      CHECK(h == expect);
      CHECK(b.words[5] == ((1u << 17) | (1u << 8) | 0u));
      const MfxForm form = mfx_form(*v);
      const uint32_t pipe = 4 + 5 + 6;
      const uint32_t ref0 = pipe + (form == MfxForm::Gen75Long ? 19u : 7u);
      const uint32_t step = form == MfxForm::Gen75Long ? 2u : 1u;
      CHECK(b.words[pipe + 1] == 0x01000000u);
      CHECK(b.words[ref0] == (type == 1 ? 0u : 0x03000000u));
      CHECK(b.words[ref0 + step] == (type == 1 ? 0u : type == 2 ? 0x03000000u : 0x04000000u));
      // The intra matrix in raster order: entry 1 of the zigzag (9) at position 1, entry 2 (10) at position 8.
      const uint64_t qm = pipe + (form == MfxForm::Gen75Long ? 61u : 24u) + (form == MfxForm::Gen75Long ? 10u : 4u) + 13u;
      CHECK(b.words[qm] == 0x70070010u && (b.words[qm + 2] & 0xFFFFu) == ((9u << 8) | 8u) && (b.words[qm + 4] & 0xFFu) == 10u);
      // The slices: row 2 has 45 + 10 macroblocks, row 3 starts at column 10; the last slice ends at row 36.
      uint64_t first = 0;
      for (uint64_t i = 0; i < w.count(); ++i)
        if (b.words[i] == 0x73280003u) {
          first = i;
          break;
        }
      const uint32_t* s2 = &b.words[first + 5 * 2];
      CHECK(s2[2] == 201u);
      CHECK(((s2[3] >> 8) & (v->hsw() ? 0xFFu : 0x7Fu)) == 55u && ((s2[3] >> 16) & 0x7Fu) == 2u && (s2[3] & 7u) == (11u & 7u));
      const uint32_t* s3 = &b.words[first + 5 * 3];
      CHECK((s3[3] >> 24) == 10u && ((s3[3] >> 8) & 0x7Fu) == 35u);
      const uint32_t* last = &b.words[first + 5 * 35];
      CHECK((last[3] & (1u << 5)) != 0 && (last[3] & (1u << 3)) != 0 && (s3[3] & (1u << 5)) == 0);
      CHECK((last[4] >> 24) == 1u + 35u % 31u);
      if (v->hsw()) {
        CHECK(((last[4] >> 8) & 0x1FFu) == 36u && (last[4] & 0xFFu) == 0);
        CHECK(((s2[4] >> 8) & 0x1FFu) == 3u && (s2[4] & 0xFFu) == 10u);
        CHECK(s2[1] == 100u - ((9u + 2u) >> 3));   // the whole remaining size
      } else {
        CHECK((last[4] & 0xFFFFFFu) == 0);
      }
      for (uint64_t room = 0; room < w.count(); room += 13) {
        Buffer c;
        auto small = c.writer(room);
        CHECK(build_mpeg2_decode(small, f.job) == MemStatus::NoSpace && small.count() == 0 && c.untouched());
      }
    }
  }
  // Ivy Bridge's slice length stops at a start code inside the slice; Haswell's does not.
  {
    Mpeg2Fixture f = mpeg2_fixture(kIvb, 1);
    f.bytes[500 + 40] = 0;
    f.bytes[500 + 41] = 0;
    f.bytes[500 + 42] = 1;
    Buffer b;
    auto w = b.writer();
    CHECK(build_mpeg2_decode(w, f.job) == MemStatus::Ok);
    uint64_t first = 0;
    for (uint64_t i = 0; i < w.count(); ++i)
      if (b.words[i] == 0x73280003u) {
        first = i;
        break;
      }
    const uint32_t skip = (9u + 5u) >> 3;
    CHECK(b.words[first + 5 * 5 + 1] == 40u - skip && b.words[first + 5 * 5 + 2] == 500u + skip);
    Mpeg2Fixture g = mpeg2_fixture(kHsw, 1);
    g.bytes = f.bytes;
    g.job.bitstream_bytes = ConstByteView(g.bytes.data(), g.bytes.size());
    Buffer c;
    auto wc = c.writer();
    CHECK(build_mpeg2_decode(wc, g.job) == MemStatus::Ok);
    for (uint64_t i = 0; i < wc.count(); ++i)
      if (c.words[i] == 0x73280003u) {
        CHECK(c.words[i + 5 * 5 + 1] == 100u - skip);
        break;
      }
  }
  // A field picture given in frame rows: every row halved, the picture ends at row 18.
  {
    Mpeg2Fixture f = mpeg2_fixture(kHsw, 3);
    f.job.picture.picture_structure = 2;
    f.job.picture.frame_pred_frame_dct = false;
    f.slices.resize(18);
    for (uint32_t i = 0; i < 18; ++i) {
      f.slices[i].vertical_position = 2 * i;
      f.slices[i].horizontal_position = 0;
    }
    f.job.slices = ArrayView<const Mpeg2Slice>(f.slices.data(), f.slices.size());
    Buffer b;
    auto w = b.writer();
    CHECK(build_mpeg2_decode(w, f.job) == MemStatus::Ok);
    uint64_t first = 0;
    for (uint64_t i = 0; i < w.count(); ++i)
      if (b.words[i] == 0x73280003u) {
        first = i;
        break;
      }
    CHECK(((b.words[first + 5 * 4 + 3] >> 16) & 0xFFu) == 4u && ((b.words[first + 5 * 4 + 3] >> 8) & 0xFFu) == 45u);
    CHECK(((b.words[first + 5 * 17 + 4] >> 8) & 0x1FFu) == 18u);
    // Bottom-field prediction slots filled (frame_pred_frame_dct 0).
    const uint32_t ref0 = 4 + 5 + 6 + 19;
    CHECK(b.words[ref0 + 4] == 0x03000000u && b.words[ref0 + 6] == 0x04000000u);
  }
  // Rejections.
  {
    Mpeg2Fixture base = mpeg2_fixture(kIvb, 2);
    std::vector<Mpeg2Fixture> bad(8, base);
    for (Mpeg2Fixture& f : bad) {
      f.job.slices = ArrayView<const Mpeg2Slice>(f.slices.data(), f.slices.size());
      f.job.bitstream_bytes = ConstByteView(f.bytes.data(), f.bytes.size());
    }
    bad[0].job.forward = 0;
    bad[1].slices[4].vertical_position = 3;   // not after the slice before it
    bad[2].slices[0].quantiser_scale_code = 0;
    bad[3].slices[35].data_size = 200;        // past the buffer
    bad[4].job.bsd_mpc_row = 0;
    bad[5].job.variant = nullptr;
    bad[6].slices[7].horizontal_position = 45;
    // Ivy Bridge's 7-bit macroblock count: a 160-macroblock row does not fit.
    bad[7].job.picture.width_mbs = 160;
    bad[7].job.output = nv12(0x01000000, 2560, 576);
    for (const Mpeg2Fixture& f : bad) {
      Buffer b;
      auto w = b.writer();
      CHECK(build_mpeg2_decode(w, f.job) == MemStatus::BadArgument && w.count() == 0 && b.untouched());
    }
  }
  srand(11);
  for (int round = 0; round < 2000; ++round) {
    Mpeg2Fixture f = mpeg2_fixture(round % 2 ? kIvb : kHsw, uint32_t(1 + round % 3));
    Mpeg2Slice& s = f.slices[size_t(rand() % 36)];
    switch (rand() % 5) {
      case 0: s.vertical_position = uint32_t(rand()) % 60; break;
      case 1: s.horizontal_position = uint32_t(rand()) % 60; break;
      case 2: s.mb_bit_offset = uint32_t(rand()) % 1000; break;
      case 3: s.data_offset = uint32_t(rand()) % 4000; break;
      default: f.bytes[size_t(rand()) % f.bytes.size()] = uint8_t(rand() % 3); break;
    }
    const uint64_t body = mpeg2_decode_dwords(f.job);
    Buffer b;
    auto w = b.writer();
    const MemStatus st = build_mpeg2_decode(w, f.job);
    if (st == MemStatus::Ok) {
      bool ok = false;
      walk(b.words.data(), w.count(), &ok);
      CHECK(ok && body != 0 && (w.count() == body + 1 || w.count() == body + 2));
    } else {
      CHECK(st == MemStatus::BadArgument && w.count() == 0 && b.untouched());
    }
  }
}

// ---------------------------------------------------------------------------------------------------------- JPEG

JpegWorkaround workaround() {
  JpegWorkaround wa;
  wa.surface = nv12(0x06000000, 16, 16);
  wa.slice = 0x06010000;
  wa.intra_row = 0x06020000;
  wa.bsd_mpc_row = 0x06030000;
  wa.mpr_row = 0x06040000;
  return wa;
}

void test_jpeg_commands() {
  uint32_t wb = 0, hb = 0;
  CHECK(jpeg_blocks(JpegSampling::Yuv400, 33, 17, &wb, &hb) && wb == 5 && hb == 3);
  CHECK(jpeg_blocks(JpegSampling::Yuv444, 8, 8, &wb, &hb) && wb == 1 && hb == 1);
  CHECK(jpeg_blocks(JpegSampling::Yuv422V2Y, 9, 9, &wb, &hb) && wb == 2 && hb == 2);
  CHECK(jpeg_blocks(JpegSampling::Yuv411, 33, 1, &wb, &hb) && wb == 8 && hb == 4);
  CHECK(jpeg_blocks(JpegSampling::Yuv420, 17, 16, &wb, &hb) && wb == 4 && hb == 2);
  CHECK(jpeg_blocks(JpegSampling::Yuv422H2Y, 1, 1, &wb, &hb) && wb == 2 && hb == 2);
  CHECK(jpeg_blocks(JpegSampling::Yuv422H4Y, 4096, 4096, &wb, &hb) && wb == 512 && hb == 512);
  CHECK(!jpeg_blocks(JpegSampling::Yuv420, 0, 16, &wb, &hb));
  CHECK(!jpeg_blocks(JpegSampling::Yuv420, 4097, 16, &wb, &hb));
  CHECK(!jpeg_blocks(JpegSampling(8), 16, 16, &wb, &hb));
  {
    Buffer b;
    auto w = b.writer();
    CHECK(jpeg_pic_state(w, JpegSampling::Yuv420, JpegRotation::Rotate270, 1920, 1080) == MemStatus::Ok && w.count() == 3);
    CHECK(b.words[0] == 0x77000001u && b.words[1] == (1u | (2u << 4)) && b.words[2] == ((135u << 16) | 239u));
    CHECK(jpeg_pic_state(w, JpegSampling::Yuv420, JpegRotation(4), 16, 16) == MemStatus::BadArgument);
  }
  {
    Buffer b;
    auto w = b.writer();
    JpegHuffmanTable t;
    for (uint32_t i = 0; i < 12; ++i) {
      t.dc_bits[i] = i == 1 ? 1 : i == 2 ? 5 : i < 9 && i > 2 ? 1 : 0;
      t.dc_values[i] = uint8_t(i);
    }
    for (uint32_t i = 0; i < 16; ++i) t.ac_bits[i] = uint8_t(i < 15 ? 10 : 12);
    for (uint32_t i = 0; i < 162; ++i) t.ac_values[i] = uint8_t(i + 1);
    CHECK(jpeg_huff_table_state(w, 1, t) == MemStatus::Ok && w.count() == 53 && b.words[0] == 0x77020033u && b.words[1] == 1);
    CHECK(b.words[2] == 0x01050100u && b.words[5] == 0x03020100u && b.words[7] == 0x0B0A0908u);
    CHECK(b.words[8] == 0x0A0A0A0Au && b.words[11] == 0x0C0A0A0Au && b.words[12] == 0x04030201u);
    CHECK(b.words[51] == 0xA09F9E9Du && b.words[52] == 0x0000A2A1u);
    JpegHuffmanTable over = t;
    over.ac_bits[15] = 13;   // 163 codes
    CHECK(jpeg_huff_table_state(w, 0, over) == MemStatus::BadArgument);
    over = t;
    over.dc_bits[0] = 4;   // 13 DC codes
    CHECK(jpeg_huff_table_state(w, 0, over) == MemStatus::BadArgument);
    CHECK(jpeg_huff_table_state(w, 2, t) == MemStatus::BadArgument);
  }
  {
    Buffer b;
    auto w = b.writer();
    JpegScan s;
    s.data_offset = 0x600;
    s.data_size = 0x12345;
    s.mcu_x = 7;
    s.mcu_y = 9;
    s.component_mask = 7;
    s.mcu_count = 8160;
    s.restart_interval = 12;
    CHECK(jpeg_bsd_object(w, s) == MemStatus::Ok && w.count() == 6 && b.words[0] == 0x77280004u);
    CHECK(b.words[1] == 0x12345 && b.words[2] == 0x600 && b.words[3] == ((7u << 16) | 9u));
    CHECK(b.words[4] == ((1u << 30) | (7u << 27) | 8160u) && b.words[5] == 12);
    s.component_mask = 2;
    CHECK(jpeg_bsd_object(w, s) == MemStatus::Ok && b.words[6 + 4] == ((2u << 27) | 8160u));
    s.component_mask = 0;
    CHECK(jpeg_bsd_object(w, s) == MemStatus::BadArgument);
    s.component_mask = 1;
    s.mcu_count = 1u << 26;
    CHECK(jpeg_bsd_object(w, s) == MemStatus::BadArgument);
    s.mcu_count = 1;
    s.mcu_x = 1u << 13;
    CHECK(jpeg_bsd_object(w, s) == MemStatus::BadArgument);
  }
  // The workaround picture of every form.
  for (MfxForm form : {MfxForm::Gen7, MfxForm::Gen75Short, MfxForm::Gen75Long}) {
    Buffer b;
    auto w = b.writer();
    const JpegWorkaround wa = workaround();
    CHECK(jpeg_workaround(w, form, wa) == MemStatus::Ok && w.count() == jpeg_workaround_dwords(form));
    bool ok = false;
    const std::vector<uint32_t> h = walk(b.words.data(), w.count(), &ok);
    CHECK(ok);
    const std::vector<uint32_t> expect = {kFlush, kPms, kSurf, kPipeBuf, kBsp, kQm, kQm, kImg, kIndObj, kDirect, kSlice, kAvcBsd};
    CHECK(h == expect);
    CHECK(b.words[5] == ((1u << 17) | (1u << 8) | 2u));
    CHECK(b.words[9 + 2] == ((15u << 18) | (15u << 4)));
    const bool lng = form == MfxForm::Gen75Long;
    const uint32_t pipe = 15;
    CHECK(b.words[pipe + 1] == 0x06000000u && b.words[pipe + (lng ? 13u : 5u)] == 0x06020000u &&
          b.words[pipe + (lng ? 4u : 2u)] == 0);
    const uint32_t bsp = pipe + (lng ? 61u : 24u);
    CHECK(b.words[bsp + 1] == 0x06030000u && b.words[bsp + (lng ? 4u : 2u)] == 0x06040000u);
    const uint32_t img = bsp + (lng ? 10u : 4u) + 36u;
    CHECK(b.words[img + 1] == 0 && b.words[img + 2] == 0 && b.words[img + 4] == ((1u << 10) | (1u << 7) | (1u << 2)));
    const uint32_t ind = img + (form == MfxForm::Gen7 ? 16u : 17u);
    CHECK(b.words[ind + 1] == 0x06010000u);
    const uint32_t direct = ind + (lng ? 26u : 11u);
    for (uint32_t i = 1; i < (lng ? 71u : 69u); ++i) CHECK(b.words[direct + i] == 0);
    const uint32_t slice = direct + (lng ? 71u : 69u);
    CHECK(b.words[slice + 1] == 2 && b.words[slice + 2] == 0 && b.words[slice + 3] == ((1u << 27) | (28u << 16)));
    CHECK(b.words[slice + 4] == 0 && b.words[slice + 5] == (1u << 16) && b.words[slice + 6] == (1u << 19));
    const uint32_t bsd = slice + 11;
    CHECK(b.words[bsd + 1] == 14 && b.words[bsd + 2] == 0 && b.words[bsd + 4] == ((5u << 16) | (1u << 7) | (1u << 3)));
    JpegWorkaround bad = wa;
    bad.surface = nv12(0x06000000, 32, 16);
    Buffer c;
    auto wc = c.writer();
    CHECK(jpeg_workaround(wc, form, bad) == MemStatus::BadArgument && c.untouched());
    bad = wa;
    bad.slice = 0x06010040;
    CHECK(jpeg_workaround(wc, form, bad) == MemStatus::BadArgument && c.untouched());
    auto small = c.writer(jpeg_workaround_dwords(form) - 1);
    CHECK(jpeg_workaround(small, form, wa) == MemStatus::NoSpace && c.untouched());
  }
  CHECK(kJpegWorkaroundSlice[0] == 0x65 && kJpegWorkaroundSlice[13] == 0x00);
}

struct JpegFixture {
  JpegDecodeJob job;
  std::vector<JpegScan> scans;
  uint8_t quant[3][64];
  JpegHuffmanTable tables[2];
};

JpegFixture jpeg_fixture(MfxForm form) {
  JpegFixture f;
  f.job.form = form;
  f.job.workaround = workaround();
  f.job.sampling = JpegSampling::Yuv420;
  f.job.width = 640;
  f.job.height = 480;
  MfxSurface o;
  o.address = 0x01000000;
  o.width = 640;
  o.height = 480;
  o.pitch = 640;
  o.format = mfx::kFormatPlanar420;
  o.interleave_chroma = false;
  o.cb_row = 480;
  o.cr_row = 480 + 256;
  f.job.output = o;
  f.job.bitstream = 0x02000000;
  for (uint32_t c = 0; c < 3; ++c) {
    for (uint32_t i = 0; i < 64; ++i) f.quant[c][i] = uint8_t(c * 64 + i);
    f.job.quant[c] = f.quant[c];
  }
  for (JpegHuffmanTable& t : f.tables) {
    t.dc_bits[1] = 2;
    t.ac_bits[3] = 4;
  }
  f.job.huffman[0] = &f.tables[0];
  f.job.huffman[1] = &f.tables[1];
  JpegScan s;
  s.data_offset = 0x300;
  s.data_size = 40000;
  s.component_mask = 7;
  s.mcu_count = 40 * 30;
  s.dc_table[1] = s.dc_table[2] = 1;
  s.ac_table[1] = s.ac_table[2] = 1;
  f.scans.push_back(s);
  f.job.scans = ArrayView<const JpegScan>(f.scans.data(), f.scans.size());
  return f;
}

void test_jpeg_batch() {
  for (MfxForm form : {MfxForm::Gen7, MfxForm::Gen75Short, MfxForm::Gen75Long}) {
    JpegFixture f = jpeg_fixture(form);
    const uint64_t body = jpeg_decode_dwords(f.job);
    CHECK(body != 0);
    Buffer b;
    auto w = b.writer();
    CHECK(build_jpeg_decode(w, f.job) == MemStatus::Ok && (w.count() == body + 1 || w.count() == body + 2));
    bool ok = false;
    const std::vector<uint32_t> h = walk(b.words.data(), w.count(), &ok);
    CHECK(ok);
    std::vector<uint32_t> expect = {kFlush, kPms, kSurf, kPipeBuf, kBsp, kQm, kQm, kImg, kIndObj, kDirect, kSlice, kAvcBsd,
                                    kFlush, kPms, kSurf, kPipeBuf, kJpegPic, kQm, kQm, kQm, kHuff, kHuff, kIndObj, kJpegBsd, kEnd};
    if (w.count() == body + 2) expect.push_back(0);
    CHECK(h == expect);
    const uint64_t jpeg = jpeg_workaround_dwords(form);
    CHECK(b.words[jpeg + 5] == ((1u << 17) | (1u << 8) | 3u));
    CHECK(b.words[jpeg + 9 + 3] == ((4u << 28) | (639u << 3) | 3u) && b.words[jpeg + 9 + 4] == 480 && b.words[jpeg + 9 + 5] == 736);
    const uint64_t pic = jpeg + 15 + (form == MfxForm::Gen75Long ? 61u : 24u);
    CHECK(b.words[pic] == 0x77000001u && b.words[pic + 2] == ((59u << 16) | 79u));
    // The Cb matrix (component 1) in raster order: entry 2 of the zigzag (66) at position 8.
    CHECK(b.words[pic + 3 + 18 + 1] == 1 && ((b.words[pic + 3 + 18 + 2 + 2]) & 0xFFu) == 66u);
    for (uint64_t room = 0; room < w.count(); room += 17) {
      Buffer c;
      auto small = c.writer(room);
      CHECK(build_jpeg_decode(small, f.job) == MemStatus::NoSpace && small.count() == 0 && c.untouched());
    }
  }
  // Monochrome with one table and one component.
  {
    JpegFixture f = jpeg_fixture(MfxForm::Gen7);
    f.job.sampling = JpegSampling::Yuv400;
    f.job.output.format = mfx::kFormatMonochrome;
    f.job.output.cb_row = f.job.output.cr_row = 0;
    f.job.quant[1] = f.job.quant[2] = nullptr;
    f.job.huffman[1] = nullptr;
    f.scans[0].component_mask = 1;
    f.scans[0].dc_table[1] = f.scans[0].dc_table[2] = 1;   // not selected: the missing table does not matter
    Buffer b;
    auto w = b.writer();
    CHECK(build_jpeg_decode(w, f.job) == MemStatus::Ok);
    bool ok = false;
    const std::vector<uint32_t> h = walk(b.words.data(), w.count(), &ok);
    CHECK(ok && h.size() >= 19 && h[16] == kJpegPic && h[17] == kQm && h[18] == kHuff && h[19] == kIndObj);
  }
  {
    JpegFixture base = jpeg_fixture(MfxForm::Gen75Long);
    std::vector<JpegFixture> bad(7, base);
    for (JpegFixture& f : bad) {
      f.job.scans = ArrayView<const JpegScan>(f.scans.data(), f.scans.size());
      for (uint32_t c = 0; c < 3; ++c) f.job.quant[c] = f.quant[c];
      f.job.huffman[0] = &f.tables[0];
      f.job.huffman[1] = &f.tables[1];
    }
    bad[0].job.huffman[1] = nullptr;          // selected by the Cb and Cr components
    bad[1].job.output.interleave_chroma = true;
    bad[2].job.output.format = mfx::kFormatMonochrome;   // not a 4:0:0 frame
    bad[3].job.workaround.intra_row = 0;
    bad[4].scans[0].dc_table[0] = 2;
    bad[5].job.width = 641;                   // larger than the surface
    bad[6].tables[0].ac_bits[0] = 200;        // more AC codes than values
    for (const JpegFixture& f : bad) {
      Buffer b;
      auto w = b.writer();
      CHECK(build_jpeg_decode(w, f.job) == MemStatus::BadArgument && w.count() == 0 && b.untouched());
    }
  }
}

// ---------------------------------------------------------------------------------------------------------- VC-1

constexpr uint32_t kVc1Pic = 0x72210000u, kVc1Pred = 0x72010000u, kVc1Dmv = 0x72020000u, kVc1Bsd = 0x72280000u;

uint32_t field(uint32_t word, uint32_t low, uint32_t high) { return (word >> low) & ((high - low == 31) ? 0xFFFFFFFFu : ((1u << (high - low + 1)) - 1u)); }

Vc1Picture vc1_full_picture() {
  Vc1Picture p;
  p.width_mbs = 45;
  p.height_mbs = 36;
  p.advanced = true;
  p.type = Vc1PictureType::B;
  p.fcm = Vc1Fcm::FieldBottomFirst;
  p.second_field = true;
  p.overlap = true;
  p.loop_filter = true;
  p.range_reduction = true;
  p.range_reduction_scale = true;
  p.interpolation = 9;
  p.sync_marker = true;
  p.rounding = true;
  p.implicit_quantizer = true;
  p.dmv_valid = true;
  p.b_scale_factor = 170;
  p.pq = 27;
  p.alt_pq = 19;
  p.condover = 3;
  p.pq_uniform = true;
  p.half_qp = true;
  p.alt_pq_config = 2;
  p.alt_pq_edge_mask = 0xA;
  p.extended_mv_range = 3;
  p.extended_dmv_range = 2;
  p.forward_distance = 5;
  p.backward_distance = 9;
  p.two_references = true;
  p.reference_bottom = true;
  p.fast_uvmc = true;
  p.four_mv_switch = true;
  p.unified_mv_mode = 2;
  p.cbp_table = 5;
  p.intra_dc_table = 1;
  p.chroma_ac_set = 2;
  p.luma_ac_set = 1;
  p.mb_mode_table = 6;
  p.mb_transform_type = true;
  p.picture_transform_type = 3;
  p.two_mv_table = 1;
  p.four_mv_table = 2;
  p.mv_table = 7;
  p.raw_fieldtx = p.raw_overflags = p.raw_skip = p.raw_forward = true;
  p.bitplane_present = true;
  return p;
}

void test_vc1_commands() {
  // MFD_VC1_LONG_PIC_STATE: every field at the companion's bit positions.
  {
    const Vc1Picture p = vc1_full_picture();
    Buffer b;
    auto w = b.writer();
    CHECK(vc1_pic_state(w, p) == MemStatus::Ok && w.count() == 6);
    const uint32_t* d = b.words.data();
    CHECK(d[0] == 0x72210004u);
    CHECK(field(d[1], 0, 7) == 44 && field(d[1], 16, 23) == 17);   // a field picture: 18 rows
    CHECK(field(d[2], 0, 0) == 1 && field(d[2], 3, 3) == 1 && field(d[2], 4, 4) == 1 && field(d[2], 5, 5) == 1 && field(d[2], 6, 6) == 1 &&
          field(d[2], 7, 7) == 1 && field(d[2], 8, 11) == 9 && field(d[2], 12, 12) == 1 && field(d[2], 13, 13) == 1 &&
          field(d[2], 14, 14) == 1 && field(d[2], 15, 15) == 1 && field(d[2], 24, 31) == 22);
    CHECK((d[2] & 0x00FF0006u) == 0);
    CHECK(field(d[3], 0, 7) == 170 && field(d[3], 8, 12) == 27 && field(d[3], 16, 20) == 19 && field(d[3], 24, 25) == 3 &&
          field(d[3], 26, 28) == 2 && field(d[3], 29, 30) == 3);
    CHECK(field(d[4], 0, 0) == 1 && field(d[4], 1, 1) == 1 && field(d[4], 2, 3) == 2 && field(d[4], 4, 7) == 0xA && field(d[4], 8, 9) == 3 &&
          field(d[4], 10, 11) == 2 && field(d[4], 16, 19) == 5 && field(d[4], 20, 23) == 9 && field(d[4], 24, 24) == 1 &&
          field(d[4], 25, 25) == 1 && field(d[4], 26, 26) == 1 && field(d[4], 27, 27) == 1 && field(d[4], 28, 29) == 2);
    CHECK(field(d[5], 0, 2) == 5 && field(d[5], 3, 3) == 1 && field(d[5], 4, 5) == 2 && field(d[5], 6, 7) == 1 && field(d[5], 8, 10) == 6 &&
          field(d[5], 11, 11) == 1 && field(d[5], 12, 13) == 3 && field(d[5], 16, 17) == 1 && field(d[5], 18, 19) == 2 &&
          field(d[5], 20, 22) == 7 && field(d[5], 24, 31) == 0xD5u);   // FIELDTX, OVERFLAGS, SKIPMB, FORWARDMB raw, the buffer present
    // A progressive frame: H rows; the bit plane pitch of an odd width.
    Vc1Picture q;
    q.width_mbs = 1;
    q.height_mbs = 256;
    Buffer c;
    auto wc = c.writer();
    CHECK(vc1_pic_state(wc, q) == MemStatus::Ok);
    CHECK(c.words[1] == (255u << 16) && field(c.words[2], 24, 31) == 0 && c.words[3] == 0 && c.words[4] == 0 && c.words[5] == 0);
    q.width_mbs = 256;
    q.fcm = Vc1Fcm::FieldTopFirst;
    q.height_mbs = 255;
    Buffer e;
    auto we = e.writer();
    CHECK(vc1_pic_state(we, q) == MemStatus::Ok);
    CHECK(e.words[1] == ((127u << 16) | 255u) && field(e.words[2], 24, 31) == 127 && field(e.words[3], 24, 25) == 2);
    // A skipped picture is written as P.
    Vc1Picture sk;
    sk.width_mbs = 4;
    sk.height_mbs = 4;
    sk.type = Vc1PictureType::Skipped;
    sk.bitplane_present = true;
    Buffer f;
    auto wf = f.writer();
    CHECK(vc1_pic_state(wf, sk) == MemStatus::Ok && field(f.words[3], 26, 28) == 1 && field(f.words[5], 31, 31) == 1);
    // Rejections.
    std::vector<Vc1Picture> bad(14, vc1_full_picture());
    bad[0].width_mbs = 0;
    bad[1].width_mbs = 257;
    bad[2].height_mbs = 257;
    bad[3].condover = 1;
    bad[4].pq = 32;
    bad[5].interpolation = 16;
    bad[6].alt_pq_edge_mask = 16;
    bad[7].forward_distance = 16;
    bad[8].mv_table = 8;
    bad[9].fcm = Vc1Fcm::Progressive;   // a second field of a frame
    bad[10].type = Vc1PictureType(5);
    bad[11] = sk;
    bad[11].loop_filter = true;
    bad[12] = sk;
    bad[12].bitplane_present = false;
    bad[13] = sk;
    bad[13].raw_skip = true;
    for (const Vc1Picture& v : bad) {
      Buffer g;
      auto wg = g.writer();
      CHECK(vc1_pic_state(wg, v) == MemStatus::BadArgument && wg.count() == 0 && g.untouched());
    }
    for (uint32_t room = 0; room < 6; ++room) {
      Buffer g;
      auto wg = g.writer(room);
      CHECK(vc1_pic_state(wg, p) == MemStatus::NoSpace && wg.count() == 0 && g.untouched());
    }
  }
  // VC1_PRED_PIPE_STATE.
  {
    Vc1PredPipe p;
    p.replication = 0xD;
    p.single_forward = 3;
    p.single_backward = 2;
    p.double_forward = 1;
    p.double_backward = 2;
    p.single_fwd = {{1, 2}, {3, 4}};
    p.double_fwd = {{5, 6}, {7, 8}};
    p.single_bwd = {{9, 10}, {11, 12}};
    p.double_bwd = {{13, 14}, {15, 63}};
    Buffer b;
    auto w = b.writer();
    CHECK(vc1_pred_pipe_state(w, p) == MemStatus::Ok && w.count() == 6);
    CHECK(b.words[0] == 0x72010004u);
    CHECK(b.words[1] == ((0xDu << 4) | (2u << 8) | (3u << 10) | (2u << 12) | (1u << 14)));
    CHECK(b.words[2] == (1u | (2u << 8) | (3u << 16) | (4u << 24)));
    CHECK(b.words[3] == (5u | (6u << 8) | (7u << 16) | (8u << 24)));
    CHECK(b.words[4] == (9u | (10u << 8) | (11u << 16) | (12u << 24)));
    CHECK(b.words[5] == (13u | (14u << 8) | (15u << 16) | (63u << 24)));
    Vc1PredPipe bad = p;
    bad.single_fwd.scale[1] = 64;
    Buffer c;
    auto wc = c.writer();
    CHECK(vc1_pred_pipe_state(wc, bad) == MemStatus::BadArgument && c.untouched());
    bad = p;
    bad.replication = 16;
    CHECK(vc1_pred_pipe_state(wc, bad) == MemStatus::BadArgument && c.untouched());
  }
  // VC1_DIRECTMODE_STATE: 3 dwords, 7 in the Haswell B0+ form.
  for (MfxForm form : {MfxForm::Gen7, MfxForm::Gen75Short, MfxForm::Gen75Long}) {
    Buffer b;
    auto w = b.writer();
    CHECK(vc1_directmode_state(w, form, 0x00100040u, 0x00200000u) == MemStatus::Ok);
    if (form == MfxForm::Gen75Long) {
      CHECK(w.count() == 7 && b.words[0] == 0x72020005u && b.words[1] == 0x00100040u && b.words[2] == 0 && b.words[3] == 0 &&
            b.words[4] == 0x00200000u && b.words[5] == 0 && b.words[6] == 0);
    } else {
      CHECK(w.count() == 3 && b.words[0] == 0x72020001u && b.words[1] == 0x00100040u && b.words[2] == 0x00200000u);
    }
    Buffer c;
    auto wc = c.writer();
    CHECK(vc1_directmode_state(wc, form, 0x00100020u, 0) == MemStatus::BadArgument && c.untouched());
    auto small = c.writer(form == MfxForm::Gen75Long ? 6 : 2);
    CHECK(vc1_directmode_state(small, form, 0, 0) == MemStatus::NoSpace && c.untouched());
  }
  // MFD_VC1_BSD_OBJECT (rule 5).
  {
    Vc1Slice s;
    s.data_offset = 1000;
    s.data_size = 300;
    s.mb_bit_offset = 8 * 13 + 5;
    s.start_row = 7;
    Buffer b;
    auto w = b.writer();
    CHECK(vc1_bsd_object(w, s, 256) == MemStatus::Ok && w.count() == 5);
    CHECK(b.words[0] == 0x72280003u && b.words[1] == 287u && b.words[2] == 1013u && b.words[3] == ((7u << 16) | 256u) && b.words[4] == 5u);
    Buffer c;
    auto wc = c.writer();
    CHECK(vc1_bsd_object(wc, s, 7) == MemStatus::BadArgument && c.untouched());
    CHECK(vc1_bsd_object(wc, s, 512) == MemStatus::BadArgument && c.untouched());
    Vc1Slice t = s;
    t.mb_bit_offset = 8 * 300;
    CHECK(vc1_bsd_object(wc, t, 8) == MemStatus::BadArgument && c.untouched());
    t = s;
    t.start_row = 256;
    CHECK(vc1_bsd_object(wc, t, 300) == MemStatus::BadArgument && c.untouched());
    t = s;
    t.data_size = 0;
    CHECK(vc1_bsd_object(wc, t, 8) == MemStatus::BadArgument && c.untouched());
  }
  // What the engine is given of a unit (rule 5).
  {
    // The engine's reading: from the first byte on, a 03 after two zeros (counted from there) followed by a byte below 4 is dropped.
    const auto engine_reads = [](const uint8_t* d, size_t n) {
      std::vector<uint8_t> o;
      for (size_t k = 0; k < n; ++k) {
        if (d[k] == 3 && k >= 2 && d[k - 1] == 0 && d[k - 2] == 0 && k + 1 < n && d[k + 1] < 4) continue;
        o.push_back(d[k]);
      }
      return o;
    };
    // SMPTE 421M E.2.1 on the whole unit (as the CPU decoder reads it).
    const auto unescape = [](const std::vector<uint8_t>& in) {
      if (in.size() < 4) return in;
      std::vector<uint8_t> o;
      for (size_t k = 0; k < in.size(); ++k) {
        if (in[k] == 3 && k >= 2 && in[k - 1] == 0 && in[k - 2] == 0 && k + 1 < in.size() && in[k + 1] < 4) {
          o.push_back(in[++k]);
          continue;
        }
        o.push_back(in[k]);
      }
      return o;
    };
    struct Case {
      std::vector<uint8_t> unit;
      uint32_t bits;
      bool advanced;
      std::vector<uint8_t> want;   // the bytes given (the bit offset is bits % 8)
    };
    const Case cases[] = {
        {{0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, 21, true, {0x33, 0x44, 0x55, 0x66}},
        {{0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, 3, true, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66}},
        // A prevention byte inside the header: the macroblock layer as stored.
        {{0x12, 0x00, 0x00, 0x03, 0x01, 0x77, 0x88, 0x99, 0xAA}, 8 * 4 + 2, true, {0x77, 0x88, 0x99, 0xAA}},
        // One in the macroblock layer: kept.
        {{0x12, 0x34, 0x00, 0x00, 0x03, 0x02, 0x99}, 8 * 1, true, {0x34, 0x00, 0x00, 0x03, 0x02, 0x99}},
        // Simple and Main profile: copied, whatever they hold.
        {{0x12, 0x00, 0x00, 0x03, 0x01, 0x77}, 8 * 3 + 1, false, {0x03, 0x01, 0x77}},
        // 00 00 03 followed by 4 or more is no prevention byte.
        {{0x12, 0x00, 0x00, 0x03, 0x04, 0x77}, 8 * 3, true, {0x03, 0x04, 0x77}},
        // A run of zeros into the first macroblock byte: the companion's rule would start the engine inside 00 00 03; the layer is
        // escaped afresh (the zeros before it are not seen).
        {{0x12, 0x34, 0x00, 0x00, 0x03, 0x02, 0x99}, 8 * 3 + 6, true, {0x00, 0x02, 0x99}},
        {{0x00, 0x00, 0x03, 0x00, 0x03, 0x01, 0x55}, 8 * 1, true, {0x00, 0x00, 0x03, 0x03, 0x01, 0x55}},
        // Units below 4 bytes have no prevention bytes.
        {{0x00, 0x00, 0x03}, 8 * 2, true, {0x03}},
    };
    for (const Case& c : cases) {
      std::vector<uint8_t> out(vc1_engine_unit_bound(c.unit.size()), 0xEE);
      uint32_t n = 0, off = 9;
      CHECK(vc1_engine_unit(ConstByteView(c.unit.data(), c.unit.size()), c.bits, c.advanced, ByteView(out.data(), out.size()), &n, &off));
      CHECK(off == c.bits % 8 && n == c.want.size() && std::equal(c.want.begin(), c.want.end(), out.begin()));
    }
    // Refusals: a position past the unit, no room.
    std::vector<uint8_t> u = {0x00, 0x00, 0x03, 0x00, 0x11};
    std::vector<uint8_t> out(16);
    uint32_t n = 0, off = 0;
    CHECK(!vc1_engine_unit(ConstByteView(u.data(), u.size()), 8 * 4, true, ByteView(out.data(), out.size()), &n, &off));
    CHECK(vc1_engine_unit(ConstByteView(u.data(), u.size()), 8 * 3, true, ByteView(out.data(), out.size()), &n, &off) && n == 1 && out[0] == 0x11);
    CHECK(!vc1_engine_unit(ConstByteView(u.data(), u.size()), 8 * 5, false, ByteView(out.data(), out.size()), &n, &off));
    CHECK(!vc1_engine_unit(ConstByteView(u.data(), u.size()), 0, true, ByteView(out.data(), 3), &n, &off));
    CHECK(!vc1_engine_unit(ConstByteView(u.data(), u.size()), 0, false, ByteView(out.data(), 4), &n, &off));
    // Truncated and bit-flipped units full of prevention sequences: the engine reads the unescaped unit from the macroblock's byte on.
    srand(5);
    int compared = 0;
    for (int round = 0; round < 6000; ++round) {
      std::vector<uint8_t> unit(size_t(1 + rand() % 24));
      for (uint8_t& b : unit) b = (rand() % 3 == 0) ? 0 : (rand() % 4 == 0) ? 3 : uint8_t(rand() % 6);
      if (rand() % 2) unit[size_t(rand()) % unit.size()] ^= uint8_t(1u << (rand() % 8));
      if (rand() % 3 == 0) unit.resize(size_t(1 + rand() % int(unit.size())));
      const std::vector<uint8_t> unescaped = unescape(unit);
      const uint32_t bits = uint32_t(rand()) % uint32_t(8 * unit.size() + 16);
      std::vector<uint8_t> given(vc1_engine_unit_bound(unit.size()));
      uint32_t written = 0, offset = 0;
      const bool ok = vc1_engine_unit(ConstByteView(unit.data(), unit.size()), bits, true, ByteView(given.data(), given.size()), &written, &offset);
      CHECK(ok == (bits / 8 < unescaped.size()));
      if (!ok) continue;
      ++compared;
      const std::vector<uint8_t> tail(unescaped.begin() + long(bits / 8), unescaped.end());
      CHECK(written <= given.size() && offset == bits % 8 && engine_reads(given.data(), written) == tail);
    }
    CHECK(compared > 1000);
  }
  // The bit plane buffer.
  {
    const std::vector<uint8_t> skip = {1, 0, 1, 0, 0, 1, 1, 1, 0}, mvtype = {0, 1, 1, 0, 0, 0, 1, 0, 1};
    ArrayView<const uint8_t> planes[3] = {ArrayView<const uint8_t>(), ArrayView<const uint8_t>(skip.data(), skip.size()),
                                          ArrayView<const uint8_t>(mvtype.data(), mvtype.size())};
    std::vector<uint8_t> out(6, 0xEE);
    CHECK(vc1_bitplane_pitch(3) == 2 && vc1_bitplane_pitch(4) == 2 && vc1_bitplane_pitch(1) == 1);
    CHECK(vc1_pack_bitplane(Vc1PictureType::P, 3, 3, planes, ByteView(out.data(), out.size())));
    // Row 0: mb 0 = skip (2), mb 1 = mvtype (4), mb 2 = both (6); row 1: 0, 0, 2; row 2: 6, 2, 4 (the even macroblock in the low nibble).
    CHECK(out[0] == 0x42 && out[1] == 0x06 && out[2] == 0x00 && out[3] == 0x02 && out[4] == 0x26 && out[5] == 0x04);
    std::vector<uint8_t> sk(4, 0xEE);
    CHECK(vc1_pack_bitplane(Vc1PictureType::Skipped, 3, 2, planes, ByteView(sk.data(), sk.size())));
    CHECK(sk[0] == 0x22 && sk[1] == 0x02 && sk[2] == 0x22 && sk[3] == 0x02);
    CHECK(!vc1_pack_bitplane(Vc1PictureType::P, 3, 3, planes, ByteView(out.data(), 5)));
    CHECK(!vc1_pack_bitplane(Vc1PictureType::P, 4, 3, planes, ByteView(out.data(), out.size())));   // the planes are too short
    CHECK(!vc1_pack_bitplane(Vc1PictureType::P, 0, 3, planes, ByteView(out.data(), out.size())));
  }
  // Step 4: the surface records and the prediction state.
  {
    Vc1SurfaceState anchor, current;
    vc1_begin_surface(anchor, Vc1PictureType::I, Vc1Fcm::Progressive, false);
    CHECK(anchor.valid && anchor.type_top == Vc1PictureType::I && anchor.type_bottom == Vc1PictureType::I && !anchor.interlaced);
    vc1_begin_surface(current, Vc1PictureType::P, Vc1Fcm::Progressive, false);
    Vc1IntensityCompensation ic;
    ic.scale[0] = ic.scale[1] = 40;
    ic.shift[0] = ic.shift[1] = 61;
    vc1_record_compensation(Vc1Fcm::Progressive, false, Vc1FieldReference{}, ic, &anchor, &current);
    CHECK(anchor.ic_count[0] == 1 && anchor.ic_count[1] == 1 && anchor.ic_scale[0][0] == 40 && anchor.ic_shift[1][0] == 61);
    CHECK(current.ic_count[0] == 0);
    Vc1PredPipe p = vc1_pred_pipe(Vc1PictureType::P, false, &anchor, nullptr);
    CHECK(p.single_forward == 1 && p.single_fwd.scale[0] == 40 && p.single_fwd.shift[0] == 61 && p.single_fwd.scale[1] == 0 && p.double_forward == 0 &&
          p.replication == 0 && p.single_backward == 0);
    p = vc1_pred_pipe(Vc1PictureType::B, false, &anchor, &current);
    CHECK(p.single_forward == 1 && p.single_backward == 0);
    p = vc1_pred_pipe(Vc1PictureType::I, false, &anchor, &current);
    CHECK(p.single_forward == 0 && p.single_fwd.scale[0] == 0);
    // An interlaced picture reads both fields' records and the replication of interlaced references.
    anchor.interlaced = true;
    p = vc1_pred_pipe(Vc1PictureType::B, true, &anchor, &anchor);
    CHECK(p.single_forward == 3 && p.single_backward == 3 && p.replication == 0xF && p.single_fwd.scale[1] == 40);
    // Re-decoding a surface clears its record; a second field keeps the first field's.
    vc1_begin_surface(anchor, Vc1PictureType::P, Vc1Fcm::FieldTopFirst, false);
    CHECK(anchor.ic_count[0] == 0 && anchor.type_top == Vc1PictureType::P && anchor.interlaced);
    anchor.ic_count[1] = 1;
    vc1_begin_surface(anchor, Vc1PictureType::I, Vc1Fcm::FieldTopFirst, true);
    CHECK(anchor.ic_count[1] == 1 && anchor.type_top == Vc1PictureType::P && anchor.type_bottom == Vc1PictureType::I);
    // Field pictures, one reference field: which field is compensated (the closest of a first field is the forward frame's last
    // field; of a second field its own first field).
    struct Case {
      Vc1Fcm fcm;
      bool second, other;
      uint32_t fields;
      int forward_top, forward_bottom, current_top, current_bottom;
    };
    const Case cases[] = {
        {Vc1Fcm::FieldTopFirst, false, false, 3, 0, 1, 0, 0},     // the forward bottom field
        {Vc1Fcm::FieldTopFirst, false, true, 3, 1, 0, 0, 0},      // the forward top field
        {Vc1Fcm::FieldBottomFirst, false, false, 3, 1, 0, 0, 0},
        {Vc1Fcm::FieldTopFirst, true, false, 3, 0, 0, 1, 0},      // a bottom second field: its own top field
        {Vc1Fcm::FieldTopFirst, true, true, 3, 0, 1, 0, 0},       // ... or the forward bottom field
        {Vc1Fcm::FieldBottomFirst, true, false, 3, 0, 0, 0, 1},   // a top second field: its own bottom field
        {Vc1Fcm::FieldBottomFirst, true, true, 3, 1, 0, 0, 0},
        {Vc1Fcm::FieldTopFirst, false, true, 2, 0, 0, 0, 0},      // the field read is not compensated
    };
    for (const Case& c : cases) {
      Vc1SurfaceState fwd, cur;
      fwd.valid = cur.valid = true;
      Vc1IntensityCompensation fic;
      fic.fields = c.fields;
      fic.scale[0] = 10;
      fic.scale[1] = 20;
      Vc1FieldReference refs;
      refs.reference_other = c.other;
      refs.top_field_first = c.fcm == Vc1Fcm::FieldTopFirst;
      vc1_record_compensation(c.fcm, c.second, refs, fic, &fwd, &cur);
      CHECK(int(fwd.ic_count[0]) == c.forward_top && int(fwd.ic_count[1]) == c.forward_bottom && int(cur.ic_count[0]) == c.current_top &&
            int(cur.ic_count[1]) == c.current_bottom);
      if (fwd.ic_count[1] == 1) CHECK(fwd.ic_scale[1][0] == 20);
      if (cur.ic_count[0] == 1) CHECK(cur.ic_scale[0][0] == 10);
    }
    // Two reference fields: both compensated fields are; a field compensated twice gets the double state, never a third.
    Vc1SurfaceState fwd, cur;
    fwd.valid = cur.valid = true;
    Vc1FieldReference two;
    two.two_references = true;
    Vc1IntensityCompensation fic;
    fic.scale[0] = 11;
    fic.scale[1] = 12;
    fic.shift[0] = 13;
    fic.shift[1] = 14;
    vc1_record_compensation(Vc1Fcm::FieldTopFirst, false, two, fic, &fwd, &cur);
    CHECK(fwd.ic_count[0] == 1 && fwd.ic_count[1] == 1);
    fic.scale[1] = 22;
    vc1_record_compensation(Vc1Fcm::FieldTopFirst, true, two, fic, &fwd, &cur);
    CHECK(fwd.ic_count[1] == 2 && fwd.ic_scale[1][1] == 22 && cur.ic_count[0] == 1 && cur.ic_scale[0][0] == 11);
    vc1_record_compensation(Vc1Fcm::FieldTopFirst, true, two, fic, &fwd, &cur);
    CHECK(fwd.ic_count[1] == 2);
    p = vc1_pred_pipe(Vc1PictureType::P, true, &fwd, nullptr);
    CHECK(p.single_forward == 3 && p.double_forward == 2 && p.double_fwd.scale[1] == 22 && p.single_fwd.shift[1] == 14);
    vc1_record_compensation(Vc1Fcm::Progressive, false, two, fic, nullptr, &cur);   // no forward surface: nothing
  }
}

struct Vc1Fixture {
  Vc1DecodeJob job;
  std::vector<Vc1Slice> slices;
};

Vc1Fixture vc1_fixture(MfxForm form, Vc1PictureType type) {
  Vc1Fixture f;
  Vc1DecodeJob& j = f.job;
  j.form = form;
  j.picture.width_mbs = 45;
  j.picture.height_mbs = 36;
  j.picture.advanced = true;
  j.picture.type = type;
  j.picture.loop_filter = type != Vc1PictureType::Skipped;
  j.picture.pq = 7;
  j.picture.bitplane_present = type == Vc1PictureType::Skipped || type == Vc1PictureType::P;
  j.output = nv12(0x02000000, 720, 576);
  j.bitstream = 0x01000000;
  j.intra_row = 0x01100000;
  j.deblocking_row = 0x01200000;
  j.bsd_mpc_row = 0x01300000;
  j.bitplane = j.picture.bitplane_present ? 0x01400000u : 0u;
  const bool inter = type == Vc1PictureType::P || type == Vc1PictureType::B || type == Vc1PictureType::Skipped;
  j.forward = inter ? 0x03000000u : 0u;
  j.backward = type == Vc1PictureType::B ? 0x04000000u : 0u;
  j.dmv_write = type == Vc1PictureType::P || type == Vc1PictureType::Skipped ? 0x05000000u : 0u;
  j.dmv_read = type == Vc1PictureType::B ? 0x06000000u : 0u;
  j.picture.dmv_valid = type == Vc1PictureType::B;
  for (uint32_t i = 0; i < 4; ++i) {
    Vc1Slice s;
    s.data_offset = i * 500;
    s.data_size = 500;
    s.mb_bit_offset = 8 * (i + 2) + i;
    s.start_row = i * 9;
    f.slices.push_back(s);
  }
  j.slices = ArrayView<const Vc1Slice>(f.slices.data(), f.slices.size());
  return f;
}

void test_vc1_batch() {
  for (MfxForm form : {MfxForm::Gen7, MfxForm::Gen75Short, MfxForm::Gen75Long}) {
    for (Vc1PictureType type : {Vc1PictureType::I, Vc1PictureType::P, Vc1PictureType::B, Vc1PictureType::BI, Vc1PictureType::Skipped}) {
      Vc1Fixture f = vc1_fixture(form, type);
      const uint64_t body = vc1_decode_dwords(f.job);
      CHECK(body != 0);
      Buffer b;
      auto w = b.writer();
      CHECK(build_vc1_decode(w, f.job) == MemStatus::Ok);
      CHECK((w.count() == body + 1 || w.count() == body + 2) && w.count() % 2 == 0);
      bool ok = false;
      const std::vector<uint32_t> h = walk(b.words.data(), w.count(), &ok);
      CHECK(ok);
      std::vector<uint32_t> expect = {kFlush, kPms, kSurf, kPipeBuf, kBsp, kVc1Pic, kVc1Pred, kVc1Dmv, kIndObj, kVc1Bsd, kVc1Bsd, kVc1Bsd, kVc1Bsd, kEnd};
      if (w.count() == body + 2) expect.push_back(0);
      CHECK(h == expect);
      // PIPE_MODE_SELECT: VC-1, decode, long format, VLD; the post-deblocking output with the loop filter (never for a skipped picture).
      const bool post = type != Vc1PictureType::Skipped;
      CHECK(b.words[5] == ((1u << 17) | (post ? 1u << 9 : 1u << 8) | 1u));
      const bool lng = form == MfxForm::Gen75Long;
      const uint32_t pipe = 4 + 5 + 6;
      CHECK(b.words[pipe + 1] == (post ? 0u : 0x02000000u) && b.words[pipe + (lng ? 4u : 2u)] == (post ? 0x02000000u : 0u));
      CHECK(b.words[pipe + (lng ? 13u : 5u)] == 0x01100000u && b.words[pipe + (lng ? 16u : 6u)] == 0x01200000u);
      // The references: forward 0 and 2, backward 1 and 3 (the forward one without one), repeated.
      const uint32_t ref0 = pipe + (lng ? 19u : 7u), step = lng ? 2u : 1u;
      const uint32_t fwd = f.job.forward, bwd = f.job.backward != 0 ? f.job.backward : f.job.forward;
      for (uint32_t i = 0; i < 16; ++i) CHECK(b.words[ref0 + step * i] == ((i & 1u) ? bwd : fwd));
      const uint32_t bsp = pipe + (lng ? 61u : 24u);
      CHECK(b.words[bsp + 1] == 0x01300000u && b.words[bsp + (lng ? 4u : 2u)] == 0 && b.words[bsp + (lng ? 7u : 3u)] == f.job.bitplane);
      const uint32_t pic = bsp + (lng ? 10u : 4u);
      CHECK(b.words[pic] == 0x72210004u && field(b.words[pic + 3], 26, 28) == (type == Vc1PictureType::Skipped ? 1u : uint32_t(type)));
      const uint32_t dmv = pic + 6 + 6;
      CHECK(b.words[dmv + 1] == f.job.dmv_write && b.words[dmv + (lng ? 4u : 2u)] == f.job.dmv_read);
      const uint32_t ind = dmv + (lng ? 7u : 3u);
      CHECK(b.words[ind + 1] == 0x01000000u && b.words[ind + (lng ? 4u : 2u)] == 0x80000000u);
      const uint32_t bsd = ind + (lng ? 26u : 11u);
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t* o = &b.words[bsd + 5 * i];
        const uint32_t header = i + 2;
        CHECK(o[0] == 0x72280003u && o[1] == 500u - header && o[2] == i * 500u + header && o[4] == i);
        CHECK(o[3] == ((i * 9u) << 16 | (i == 3 ? 36u : (i + 1) * 9u)));
      }
      for (uint64_t room = 0; room < w.count(); room += 7) {
        Buffer c;
        auto small = c.writer(room);
        CHECK(build_vc1_decode(small, f.job) == MemStatus::NoSpace && small.count() == 0 && c.untouched());
      }
    }
  }
  // A second field puts its own surface at its first field's reference place.
  {
    Vc1Fixture f = vc1_fixture(MfxForm::Gen7, Vc1PictureType::P);
    f.job.picture.fcm = Vc1Fcm::FieldTopFirst;
    f.job.picture.second_field = true;
    uint32_t slots[16];
    CHECK(vc1_reference_slots(f.job, slots));
    CHECK(slots[0] == 0x02000000u && slots[1] == 0x02000000u && slots[2] == 0x03000000u && slots[3] == 0x03000000u && slots[4] == 0x02000000u);
    f.job.picture.fcm = Vc1Fcm::FieldBottomFirst;
    CHECK(vc1_reference_slots(f.job, slots));
    CHECK(slots[0] == 0x03000000u && slots[2] == 0x02000000u && slots[3] == 0x02000000u);
    // A field picture's rows: the last unit ends at row 18.
    f.slices.resize(2);
    f.slices[1].start_row = 9;
    f.job.slices = ArrayView<const Vc1Slice>(f.slices.data(), f.slices.size());
    f.job.forward = 0;   // a P second field may read only its first field
    Buffer b;
    auto w = b.writer();
    CHECK(build_vc1_decode(w, f.job) == MemStatus::Ok);
    for (uint64_t i = 0; i < w.count(); ++i)
      if (b.words[i] == 0x72280003u && (b.words[i + 3] >> 16) == 9) CHECK((b.words[i + 3] & 0x1FFu) == 18);
  }
  // Rejections.
  {
    const Vc1Fixture base = vc1_fixture(MfxForm::Gen7, Vc1PictureType::B);
    std::vector<Vc1Fixture> bad(16, base);
    bad[0].job.forward = 0;
    bad[1].job.backward = 0;
    bad[2].job.bitstream = 0x01000040;
    bad[3].job.intra_row = 0;
    bad[4].job.bitplane = 0x01400000;          // a buffer the state does not say is present
    bad[5].slices[0].start_row = 1;            // the first unit starts at row 0
    bad[6].slices[2].start_row = 9;            // not after the unit before it
    bad[7].slices[3].start_row = 36;           // past the picture
    bad[8].slices[1].mb_bit_offset = 8 * 500;  // the header past the unit
    bad[9].job.output = nv12(0x02000000, 1280, 576);
    bad[10].job.output.address = 0x02000040;
    bad[11].job.picture.pq = 40;
    bad[12].job.pred.single_fwd.shift[0] = 64;
    bad[13].job.dmv_read = 0;                  // the direct MVs are said to be valid
    bad[14].job.picture.type = Vc1PictureType::Skipped;   // a skipped picture with the loop filter
    bad[15].job.dmv_write = 0x05000010;
    for (Vc1Fixture& f : bad) {
      f.job.slices = ArrayView<const Vc1Slice>(f.slices.data(), f.slices.size());
      Buffer b;
      auto w = b.writer();
      CHECK(vc1_decode_dwords(f.job) == 0 || build_vc1_decode(w, f.job) == MemStatus::BadArgument);
      CHECK(build_vc1_decode(w, f.job) == MemStatus::BadArgument && w.count() == 0 && b.untouched());
    }
  }
  srand(29);
  for (int round = 0; round < 3000; ++round) {
    Vc1Fixture f = vc1_fixture(round % 3 == 0 ? MfxForm::Gen7 : round % 3 == 1 ? MfxForm::Gen75Short : MfxForm::Gen75Long,
                               Vc1PictureType(round % 5));
    Vc1Slice& s = f.slices[size_t(rand() % 4)];
    switch (rand() % 6) {
      case 0: s.start_row = uint32_t(rand()) % 60; break;
      case 1: s.mb_bit_offset = uint32_t(rand()) % 5000; break;
      case 2: s.data_size = uint32_t(rand()) % 700; break;
      case 3: f.job.picture.pq = uint32_t(rand()) % 40; break;
      case 4: f.job.picture.height_mbs = uint32_t(rand()) % 300; break;
      default: f.job.picture.fcm = Vc1Fcm(rand() % 4); break;
    }
    const uint64_t body = vc1_decode_dwords(f.job);
    Buffer b;
    auto w = b.writer();
    const MemStatus st = build_vc1_decode(w, f.job);
    if (st == MemStatus::Ok) {
      bool ok = false;
      walk(b.words.data(), w.count(), &ok);
      CHECK(ok && body != 0 && (w.count() == body + 1 || w.count() == body + 2));
    } else {
      CHECK(st == MemStatus::BadArgument && w.count() == 0 && b.untouched());
    }
  }
}

}  // namespace

int main() {
  test_forms_and_sizes();
  test_common();
  test_zigzag();
  test_avc_commands();
  test_avc_batch();
  test_mpeg2_commands();
  test_mpeg2_batch();
  test_jpeg_commands();
  test_jpeg_batch();
  test_vc1_commands();
  test_vc1_batch();
  if (g_failed != 0) {
    printf("IntelGen7MfxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7MfxTest: all passed\n");
  return 0;
}
