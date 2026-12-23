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

// The blitter commands of Gen6SandyBridge.md 13.3 and the Blitter companion: the generated table against the companion's own checks,
// the exact dwords of the common commands, every one of the 26 commands with every field at its place, each rule of section 3 refused,
// and the batch helpers (Y-tiling select and restore, chunking and rebasing, the overlap rules, the setup state, the zero clip).
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Blitter.hpp"

using namespace hardware::intel_gen6;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Buffer {
  explicit Buffer(size_t n = 512) : space(n, 0xDEADBEEFu), w(ArrayView<uint32_t>(space.data(), space.size())) {}
  std::vector<uint32_t> out() const { return std::vector<uint32_t>(space.begin(), space.begin() + static_cast<long>(w.count())); }
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
};

BltRule rule_of(BltCommand c, const BltOperands& o, std::vector<uint32_t> payload = {}) {
  Buffer b;
  BltRule r = BltRule::None;
  const MemStatus st = emit_blt(b.w, c, o, ArrayView<const uint32_t>(payload.data(), payload.size()), &r);
  if (r != BltRule::None) {
    if (st != MemStatus::BadArgument || b.w.count() != 0) return BltRule::UnknownCommand;   // a refusal writes nothing
  }
  return r;
}

void test_table() {
  CHECK(blt::kBltCommandCount == 26);
  const blt::BltCommandInfo& copy = blt_info(BltCommand::XySrcCopyBlt);
  CHECK(copy.opcode == 0x53 && copy.header == 0x54C00006u && copy.dwords == 8 && copy.field_count == 7);
  const blt::BltCommandInfo& chroma = blt_info(BltCommand::XySrcCopyChromaBlt);
  CHECK(chroma.dwords == 10 && chroma.fields[7] == 18 && chroma.fields[8] == 19);
  CHECK(blt_info(BltCommand::ColorBlt).header == 0x50000003u && !blt_info(BltCommand::ColorBlt).xy);
  CHECK(blt_info(BltCommand::XyPixelBlt).uses_setup && !blt_info(BltCommand::XySetupBlt).uses_setup);
  CHECK(blt_info(BltCommand::XyMonoSrcCopyImmediateBlt).payload == blt::BltPayload::MonoSource);
  for (uint32_t i = 0; i < blt::kBltCommandCount; ++i) {
    const blt::BltCommandInfo& info = blt::kBltCommands[i];
    CHECK((info.header >> 29) == 2 && ((info.header >> 22) & 0x7F) == info.opcode && info.field_count + 1u == info.dwords);
  }
  uint64_t bits = 0;
  CHECK(blt_fixed_pattern_bits(5, &bits) && bits == 0x8142241818244281ull);
  CHECK(blt_fixed_pattern_bits(0, &bits) && bits == 0x00000000FF000000ull);
  CHECK(!blt_fixed_pattern_bits(6, &bits) && !blt_fixed_pattern_bits(12, &bits) && !blt_fixed_pattern_bits(15, &bits));
}

