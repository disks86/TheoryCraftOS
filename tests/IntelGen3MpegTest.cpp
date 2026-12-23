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

// MPEG-2 motion compensation (docs/Hardware/Intel/Gen3.MpegMC.md, H1 to H3): the surface layout and correction sizes (3, 6), every
// packet dword by dword against the bit positions of the document (literal shifts, not the generated constants), the block lengths and
// headers of 4.1 and 4.2, the client's macroblock rules (5.3, 4.3), the call sequence, and every refusal and every short batch with
// nothing written to the batch, the state memory or the correction buffer.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Mpeg.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}
const Chip k945 = chip_of(0x2772), k915 = chip_of(0x2582), k855 = chip_of(0x3582), kG33 = chip_of(0x29c2);

struct Batch {
  uint32_t space[4096] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  explicit Batch(uint32_t size = 4096) : w{ArrayView<uint32_t>(space, size)} {}
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> out;
    for (uint32_t d : w.written()) out.push_back(d);
    return out;
  }
};

uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

void test_layout() {
  MpegSurfaceLayout l;
  CHECK(mpeg_surface_layout(k945, 720, 576, &l) == Status::Ok);
  CHECK(l.luma_pitch == 1024 && l.chroma_pitch == 1024);
  CHECK(l.u_offset == 1024u * 576 && l.v_offset == l.u_offset + 1024u * 288 && l.bytes == l.v_offset + 1024u * 288);
  CHECK(mpeg_surface_layout(kG33, 352, 288, &l) == Status::Ok && l.luma_pitch == 1024 && l.chroma_pitch == 1024);
  CHECK(mpeg_surface_layout(k915, 352, 288, &l) == Status::Unsupported);   // 1: not offered before the 945 class
  CHECK(mpeg_surface_layout(k855, 352, 288, &l) == Status::Unsupported);
  CHECK(mpeg_surface_layout(k945, 736, 576, &l) == Status::BadArgument);
  CHECK(mpeg_surface_layout(k945, 720, 592, &l) == Status::BadArgument);
  CHECK(mpeg_surface_layout(k945, 0, 16, &l) == Status::BadArgument);
  CHECK(mpeg_surface_layout(k945, 24, 16, &l) == Status::BadArgument);
  CHECK(mpeg_surface_layout(k945, 16, 8, &l) == Status::BadArgument);
  for (uint32_t cbp = 0; cbp < 64; ++cbp) {
    uint32_t bits = 0;
    for (uint32_t b = 0; b < 6; ++b) bits += (cbp >> b) & 1;
    CHECK(mpeg_correction_bytes(static_cast<uint8_t>(cbp)) == 128 * bits);
  }
}

