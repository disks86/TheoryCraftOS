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

// The blitter commands of Gen9Skylake.Blitter.md (J10): the generated table against opcodes and fields typed here from the companion,
// the walker on 2D streams (with every truncated prefix and every bit flip), and the blit emitter: XY_COLOR_BLT, XY_SRC_COPY_BLT and
// XY_FAST_COPY_BLT encoded by hand from the companion's layouts, the BCS_SWCTRL sequence for Y tiling, chunking, coordinate resolution,
// every rule the companion gives as a refusal, the flushes between fast copies, the immediate forms' padding, and a too-small writer at
// every size (nothing written).
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklBlitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::PostSync;

namespace {

constexpr uint32_t xy(uint32_t opcode) { return (2u << 29) | (opcode << 22); }

IntelSklIdentity skylake() {
  IntelSklIdentity id;
  CHECK(identify(0x1912, 0x9, &id));
  return id;
}

BltSurface linear(uint64_t address, int32_t pitch, uint8_t bpp = 4) {
  BltSurface s;
  s.address = address, s.pitch = pitch, s.bytes_per_pixel = bpp;
  return s;
}
BltSurface tiled(uint64_t address, int32_t pitch, Tiling t, uint8_t bpp = 4) {
  BltSurface s = linear(address, pitch, bpp);
  s.tiling = t;
  return s;
}

// The names of the commands in a blitter stream, separated by spaces; "?" at a word the walker cannot place.
void names_of(ArrayView<const uint32_t> stream, char* out, size_t size) {
  out[0] = 0;
  IntelSklCommandWalker walker(stream, packet::kBlitter);
  WalkedCommand c;
  while (walker.next(&c)) {
    strncat(out, c.info->name, size - strlen(out) - 1);
    strncat(out, " ", size - strlen(out) - 1);
  }
  if (walker.error() != WalkError::None) strncat(out, "?", size - strlen(out) - 1);
}

void test_table() {
  CHECK(blt::kCommandCount == 25);
  for (uint32_t i = 1; i < blt::kCommandCount; ++i) CHECK(blt::kCommands[i - 1].header < blt::kCommands[i].header);
  // Opcodes from the companion's "Opcode (bits 28:22)" lines.
  struct Expect { const char* name; uint32_t opcode; uint16_t dwords; } expect[] = {
      {"XY_SETUP_BLT", 0x01, 10}, {"XY_SETUP_CLIP_BLT", 0x03, 3}, {"XY_SETUP_MONO_PATTERN_SL_BLT", 0x11, 10}, {"XY_PIXEL_BLT", 0x24, 2},
      {"XY_SCANLINES_BLT", 0x25, 3}, {"XY_TEXT_BLT", 0x26, 5}, {"XY_TEXT_IMMEDIATE_BLT", 0x31, 0}, {"XY_FAST_COPY_BLT", 0x42, 10},
      {"XY_COLOR_BLT", 0x50, 7}, {"XY_PAT_BLT", 0x51, 8}, {"XY_MONO_PAT_BLT", 0x52, 10}, {"XY_SRC_COPY_BLT", 0x53, 10},
      {"XY_MONO_SRC_COPY_BLT", 0x54, 10}, {"XY_FULL_BLT", 0x55, 12}, {"XY_FULL_MONO_SRC_BLT", 0x56, 12},
      {"XY_FULL_MONO_PATTERN_BLT", 0x57, 14}, {"XY_FULL_MONO_PATTERN_MONO_SRC_BLT", 0x58, 14}, {"XY_MONO_PAT_FIXED_BLT", 0x59, 8},
      {"XY_MONO_SRC_COPY_IMMEDIATE_BLT", 0x71, 0}, {"XY_PAT_BLT_IMMEDIATE", 0x72, 0}, {"XY_SRC_COPY_CHROMA_BLT", 0x73, 12},
      {"XY_FULL_IMMEDIATE_PATTERN_BLT", 0x74, 0}, {"XY_FULL_MONO_SRC_IMMEDIATE_PATTERN_BLT", 0x75, 0}, {"XY_PAT_CHROMA_BLT", 0x76, 10},
      {"XY_PAT_CHROMA_BLT_IMMEDIATE", 0x77, 0}};
  for (const Expect& e : expect) {
    const packet::CommandInfo* info = find_command(xy(e.opcode) | 0x12, packet::kBlitter);
    CHECK(info && strcmp(info->name, e.name) == 0 && info->dwords == e.dwords && info->bias == 2 && info->length_bits == 8);
    if (info) CHECK(command_dwords(*info, xy(e.opcode) | 0x12) == 0x14);
    bool other = false;
    CHECK(find_command(xy(e.opcode), packet::kRender, &other) == nullptr && other);   // a 2D command is the blitter's only
  }
  CHECK(find_command(xy(0x7F), packet::kBlitter) == nullptr);
  CHECK(blt::XySrcCopyBlt::kHeader == 0x54C00000u && blt::XyColorBlt::kHeader == 0x54000000u && blt::XyFastCopyBlt::kHeader == 0x50800000u);
  // Fields: the 48-bit addresses join "<name>" and "<name> High"; the companion's value rows below a field are values, not fields.
  CHECK(blt::XySrcCopyBlt::kSourceBaseAddress.dword == 8 && blt::XySrcCopyBlt::kSourceBaseAddress.bits == 48);
  CHECK(blt::XyFullMonoPatternBlt::kSolidPatternSelect.dword == 1 && blt::XyFullMonoPatternBlt::kSolidPatternSelect.shift == 31);
  CHECK(blt::XyFullMonoPatternBlt::kSolidPatternSelectSolidPattern == 1);
  CHECK(blt::XyFullMonoPatternBlt::kMonoSourceTransparencyMode.shift == 27 && blt::XyFullMonoPatternBlt::kMonoSourceTransparencyMode.bits == 2);
  CHECK(blt::XyTextBlt::kBitBytePacked.dword == 0 && blt::XyTextBlt::kBitBytePacked.shift == 16 && blt::XyTextBlt::kBitBytePackedByte == 1);
  CHECK(blt::XyFastCopyBlt::kColorDepth.bits == 3 && blt::XyFastCopyBlt::kColorDepthN128BitColorFor64kbTiling == 5);
  CHECK(blt::XyPatBltImmediate::kImmediate && !blt::XyPatBlt::kImmediate && blt::XyPatBltImmediate::kDwords == 6);
}

void test_fill() {
  const IntelSklIdentity id = skylake();
  IntelSklBlitter blitter(id);
  uint32_t space[64] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(blitter.fill(w, linear(0x100000, 4096), BltRect{10, 20, 110, 70}, 0xFF00FF00u) == MemStatus::Ok);
  const uint32_t want[] = {0x54300005u, 0x03F01000u, (20u << 16) | 10, (70u << 16) | 110, 0x100000u, 0, 0xFF00FF00u};
  CHECK(w.count() == 7 && memcmp(space, want, sizeof(want)) == 0);
  CHECK(blitter.last_dwords() == 7 && blitter.last_commands() == 1);

  // 16 bpp 1555, RGB only is meaningless below 32 bpp (no byte mask), negative start clipped to 0.
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  BltSurface s16 = linear(0x200040, -2048, 2);
  s16.rgb1555 = true;
  CHECK(blitter.fill(w2, s16, BltRect{-4, -1, 8, 2}, 0x7C00, 1, 0x00) == MemStatus::Ok);
  CHECK(space[0] == 0x54000005u && space[1] == ((2u << 24) | (0x00u << 16) | 0xF800u) && space[2] == 0 && space[3] == ((2u << 16) | 8));

  // Y tiling: MI_FLUSH_DW, BCS_SWCTRL destination Y, the blit with its tiling bit and the pitch in dwords, MI_FLUSH_DW, restore.
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space)};
  CHECK(blitter.fill(w3, tiled(0x400000, 4096, Tiling::Y), BltRect{0, 0, 64, 64}, 0) == MemStatus::Ok);
  char names[256];
  names_of(w3.written(), names, sizeof(names));
  CHECK(strcmp(names, "MI_FLUSH_DW MI_LOAD_REGISTER_IMM XY_COLOR_BLT MI_FLUSH_DW MI_LOAD_REGISTER_IMM ") == 0);
  CHECK(space[5] == kBcsSwctrl && space[6] == 0x00030002u);
  CHECK(space[7] == (0x54000005u | (3u << 20) | (1u << 11)) && (space[8] & 0xFFFF) == 1024);
  CHECK(space[19] == kBcsSwctrl && space[20] == 0x00030000u && w3.count() == 21);
  // X tiling needs no BCS_SWCTRL.
  IntelMemCommandWriter w4{ArrayView<uint32_t>(space)};
  CHECK(blitter.fill(w4, tiled(0x400000, 4096, Tiling::X), BltRect{0, 0, 64, 64}, 0) == MemStatus::Ok && w4.count() == 7);
  CHECK((space[0] & (1u << 11)) != 0 && (space[1] & 0xFFFF) == 1024);

  // Refusals; nothing is written.
  IntelMemCommandWriter r{ArrayView<uint32_t>(space)};
  const BltRect rect{0, 0, 8, 8};
  CHECK(blitter.fill(r, linear(0x100000, 4096), rect, 0, 3, 0xCC) == MemStatus::BadArgument);       // reads a source
  CHECK(blitter.fill(r, linear(0x100020, 4096), rect, 0) == MemStatus::BadArgument);                // linear base not 64-byte aligned
  CHECK(blitter.fill(r, linear(0x100000, 4096, 3), rect, 0) == MemStatus::BadArgument);             // 24 bpp
  CHECK(blitter.fill(r, linear(0x100000, 4096), rect, 0, 0) == MemStatus::BadArgument);             // writes nothing
  CHECK(blitter.fill(r, linear(0x100000, 32768), rect, 0) == MemStatus::BadArgument);               // pitch past 32767 bytes
  CHECK(blitter.fill(r, linear(uint64_t{1} << 48, 4096), rect, 0) == MemStatus::BadArgument);       // past 48 bits
  CHECK(blitter.fill(r, tiled(0x100000, 4096 + 64, Tiling::Y), rect, 0) == MemStatus::BadArgument); // not a Y tile multiple
  CHECK(blitter.fill(r, tiled(0x100000, 4096 + 128, Tiling::X), rect, 0) == MemStatus::BadArgument);// not an X tile multiple
  CHECK(blitter.fill(r, tiled(0x100000, 131072 + 512, Tiling::X), rect, 0) == MemStatus::BadArgument);   // 32896 dwords
  CHECK(blitter.fill(r, tiled(0x100000, 4096, Tiling::Yf), rect, 0) == MemStatus::Unsupported);
  CHECK(blitter.fill(r, tiled(0x100000, 4096, Tiling::W), rect, 0) == MemStatus::Unsupported);
  CHECK(blitter.fill(r, linear(0x100000, 4096), BltRect{0, 0, 40000, 8}, 0) == MemStatus::BadArgument);
  CHECK(r.count() == 0 && r.ok());
  // Dropped: an empty rectangle, before or after clipping.
  CHECK(blitter.fill(r, linear(0x100000, 4096), BltRect{5, 5, 5, 9}, 0) == MemStatus::Ok && r.count() == 0 && blitter.last_commands() == 0);
  CHECK(blitter.fill(r, linear(0x100000, 4096), BltRect{-9, 0, -1, 9}, 0) == MemStatus::Ok && r.count() == 0);
  // Every too-small writer: NoSpace and nothing written.
  for (uint32_t size = 0; size < 21; ++size) {
    uint32_t small[21] = {};
    IntelMemCommandWriter s{ArrayView<uint32_t>(small, size)};
    CHECK(blitter.fill(s, tiled(0x400000, 4096, Tiling::Y), BltRect{0, 0, 64, 64}, 0) == MemStatus::NoSpace);
    CHECK(s.count() == 0 && !s.ok());
  }
}