void test_common_dwords() {
  // XY_COLOR_BLT, 32 bpp linear, pitch 4096: header with both write bits, BR13 = pitch | ROP F0 | depth 3.
  BltOperands o;
  o.rop = 0xF0;
  o.destination = {0x00100000, 4096, BltTiling::Linear};
  o.rect = {10, 20, 30, 40};
  o.pattern_background = 0x11223344;
  Buffer b;
  CHECK(emit_blt(b.w, BltCommand::XyColorBlt, o) == MemStatus::Ok);
  CHECK(b.out() == (std::vector<uint32_t>{0x54300004u, 0x03F01000u, (20u << 16) | 10u, (40u << 16) | 30u, 0x00100000u, 0x11223344u}));

  // 16 bpp 5-6-5: only bit 20; the colour keeps 32 bits as given.
  o.depth = BltDepth::Rgb565;
  Buffer b16;
  CHECK(emit_blt(b16.w, BltCommand::XyColorBlt, o) == MemStatus::Ok);
  CHECK(b16.out()[0] == 0x54100004u && b16.out()[1] == 0x01F01000u);

  // XY_SRC_COPY_BLT: X-tiled destination (pitch in dwords), Y-tiled source with BCS_SWCTRL bit 0, negative source coordinates.
  BltOperands c;
  c.destination = {0x00200000, 8192, BltTiling::X};
  c.source = {0x00400000, 1024, BltTiling::Y};
  c.y_tiling = bltreg::kSwctrlSourceY;
  c.rect = {0, 0, 64, 32};
  c.source_x = -4;
  c.source_y = -2;
  Buffer bc;
  CHECK(emit_blt(bc.w, BltCommand::XySrcCopyBlt, c) == MemStatus::Ok);
  CHECK(bc.out() == (std::vector<uint32_t>{0x54F08806u, 0x03CC0800u, 0u, (32u << 16) | 64u, 0x00200000u, 0xFFFEFFFCu, 256u, 0x00400000u}));

  // The non-XY forms: BR14 = height << 16 | width in bytes; SRC_COPY_BLT's bit 30 is the direction; a negative linear pitch.
  BltOperands n;
  n.rop = 0xF0;
  n.depth = BltDepth::Bpp8;
  n.destination = {0x5000, -640, BltTiling::Linear};
  n.width_bytes = 640;
  n.height = 480;
  n.pattern_background = 0x7F;
  Buffer bn;
  CHECK(emit_blt(bn.w, BltCommand::ColorBlt, n) == MemStatus::Ok);
  CHECK(bn.out() == (std::vector<uint32_t>{0x50100003u, 0x00F0FD80u, (480u << 16) | 640u, 0x5000u, 0x7Fu}));
  BltOperands s;
  s.right_to_left = true;
  s.destination = {0x6000, 256, BltTiling::Linear};
  s.source = {0x7000, 256, BltTiling::Linear};
  s.width_bytes = 128;
  s.height = 4;
  Buffer bs;
  CHECK(emit_blt(bs.w, BltCommand::SrcCopyBlt, s) == MemStatus::Ok);
  CHECK(bs.out() == (std::vector<uint32_t>{0x50F00004u, 0x43CC0100u, (4u << 16) | 128u, 0x6000u, 256u, 0x7000u}));
}

// Operands that every command accepts, with a distinct value in each field so that its position can be checked.
BltOperands every_field(const blt::BltCommandInfo& info) {
  BltOperands o;
  auto has = [&](uint8_t br) {
    for (uint32_t i = 0; i < info.field_count; ++i)
      if (info.fields[i] == br) return true;
    return false;
  };
  if (has(13) || has(1)) o.destination.pitch = 1024;
  if (has(9)) o.destination.address = 0x00010000;
  if (has(11)) o.source.pitch = 2048;
  if (has(12)) o.source.address = 0x00020000;
  if (has(22)) o.rect = has(23) ? BltRect{1, 2, 9, 3} : BltRect{1, 2, 0, 0};
  if (has(26)) { o.source_x = 4; o.source_y = 5; }
  if (has(14)) { o.width_bytes = 32; o.height = 6; }
  if (has(24)) o.clip_rect = {0, 0, 100, 200};
  if (has(15) || has(7)) o.pattern_address = 0x00030000;
  if (has(20)) o.mono_pattern = 0x0807060504030201ull;
  if (has(5)) o.setup_background = 0x05050505;
  if (has(6)) o.setup_foreground = 0x06060606;
  if (has(16)) o.pattern_background = 0x16161616;
  if (has(17)) o.pattern_foreground = 0x17171717;
  const bool chroma = info.opcode == 0x73 || info.opcode == 0x76 || info.opcode == 0x77;
  if (has(18)) { if (chroma) o.chroma_low = 0x18181818; else o.source_background = 0x18181818; }
  if (has(19)) { if (chroma) o.chroma_high = 0x19191919; else o.source_foreground = 0x19191919; }
  return o;
}

