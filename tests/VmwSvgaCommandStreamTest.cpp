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

// The SVGA command stream (Svga.md 10.1): the size of every kind of 2D command (fixed bodies and the variable parts of DEFINE_CURSOR,
// DEFINE_ALPHA_CURSOR, ESCAPE and REMAP_GMR2), 3D headers and their limits, retired ids, the writer, and a mixed stream cut at every length and with
// every bit flipped (no crash, no read outside, an error or a stream that still walks within its bytes).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"

using namespace hardware::vmw_svga;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> bytes_of(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> out;
  for (uint32_t w : words)
    for (int b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(w >> (8 * b)));
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

uint32_t size_of(const std::vector<uint32_t>& words, StreamError* error = nullptr, bool in_cb = false) {
  const std::vector<uint8_t> b = bytes_of(words);
  uint32_t bytes = 0;
  const StreamError e = command_size(view(b), in_cb, &bytes);
  if (error) *error = e;
  return e == StreamError::None ? bytes : 0;
}

void test_2d_sizes() {
  CHECK(size_of({cmd::kUpdate, 0, 0, 10, 10}) == 20);
  CHECK(size_of({cmd::kFence, 5}) == 8);
  StreamError e;
  CHECK(size_of({cmd::kUpdate, 0, 0, 10}, &e) == 0 && e == StreamError::Truncated);
  // ESCAPE: 12 + size.
  CHECK(size_of({cmd::kEscape, 0x10, 8, 1, 2}) == 20);
  CHECK(size_of({cmd::kEscape, 0x10, 6, 1, 2}, &e) == 0 && e == StreamError::BadSize);
  CHECK(size_of({cmd::kEscape, 0x10, 16, 1, 2}, &e) == 0 && e == StreamError::Truncated);
  CHECK(size_of({cmd::kEscape, 0x10, 0xFFFFFFFC}, &e) == 0 && e == StreamError::Truncated);
  // DEFINE_CURSOR 4 x 2, AND depth 1 (1 dword per line), XOR depth 32 (4 dwords per line): 2 * 4 + 2 * 16 = 40 bytes of masks.
  std::vector<uint32_t> cursor = {cmd::kDefineCursor, 0, 0, 0, 4, 2, 1, 32};
  cursor.resize(cursor.size() + 10, 0);
  CHECK(size_of(cursor) == 4 + 28 + 40);
  std::vector<uint32_t> bad_depth = {cmd::kDefineCursor, 0, 0, 0, 4, 2, 0, 32};
  CHECK(size_of(bad_depth, &e) == 0 && e == StreamError::BadSize);
  std::vector<uint32_t> huge_cursor = {cmd::kDefineCursor, 0, 0, 0, 0xFFFFFFFF, 0xFFFFFFFF, 32, 32};
  CHECK(size_of(huge_cursor, &e) == 0 && (e == StreamError::Truncated || e == StreamError::TooLarge));
  // DEFINE_ALPHA_CURSOR 2 x 3: 24 bytes... 2 * 3 * 4 = 24.
  std::vector<uint32_t> alpha = {cmd::kDefineAlphaCursor, 0, 0, 0, 2, 3};
  alpha.resize(alpha.size() + 6, 0);
  CHECK(size_of(alpha) == 4 + 20 + 24);
  std::vector<uint32_t> huge_alpha = {cmd::kDefineAlphaCursor, 0, 0, 0, 0xFFFFFFFF, 0xFFFFFFFF};
  CHECK(size_of(huge_alpha, &e) == 0 && (e == StreamError::Truncated || e == StreamError::TooLarge));
  // REMAP_GMR2: PPN32 list, PPN64 list, single PPN, via GMR.
  std::vector<uint32_t> remap32 = {cmd::kRemapGmr2, 1, 0, 0, 3, 10, 11, 12};
  CHECK(size_of(remap32) == 4 + 16 + 12);
  std::vector<uint32_t> remap64 = {cmd::kRemapGmr2, 1, 2, 0, 2, 10, 0, 11, 0};
  CHECK(size_of(remap64) == 4 + 16 + 16);
  std::vector<uint32_t> single = {cmd::kRemapGmr2, 1, 4, 0, 100, 10};
  CHECK(size_of(single) == 4 + 16 + 4);
  std::vector<uint32_t> via = {cmd::kRemapGmr2, 1, 1, 0, 100, 2, 0};
  CHECK(size_of(via) == 4 + 16 + 8);
  std::vector<uint32_t> bad_flags = {cmd::kRemapGmr2, 1, 8, 0, 1, 10};
  CHECK(size_of(bad_flags, &e) == 0 && e == StreamError::BadSize);
  std::vector<uint32_t> via_single = {cmd::kRemapGmr2, 1, 5, 0, 1, 10, 0};
  CHECK(size_of(via_single, &e) == 0 && e == StreamError::BadSize);
  // Retired and undefined ids.
  CHECK(size_of({cmd::kInvalidCmd, 0}, &e) == 0 && e == StreamError::UnknownCommand);
  CHECK(size_of({cmd::kDead, 0, 0, 0, 0}, &e) == 0 && e == StreamError::UnknownCommand);
  CHECK(size_of({cmd::kDead2, 0, 0, 0, 0}, &e) == 0 && e == StreamError::UnknownCommand);
  CHECK(size_of({46, 0, 0, 0}, &e) == 0 || e == StreamError::None);   // (46: whatever the table says, never a crash)
  CHECK(size_of({100, 0}, &e) == 0 && e == StreamError::UnknownCommand);
  CHECK(size_of({cmd::k3dLast + 1, 0}, &e) == 0 && e == StreamError::UnknownCommand);
  // Every 2D id: either known or refused, never a crash, with a long zero body.
  for (uint32_t id = 0; id < cmd::kMax2d; ++id) {
    std::vector<uint32_t> words(64, 0);
    words[0] = id;
    if (id == cmd::kDefineCursor) words[6] = words[7] = 1;
    (void)size_of(words, &e);
    CHECK(e == StreamError::None || e == StreamError::UnknownCommand);
  }
}

void test_3d_sizes() {
  StreamError e;
  // DEFINE_GB_MOB64: 20-byte body.
  CHECK(size_of({cmd::k3dDefineGbMob64, 20, 1, 5, 0, 0, 4096}) == 28);
  CHECK(size_of({cmd::k3dDefineGbMob64, 16, 1, 5, 0, 0}, &e) == 0 && e == StreamError::BadSize);   // below the fixed body
  CHECK(size_of({cmd::k3dDefineGbMob64, 22, 1, 5, 0, 0, 4096, 0}, &e) == 0 && e == StreamError::BadSize);
  CHECK(size_of({cmd::k3dDefineGbMob64, 24, 1, 5, 0, 0, 4096}, &e) == 0 && e == StreamError::Truncated);
  CHECK(size_of({cmd::k3dDefineGbMob64}, &e) == 0 && e == StreamError::Truncated);
  // Over 256 KiB.
  CHECK(size_of({cmd::k3dDefineGbMob64, 256 * 1024 + 4}, &e) == 0 && e == StreamError::TooLarge);
  // In a command buffer, over 32 KiB.
  std::vector<uint32_t> big(2 + 9000, 0);
  big[0] = cmd::k3dDefineGbMob64;
  big[1] = 9000 * 4;
  CHECK(size_of(big) == 8 + 36000);
  CHECK(size_of(big, &e, true) == 0 && e == StreamError::TooLarge);
  // Every 3D id with a defined body accepts exactly that body.
  uint32_t known = 0;
  for (uint32_t id = cmd::k3dFirst; id <= cmd::k3dLast; ++id) {
    const uint32_t body = cmd::kBody3dBytes[id - cmd::k3dFirst];
    std::vector<uint32_t> words(2 + (body == cmd::kNoBody3d ? 0 : body / 4), 0);
    words[0] = id;
    words[1] = body == cmd::kNoBody3d ? 0 : body;
    const uint32_t got = size_of(words, &e);
    if (body == cmd::kNoBody3d) {
      CHECK(e == StreamError::UnknownCommand);
    } else {
      ++known;
      CHECK(got == 8 + body);
    }
  }
  CHECK(known == 223);   // 248 defined 3D ids, 25 of them DEAD or RESERVED
}

std::vector<uint8_t> mixed_stream() {
  std::vector<uint32_t> w = {cmd::kUpdate, 0, 0, 640, 480, cmd::kFence, 1, cmd::kEscape, 0x10, 8, 0xAA, 0xBB, cmd::k3dDestroyGbMob, 4, 7,
                             cmd::kRemapGmr2, 3, 0, 0, 2, 100, 101, cmd::k3dDefineGbMob64, 20, 2, 5, 9, 0, 8192, cmd::kFence, 2};
  return bytes_of(w);
}

void test_streams() {
  const std::vector<uint8_t> s = mixed_stream();
  uint64_t at = 99;
  CHECK(check_stream(view(s), false, &at) == StreamError::None);
  CHECK(at == s.size());
  CHECK(check_stream(ConstByteView(), false) == StreamError::None);
  // Truncated at every length: an error at the command that was cut, or (on a command boundary) a shorter valid stream.
  uint32_t boundaries = 0;
  for (uint64_t n = 0; n < s.size(); ++n) {
    const StreamError err = check_stream(ConstByteView(s.data(), n), false, &at);
    if (err == StreamError::None) {
      ++boundaries;
      CHECK(n % 4 == 0);
      CHECK(at == n);
    } else {
      CHECK(at < n);
      CHECK(err == StreamError::Truncated);
    }
  }
  CHECK(boundaries == 7);   // 0 and after each of the first 6 of the 7 commands
  // Every bit flipped: never reads outside, every outcome is a defined status, and a valid result walks to the end exactly.
  for (uint64_t byte = 0; byte < s.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = s;
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      const StreamError err = check_stream(view(f), true, &at);
      CHECK(err == StreamError::None || err == StreamError::Truncated || err == StreamError::UnknownCommand || err == StreamError::BadSize ||
            err == StreamError::TooLarge);
      if (err == StreamError::None) CHECK(at == f.size());
      else CHECK(at < f.size());
    }
  }
  // The offset of the failing command is reported.
  std::vector<uint8_t> bad = bytes_of({cmd::kFence, 1, cmd::kDead, 0, 0, 0, 0});
  CHECK(check_stream(view(bad), false, &at) == StreamError::UnknownCommand);
  CHECK(at == 8);
  CHECK(stream_error_name(StreamError::UnknownCommand)[0] != 0);
}