void test_copy() {
  const IntelSklIdentity id = skylake();
  IntelSklBlitter blitter(id);
  uint32_t space[128] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(blitter.copy(w, linear(0x800000, 1024), 3, 4, linear(0x100000, 4096), BltRect{10, 20, 110, 70}) == MemStatus::Ok);
  const uint32_t want[] = {0x54F00008u, 0x03CC1000u, (20u << 16) | 10, (70u << 16) | 110, 0x100000u, 0, (4u << 16) | 3, 1024,
                           0x800000u, 0};
  CHECK(w.count() == 10 && memcmp(space, want, sizeof(want)) == 0);

  // A negative source start moves both starts.
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  CHECK(blitter.copy(w2, linear(0x800000, 1024), -5, 0, linear(0x100000, 4096), BltRect{10, 0, 20, 1}) == MemStatus::Ok);
  CHECK(space[2] == 15 && space[3] == ((1u << 16) | 20) && space[6] == 0);
  // Source wholly off the left: dropped.
  CHECK(blitter.copy(w2, linear(0x800000, 1024), -50, 0, linear(0x100000, 4096), BltRect{10, 0, 20, 1}) == MemStatus::Ok);
  CHECK(blitter.last_commands() == 0);

  // Both linear, both negative: allowed; the pitch fields are two's complement.
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space)};
  CHECK(blitter.copy(w3, linear(0x800000, -1024), 0, 0, linear(0x100000, -4096), BltRect{0, 0, 4, 4}) == MemStatus::Ok);
  CHECK((space[1] & 0xFFFF) == 0xF000 && space[7] == 0xFC00);

  // Y source, X destination: BCS_SWCTRL source bit only.
  IntelMemCommandWriter w4{ArrayView<uint32_t>(space)};
  CHECK(blitter.copy(w4, tiled(0x800000, 512, Tiling::Y), 0, 0, tiled(0x100000, 4096, Tiling::X), BltRect{0, 0, 8, 8}) == MemStatus::Ok);
  char names[256];
  names_of(w4.written(), names, sizeof(names));
  CHECK(strcmp(names, "MI_FLUSH_DW MI_LOAD_REGISTER_IMM XY_SRC_COPY_BLT MI_FLUSH_DW MI_LOAD_REGISTER_IMM ") == 0);
  CHECK(space[6] == 0x00030001u && (space[7] & ((1u << 15) | (1u << 11))) == ((1u << 15) | (1u << 11)));
  CHECK((space[8] & 0xFFFF) == 1024 && space[14] == 128 && space[23] == 0x00030000u && w4.count() == 24);

  // Chunks of 16384: 20000 x 3 is two commands.
  IntelMemCommandWriter w5{ArrayView<uint32_t>(space)};
  CHECK(blitter.copy(w5, linear(0x10000000, 20032, 1), 0, 0, linear(0x20000000, 20032, 1), BltRect{0, 0, 20000, 3}) == MemStatus::Ok);
  CHECK(blitter.last_commands() == 2 && w5.count() == 20 && space[0] == 0x54C00008u && (space[1] >> 24 & 3) == 0);
  CHECK(space[2] == 0 && space[3] == ((3u << 16) | 16384) && space[12] == 16384 && space[13] == ((3u << 16) | 20000) && space[16] == 16384);
  // An overlapping scroll down within one surface: the lower chunk first.
  IntelMemCommandWriter w6{ArrayView<uint32_t>(space)};
  CHECK(blitter.copy(w6, linear(0x10000000, 64, 1), 0, 0, linear(0x10000000, 64, 1), BltRect{0, 1, 16, 20001}) == MemStatus::Ok);
  CHECK(blitter.last_commands() == 2 && space[2] == ((16385u) << 16) && space[6] == (16384u << 16) && space[12] == (1u << 16) && space[16] == 0);

  // Refusals.
  IntelMemCommandWriter r{ArrayView<uint32_t>(space)};
  const BltRect rect{0, 0, 8, 8};
  CHECK(blitter.copy(r, linear(0x800000, 1024), 0, 0, linear(0x100000, 4096), rect, 3, 0xF0) == MemStatus::BadArgument);   // pattern
  CHECK(blitter.copy(r, linear(0x800000, 1024), 0, 0, linear(0x100000, 4096), rect, 3, 0x5A) == MemStatus::BadArgument);   // no source
  CHECK(blitter.copy(r, linear(0x800000, 1024, 2), 0, 0, linear(0x100000, 4096), rect) == MemStatus::BadArgument);   // depths differ
  BltSurface cs = linear(0x800000, 1024), cd = linear(0x100000, 4096);
  cs.cacheable = cd.cacheable = true;
  CHECK(blitter.copy(r, cs, 0, 0, cd, rect) == MemStatus::Unsupported);
  CHECK(blitter.copy(r, linear(0x800000, -1024), 0, 0, tiled(0x100000, 4096, Tiling::X), rect) == MemStatus::BadArgument);
  CHECK(blitter.copy(r, linear(0x100000, 4096), 0, 0, linear(0x100040, 4096), rect) == MemStatus::BadArgument);   // overlap, two bases
  CHECK(blitter.copy(r, linear(0x100000, -4096), 0, 0, linear(0x100000, 4096), BltRect{0, 0, 8, 1}) == MemStatus::BadArgument);
  CHECK(blitter.copy(r, linear(0x800000, 1024), 32760, 0, linear(0x100000, 4096), rect) == MemStatus::BadArgument);  // source past 32767
  CHECK(r.count() == 0);
  // Every too-small writer for the Y-tiled copy.
  for (uint32_t size = 0; size < 24; ++size) {
    uint32_t small[24] = {};
    IntelMemCommandWriter s{ArrayView<uint32_t>(small, size)};
    CHECK(blitter.copy(s, tiled(0x800000, 512, Tiling::Y), 0, 0, tiled(0x100000, 4096, Tiling::Y), rect) == MemStatus::NoSpace);
    CHECK(s.count() == 0);
  }
}