void test_packets() {
  {
    Batch b;
    CHECK(emit_mpeg_destination_variables(b.w, 45, MpegPictureType::B) == Status::Ok);
    CHECK(b.words() == (std::vector<uint32_t>{0x7d870001u, (0u << 30) | (1u << 16) | (1u << 12) | 45u, 3u << 1}));
    Batch c;
    CHECK(emit_mpeg_destination_variables(c.w, 0, MpegPictureType::I) == Status::BadArgument);
    CHECK(emit_mpeg_destination_variables(c.w, 128, MpegPictureType::I) == Status::BadArgument);
    CHECK(emit_mpeg_destination_variables(c.w, 1, static_cast<MpegPictureType>(0)) == Status::BadArgument);
    CHECK(c.w.count() == 0);
    for (uint32_t size = 0; size < 3; ++size) {
      Batch s(size);
      CHECK(emit_mpeg_destination_variables(s.w, 1, MpegPictureType::P) == Status::NoSpace && s.w.count() == 0);
    }
  }
  {
    Batch b;
    CHECK(emit_mpeg_set_origin(b.w, 44, 35) == Status::Ok);
    CHECK(b.words() == (std::vector<uint32_t>{0x7e800000u, (44u << 8) | 35u}));
    CHECK(emit_mpeg_set_origin(b.w, 128, 0) == Status::BadArgument && emit_mpeg_set_origin(b.w, 0, 128) == Status::BadArgument);
    Batch s(1);
    CHECK(emit_mpeg_set_origin(s.w, 0, 0) == Status::NoSpace && s.w.count() == 0);
  }
  MpegPicture frame;
  frame.type = MpegPictureType::B;
  MpegPicture field = frame;
  field.structure = MpegStructure::TopField;
  // Intra: one dword, DCT type in bit 5.
  {
    MpegMacroblock mb;
    mb.intra = true;
    mb.coded_block_pattern = 0x3f;
    mb.dct_field = true;
    Batch b;
    CHECK(emit_mpeg_macroblock(b.w, frame, mb) == Status::Ok);
    CHECK(emit_mpeg_macroblock(b.w, frame, (mb.dct_field = false, mb)) == Status::Ok);
    CHECK(b.words() == (std::vector<uint32_t>{0x7e080000u | (1u << 5), 0x7e080000u}));
    mb.coded_block_pattern = 0x3e;
    CHECK(emit_mpeg_macroblock(b.w, frame, mb) == Status::BadArgument);   // intra codes all six blocks
  }
  // Frame picture, frame prediction: two vectors, forward then backward.
  {
    MpegMacroblock mb;
    mb.forward = mb.backward = true;
    mb.motion_type = 2;
    mb.coded_block_pattern = 0x21;
    mb.field_select = 0xa;
    mb.dct_field = true;
    mb.mv[0][0][0] = -3;
    mb.mv[0][0][1] = 5;
    mb.mv[0][1][0] = 7;
    mb.mv[0][1][1] = -9;
    Batch b;
    CHECK(emit_mpeg_macroblock(b.w, frame, mb) == Status::Ok);
    const uint32_t d1 = (0x21u << 16) | (0xau << 12) | (2u << 8) | (1u << 5) | (1u << 2) | (1u << 1);
    CHECK(b.words() == (std::vector<uint32_t>{0x7e880000u + 2, d1, (5u << 16) | 0xfffdu, (0xfff7u << 16) | 7u}));
    // Pattern 0 takes the frame DCT type (4.3).
    mb.coded_block_pattern = 0;
    Batch c;
    CHECK(emit_mpeg_macroblock(c.w, frame, mb) == Status::Ok && ((c.words()[1] >> 5) & 1) == 0 && ((c.words()[1] >> 16) & 0x3f) == 0);
  }
  // Frame picture, field prediction: four vectors, vertical components halved with an arithmetic shift.
  {
    MpegMacroblock mb;
    mb.forward = true;
    mb.motion_type = 1;
    mb.mv[0][0][0] = 4;
    mb.mv[0][0][1] = -7;   // -> -4
    mb.mv[1][0][0] = -2;
    mb.mv[1][0][1] = 9;    // -> 4
    mb.mv[0][1][1] = -1;   // -> -1
    Batch b;
    CHECK(emit_mpeg_macroblock(b.w, frame, mb) == Status::Ok);
    const std::vector<uint32_t> got = b.words();
    CHECK(got.size() == 6 && got[0] == 0x7e880000u + 4);
    CHECK(got.size() == 6 && got[2] == ((0xfffcu << 16) | 4u) && got[3] == 0xffff0000u && got[4] == ((4u << 16) | 0xfffeu) && got[5] == 0);
    // The same macroblock in a field picture is field prediction: two vectors, not halved.
    Batch c;
    CHECK(emit_mpeg_macroblock(c.w, field, mb) == Status::Ok);
    CHECK(c.words().size() == 4 && c.words()[0] == 0x7e880000u + 2 && c.words()[2] == ((0xfff9u << 16) | 4u));
    // 16 x 8 in a field picture: four vectors, not halved.
    mb.motion_type = 2;
    Batch d;
    CHECK(emit_mpeg_macroblock(d.w, field, mb) == Status::Ok);
    CHECK(d.words().size() == 6 && d.words()[0] == 0x7e880000u + 4 && d.words()[4] == ((9u << 16) | 0xfffeu));
    for (uint32_t size = 0; size < 6; ++size) {
      Batch s(size);
      CHECK(emit_mpeg_macroblock(s.w, field, mb) == Status::NoSpace && s.w.count() == 0);
    }
  }
  // Dual prime: P pictures, forward only; halved in frame pictures.
  {
    MpegPicture p = frame;
    p.type = MpegPictureType::P;
    MpegMacroblock mb;
    mb.forward = true;
    mb.motion_type = 3;
    mb.mv[0][0][1] = 6;
    Batch b;
    CHECK(emit_mpeg_macroblock(b.w, p, mb) == Status::Ok && b.words().size() == 6 && b.words()[2] == (3u << 16));
    CHECK(emit_mpeg_macroblock(b.w, frame, mb) == Status::BadArgument);   // dual prime in a B picture
    mb.backward = true;
    CHECK(emit_mpeg_macroblock(b.w, p, mb) == Status::BadArgument);       // backward in a P picture
  }
  // Refusals.
  {
    Batch b;
    MpegMacroblock mb;
    mb.forward = true;
    MpegPicture i = frame;
    i.type = MpegPictureType::I;
    CHECK(emit_mpeg_macroblock(b.w, i, mb) == Status::BadArgument);   // a non-intra macroblock in an I picture
    MpegMacroblock none;
    CHECK(emit_mpeg_macroblock(b.w, frame, none) == Status::BadArgument);   // no direction
    mb.motion_type = 0;
    CHECK(emit_mpeg_macroblock(b.w, frame, mb) == Status::BadArgument);
    mb.motion_type = 4;
    CHECK(emit_mpeg_macroblock(b.w, frame, mb) == Status::BadArgument);
    mb.motion_type = 2;
    mb.coded_block_pattern = 0x40;
    CHECK(emit_mpeg_macroblock(b.w, frame, mb) == Status::BadArgument);
    mb.coded_block_pattern = 0;
    mb.field_select = 0x10;
    CHECK(emit_mpeg_macroblock(b.w, frame, mb) == Status::BadArgument);
    CHECK(b.w.count() == 0);
  }
}