void test_writer() {
  uint8_t buffer[64] = {};
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  const uint32_t update[4] = {1, 2, 3, 4};
  CHECK(writer.command_2d(cmd::kUpdate, ArrayView<const uint32_t>(update, 4)));
  const uint32_t mob[1] = {9};
  CHECK(writer.command_3d(cmd::k3dDestroyGbMob, ArrayView<const uint32_t>(mob, 1)));
  CHECK(writer.size() == 20 + 12);
  CHECK(check_stream(writer.written(), true) == StreamError::None);
  CHECK(buffer[20] == (cmd::k3dDestroyGbMob & 0xFF) && buffer[24] == 4 && buffer[28] == 9);
  // A trailing part that is not whole dwords fails, and writes nothing.
  const uint8_t odd[3] = {1, 2, 3};
  CHECK(!writer.command_2d(cmd::kEscape, ArrayView<const uint32_t>(), ConstByteView(odd, 3)));
  CHECK(!writer.ok());
  CHECK(writer.size() == 32);
  // Out of room: nothing of the command is written.
  VmwSvgaCommandWriter small(ByteView(buffer, 16));
  CHECK(!small.command_2d(cmd::kUpdate, ArrayView<const uint32_t>(update, 4)));
  CHECK(small.size() == 0 && !small.ok());
  // Escape with a payload, written and walked.
  uint8_t room[64] = {};
  VmwSvgaCommandWriter w2(ByteView(room, sizeof(room)));
  const uint32_t escape_body[2] = {0x10, 8};
  const uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(w2.command_2d(cmd::kEscape, ArrayView<const uint32_t>(escape_body, 2), ConstByteView(payload, 8)));
  uint32_t bytes = 0;
  CHECK(command_size(w2.written(), false, &bytes) == StreamError::None && bytes == 20);
}

}  // namespace

int main() {
  test_2d_sizes();
  test_3d_sizes();
  test_streams();
  test_writer();
  if (g_failed) {
    printf("VmwSvgaCommandStreamTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaCommandStreamTest: all passed\n");
  return 0;
}
