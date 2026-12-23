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

// The class 0x3174 command and data buffers of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md section 13): the object methods in the
// push buffer, the macroblock and motion-vector words of each picture and motion form worked out by hand from "Decoding a picture",
// the IDCT and MC data layouts, all-or-nothing writes, and the command-list validator on hand-built lists, every truncated prefix and
// every bit flip of an encoded list.
#include <stdio.h>
#include <vector>
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30MpegStream.hpp"

using namespace hardware::nv_nv30;
namespace mf = hardware::nv_memfifo;

namespace {

uint32_t le32(const std::vector<uint8_t>& d, size_t at) {
  return uint32_t{d[at]} | uint32_t{d[at + 1]} << 8 | uint32_t{d[at + 2]} << 16 | uint32_t{d[at + 3]} << 24;
}

struct Buffers {
  explicit Buffers(size_t command_words = 256, size_t data_bytes = 8192) : commands(command_words, 0xdeadbeef), data(data_bytes, 0xee) {}
  Nv30MpegStream stream() { return Nv30MpegStream(ArrayView<uint32_t>(commands.data(), commands.size()), ByteView(data.data(), data.size())); }
  std::vector<uint32_t> commands;
  std::vector<uint8_t> data;
};

Nv30MpegPicture frame_picture() {
  Nv30MpegPicture p;
  p.width = 320;
  p.height = 240;
  p.surface = 2;
  p.past = 1;
  p.future = 3;
  return p;
}

void methods() {
  mf::NvMemFifoChip chip{};
  CHECK(mf::nvmf_describe_chip(0x40, &chip));
  std::vector<uint32_t> buffer(64, 0);
  mf::NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  Nv30MpegObjectSetup s;
  s.object = 0xbeef3174;
  s.dma_command = 0xd0000001;
  s.dma_data = 0xd0000002;
  s.dma_image = 0xd0000003;
  s.pitch = 384;
  s.width = 384;
  s.height = 256;
  CHECK(nv30_mpeg_push_setup(push, 1, s) == Nv30Status::Ok);
  const uint32_t subc = 1u << 13;
  const uint32_t one = 1u << 18;
  const uint32_t expected[] = {one | subc | 0x0000, 0xbeef3174, one | subc | 0x0190, 0xd0000001, one | subc | 0x01a0, 0xd0000002,
                               one | subc | 0x01b0, 0xd0000003, one | subc | 0x0160, 0x10180,    one | subc | 0x0164, 0x01000180,
                               one | subc | 0x0310, 0,          one | subc | 0x0314, 1};
  CHECK(push.size() == 16);
  for (uint32_t i = 0; i < 16 && i < push.size(); ++i) CHECK(buffer[i] == expected[i]);
  CHECK(nv30_mpeg_push_surface(push, 1, 7, 0x100000, 0x118000) == Nv30Status::Ok);
  CHECK(buffer[16] == (one | subc | 0x0238) && buffer[17] == 0x100000 && buffer[18] == (one | subc | 0x023c) && buffer[19] == 0x118000);
  CHECK(nv30_mpeg_push_execute(push, 1, 0x40, 0x80, 0x1000, 0x200) == Nv30Status::Ok);
  CHECK(buffer[20] == (one | subc | 0x0380) && buffer[21] == 0x40 && buffer[23] == 0x80 && buffer[25] == 0x1000 && buffer[27] == 0x200);
  CHECK(buffer[28] == (one | subc | 0x0394) && buffer[29] == 1);
  // Arguments outside the fields.
  Nv30MpegObjectSetup bad = s;
  bad.pitch = 0x2000;
  CHECK(nv30_mpeg_push_setup(push, 1, bad) == Nv30Status::BadArgument);
  bad.pitch = 100;
  CHECK(nv30_mpeg_push_setup(push, 1, bad) == Nv30Status::BadArgument);
  bad = s;
  bad.width = 0x10000;
  CHECK(nv30_mpeg_push_setup(push, 1, bad) == Nv30Status::BadArgument);
  CHECK(nv30_mpeg_push_setup(push, 8, s) == Nv30Status::BadArgument);
  CHECK(nv30_mpeg_push_surface(push, 1, 8, 0, 0) == Nv30Status::BadArgument);
  CHECK(nv30_mpeg_push_execute(push, 1, 0, 0, 0, 0) == Nv30Status::BadArgument);
  CHECK(nv30_mpeg_push_execute(push, 1, 2, 4, 0, 0) == Nv30Status::BadArgument);
  CHECK(push.size() == 30);
  // A push buffer too small for the group: nothing of it stays.
  std::vector<uint32_t> small(10, 0);
  mf::NvMemFifoPushWriter tight(chip, ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(nv30_mpeg_push_setup(tight, 0, s) == Nv30Status::OutOfMemory);
  CHECK(tight.size() == 0 && !tight.failed());
  CHECK(nv30_mpeg_push_execute(tight, 0, 0, 4, 0, 0) == Nv30Status::Ok);
}

void intra_idct() {
  Buffers b;
  Nv30MpegStream s = b.stream();
  std::vector<int16_t> blocks(kNv30MpegMacroblockValues, 0);
  blocks[0] = 100;     // Y0 DC
  blocks[5] = -3;      // Y0 raster index 5
  blocks[64 + 7] = 9;  // Y1 has a value but is not coded: ignored
  Nv30MpegMacroblock mb;
  mb.mb_x = 1;
  mb.mb_y = 2;
  mb.intra = true;
  mb.cbp = 0x24;       // Y0 and Y3 coded (Y3 without non-zero values)
  mb.blocks = ArrayView<const int16_t>(blocks.data(), blocks.size());
  CHECK(s.begin_batch());
  CHECK(s.macroblock(frame_picture(), mb) == Nv30Status::Ok);
  // Commands: DATA_SETUP at word 0, then luma header and coordinates, chroma header and coordinates (worked by hand from step 3).
  CHECK(s.command_bytes() == 6 * 4);
  CHECK(b.commands[0] == 0x720000c0 && b.commands[1] == 0);
  CHECK(b.commands[2] == 0x9f290000);   // CBP 0x3f >> 2, surface 2, frame picture, single run, odd column
  CHECK(b.commands[3] == 0xa0020010);   // X 16, Y 32
  CHECK(b.commands[4] == 0x8c290000);   // chroma CBP 3
  CHECK(b.commands[5] == 0xa0010010);   // X 16, Y 16
  // Data: Y0 two words, then one word 1 for each of the five others (uncoded blocks of an intra macroblock, and coded Y3 with zeros).
  CHECK(s.data_bytes() == 7 * 4);
  CHECK(le32(b.data, 0) == 0x00640000);
  CHECK(le32(b.data, 4) == 0xfffd000b);
  for (uint32_t i = 2; i < 7; ++i) CHECK(le32(b.data, 4 * i) == 1);
  CHECK(b.data[28] == 0xee);   // nothing written beyond
  // The next batch starts at the data position in words.
  CHECK(s.begin_batch());
  CHECK(b.commands[6] == 0x720000c0 && b.commands[7] == 7);
  CHECK(s.sync());
  CHECK(b.commands[8] == 0x70000001);
  Nv30MpegCheck check;
  CHECK(nv30_mpeg_check_commands(s.words(), {320, 240, 64}, &check));
  CHECK(check.macroblock_headers == 2 && check.vector_headers == 0);
  s.restart();
  CHECK(s.command_bytes() == 0 && s.data_bytes() == 0);
}

void inter_frame() {
  Buffers b;
  Nv30MpegStream s = b.stream();
  std::vector<int16_t> blocks(kNv30MpegMacroblockValues, 0);
  Nv30MpegMacroblock mb;
  mb.mb_x = 2;
  mb.mb_y = 1;
  mb.cbp = 0x01;
  mb.motion = Nv30MpegMotion::Frame;
  mb.forward = true;
  mb.vectors[0][0] = {5, -3, false};
  mb.blocks = ArrayView<const int16_t>(blocks.data(), blocks.size());
  CHECK(s.macroblock(frame_picture(), mb) == Nv30Status::Ok);
  // Step 4, frame motion: one vector, half-MB and frame bits; luma (5, -3) has both half-pel bits, source (32 + 2, 16 - 2).
  const uint32_t expected[] = {0xd7180000, 0xe000e022,  // luma MV, coords (34, 14)
                               0x90298000, 0xa0010020,  // luma MB: even column, CBP 0, X 32, Y 16
                               0xc7180000, 0xe0007022,  // chroma MV: (3, -1) halved up, source (32 + 2, 8 - 1)
                               0x84298000, 0xa0008020}; // chroma MB: CBP 1, Y 8
  CHECK(s.command_bytes() == sizeof(expected));
  for (uint32_t i = 0; i < 8; ++i) CHECK(b.commands[i] == expected[i]);
  CHECK(s.data_bytes() == 4 && le32(b.data, 0) == 1);   // Cr coded, no coefficient
  Nv30MpegCheck check;
  CHECK(nv30_mpeg_check_commands(s.words(), {320, 240, 1}, &check));
  CHECK(check.macroblock_headers == 2 && check.vector_headers == 2);
  // Field motion in a frame picture, both directions: two vectors per direction, the second flagged, field selects as "bottom".
  s.restart();
  mb.motion = Nv30MpegMotion::Field;
  mb.backward = true;
  mb.vectors[0][0] = {4, 6, false};
  mb.vectors[1][0] = {-2, 3, true};
  mb.vectors[0][1] = {0, 0, true};
  mb.vectors[1][1] = {1, 1, false};
  CHECK(s.macroblock(frame_picture(), mb) == Nv30Status::Ok);
  CHECK(s.command_bytes() == 20 * 4);
  CHECK(b.commands[0] == 0xd2110000);   // forward v0: two vectors, ref 1, (4, 6 -> 3): Y half-pel
  CHECK(b.commands[1] == 0xe0012022);   // (32 + 2, 16 + (3 & ~1))
  CHECK(b.commands[2] == 0xd2930000);   // forward v1: second, bottom, (-2, 3 -> 1): Y half-pel
  CHECK(b.commands[3] == 0xe001001f);   // (32 - 1, 16 + 0)
  CHECK(b.commands[4] == 0xd8330000);   // backward v0: ref 3, bottom, backward
  CHECK(b.commands[6] == 0xdcb10000);   // backward v1: second, X half-pel, (1, 1 -> 0)
  CHECK(b.commands[8] == 0x90298000);
  CHECK(nv30_mpeg_check_commands(s.words(), {320, 240, 1}, &check));
  CHECK(check.vector_headers == 8);
}

void field_picture() {
  Buffers b;
  Nv30MpegStream s = b.stream();
  std::vector<int16_t> blocks(kNv30MpegMacroblockValues, 0);
  blocks[4 * 64 + 63] = 2;   // Cb, last raster index
  Nv30MpegPicture p = frame_picture();
  p.frame_picture = false;
  p.bottom_field = true;
  p.past = 3;
  p.future = 4;
  Nv30MpegMacroblock mb;
  mb.mb_x = 0;
  mb.mb_y = 1;
  mb.cbp = 0x02;
  mb.motion = Nv30MpegMotion::Mc16x8;
  mb.forward = true;
  mb.vectors[0][0] = {4, 6, false};
  mb.vectors[1][0] = {-2, 3, true};
  mb.blocks = ArrayView<const int16_t>(blocks.data(), blocks.size());
  CHECK(s.macroblock(p, mb) == Nv30Status::Ok);
  // Non-intra in a field picture: Y doubled (luma 32, chroma 16).
  CHECK(b.commands[0] == 0xd3310000);   // two vectors | half-MB, ref 3, Y half-pel
  CHECK(b.commands[1] == 0xe0022002);   // (0 + 2, 32 + 2)
  CHECK(b.commands[2] == 0xd3b30000);   // second, bottom
  CHECK(b.commands[3] == 0xe0020000);   // X clamped to 0
  CHECK(b.commands[4] == 0x90238000);   // even column, bottom field, no frame bit, CBP 0
  CHECK(b.commands[5] == 0xa0020000);   // X 0, Y 32
  CHECK(b.commands[10] == 0x88238000);  // chroma CBP 2
  CHECK(b.commands[11] == 0xa0010000);   // chroma Y 16
  CHECK(s.data_bytes() == 4 && le32(b.data, 0) == (0x00020000u | 126u | 1u));
  // One field vector in a field picture: half-MB only.
  s.restart();
  mb.motion = Nv30MpegMotion::Field;
  CHECK(s.macroblock(p, mb) == Nv30Status::Ok);
  CHECK(b.commands[0] == 0xd1300000);   // half-MB, ref 3, (4, 6) unhalved: no half-pel bit
  // The forms the document does not give, and out-of-range arguments: nothing written.
  s.restart();
  mb.motion = Nv30MpegMotion::Frame;
  CHECK(s.macroblock(p, mb) == Nv30Status::BadArgument);
  mb.motion = Nv30MpegMotion::DualPrime;
  CHECK(s.macroblock(p, mb) == Nv30Status::BadArgument);
  mb.motion = Nv30MpegMotion::Mc16x8;
  CHECK(s.macroblock(frame_picture(), mb) == Nv30Status::BadArgument);
  mb.motion = Nv30MpegMotion::Field;
  mb.forward = false;
  CHECK(s.macroblock(p, mb) == Nv30Status::BadArgument);
  mb.forward = true;
  mb.mb_y = 240 / 32;   // a field has half the rows
  CHECK(s.macroblock(p, mb) == Nv30Status::BadArgument);
  mb.mb_y = 0;
  mb.blocks = ArrayView<const int16_t>(blocks.data(), blocks.size() - 1);
  CHECK(s.macroblock(p, mb) == Nv30Status::BadArgument);
  mb.blocks = ArrayView<const int16_t>(blocks.data(), blocks.size());
  Nv30MpegPicture bad = p;
  bad.surface = 8;
  CHECK(s.macroblock(bad, mb) == Nv30Status::BadArgument);
  bad = p;
  bad.width = 2048;
  CHECK(s.macroblock(bad, mb) == Nv30Status::BadArgument);
  mb.cbp = 0x40;
  CHECK(s.macroblock(p, mb) == Nv30Status::BadArgument);
  CHECK(s.command_bytes() == 0 && s.data_bytes() == 0);
}

void motion_compensation() {
  Buffers b;
  Nv30MpegStream s = b.stream();
  std::vector<int16_t> blocks(kNv30MpegMacroblockValues, 0);
  for (uint32_t i = 0; i < 64; ++i) blocks[i] = static_cast<int16_t>(i * 3 - 90);
  Nv30MpegPicture p = frame_picture();
  p.idct = false;
  Nv30MpegMacroblock mb;
  mb.intra = true;
  mb.cbp = 0x20;
  mb.blocks = ArrayView<const int16_t>(blocks.data(), blocks.size());
  CHECK(s.macroblock(p, mb) == Nv30Status::Ok);
  // 128 bytes of Y0, then 128 zero bytes for each of the five uncoded blocks of the intra macroblock.
  CHECK(s.data_bytes() == 6 * 128);
  for (uint32_t i = 0; i < 64; ++i) {
    const uint16_t v = static_cast<uint16_t>(blocks[i]);
    CHECK(b.data[2 * i] == (v & 0xff) && b.data[2 * i + 1] == (v >> 8));
  }
  bool zeros = true;
  for (uint32_t i = 128; i < 768; ++i) zeros &= b.data[i] == 0;
  CHECK(zeros);
  // Inter: only the coded block.
  mb.intra = false;
  mb.forward = true;
  mb.cbp = 0x10;
  CHECK(s.macroblock(p, mb) == Nv30Status::Ok);
  CHECK(s.data_bytes() == 7 * 128);
}

void all_or_nothing() {
  std::vector<int16_t> blocks(kNv30MpegMacroblockValues, 1);
  Nv30MpegMacroblock mb;
  mb.intra = true;
  mb.cbp = 0x3f;
  mb.blocks = ArrayView<const int16_t>(blocks.data(), blocks.size());
  {
    Buffers b(3, 8192);   // one word short of the four of an intra macroblock
    Nv30MpegStream s = b.stream();
    CHECK(s.macroblock(frame_picture(), mb) == Nv30Status::OutOfMemory);
    CHECK(s.command_bytes() == 0 && s.data_bytes() == 0);
    CHECK(b.commands[0] == 0xdeadbeef && b.data[0] == 0xee);
    CHECK(s.begin_batch());
    CHECK(!s.begin_batch());   // one word left
    CHECK(s.sync());
    CHECK(!s.sync());
  }
  {
    Buffers b(64, 6 * 64 * 4 - 1);   // every value non-zero: 384 words, one byte short
    Nv30MpegStream s = b.stream();
    CHECK(s.macroblock(frame_picture(), mb) == Nv30Status::OutOfMemory);
    CHECK(s.command_bytes() == 0 && b.commands[0] == 0xdeadbeef && b.data[0] == 0xee);
  }
  {
    Buffers b(64, 6 * 64 * 4);
    Nv30MpegStream s = b.stream();
    CHECK(s.macroblock(frame_picture(), mb) == Nv30Status::Ok);
    CHECK(s.data_bytes() == 6 * 64 * 4);
    CHECK(le32(b.data, 63 * 4) == (0x00010000u | 126u | 1u));
    CHECK(le32(b.data, 62 * 4) == (0x00010000u | 124u));
  }
}

void validator_lists() {
  const Nv30MpegCheckLimits limits{320, 240, 16};
  Nv30MpegCheck c;
  auto run = [&](std::vector<uint32_t> words) { return nv30_mpeg_check_commands(ArrayView<const uint32_t>(words.data(), words.size()), limits, &c); };
  CHECK(run({}));
  CHECK(run({0x10000000, 0x2abcdef0, 0x300f0140, 0x3100000c, 0x32000011, 0x40001ffe, 0x60ffff01, 0x70000000, 0x71000000, 0x12345678}));
  std::vector<uint32_t> matrix(17, 0x01020304);
  matrix[0] = 0x50000001;
  CHECK(run(matrix));
  matrix.pop_back();
  CHECK(!run(matrix) && c.error == Nv30MpegCheckError::Truncated && c.word == 0);
  CHECK(!run({0x00000000}) && c.error == Nv30MpegCheckError::ReservedOpcode);
  CHECK(!run({0xb0000000}) && c.error == Nv30MpegCheckError::ReservedOpcode);
  CHECK(!run({0xf0000000}) && c.error == Nv30MpegCheckError::ReservedOpcode);
  CHECK(!run({0x33000000}) && c.error == Nv30MpegCheckError::ReservedOpcode);
  CHECK(!run({0x73000000}) && c.error == Nv30MpegCheckError::ReservedOpcode);
  CHECK(!run({0x10000001}) && c.error == Nv30MpegCheckError::ReservedBits);
  CHECK(!run({0x60000002}) && c.error == Nv30MpegCheckError::ReservedBits);   // BLOCK_DATA type 2
  CHECK(!run({0x720000c0}) && c.error == Nv30MpegCheckError::Truncated);
  CHECK(run({0x720000c0, 15}));
  CHECK(!run({0x720000c0, 16}) && c.error == Nv30MpegCheckError::OutsidePicture && c.word == 1);
  CHECK(!run({0x720001c0, 0}) && c.error == Nv30MpegCheckError::ReservedBits);
  CHECK(!run({0x90010000}) && c.error == Nv30MpegCheckError::Truncated);
  CHECK(!run({0x90010000, 0x10000000}) && c.error == Nv30MpegCheckError::MissingCoords && c.word == 1);
  CHECK(!run({0x90010000, 0xe0000000}) && c.error == Nv30MpegCheckError::MissingCoords);
  CHECK(!run({0xd0000000, 0xa0000000}) && c.error == Nv30MpegCheckError::MissingCoords);
  CHECK(!run({0xa0000000}) && c.error == Nv30MpegCheckError::StrayCoords);
  CHECK(!run({0xe0000000}) && c.error == Nv30MpegCheckError::StrayCoords);
  CHECK(!run({0x90050000, 0xa0000000}) && c.error == Nv30MpegCheckError::ReservedBits);   // bit 18
  CHECK(!run({0x88810000, 0xa0000000}) && c.error == Nv30MpegCheckError::ReservedBits);   // field DCT on chroma
  CHECK(!run({0x90010000, 0xa0000800}) && c.error == Nv30MpegCheckError::ReservedBits);
  CHECK(run({0x90010000, 0xa00ef13f}));                                                    // (319, 239)
  CHECK(!run({0x90010000, 0xa00ef140}) && c.error == Nv30MpegCheckError::OutsidePicture);   // X 320
  CHECK(!run({0x80010000, 0xa0078000}) && c.error == Nv30MpegCheckError::OutsidePicture);   // chroma Y 120
  CHECK(run({0x80010000, 0xa0077000}));
  CHECK(!run({0xd0000001, 0xe0000000}) && c.error == Nv30MpegCheckError::ReservedBits);
}

// An encoded picture of several macroblock kinds, for the truncation and bit-flip runs. `ends` gets the word count after each
// complete command (where a prefix is a valid list).
std::vector<uint32_t> sample_list(std::vector<uint32_t>* ends) {
  Buffers b;
  Nv30MpegStream s = b.stream();
  std::vector<int16_t> blocks(kNv30MpegMacroblockValues, 0);
  blocks[3] = 7;
  Nv30MpegMacroblock mb;
  mb.blocks = ArrayView<const int16_t>(blocks.data(), blocks.size());
  auto mark = [&] {
    // Every word pair of headers and coordinates, and the two-word DATA_SETUP, is one command: record the boundary after it.
    ends->push_back(s.command_bytes() / 4);
  };
  ends->push_back(0);
  CHECK(s.begin_batch());
  mark();
  mb.intra = true;
  mb.cbp = 0x3f;
  const uint32_t before_intra = s.command_bytes() / 4;
  CHECK(s.macroblock(frame_picture(), mb) == Nv30Status::Ok);
  for (uint32_t w = before_intra + 2; w <= s.command_bytes() / 4; w += 2) ends->push_back(w);
  mb.intra = false;
  mb.mb_x = 3;
  mb.cbp = 0x05;
  mb.motion = Nv30MpegMotion::Field;
  mb.forward = mb.backward = true;
  mb.vectors[0][0] = {7, -5, true};
  mb.vectors[1][0] = {-9, 2, false};
  mb.vectors[0][1] = {3, 3, false};
  mb.vectors[1][1] = {-1, -1, true};
  const uint32_t before_inter = s.command_bytes() / 4;
  CHECK(s.macroblock(frame_picture(), mb) == Nv30Status::Ok);
  for (uint32_t w = before_inter + 2; w <= s.command_bytes() / 4; w += 2) ends->push_back(w);
  CHECK(s.sync());
  mark();
  const ArrayView<const uint32_t> words = s.words();
  return std::vector<uint32_t>(words.begin(), words.begin() + words.size());
}

void validator_truncation_and_flips() {
  std::vector<uint32_t> ends;
  const std::vector<uint32_t> list = sample_list(&ends);
  const Nv30MpegCheckLimits limits{320, 240, 1024};
  Nv30MpegCheck c;
  CHECK(nv30_mpeg_check_commands(ArrayView<const uint32_t>(list.data(), list.size()), limits, &c));
  // Every prefix: valid exactly at a command boundary.
  for (size_t n = 0; n <= list.size(); ++n) {
    bool boundary = false;
    for (uint32_t e : ends) boundary |= e == n;
    std::vector<uint32_t> prefix(list.begin(), list.begin() + n);
    const bool ok = nv30_mpeg_check_commands(ArrayView<const uint32_t>(prefix.data(), prefix.size()), limits, &c);
    CHECK(ok == boundary);
    if (!ok) CHECK(c.error == Nv30MpegCheckError::Truncated || c.word < n);
  }
  // Every single-bit flip: never a crash or an out-of-bounds read (ASan), and every flip of an opcode bit of a coordinate word, of a
  // reserved bit of a header or coordinate word, is refused.
  for (size_t i = 0; i < list.size(); ++i) {
    const uint32_t op = list[i] >> 28;
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> flipped = list;
      flipped[i] ^= 1u << bit;
      const bool ok = nv30_mpeg_check_commands(ArrayView<const uint32_t>(flipped.data(), flipped.size()), limits, &c);
      uint32_t reserved = 0;
      if (op == 0x9) reserved = 0x00047fffu;
      if (op == 0x8) reserved = 0x03847fffu;
      if (op == 0xc || op == 0xd) reserved = 0x0004ffffu;
      if (op == 0xa || op == 0xe) reserved = 0x0f800800u | 0xf0000000u;
      if (op == 0x7 && (list[i] & 0x0f000000u) == 0) reserved = 0x0ffffffeu;   // SYNC (the last word)
      if ((reserved >> bit) & 1u) {
        CHECK(!ok);
        if (ok) printf("  flip accepted: word %zu bit %u\n", i, bit);
      }
    }
  }
}

}  // namespace

int main() {
  methods();
  intra_idct();
  inter_frame();
  field_picture();
  motion_compensation();
  all_or_nothing();
  validator_lists();
  validator_truncation_and_flips();
  return nv30test::report("Nv30MpegStreamTest");
}