void test_fast_copy() {
  const IntelSklIdentity id = skylake();
  IntelSklBlitter blitter(id);
  uint32_t space[128] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(blitter.fast_copy(w, linear(0x800000, 256), 4, 2, tiled(0x100000, 512, Tiling::Y), BltRect{8, 1, 40, 9}) == MemStatus::Ok);
  const uint32_t want[] = {0x50804008u, 0x03000080u, (1u << 16) | 8, (9u << 16) | 40, 0x100000u, 0, (2u << 16) | 4, 256, 0x800000u, 0};
  CHECK(w.count() == 10 && memcmp(space, want, sizeof(want)) == 0);
  // The same source into the same destination: no flush. A different source into it: MI_FLUSH_DW first.
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  CHECK(blitter.fast_copy(w2, linear(0x800000, 256), 4, 2, tiled(0x100000, 512, Tiling::Y), BltRect{8, 1, 40, 9}) == MemStatus::Ok);
  CHECK(w2.count() == 10);
  CHECK(blitter.fast_copy(w2, linear(0x900000, 256), 4, 2, tiled(0x100000, 512, Tiling::Y), BltRect{8, 1, 40, 9}) == MemStatus::Ok);
  char names[256];
  names_of(w2.written(), names, sizeof(names));
  CHECK(strcmp(names, "XY_FAST_COPY_BLT MI_FLUSH_DW XY_FAST_COPY_BLT ") == 0);
  // Different tiling fields (Yf destination): flush, method 2 with the Tile-YF bit.
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space)};
  CHECK(blitter.fast_copy(w3, linear(0x900000, 256), 0, 0, tiled(0x200000, 512, Tiling::Yf), BltRect{0, 0, 32, 4}) == MemStatus::Ok);
  CHECK(w3.count() == 14 && space[4] == (0x50800008u | (2u << 13)) && (space[5] >> 30) == 1);
  // After finish() or a legacy blit no flush is added.
  IntelMemCommandWriter w4{ArrayView<uint32_t>(space)};
  CHECK(blitter.finish(w4) == MemStatus::Ok && blitter.last_dwords() == 4);
  CHECK(blitter.fast_copy(w4, linear(0xA00000, 256), 0, 0, tiled(0x100000, 512, Tiling::Y), BltRect{0, 0, 32, 4}) == MemStatus::Ok);
  CHECK(blitter.fill(w4, linear(0x300000, 256), BltRect{0, 0, 4, 4}, 0) == MemStatus::Ok);
  CHECK(blitter.fast_copy(w4, linear(0xB00000, 256), 0, 0, tiled(0x100000, 512, Tiling::X), BltRect{0, 0, 32, 4}) == MemStatus::Ok);
  names_of(w4.written(), names, sizeof(names));
  CHECK(strcmp(names, "MI_FLUSH_DW XY_FAST_COPY_BLT XY_COLOR_BLT XY_FAST_COPY_BLT ") == 0);
  // 64 bits per pixel between Ys surfaces: colour depth 4, methods 3; tiled pitches in dwords.
  IntelMemCommandWriter w5{ArrayView<uint32_t>(space)};
  CHECK(blitter.fast_copy(w5, tiled(0x1000000, 4096, Tiling::Ys, 8), 0, 0, tiled(0x2000000, 8192, Tiling::Ys, 8), BltRect{0, 0, 16, 16}) ==
        MemStatus::Ok);
  CHECK(w5.count() == 14 && space[4] == (0x50800008u | (3u << 20) | (3u << 13)) && space[5] == ((4u << 24) | 2048) && space[11] == 1024);
  // Fence at the end.
  IntelMemCommandWriter w6{ArrayView<uint32_t>(space)};
  CHECK(blitter.finish(w6, PostSync::Dword, 0x1000, 7) == MemStatus::Ok);
  names_of(w6.written(), names, sizeof(names));
  CHECK(strcmp(names, "MI_FLUSH_DW ") == 0);

  // Refusals.
  IntelMemCommandWriter r{ArrayView<uint32_t>(space)};
  const BltRect rect{0, 0, 8, 8};
  CHECK(blitter.fast_copy(r, linear(0x800000, 256, 8), 0, 0, linear(0x100000, 256, 8), rect) == MemStatus::Unsupported);  // 64 bpp linear
  CHECK(blitter.fast_copy(r, linear(0x800000, 256, 3), 0, 0, linear(0x100000, 256, 3), rect) == MemStatus::BadArgument);
  CHECK(blitter.fast_copy(r, linear(0x800000, 264), 0, 0, linear(0x100000, 256), rect) == MemStatus::BadArgument);   // pitch % 16
  CHECK(blitter.fast_copy(r, linear(0x800000, 256), 1, 0, linear(0x100000, 256), rect) == MemStatus::BadArgument);   // start 4 bytes
  CHECK(blitter.fast_copy(r, linear(0x800000, 256), 0, 0, linear(0x100000, 256), BltRect{2, 0, 8, 8}) == MemStatus::BadArgument);
  CHECK(blitter.fast_copy(r, linear(0x800010, 256), 0, 0, linear(0x100000, 256), rect) == MemStatus::BadArgument);   // 64-byte base
  CHECK(blitter.fast_copy(r, tiled(0x800000, 256, Tiling::X), 0, 0, linear(0x100000, 256), rect) == MemStatus::BadArgument);  // X tile
  CHECK(blitter.fast_copy(r, linear(0x100000, 256), 0, 0, linear(0x100000 + 512, 256), rect) == MemStatus::BadArgument);   // overlap
  BltSurface front = linear(0x100000, 256);
  front.compressed_front_buffer = true;
  CHECK(blitter.fast_copy(r, linear(0x800000, 256), 0, 0, front, rect) == MemStatus::Unsupported);
  CHECK(blitter.fast_copy(r, tiled(0x800000, 256, Tiling::W), 0, 0, linear(0x100000, 256), rect) == MemStatus::Unsupported);
  CHECK(r.count() == 0);
}