void test_fixed_blocks() {
  uint32_t state[kMpegStateDwords] = {};
  CHECK(mpeg_fixed_blocks(ArrayView<uint32_t>(state)) == Status::Ok);
  // Sampler block: header length 6, samplers 0 and 1.
  CHECK(state[0] == (0x7d010000u | 6) && state[1] == 3);
  for (uint32_t s = 0; s < 2; ++s) {
    const uint32_t ss2 = state[2 + 3 * s], ss3 = state[3 + 3 * s], ss4 = state[4 + 3 * s];
    CHECK(((ss2 >> 20) & 3) == 0);                                      // no mip filter
    CHECK(((ss2 >> 17) & 7) == 1 && ((ss2 >> 14) & 7) == 1);           // linear magnification and minification
    CHECK(((ss2 >> 3) & 1) == 0 && ((ss2 >> 5) & 0x1ff) == 0);         // 2x anisotropy limit, LOD bias 0
    CHECK(((ss2 >> 4) & 1) == 0 && ((ss2 >> 22) & 0x1f) == 0);         // no shadow, base level 0
    CHECK(((ss3 >> 1) & 0xf) == s);                                    // texture map index
    CHECK(((ss3 >> 5) & 1) == 0);                                      // unnormalised coordinates
    CHECK(((ss3 >> 12) & 7) == 2 && ((ss3 >> 9) & 7) == 2 && ((ss3 >> 6) & 7) == 2);   // clamp (to the edge) on all three axes
    CHECK(((ss3 >> 24) & 0xff) == 0);                                  // minimum LOD 0
    (void)ss4;
  }
  // Program block: four programs with the retain bit, lengths 2, 14, 14, 29.
  const uint32_t lengths[4] = {2, 14, 14, 29};
  uint32_t at = 8;
  for (uint32_t length : lengths) {
    CHECK(state[at] == (0x7d050000u | (1u << 15) | length));
    at += 2 + length;   // the header and length + 1 dwords
  }
  CHECK(at == 8 + kMpegProgramBlockDwords);
  // Program 0: MOV_SAT oC, c0 (opcode 2 in bits 28:24, saturate bit 22, destination type 4 = OC in 21:19).
  CHECK(((state[9] >> 24) & 0x1f) == 2 && ((state[9] >> 22) & 1) == 1 && ((state[9] >> 19) & 7) == 4);
  // Constant block: header length 4, mask 1, c0 = 0.5.
  CHECK(state[75] == (0x7d060000u | 4) && state[76] == 1);
  for (uint32_t i = 0; i < 4; ++i) CHECK(state[77 + i] == fbits(0.5f));
  uint32_t small[kMpegStateDwords - kMpegStaticBlockDwords - kMpegMapBlockDwords - 1] = {};
  CHECK(mpeg_fixed_blocks(ArrayView<uint32_t>(small)) == Status::BadArgument);
}