uint32_t expected_field(uint8_t br, const BltOperands& o, bool chroma) {
  switch (br) {
    case 1: case 13: return 0x03CC0400u;
    case 5: return o.setup_background;
    case 6: return o.setup_foreground;
    case 7: case 15: return 0x00030000u;
    case 9: return 0x00010000u;
    case 11: return 2048u;
    case 12: return 0x00020000u;
    case 14: return (6u << 16) | 32u;
    case 16: return o.pattern_background;
    case 17: return o.pattern_foreground;
    case 18: return chroma ? o.chroma_low : o.source_background;
    case 19: return chroma ? o.chroma_high : o.source_foreground;
    case 20: return 0x04030201u;
    case 21: return 0x08070605u;
    case 22: return (2u << 16) | 1u;
    case 23: return (3u << 16) | 9u;
    case 24: return 0u;
    case 25: return (200u << 16) | 100u;
    case 26: return (5u << 16) | 4u;
  }
  return 0xFFFFFFFFu;
}

void test_every_command() {
  for (uint32_t i = 0; i < blt::kBltCommandCount; ++i) {
    const BltCommand c = static_cast<BltCommand>(i);
    const blt::BltCommandInfo& info = blt_info(c);
    const BltOperands o = every_field(info);
    const uint32_t n = blt_payload_dwords(c, o);
    std::vector<uint32_t> payload(n);
    for (uint32_t k = 0; k < n; ++k) payload[k] = 0xA0000000u + k;
    Buffer b;
    BltRule r = BltRule::UnknownCommand;
    const MemStatus st = emit_blt(b.w, c, o, ArrayView<const uint32_t>(payload.data(), payload.size()), &r);
    if (st != MemStatus::Ok) printf("  %s: %s\n", info.name, blt_rule_name(r));
    CHECK(st == MemStatus::Ok);
    const std::vector<uint32_t> out = b.out();
    CHECK(out.size() == blt_dwords(c, n));
    if (out.size() != blt_dwords(c, n)) continue;
    CHECK((out[0] & 0xFFC00000u) == (info.header & 0xFFC00000u));
    CHECK((out[0] & (info.xy ? 0xFFu : 0x1Fu)) == info.dwords - 2u + n);
    const bool chroma = info.opcode == 0x73 || info.opcode == 0x76 || info.opcode == 0x77;
    for (uint32_t f = 0; f < info.field_count; ++f) CHECK(out[1 + f] == expected_field(info.fields[f], o, chroma));
    for (uint32_t k = 0; k < n; ++k) CHECK(out[info.dwords + k] == payload[k]);
  }
  // Payload sizes: a mono source of 20 pixels with offset 3: lines of 32 bits, 3 lines = 3 dwords -> 4 (whole quadwords).
  BltOperands m;
  m.rect = {0, 0, 20, 3};
  m.mono_source_offset = 3;
  CHECK(blt_payload_dwords(BltCommand::XyMonoSrcCopyImmediateBlt, m) == 4);
  m.mono_source_offset = 0;
  m.rect = {0, 0, 16, 4};
  CHECK(blt_payload_dwords(BltCommand::XyMonoSrcCopyImmediateBlt, m) == 2);
  BltOperands t;
  t.rect = {0, 0, 9, 3};
  CHECK(blt_payload_dwords(BltCommand::XyTextImmediateBlt, t) == 2);    // 27 bits packed
  t.text_byte_packed = true;
  t.rect = {0, 0, 9, 9};
  CHECK(blt_payload_dwords(BltCommand::XyTextImmediateBlt, t) == 6);    // 9 lines of 2 bytes = 18 bytes = 5 dwords -> 6
  BltOperands p;
  p.depth = BltDepth::Bpp8;
  CHECK(blt_payload_dwords(BltCommand::XyPatBltImmediate, p) == 16);
  p.depth = BltDepth::Argb1555;
  CHECK(blt_payload_dwords(BltCommand::XyPatBltImmediate, p) == 32);
  p.depth = BltDepth::Bpp32;
  CHECK(blt_payload_dwords(BltCommand::XyFullImmediatePatternBlt, p) == 64);
}