void test_immediate() {
  uint32_t space[32] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  const uint32_t payload[] = {0x11, 0x22, 0x33};
  ArrayView<uint32_t> fixed;
  CHECK(IntelSklBlitter::begin_immediate(w, blt::XyPatBltImmediate::kHeader, ArrayView<const uint32_t>(payload), &fixed) == MemStatus::Ok);
  CHECK(w.count() == 10 && space[0] == (blt::XyPatBltImmediate::kHeader | 8) && fixed.size() == 6);
  CHECK(space[6] == 0x11 && space[8] == 0x33 && space[9] == 0);   // padded to an even payload
  CHECK(packet_set(fixed, blt::XyPatBltImmediate::kRasterOperation, 0xF0));
  CHECK((space[1] >> 16 & 0xFF) == 0xF0);
  char names[128];
  names_of(w.written(), names, sizeof(names));
  CHECK(strcmp(names, "XY_PAT_BLT_IMMEDIATE ") == 0);
  // Not an immediate form, a payload past the length field, a full writer.
  IntelMemCommandWriter r{ArrayView<uint32_t>(space)};
  CHECK(IntelSklBlitter::begin_immediate(r, blt::XyPatBlt::kHeader, ArrayView<const uint32_t>(payload), &fixed) == MemStatus::BadArgument);
  uint32_t big[252] = {};
  CHECK(IntelSklBlitter::begin_immediate(r, blt::XyFullImmediatePatternBlt::kHeader, ArrayView<const uint32_t>(big), &fixed) ==
        MemStatus::BadArgument);   // 10 + 252 - 2 > 255
  CHECK(IntelSklBlitter::begin_immediate(r, blt::XyTextImmediateBlt::kHeader, ArrayView<const uint32_t>(payload), nullptr) ==
        MemStatus::BadArgument);
  CHECK(r.count() == 0);
  IntelMemCommandWriter s{ArrayView<uint32_t>(space, 9)};
  CHECK(IntelSklBlitter::begin_immediate(s, blt::XyPatBltImmediate::kHeader, ArrayView<const uint32_t>(payload), &fixed) == MemStatus::NoSpace);
  CHECK(s.count() == 0);
}