struct Call {
  MpegPicture picture;
  uint32_t state[kMpegStateDwords] = {};
  std::vector<uint8_t> correction = std::vector<uint8_t>(kMpegCorrectionBufferBytes, 0xcd);
  Call(MpegPictureType type, MpegStructure structure, uint32_t w, uint32_t h) {
    picture.type = type;
    picture.structure = structure;
    picture.width = w;
    picture.height = h;
    picture.target.address = 0x01000000;
    picture.past.address = 0x02000000;
    picture.future.address = 0x03000000;
    picture.correction_address = 0x04000000;
    picture.correction = ArrayView<uint8_t>(correction.data(), correction.size());
    picture.state_address = 0x05000000;
    picture.state = ArrayView<uint32_t>(state);
    for (uint32_t& d : state) d = 0xdeadbeef;
  }
};

void test_picture() {
  // A B frame of 64 x 32 (4 x 2 macroblocks), three macroblocks from (2, 0).
  Call c(MpegPictureType::B, MpegStructure::Frame, 64, 32);
  std::vector<int16_t> blocks_a(64 * 2), blocks_c(64 * 6);
  for (uint32_t i = 0; i < blocks_a.size(); ++i) blocks_a[i] = static_cast<int16_t>(static_cast<int32_t>(i) - 100);
  for (uint32_t i = 0; i < blocks_c.size(); ++i) blocks_c[i] = static_cast<int16_t>(i * 37);
  MpegMacroblock mbs[3];
  mbs[0].x = 2;
  mbs[0].forward = true;
  mbs[0].coded_block_pattern = 0x24;
  mbs[0].blocks = ArrayView<const int16_t>(blocks_a.data(), blocks_a.size());
  mbs[1].x = 3;
  mbs[1].backward = true;
  mbs[1].motion_type = 1;
  mbs[2].x = 0;
  mbs[2].y = 1;
  mbs[2].intra = true;
  mbs[2].coded_block_pattern = 0x3f;
  mbs[2].blocks = ArrayView<const int16_t>(blocks_c.data(), blocks_c.size());
  Batch b;
  CHECK(emit_mpeg_picture(k945, b.w, c.picture, ArrayView<const MpegMacroblock>(mbs)) == Status::Ok);
  const std::vector<uint32_t> got = b.words();
  // Load state immediate 1 with S3 and S6 (header length 1).
  CHECK(got.size() == 3 + 8 + 5 + 2 + 4 + 6 + 1);
  if (got.size() != 3 + 8 + 5 + 2 + 4 + 6 + 1) return;
  CHECK(got[0] == (0x7d040000u | (1u << 7) | (1u << 10) | 1));
  CHECK(got[1] == 0x11111111u);
  CHECK(((got[2] >> 2) & 1) == 1 && ((got[2] >> 19) & 1) == 1 && ((got[2] >> 8) & 0xf) == 1 && ((got[2] >> 4) & 0xf) == 1);
  // Load indirect: dynamic, sampler, program, constants (length 6, memory select), then static and map (length 3).
  CHECK(got[3] == (0x7d070000u | (1u << 14) | (0x36u << 8) | 6));
  CHECK(got[4] == 0);
  CHECK(got[5] == (0x05000000u | 3) && got[6] == 7);
  CHECK(got[7] == (0x05000000u + 8 * 4 + 3) && got[8] == 66);
  CHECK(got[9] == (0x05000000u + 75 * 4 + 3) && got[10] == 5);
  CHECK(got[11] == (0x7d070000u | (1u << 14) | (0x09u << 8) | 3));
  CHECK(got[12] == (0x05000000u + 81 * 4 + 3) && got[13] == 16);
  CHECK(got[14] == (0x05000000u + 98 * 4 + 3) && got[15] == 23);
  // SET_ORIGIN at the first macroblock, then the commands.
  CHECK(got[16] == 0x7e800000u && got[17] == (2u << 8));
  CHECK(got[18] == 0x7e880000u + 2 && got[19] == ((0x24u << 16) | (2u << 8) | (1u << 1)));
  CHECK(got[22] == 0x7e880000u + 4 && got[23] == ((1u << 8) | (1u << 2)));
  CHECK(got[28] == 0x7e080000u);
  // The correction buffer: macroblock order, little-endian, the rest untouched.
  for (uint32_t i = 0; i < blocks_a.size(); ++i) {
    const uint16_t v = static_cast<uint16_t>(blocks_a[i]);
    CHECK(c.correction[2 * i] == (v & 0xff) && c.correction[2 * i + 1] == (v >> 8));
  }
  const uint32_t base = static_cast<uint32_t>(blocks_a.size() * 2);
  for (uint32_t i = 0; i < blocks_c.size(); ++i) {
    const uint16_t v = static_cast<uint16_t>(blocks_c[i]);
    CHECK(c.correction[base + 2 * i] == (v & 0xff) && c.correction[base + 2 * i + 1] == (v >> 8));
  }
  CHECK(c.correction[base + blocks_c.size() * 2] == 0xcd);
  // The static block: buffer info Y, U, V, destination variables, MPEG variables, correction buffer info.
  const uint32_t* s = c.state + 81;
  CHECK(s[0] == 0x7d8e0001u && ((s[1] >> 24) & 0xf) == 3 && s[2] == 0x01000000u);
  CHECK(s[3] == 0x7d8e0001u && ((s[4] >> 24) & 0xf) == 4 && ((s[4] >> 28) & 1) == 0 && s[5] == 0x01000000u + 1024 * 32);
  CHECK(s[6] == 0x7d8e0001u && ((s[7] >> 24) & 0xf) == 4 && ((s[7] >> 28) & 1) == 1 && s[8] == 0x01000000u + 1024 * 32 + 1024 * 16);
  CHECK(s[9] == 0x7d850000u && ((s[10] >> 20) & 0xf) == 8 && ((s[10] >> 16) & 0xf) == 8 && ((s[10] >> 8) & 0xf) == 0 && (s[10] & 3) == 0);
  CHECK(s[11] == 0x7d870001u && s[12] == ((1u << 16) | (1u << 12) | 4u) && s[13] == (3u << 1));
  CHECK((s[1] & 0xfffcu) == 1024 && (s[4] & 0xfffcu) == 1024 && (s[7] & 0xfffcu) == 1024);   // pitch bits 15:2 (dwords)
  CHECK(((s[1] >> 21) & 1) == 0 && ((s[1] >> 22) & 1) == 0);                                   // linear
  CHECK(s[14] == 0x7d8e0001u && s[15] == (5u << 24) && s[16] == 0x04000000u);
  // The map block: Y, U, V, each maps 0 (past) and 1 (future), retain bit.
  const uint32_t* m = c.state + 98;
  const uint32_t offsets[3] = {0, 1024 * 32, 1024 * 32 + 1024 * 16}, widths[3] = {64, 32, 32}, heights[3] = {32, 16, 16};
  for (uint32_t plane = 0; plane < 3; ++plane) {
    const uint32_t* p = m + 8 * plane;
    CHECK(p[0] == (0x7d000000u | (1u << 15) | 6) && p[1] == 3);
    CHECK(p[2] == 0x02000000u + offsets[plane] && p[5] == 0x03000000u + offsets[plane]);
    const uint32_t ms3 = ((heights[plane] - 1) << 21) | ((widths[plane] - 1) << 10) | (1u << 7);
    CHECK(p[3] == ms3 && p[6] == ms3);
    CHECK(p[4] == ((1024u / 4 - 1) << 21) && p[7] == p[4]);
  }

  // An I field picture: maps on the destination, line stride and offset for the bottom field, width in macroblocks.
  Call f(MpegPictureType::I, MpegStructure::BottomField, 64, 64);
  MpegMacroblock intra;
  intra.intra = true;
  intra.coded_block_pattern = 0x3f;
  intra.blocks = ArrayView<const int16_t>(blocks_c.data(), blocks_c.size());
  Batch fb;
  CHECK(emit_mpeg_picture(k945, fb.w, f.picture, ArrayView<const MpegMacroblock>(&intra, 1)) == Status::Ok);
  CHECK((f.state[81 + 10] & 3) == 3);
  CHECK(f.state[81 + 13] == (1u << 1));
  CHECK(f.state[98 + 2] == 0x01000000u && f.state[98 + 5] == 0x01000000u);
  // A P picture: both maps on the past picture.
  Call pp(MpegPictureType::P, MpegStructure::TopField, 64, 64);
  Batch pb;
  CHECK(emit_mpeg_picture(k945, pb.w, pp.picture, ArrayView<const MpegMacroblock>(&intra, 1)) == Status::Ok);
  CHECK((pp.state[81 + 10] & 3) == 2 && pp.state[98 + 2] == 0x02000000u && pp.state[98 + 5] == 0x02000000u);

  // Refusals and short batches: nothing written anywhere.
  auto untouched = [](const Call& call, const Batch& batch) {
    bool ok = batch.w.count() == 0;
    for (uint32_t d : call.state) ok = ok && d == 0xdeadbeef;
    for (uint8_t v : call.correction) ok = ok && v == 0xcd;
    return ok;
  };
  const uint32_t needed = static_cast<uint32_t>(got.size());
  for (uint32_t size = 0; size < needed; ++size) {
    Call r(MpegPictureType::B, MpegStructure::Frame, 64, 32);
    Batch s(size);
    CHECK(emit_mpeg_picture(k945, s.w, r.picture, ArrayView<const MpegMacroblock>(mbs)) == Status::NoSpace);
    CHECK(untouched(r, s));
  }
  struct Case {
    const char* what;
    void (*change)(Call&, MpegMacroblock (&)[3]);
    Status expected;
  };
  const Case cases[] = {
      {"gap in raster order", [](Call&, MpegMacroblock (&v)[3]) { v[1].x = 2; }, Status::BadArgument},
      {"past the picture", [](Call&, MpegMacroblock (&v)[3]) { v[0].x = 3; v[1].x = 4; }, Status::BadArgument},
      {"block count", [](Call&, MpegMacroblock (&v)[3]) { v[0].coded_block_pattern = 0x25; }, Status::BadArgument},
      {"macroblock rule", [](Call&, MpegMacroblock (&v)[3]) { v[1].backward = false; }, Status::BadArgument},
      {"correction view", [](Call& c, MpegMacroblock (&)[3]) { c.picture.correction = c.picture.correction.first(1000); }, Status::BadArgument},
      {"state view", [](Call& c, MpegMacroblock (&)[3]) { c.picture.state = c.picture.state.first(10); }, Status::BadArgument},
      {"state address", [](Call& c, MpegMacroblock (&)[3]) { c.picture.state_address = 0x05000002; }, Status::BadArgument},
      {"surface address", [](Call& c, MpegMacroblock (&)[3]) { c.picture.future.address = uint64_t{1} << 29; }, Status::BadArgument},
      {"field height", [](Call& c, MpegMacroblock (&)[3]) { c.picture.structure = MpegStructure::TopField; c.picture.height = 48; }, Status::BadArgument},
      {"field rows", [](Call& c, MpegMacroblock (&v)[3]) { c.picture.structure = MpegStructure::TopField; v[2].y = 1; }, Status::BadArgument},
      {"size", [](Call& c, MpegMacroblock (&)[3]) { c.picture.width = 736; }, Status::BadArgument},
  };
  for (const Case& k : cases) {
    Call r(MpegPictureType::B, MpegStructure::Frame, 64, 32);
    MpegMacroblock v[3] = {mbs[0], mbs[1], mbs[2]};
    k.change(r, v);
    Batch s;
    const Status got_status = emit_mpeg_picture(k945, s.w, r.picture, ArrayView<const MpegMacroblock>(v));
    if (got_status != k.expected || !untouched(r, s)) printf("case %s\n", k.what);
    CHECK(got_status == k.expected);
    CHECK(untouched(r, s));
  }
  {
    Call r(MpegPictureType::B, MpegStructure::Frame, 64, 32);
    Batch s;
    CHECK(emit_mpeg_picture(k915, s.w, r.picture, ArrayView<const MpegMacroblock>(mbs)) == Status::Unsupported && untouched(r, s));
    CHECK(emit_mpeg_picture(k945, s.w, r.picture, ArrayView<const MpegMacroblock>()) == Status::BadArgument && untouched(r, s));
  }
  // The correction data of one call must fit 512 KiB: 683 intra macroblocks need 524,544 bytes.
  {
    Call r(MpegPictureType::I, MpegStructure::Frame, 720, 576);
    std::vector<MpegMacroblock> many(683, intra);
    for (uint32_t i = 0; i < many.size(); ++i) {
      many[i].x = static_cast<uint8_t>(i % 45);
      many[i].y = static_cast<uint8_t>(i / 45);
    }
    Batch s;
    CHECK(emit_mpeg_picture(k945, s.w, r.picture, ArrayView<const MpegMacroblock>(many.data(), many.size())) == Status::BadArgument);
    CHECK(untouched(r, s));
    many.pop_back();   // 682 fit
    CHECK(emit_mpeg_picture(k945, s.w, r.picture, ArrayView<const MpegMacroblock>(many.data(), many.size())) == Status::Ok);
  }
}

}  // namespace

int main() {
  test_layout();
  test_packets();
  test_fixed_blocks();
  test_picture();
  if (g_failed) {
    printf("IntelGen3MpegTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3MpegTest: all checks passed\n");
  return 0;
}