void test_rules() {
  BltOperands fill;
  fill.rop = 0xF0;
  fill.destination = {0x10000, 4096, BltTiling::Linear};
  fill.rect = {0, 0, 16, 16};
  CHECK(rule_of(BltCommand::XyColorBlt, fill) == BltRule::None);

  BltOperands o = fill;
  o.destination.tiling = BltTiling::X;
  o.destination.pitch = 4000;                   // not a multiple of 512
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::Pitch);
  o.destination.pitch = 512 * 300;              // above 32767 dwords
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::Pitch);
  o.destination.pitch = -4096;                  // no negative tiled pitch
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::Pitch);
  o.destination.pitch = 4096;
  o.destination.address = 0x10800;              // tiled base not 4 KiB aligned
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::TiledAddress);
  o.destination.address = 0x10000;
  o.y_tiling = bltreg::kSwctrlDestinationY;     // X tiling while BCS_SWCTRL says Y
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::TilingSelect);
  o.destination.tiling = BltTiling::Y;
  o.destination.pitch = 128 * 3;
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::None);
  o.y_tiling = 0;                               // Y tiling without the select
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::TilingSelect);

  o = fill;
  o.destination.pitch = 40000;                  // linear limit
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::Pitch);
  o = fill;
  o.destination.address = uint64_t{1} << 32;
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::Address);
  o = fill;
  o.rect = {5, 5, 5, 9};
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::EmptyRectangle);
  o.rect = {0, 0, 40000, 1};
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::Coordinates);
  o = fill;
  o.pattern_address = 0x1000;                   // XY_COLOR_BLT has no pattern
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::UnusedOption);
  o = fill;
  o.source_x = 1;
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::UnusedOption);
  o = fill;
  o.right_to_left = true;
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::UnusedOption);
  o = fill;
  o.pattern_seed_x = 1;
  CHECK(rule_of(BltCommand::XyColorBlt, o) == BltRule::UnusedOption);

  BltOperands copy;
  copy.destination = {0x10000, 4096, BltTiling::Linear};
  copy.source = {0x20000, 4098, BltTiling::Linear};   // a linear colour source pitch must be a multiple of 4
  copy.rect = {0, 0, 8, 8};
  CHECK(rule_of(BltCommand::XySrcCopyBlt, copy) == BltRule::SourcePitch);
  copy.source.pitch = 4096;
  CHECK(rule_of(BltCommand::XySrcCopyBlt, copy) == BltRule::None);

  BltOperands nonxy;
  nonxy.destination = {0x10000, 4096, BltTiling::X};
  nonxy.width_bytes = 64;
  nonxy.height = 1;
  CHECK(rule_of(BltCommand::ColorBlt, nonxy) == BltRule::TiledNotAllowed);
  nonxy.destination.tiling = BltTiling::Linear;
  nonxy.height = 0;
  CHECK(rule_of(BltCommand::ColorBlt, nonxy) == BltRule::Size);
  nonxy.height = 8192;
  CHECK(rule_of(BltCommand::ColorBlt, nonxy) == BltRule::Size);

  BltOperands pat;
  pat.destination = {0x10000, 4096, BltTiling::Linear};
  pat.rect = {0, 0, 8, 8};
  pat.pattern_address = 0x100 + 0x80;           // 32 bpp needs 256
  CHECK(rule_of(BltCommand::XyPatBlt, pat) == BltRule::PatternAlignment);
  pat.depth = BltDepth::Rgb565;                 // 16 bpp needs 128
  CHECK(rule_of(BltCommand::XyPatBlt, pat) == BltRule::None);

  BltOperands mono;
  mono.destination = {0x10000, 4096, BltTiling::Linear};
  mono.rect = {0, 0, 8, 8};
  mono.solid_pattern = true;
  mono.mono_pattern_transparent = true;
  CHECK(rule_of(BltCommand::XyMonoPatBlt, mono) == BltRule::Transparency);
  mono.mono_pattern_transparent = false;
  mono.pattern_seed_y = 8;
  CHECK(rule_of(BltCommand::XyMonoPatBlt, mono) == BltRule::Seed);

  BltOperands fixed;
  fixed.destination = {0x10000, 4096, BltTiling::Linear};
  fixed.rect = {0, 0, 8, 8};
  fixed.fixed_pattern = 6;
  CHECK(rule_of(BltCommand::XyMonoPatFixedBlt, fixed) == BltRule::FixedPattern);
  fixed.fixed_pattern = 11;
  Buffer bf;
  CHECK(emit_blt(bf.w, BltCommand::XyMonoPatFixedBlt, fixed) == MemStatus::Ok);
  CHECK((bf.out()[0] & (0xFu << 15)) == (11u << 15));

  BltOperands scan;
  scan.rect = {0, 4, 100, 6};
  CHECK(rule_of(BltCommand::XyScanlinesBlt, scan) == BltRule::ScanLine);
  scan.rect = {0, 4, 100, 5};
  CHECK(rule_of(BltCommand::XyScanlinesBlt, scan) == BltRule::None);

  BltOperands setup;
  setup.destination = {0x10000, 4096, BltTiling::Linear};
  setup.clip_rect = {-1, 0, 10, 10};
  CHECK(rule_of(BltCommand::XySetupBlt, setup) == BltRule::Clip);
  setup.clip_rect = {10, 0, 5, 10};
  CHECK(rule_of(BltCommand::XySetupBlt, setup) == BltRule::Clip);
  setup.clip_rect = {0, 0, 32768, 10};
  CHECK(rule_of(BltCommand::XySetupBlt, setup) == BltRule::Clip);
  setup.clip_rect = {};
  CHECK(rule_of(BltCommand::XySetupBlt, setup) == BltRule::None);

  BltOperands chroma;
  chroma.destination = {0x10000, 4096, BltTiling::Linear};
  chroma.rect = {0, 0, 8, 8};
  chroma.chroma_mode = 3;                        // source key: not for the pattern CHROMA commands
  CHECK(rule_of(BltCommand::XyPatChromaBlt, chroma) == BltRule::ChromaMode);
  chroma.chroma_mode = 2;                        // only 0 means off
  CHECK(rule_of(BltCommand::XyPatChromaBlt, chroma) == BltRule::ChromaMode);
  chroma.chroma_mode = 7;
  CHECK(rule_of(BltCommand::XyPatChromaBlt, chroma) == BltRule::None);
  BltOperands sck = chroma;
  sck.source = {0x20000, 4096, BltTiling::Linear};
  sck.chroma_mode = 1;
  CHECK(rule_of(BltCommand::XySrcCopyChromaBlt, sck) == BltRule::None);
  Buffer bk;
  CHECK(emit_blt(bk.w, BltCommand::XySrcCopyChromaBlt, sck) == MemStatus::Ok);
  CHECK(((bk.out()[0] >> 17) & 7u) == 1u);

  BltOperands ms;
  ms.destination = {0x10000, 32768 - 1, BltTiling::Linear};
  ms.rect = {-10000, 0, 30000, 1};               // 40000 pixels of mono source
  ms.source.address = 0x40000;
  CHECK(rule_of(BltCommand::XyMonoSrcCopyBlt, ms) == BltRule::MonoWidth);
  ms.rect = {0, 0, 32, 1};
  ms.source.tiling = BltTiling::X;               // mono sources are linear
  CHECK(rule_of(BltCommand::XyMonoSrcCopyBlt, ms) == BltRule::TiledNotAllowed);

  BltOperands imm;
  imm.destination = {0x10000, 4096, BltTiling::Linear};
  imm.rect = {0, 0, 16, 4};                      // 2 dwords
  CHECK(rule_of(BltCommand::XyMonoSrcCopyImmediateBlt, imm, {1, 2, 3, 4}) == BltRule::Payload);
  CHECK(rule_of(BltCommand::XyMonoSrcCopyImmediateBlt, imm, {1}) == BltRule::Payload);
  CHECK(rule_of(BltCommand::XyMonoSrcCopyImmediateBlt, imm, {1, 2}) == BltRule::None);
  CHECK(rule_of(BltCommand::XyColorBlt, fill, {1, 2}) == BltRule::Payload);
  CHECK(rule_of(static_cast<BltCommand>(26), fill) == BltRule::UnknownCommand);

  // A full writer: NoSpace and nothing written.
  std::vector<uint32_t> small(5, 0);
  IntelMemCommandWriter w(ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(emit_blt(w, BltCommand::XyColorBlt, fill) == MemStatus::NoSpace && w.count() == 0);
}