void test_resolve() {
  int32_t sx = 3, sy = 4;
  BltRect d{-2, -3, 10, 10};
  CHECK(blt_resolve(&sx, &sy, &d) && sx == 5 && sy == 7 && d.x1 == 0 && d.y1 == 0);
  sx = -3, sy = 0, d = BltRect{0, 0, 2, 2};
  CHECK(!blt_resolve(&sx, &sy, &d));   // the source starts 3 left: nothing of a 2-wide blit is left
  CHECK(rop_reads_source(0xCC) && !rop_reads_pattern(0xCC) && rop_reads_pattern(0xF0) && !rop_reads_source(0xF0));
  CHECK(!rop_reads_source(0x00) && !rop_reads_pattern(0xFF) && rop_reads_source(0x66) && rop_reads_pattern(0x5A) && !rop_reads_source(0x5A));
}

// The walker on a blitter stream: every truncated prefix stops at the cut command, every bit flip stays inside the stream.
void test_walker_robust() {
  const IntelSklIdentity id = skylake();
  IntelSklBlitter blitter(id);
  uint32_t space[64] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(blitter.copy(w, tiled(0x800000, 512, Tiling::Y), 0, 0, linear(0x100000, 4096), BltRect{0, 0, 8, 8}) == MemStatus::Ok);
  const uint32_t payload[] = {1, 2};
  ArrayView<uint32_t> fixed;
  CHECK(IntelSklBlitter::begin_immediate(w, blt::XyTextImmediateBlt::kHeader, ArrayView<const uint32_t>(payload), &fixed) == MemStatus::Ok);
  CHECK(blitter.finish(w) == MemStatus::Ok);
  const uint32_t total = static_cast<uint32_t>(w.count());
  for (uint32_t cut = 0; cut <= total; ++cut) {
    IntelSklCommandWalker walker(ArrayView<const uint32_t>(space, cut), packet::kBlitter);
    WalkedCommand c;
    uint32_t end = 0;
    while (walker.next(&c)) end = c.offset + c.dwords;
    CHECK(end <= cut);
    if (walker.error() != WalkError::None) CHECK(walker.error() == WalkError::Truncated && walker.error_offset() == end);
  }
  for (uint32_t word = 0; word < total; ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint32_t copy[64];
      memcpy(copy, space, sizeof(copy));
      copy[word] ^= 1u << bit;
      IntelSklCommandWalker walker(ArrayView<const uint32_t>(copy, total), packet::kBlitter);
      WalkedCommand c;
      uint32_t end = 0;
      while (walker.next(&c)) {
        CHECK(c.offset == end && c.dwords >= 1 && c.offset + c.dwords <= total);
        end = c.offset + c.dwords;
      }
      if (walker.error() == WalkError::None) CHECK(end == total);
      else CHECK(walker.error_offset() == end);
    }
  }
}

}  // namespace

int main() {
  test_table();
  test_fill();
  test_copy();
  test_fast_copy();
  test_immediate();
  test_resolve();
  test_walker_robust();
  if (g_failed) {
    printf("IntelSklBlitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklBlitTest: all passed\n");
  return 0;
}