const uint32_t kFlush[3] = {0x13000001u, 0, 0};

void test_batch_y_tiling() {
  Buffer b;
  IntelGen6BltBatch batch(b.w);
  BltImage dst;
  dst.surface = {0x100000, 512, BltTiling::Y};
  dst.width = 128;
  dst.height = 64;
  CHECK(batch.fill(dst, {0, 0, 128, 64}, 0xFF00FF00u) == MemStatus::Ok);
  CHECK(batch.y_tiling() == bltreg::kSwctrlDestinationY);
  CHECK(batch.fill(dst, {0, 0, 4, 4}, 1) == MemStatus::Ok);       // no second select
  BltPostSync post{0x2008, 77};
  CHECK(batch.finish(&post) == MemStatus::Ok);
  CHECK(batch.y_tiling() == 0);
  const std::vector<uint32_t> want = {
      kFlush[0], 0, 0, 0x11000001u, 0x22200u, 0x00030002u,
      0x54300804u, 0x03F00080u, 0u, (64u << 16) | 128u, 0x100000u, 0xFF00FF00u,
      0x54300804u, 0x03F00080u, 0u, (4u << 16) | 4u, 0x100000u, 1u,
      kFlush[0], 0, 0, 0x11000001u, 0x22200u, 0x00030000u,
      0x13004001u, 0x2008u | 4u, 77u,
  };
  CHECK(b.out() == want);
  // A post-sync address that is not 8-byte aligned: refused, nothing written.
  Buffer b2;
  IntelGen6BltBatch batch2(b2.w);
  BltPostSync bad{0x2004, 1};
  CHECK(batch2.finish(&bad) == MemStatus::BadArgument && b2.w.count() == 0);
}

void test_batch_chunks() {
  // 20000 x 2 linear 8 bpp: two chunks, the second rebased by 16384 pixels.
  Buffer b;
  IntelGen6BltBatch batch(b.w);
  BltImage dst;
  dst.surface = {0x1000000, 20000, BltTiling::Linear};
  dst.width = 20000;
  dst.height = 2;
  dst.element_bytes = 1;
  CHECK(batch.fill(dst, {0, 0, 20000, 2}, 5) == MemStatus::Ok);
  std::vector<uint32_t> out = b.out();
  CHECK(out.size() == 12);
  if (out.size() == 12) {
    CHECK(out[3] == ((2u << 16) | 16384u) && out[4] == 0x1000000u);
    CHECK(out[9] == ((2u << 16) | (20000u - 16384u)) && out[10] == 0x1000000u + 16384u);
    CHECK(out[0] == 0x54100004u && out[1] == 0x00F04E20u && out[5] == 5u);
  }
  // X-tiled at (600, 20), 4-byte pixels, pitch 4096: base + 2 tile rows (2 * 8 * 4096) + 4 tile columns, inside offset (88, 4).
  Buffer bt;
  IntelGen6BltBatch tb(bt.w);
  BltImage xt;
  xt.surface = {0x200000, 4096, BltTiling::X};
  xt.width = 1024;
  xt.height = 64;
  CHECK(tb.fill(xt, {600, 20, 610, 21}, 9) == MemStatus::Ok);
  out = bt.out();
  CHECK(out.size() == 6 && out[2] == ((4u << 16) | 88u) && out[3] == ((5u << 16) | 98u) && out[4] == 0x200000u + 2 * 8 * 4096u + 4 * 4096u);
  // 8-byte elements are filled as twice as many 32-bit pixels.
  Buffer b8;
  IntelGen6BltBatch eb(b8.w);
  BltImage wide;
  wide.surface = {0x300000, 1024, BltTiling::Linear};
  wide.width = 128;
  wide.height = 8;
  wide.element_bytes = 8;
  CHECK(eb.fill(wide, {0, 0, 10, 1}, 3) == MemStatus::Ok);
  CHECK(b8.out()[3] == ((1u << 16) | 20u));
  // Outside the image, an unsupported element size.
  BltRule r = BltRule::None;
  CHECK(eb.fill(wide, {0, 0, 129, 1}, 3, &r) == MemStatus::BadArgument && r == BltRule::Bounds);
  wide.element_bytes = 3;
  CHECK(eb.fill(wide, {0, 0, 1, 1}, 3, &r) == MemStatus::BadArgument && r == BltRule::Bounds);
}

void test_batch_copies() {
  // Two surfaces, Y-tiled source and X-tiled destination: one select with bit 0 only.
  Buffer b;
  IntelGen6BltBatch batch(b.w);
  BltImage src, dst;
  src.surface = {0x400000, 1024, BltTiling::Y};
  src.width = 256;
  src.height = 64;
  dst.surface = {0x800000, 1024, BltTiling::X};
  dst.width = 256;
  dst.height = 64;
  CHECK(batch.copy(src, 0, 0, dst, {0, 0, 16, 16}) == MemStatus::Ok);
  std::vector<uint32_t> out = b.out();
  CHECK(out.size() == 14 && out[5] == 0x00030001u && out[6] == 0x54F08806u);

  // A self-copy of a tiled surface moving down: chunks bottom to top, one base for both, the zero clip after each command.
  Buffer bs;
  IntelGen6BltBatch sb(bs.w);
  BltImage self;
  self.surface = {0x1000000, 4096, BltTiling::X};
  self.width = 1024;
  self.height = 20000;
  CHECK(sb.copy(self, 0, 0, self, {0, 100, 8, 100 + 17000}) == MemStatus::Ok);
  out = bs.out();
  CHECK(out.size() == 2 * (8 + 3));
  if (out.size() == 22) {
    // First command: the second chunk of rows (16384 to 17000), source rows from 16384.
    CHECK(out[0] == 0x54F08806u);
    CHECK(out[4] == out[7]);                              // one base
    CHECK((out[8] & 0xFFFFFFFFu) == 0x40C00001u && out[9] == 0 && out[10] == 0);
    CHECK(out[11] == 0x54F08806u && out[15] == out[18]);
    CHECK(out[4] > out[15]);                              // the lower chunk first
  }
  CHECK(!sb.clip_loaded());

  // A linear self-copy that overlaps with a pitch that is not a multiple of 64: refused without a temporary, through it with one.
  Buffer bl;
  IntelGen6BltBatch lb(bl.w);
  BltImage lin;
  lin.surface = {0x2000000, 100 * 4, BltTiling::Linear};
  lin.width = 100;
  lin.height = 100;
  BltRule r = BltRule::None;
  CHECK(lb.copy(lin, 0, 0, lin, {1, 1, 51, 51}, nullptr, &r) == MemStatus::BadArgument && r == BltRule::Overlap && bl.w.count() == 0);
  BltImage tmp;
  tmp.surface = {0x3000000, 256, BltTiling::Linear};
  tmp.width = 64;
  tmp.height = 64;
  CHECK(lb.copy(lin, 0, 0, lin, {1, 1, 51, 51}, &tmp) == MemStatus::Ok);
  out = bl.out();
  CHECK(out.size() == 8 + 3 + 8 + 3);                    // copy, flush, copy, zero clip
  if (out.size() == 22) {
    CHECK(out[4] == 0x3000000u && out[7] == 0x2000000u);
    CHECK(out[8] == 0x13000001u && out[19] == 0x40C00001u);
  }
  BltImage small = tmp;
  small.width = 10;
  CHECK(lb.copy(lin, 0, 0, lin, {1, 1, 51, 51}, &small, &r) == MemStatus::BadArgument && r == BltRule::Overlap);
  // With a pitch that is a multiple of 64 the engine copies it directly (same base, direction chosen by the hardware).
  Buffer bd;
  IntelGen6BltBatch db(bd.w);
  BltImage lin64 = lin;
  lin64.surface.pitch = 448;
  CHECK(db.copy(lin64, 0, 0, lin64, {1, 1, 51, 51}) == MemStatus::Ok);
  out = bd.out();
  CHECK(out.size() == 11 && out[4] == out[7] && out[5] == 0u && out[3] == ((51u << 16) | 51u) && out[2] == ((1u << 16) | 1u));
  // Mismatched element sizes; a source rectangle outside the source.
  BltImage wide = dst;
  wide.element_bytes = 8;
  CHECK(db.copy(src, 0, 0, wide, {0, 0, 1, 1}, nullptr, &r) == MemStatus::BadArgument && r == BltRule::Bounds);
  CHECK(db.copy(src, 250, 0, dst, {0, 0, 16, 1}, nullptr, &r) == MemStatus::BadArgument && r == BltRule::Bounds);
}

void test_batch_setup_state() {
  Buffer b;
  IntelGen6BltBatch batch(b.w);
  BltOperands px;
  px.rect = {3, 4, 0, 0};
  BltRule r = BltRule::None;
  CHECK(batch.command(BltCommand::XyPixelBlt, px, {}, &r) == MemStatus::BadArgument && r == BltRule::SetupMissing);
  BltOperands clip;
  clip.destination = {0x10000, 4096, BltTiling::Linear};
  clip.rect = {0, 0, 4, 4};
  clip.clip = true;
  CHECK(batch.command(BltCommand::XyColorBlt, clip, {}, &r) == MemStatus::BadArgument && r == BltRule::SetupMissing);
  CHECK(b.w.count() == 0);

  BltOperands setup;
  setup.destination = {0x10000, -4096, BltTiling::Linear};
  CHECK(batch.command(BltCommand::XySetupBlt, setup) == MemStatus::Ok && batch.setup_loaded() && batch.clip_loaded());
  CHECK(batch.command(BltCommand::XyPixelBlt, px, {}, &r) == MemStatus::BadArgument && r == BltRule::NegativePitch);
  BltOperands scan;
  scan.rect = {0, 4, 10, 5};
  CHECK(batch.command(BltCommand::XyScanlinesBlt, scan) == MemStatus::Ok);
  CHECK(batch.command(BltCommand::XyColorBlt, clip) == MemStatus::Ok);

  // A Y-tiled setup: the setup-dependent commands get the destination select.
  Buffer by;
  IntelGen6BltBatch yb(by.w);
  BltOperands ys;
  ys.destination = {0x20000, 1024, BltTiling::Y};
  CHECK(yb.command(BltCommand::XySetupBlt, ys) == MemStatus::Ok && yb.y_tiling() == bltreg::kSwctrlDestinationY);
  CHECK(yb.command(BltCommand::XyPixelBlt, px) == MemStatus::Ok);
  const std::vector<uint32_t> out = by.out();
  CHECK(out.size() == 6 + 8 + 2 && (out[14] & bltreg::kDestinationTiled) != 0);

  // An immediate blit is the last command until something follows it.
  Buffer bi;
  IntelGen6BltBatch ib(bi.w);
  BltOperands imm;
  imm.destination = {0x10000, 4096, BltTiling::Linear};
  imm.rect = {0, 0, 16, 4};
  const uint32_t bits[2] = {0x12345678, 0x9ABCDEF0};
  CHECK(ib.command(BltCommand::XyMonoSrcCopyImmediateBlt, imm, ArrayView<const uint32_t>(bits, 2)) == MemStatus::Ok);
  CHECK(ib.needs_following_command());
  CHECK(ib.finish() == MemStatus::Ok && !ib.needs_following_command());
  CHECK(bi.out().size() == 9 + 3 && bi.out()[0] == 0x5C700007u && bi.out()[9] == 0x13000001u);

  // A writer too small for the select and the command: NoSpace, nothing written.
  std::vector<uint32_t> tiny(8, 0);
  IntelMemCommandWriter w(ArrayView<uint32_t>(tiny.data(), tiny.size()));
  IntelGen6BltBatch nb(w);
  BltImage yimg;
  yimg.surface = {0x100000, 512, BltTiling::Y};
  yimg.width = 128;
  yimg.height = 64;
  CHECK(nb.fill(yimg, {0, 0, 8, 8}, 0) == MemStatus::NoSpace && w.count() == 0 && nb.y_tiling() == 0);
}

}  // namespace

int main() {
  test_table();
  test_common_dwords();
  test_every_command();
  test_rules();
  test_batch_y_tiling();
  test_batch_chunks();
  test_batch_copies();
  test_batch_setup_state();
  if (g_failed) {
    printf("IntelGen6BlitterTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6BlitterTest: all passed\n");
  return 0;
}
