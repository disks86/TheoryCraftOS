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

// The R300/R400 fragment encoder (AMD/R300/AmdR300Fragment) against docs/Hardware/AMD/R300.md 11.10: the 24-bit constant format,
// texture and ALU words worked out from the field tables, every selector of the swizzle tables and the move legalisation, node
// layout (right alignment, the no-op ALU, US_CONFIG, US_CODE_OFFSET), indirection rules, the R400 extended mode (banks, US_CODE_EXT,
// extension address words, the bank reset, the zero writes on R400 chips that do not use it), the upload order, every rejection,
// and programs run in the US model (tests/FakeAmdR300Us.hpp) on pixels.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Stream.hpp"
#include "FakeAmdR300Us.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Fragment.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
constexpr uint16_t kR300 = 0x4144, kRv350 = 0x4150, kR420 = 0x4A48, kRs480 = 0x5954, kRs690 = 0x791E;

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }

struct Out {
  DmaArena arena;
  List<uint32_t> list{arena};
  AmdR300CommandWriter writer{list};
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> w;
    for (uint64_t i = 0; i < list.count(); ++i) w.push_back(list[i]);
    return w;
  }
};

void test_float24() {
  CHECK(us_float24(fb(1.0f)) == 0x3F0000);
  CHECK(us_float24(fb(2.0f)) == 0x400000);
  CHECK(us_float24(fb(-0.5f)) == 0xBE0000);
  CHECK(us_float24(fb(1.5f)) == 0x3F8000);
  CHECK(us_float24(fb(1.0f + 1.0f / 65536.0f)) == 0x3F0001);
  CHECK(us_float24(fb(1.0f + 1.0f / 131072.0f)) == 0x3F0000);   // below the 16 kept bits: dropped
  CHECK(us_float24(0) == 0 && us_float24(0x80000000u) == 0);
  CHECK(us_float24(fb(ldexpf(1.0f, -63))) == 0);                  // exponent field 0: zero
  CHECK(us_float24(fb(ldexpf(1.0f, -62))) == 0x010000);           // the smallest value
  CHECK(us_float24(fb(ldexpf(1.0f, 63))) == 0x7E0000);            // the largest exponent
  CHECK(us_float24(fb(ldexpf(1.0f, 64))) == 0x7EFFFF);            // too large: clamped
  CHECK(us_float24(fb(-ldexpf(1.0f, 100))) == 0xFEFFFF);
  CHECK(us_float24(0x7F800000u) == 0x7EFFFF && us_float24(0xFF800000u) == 0xFEFFFF);
  CHECK(us_float24(0x7FC00000u) == 0);                            // NaN
  CHECK(us_float24(1) == 0);                                      // a denormal
  // Round trip through the model's decoder for a spread of values.
  for (float v : {0.25f, 0.75f, -3.0f, 100.0f, 1.0f / 3.0f}) CHECK(fabsf(r300_float24_to_float(us_float24(fb(v))) - v) < fabsf(v) / 32768);
}

void test_tex_words() {
  uint32_t w = 0;
  UsTexInstruction t{UsTexOp::Projective, 9, 3, 17};
  CHECK(encode_us_tex(t, false, &w) == FragmentStatus::Ok);
  CHECK(w == (3u | 17u << 6 | 9u << 11 | 3u << 15));
  // R400 extension bits for temporaries 32-63.
  t = {UsTexOp::Sample, 1, 40, 63};
  CHECK(encode_us_tex(t, false, &w) == FragmentStatus::BadInstruction);
  CHECK(encode_us_tex(t, true, &w) == FragmentStatus::Ok);
  CHECK(w == (8u | 31u << 6 | 1u << 11 | 1u << 15 | 1u << 19 | 1u << 20));
  // Kill: unit and destination are 0.
  t = {UsTexOp::Kill, 7, 5, 12};
  CHECK(encode_us_tex(t, false, &w) == FragmentStatus::Ok && w == (5u | 2u << 15));
  t = {UsTexOp::LodBias, 15, 31, 31};
  CHECK(encode_us_tex(t, false, &w) == FragmentStatus::Ok && w == (31u | 31u << 6 | 15u << 11 | 4u << 15));
  t = {static_cast<UsTexOp>(5), 0, 0, 0};
  CHECK(encode_us_tex(t, false, &w) == FragmentStatus::BadInstruction);
  t = {UsTexOp::Sample, 16, 0, 0};
  CHECK(encode_us_tex(t, false, &w) == FragmentStatus::BadInstruction);
  t = {UsTexOp::Sample, 0, 64, 0};
  CHECK(encode_us_tex(t, true, &w) == FragmentStatus::BadInstruction);
}

UsAluInstruction mov_rgba(uint8_t dest, UsAluSource src, bool output) {
  UsAluInstruction i;
  i.rgb.src[0] = src, i.alpha.src[0] = src;
  i.rgb.arg[0].select = us_rgb_sel::kSrc0Rgb, i.rgb.arg[1].select = us_rgb_sel::kOne, i.rgb.arg[2].select = us_rgb_sel::kZero;
  i.alpha.arg[0].select = us_alpha_sel::kSrc0A, i.alpha.arg[1].select = us_alpha_sel::kOne, i.alpha.arg[2].select = us_alpha_sel::kZero;
  i.rgb.dest = dest, i.alpha.dest = dest;
  if (output) {
    i.rgb.output_mask = 7, i.alpha.output = true;
  } else {
    i.rgb.write_mask = 7, i.alpha.write = true;
  }
  return i;
}

void test_alu_words() {
  UsAluInstruction i;
  i.rgb.src[0] = {false, 3}, i.rgb.src[1] = {true, 31}, i.rgb.src[2] = {false, 30};
  i.rgb.dest = 7, i.rgb.write_mask = 5, i.rgb.output_mask = 2, i.rgb.target = 3;
  i.rgb.arg[0] = {us_rgb_sel::kSrc1Rgb, UsArgMod::Negate};
  i.rgb.arg[1] = {us_rgb_sel::kSrc0Abg, UsArgMod::NegativeAbsolute};
  i.rgb.arg[2] = {us_rgb_sel::kSrcpBbb, UsArgMod::Absolute};
  i.rgb.presub = UsPresub::Src1PlusSrc0, i.rgb.op = UsRgbOp::Cmp, i.rgb.omod = UsOmod::Div8, i.rgb.clamp = true;
  i.nop_after = true;
  i.alpha.src[0] = {true, 0}, i.alpha.src[1] = {false, 1}, i.alpha.src[2] = {false, 2};
  i.alpha.dest = 9, i.alpha.write = true, i.alpha.output = true, i.alpha.target = 2, i.alpha.depth = true;
  i.alpha.arg[0] = {us_alpha_sel::kSrc2A, UsArgMod::None};
  i.alpha.arg[1] = {us_alpha_sel::kHalf, UsArgMod::Absolute};
  i.alpha.arg[2] = {8, UsArgMod::Negate};
  i.alpha.presub = UsPresub::OneMinusSrc0, i.alpha.op = UsAlphaOp::Rsq, i.alpha.omod = UsOmod::Mul2;
  UsAluWords w;
  CHECK(encode_us_alu(i, false, &w) == FragmentStatus::Ok);
  CHECK(w.rgb_addr == (3u | (31u | 32u) << 6 | 30u << 12 | 7u << 18 | 5u << 23 | 2u << 26 | 3u << 29));
  CHECK(w.alpha_addr == (32u | 1u << 6 | 2u << 12 | 9u << 18 | 1u << 23 | 1u << 24 | 2u << 25 | 1u << 27));
  CHECK(w.rgb_inst == (4u | 1u << 5 | 29u << 7 | 3u << 12 | 18u << 14 | 2u << 19 | 2u << 21 | 8u << 23 | 6u << 27 | 1u << 30 | 1u << 31));
  CHECK(w.alpha_inst == (11u | 0u << 5 | 18u << 7 | 2u << 12 | 8u << 14 | 1u << 19 | 3u << 21 | 11u << 23 | 1u << 27));
  CHECK(w.ext_addr == 0);

  // Extended mode: bit 5 of the register numbers in the extension word.
  UsAluInstruction e = mov_rgba(40, {false, 33}, false);
  e.rgb.src[2] = {false, 63};
  e.alpha.src[1] = {false, 32};
  CHECK(encode_us_alu(e, false, &w) == FragmentStatus::BadInstruction);
  CHECK(encode_us_alu(e, true, &w) == FragmentStatus::Ok);
  CHECK(w.ext_addr == (1u | 1u << 2 | 1u << 3 | 1u << 4 | 1u << 5 | 1u << 7));
  CHECK(((w.rgb_addr >> 18) & 31) == 8 && (w.rgb_addr & 63) == 1);

  // Rejections: the "-" opcodes, selectors past their tables, omod 7 (R500 only), fields too wide, constants above 31, a dot
  // product without its alpha pair.
  auto bad = [&](UsAluInstruction x) { return encode_us_alu(x, false, &w) == FragmentStatus::BadInstruction; };
  const UsAluInstruction base = mov_rgba(0, {false, 1}, false);
  CHECK(encode_us_alu(base, false, &w) == FragmentStatus::Ok);
  UsAluInstruction x = base;
  x.rgb.op = static_cast<UsRgbOp>(6);
  CHECK(bad(x));
  x = base, x.rgb.op = static_cast<UsRgbOp>(11);
  CHECK(bad(x));
  x = base, x.alpha.op = static_cast<UsAlphaOp>(4);
  CHECK(bad(x));
  x = base, x.alpha.op = static_cast<UsAlphaOp>(12);
  CHECK(bad(x));
  x = base, x.rgb.arg[1].select = 32;
  CHECK(bad(x));
  x = base, x.alpha.arg[2].select = 19;
  CHECK(bad(x));
  x = base, x.rgb.omod = UsOmod::Disable;
  CHECK(bad(x));
  x = base, x.alpha.omod = UsOmod::Disable;
  CHECK(bad(x));
  x = base, x.rgb.write_mask = 8;
  CHECK(bad(x));
  x = base, x.rgb.target = 4;
  CHECK(bad(x));
  x = base, x.alpha.src[1] = {true, 32};
  CHECK(bad(x));
  x = base, x.rgb.op = UsRgbOp::Dp3;
  CHECK(bad(x));
  x.alpha.op = UsAlphaOp::Dp;
  CHECK(encode_us_alu(x, false, &w) == FragmentStatus::Ok);
  x = base, x.rgb.op = UsRgbOp::Dp4, x.alpha.op = UsAlphaOp::Dp;
  CHECK(encode_us_alu(x, false, &w) == FragmentStatus::Ok);
}

void test_selectors() {
  using C = UsComponent;
  uint8_t s = 0;
  for (uint32_t src = 0; src < 3; ++src) {
    CHECK(us_rgb_selector(src, C::R, C::G, C::B, &s) && s == 4 * src);
    CHECK(us_rgb_selector(src, C::R, C::R, C::R, &s) && s == 4 * src + 1);
    CHECK(us_rgb_selector(src, C::G, C::G, C::G, &s) && s == 4 * src + 2);
    CHECK(us_rgb_selector(src, C::B, C::B, C::B, &s) && s == 4 * src + 3);
    CHECK(us_rgb_selector(src, C::A, C::A, C::A, &s) && s == 12 + src);
    CHECK(us_rgb_selector(src, C::G, C::B, C::R, &s) && s == 23 + src);
    CHECK(us_rgb_selector(src, C::B, C::R, C::G, &s) && s == 26 + src);
    CHECK(us_rgb_selector(src, C::A, C::B, C::G, &s) && s == 29 + src);
    CHECK(!us_rgb_selector(src, C::R, C::B, C::G, &s));
    CHECK(!us_rgb_selector(src, C::R, C::G, C::A, &s));
    CHECK(!us_rgb_selector(src, C::R, C::Zero, C::Zero, &s));
    CHECK(us_alpha_selector(src, C::R, &s) && s == 3 * src);
    CHECK(us_alpha_selector(src, C::G, &s) && s == 3 * src + 1);
    CHECK(us_alpha_selector(src, C::B, &s) && s == 3 * src + 2);
    CHECK(us_alpha_selector(src, C::A, &s) && s == 9 + src);
  }
  CHECK(us_rgb_selector(3, C::R, C::G, C::B, &s) && s == 15);
  CHECK(us_rgb_selector(3, C::R, C::R, C::R, &s) && s == 16);
  CHECK(us_rgb_selector(3, C::A, C::A, C::A, &s) && s == 19);
  CHECK(!us_rgb_selector(3, C::G, C::B, C::R, &s));
  CHECK(us_rgb_selector(1, C::Zero, C::Zero, C::Zero, &s) && s == 20);
  CHECK(us_rgb_selector(2, C::One, C::One, C::One, &s) && s == 21);
  CHECK(us_rgb_selector(0, C::Half, C::Half, C::Half, &s) && s == 22);
  CHECK(!us_rgb_selector(4, C::R, C::G, C::B, &s));
  CHECK(us_alpha_selector(3, C::R, &s) && s == 12 && us_alpha_selector(3, C::A, &s) && s == 15);
  CHECK(us_alpha_selector(0, C::Zero, &s) && s == 16 && us_alpha_selector(0, C::One, &s) && s == 17);
  CHECK(us_alpha_selector(0, C::Half, &s) && s == 18);
  CHECK(!us_alpha_selector(4, C::R, &s));

  // Legalisation: (R, B, G) takes three moves, (A, 1, A) two, (G, G, G) one.
  UsSwizzleMove m[3];
  CHECK(us_swizzle_moves(C::R, C::B, C::G, m) == 3);
  CHECK(m[0].select == 1 && m[0].write_mask == 1 && m[1].select == 3 && m[1].write_mask == 2 && m[2].select == 2 && m[2].write_mask == 4);
  CHECK(us_swizzle_moves(C::A, C::One, C::A, m) == 2);
  CHECK(m[0].select == 12 && m[0].write_mask == 5 && m[1].select == 21 && m[1].write_mask == 2);
  CHECK(us_swizzle_moves(C::G, C::G, C::G, m) == 1 && m[0].select == 2 && m[0].write_mask == 7);
}

UsTexInstruction sample(uint8_t unit, uint8_t src, uint8_t dst) { return UsTexInstruction{UsTexOp::Sample, unit, src, dst}; }

void test_nodes() {
  DmaArena arena;
  UsProgram p(arena);
  const AmdR300Chip r300 = chip(kR300);
  // One node, no texture: US_CONFIG 0, CODE_ADDR_3 only, colour bit.
  UsAluInstruction alu[3] = {mov_rgba(0, {false, 0}, true), mov_rgba(1, {false, 0}, false), mov_rgba(0, {false, 1}, true)};
  UsNode one[1] = {{0, 0, 0, 1}};
  UsProgramDesc d;
  d.alu = ArrayView<const UsAluInstruction>(alu, 1);
  d.nodes = ArrayView<const UsNode>(one, 1);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::Ok);
  CHECK(p.config == 0 && p.pixsize == 0 && p.code_offset == 0);
  CHECK(p.code_addr[0] == 0 && p.code_addr[1] == 0 && p.code_addr[2] == 0 && p.code_addr[3] == (1u << 22));
  CHECK(p.writes_color && !p.writes_depth && !p.kills && !p.extended && !p.r400);
  CHECK(p.w_fmt == 0 && p.fg_depth_src == 0);

  // Three nodes: tex(1) alu(2) | tex(1) alu(0 -> no-op) | tex(2) alu(1). Right-aligned into registers 1-3.
  UsTexInstruction tex[4] = {sample(0, 0, 2), sample(1, 1, 3), sample(2, 3, 4), UsTexInstruction{UsTexOp::Kill, 0, 2, 0}};
  UsNode three[3] = {{0, 1, 0, 2}, {1, 1, 2, 0}, {2, 2, 2, 1}};
  d.tex = ArrayView<const UsTexInstruction>(tex, 4);
  d.alu = ArrayView<const UsAluInstruction>(alu, 3);
  d.nodes = ArrayView<const UsNode>(three, 3);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::Ok);
  CHECK(p.config == (2u | 1u << 3));
  CHECK(p.alu.count() == 4 && p.tex.count() == 4);
  CHECK(p.code_offset == (3u << 6 | 3u << 18));
  CHECK(p.code_addr[0] == 0);
  CHECK(p.code_addr[1] == (0u | 1u << 6 | 0u << 12 | 0u << 17 | 1u << 22));
  CHECK(p.code_addr[2] == (2u | 0u << 6 | 1u << 12 | 0u << 17));
  CHECK(p.code_addr[3] == (3u | 0u << 6 | 2u << 12 | 1u << 17 | 1u << 22));
  CHECK(p.pixsize == 4 && p.kills);
  // The no-op is an ALU word with no writes.
  CHECK((p.alu[2].rgb_addr >> 23) == 0 && ((p.alu[2].alpha_addr >> 23) & 0x1F) == 0);

  // Four nodes is the maximum; five is refused.
  UsTexInstruction four_tex[4] = {sample(0, 0, 1), sample(0, 1, 2), sample(0, 2, 3), sample(0, 3, 4)};
  UsNode four[5] = {{0, 1, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}, {3, 1, 0, 0}, {4, 1, 0, 0}};
  d.tex = ArrayView<const UsTexInstruction>(four_tex, 4);
  d.alu = ArrayView<const UsAluInstruction>();
  d.nodes = ArrayView<const UsNode>(four, 4);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::Ok && p.config == (3u | 1u << 3) && p.alu.count() == 4);
  CHECK(p.code_addr[0] == (0u | 0u << 12) && p.code_addr[3] == (3u | 3u << 12));
  d.nodes = ArrayView<const UsNode>(four, 5);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::BadProgram);
  d.nodes = ArrayView<const UsNode>();
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::BadProgram);

  // Only the first node may lack texture instructions; nodes must cover the lists in order.
  UsNode gap[2] = {{0, 1, 0, 1}, {1, 0, 1, 1}};
  d.tex = ArrayView<const UsTexInstruction>(tex, 1);
  d.alu = ArrayView<const UsAluInstruction>(alu, 2);
  d.nodes = ArrayView<const UsNode>(gap, 2);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::BadProgram);
  UsNode skip[1] = {{0, 1, 1, 1}};
  d.alu = ArrayView<const UsAluInstruction>(alu, 2);
  d.nodes = ArrayView<const UsNode>(skip, 1);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::BadProgram);
  UsNode short_cover[1] = {{0, 1, 0, 1}};
  d.nodes = ArrayView<const UsNode>(short_cover, 1);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::BadProgram);   // ALU 1 not in a node
  UsNode past[1] = {{0, 2, 0, 2}};
  d.nodes = ArrayView<const UsNode>(past, 1);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::BadProgram);

  // Indirection: a texture reading the result of a texture in the same node.
  UsTexInstruction dep[2] = {sample(0, 0, 5), sample(1, 5, 6)};
  UsNode same_node[1] = {{0, 2, 0, 1}};
  d.tex = ArrayView<const UsTexInstruction>(dep, 2);
  d.alu = ArrayView<const UsAluInstruction>(alu, 1);
  d.nodes = ArrayView<const UsNode>(same_node, 1);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::BadIndirection);
  UsNode split[2] = {{0, 1, 0, 0}, {1, 1, 0, 1}};
  d.nodes = ArrayView<const UsNode>(split, 2);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::Ok);

  // Depth output.
  UsAluInstruction depth = mov_rgba(0, {false, 0}, true);
  depth.alpha.depth = true;
  UsNode dn[1] = {{0, 0, 0, 1}};
  d.tex = ArrayView<const UsTexInstruction>();
  d.alu = ArrayView<const UsAluInstruction>(&depth, 1);
  d.nodes = ArrayView<const UsNode>(dn, 1);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::Ok);
  CHECK(p.writes_depth && p.fg_depth_src == 1 && p.w_fmt == 1 && p.code_addr[3] == (1u << 22 | 1u << 23));
  // A bad instruction surfaces.
  depth.rgb.op = static_cast<UsRgbOp>(6);
  CHECK(build_us_program(r300, d, &p) == FragmentStatus::BadInstruction);
}

void test_upload_normal() {
  DmaArena arena;
  UsProgram p(arena);
  UsTexInstruction tex[1] = {sample(0, 0, 1)};
  UsAluInstruction alu[2] = {mov_rgba(2, {false, 1}, false), mov_rgba(0, {false, 2}, true)};
  UsNode n[1] = {{0, 1, 0, 2}};
  UsProgramDesc d;
  d.tex = ArrayView<const UsTexInstruction>(tex, 1);
  d.alu = ArrayView<const UsAluInstruction>(alu, 2);
  d.nodes = ArrayView<const UsNode>(n, 1);
  // R300: no CODE_EXT / CODE_BANK.
  CHECK(build_us_program(chip(kRv350), d, &p) == FragmentStatus::Ok);
  Out o;
  append_us_program(o.writer, p);
  CHECK(o.writer.ok());
  R300Stream s = R300Stream::parse(o.words());
  std::vector<uint32_t> regs;
  for (const R300StreamItem& i : s.items) regs.push_back(i.reg);
  const std::vector<uint32_t> want = {0x4600, 0x4604, 0x4608, 0x4610, 0x4614, 0x4618, 0x461C, 0x48C0, 0x48C4, 0x46C0, 0x46C4,
                                      0x49C0, 0x49C4, 0x47C0, 0x47C4, 0x4620, 0x46B4, 0x4BD8};
  CHECK(s.ok && regs == want);
  CHECK(s.items[7].value == p.alu[0].rgb_inst && s.items[10].value == p.alu[1].rgb_addr && s.items[15].value == p.tex[0]);

  // R400 class without the extended mode: US_CODE_EXT = 0 after CODE_OFFSET and US_CODE_BANK = 0 before the instructions.
  for (uint16_t id : {kR420, kRs690}) {
    CHECK(build_us_program(chip(id), d, &p) == FragmentStatus::Ok && p.r400 && !p.extended);
    Out r;
    append_us_program(r.writer, p);
    s = R300Stream::parse(r.words());
    CHECK(s.ok && s.items.size() == want.size() + 2);
    CHECK(s.items[3].reg == 0x46BC && s.items[3].value == 0);
    CHECK(s.items[8].reg == 0x46B8 && s.items[8].value == 0);
    CHECK(s.items[9].reg == 0x48C0 && s.items.back().reg == 0x4BD8);
  }
  UsProgram empty(arena);
  Out e;
  append_us_program(e.writer, empty);
  CHECK(!e.writer.ok());
}

void test_extended() {
  DmaArena arena;
  UsProgram p(arena);
  // 70 ALU instructions, 40 texture instructions, one temporary above 31.
  std::vector<UsAluInstruction> alu(70, mov_rgba(1, {false, 2}, false));
  alu[69] = mov_rgba(0, {false, 1}, true);
  alu[5].rgb.dest = 45;
  std::vector<UsTexInstruction> tex;
  for (int k = 0; k < 40; ++k) tex.push_back(sample(static_cast<uint8_t>(k & 15), 0, 3));
  UsNode nodes[2] = {{0, 20, 0, 30}, {20, 20, 30, 40}};
  UsProgramDesc d;
  d.tex = ArrayView<const UsTexInstruction>(tex.data(), tex.size());
  d.alu = ArrayView<const UsAluInstruction>(alu.data(), alu.size());
  d.nodes = ArrayView<const UsNode>(nodes, 2);
  CHECK(build_us_program(chip(kR300), d, &p) == FragmentStatus::NeedsExtendedMode);
  CHECK(build_us_program(chip(kRs480), d, &p) == FragmentStatus::NeedsExtendedMode);
  CHECK(build_us_program(chip(kR420), d, &p) == FragmentStatus::Ok);
  CHECK(p.extended && p.pixsize == 45);
  // Last ALU 69 = 1 << 6 | 5: 5 in CODE_OFFSET, 1 in CODE_EXT bits 5:3. Last texture 39 = 1 << 5 | 7.
  CHECK(p.code_offset == (5u << 6 | 7u << 18 | 1u << 28));
  // Node registers 2 and 3: node 2 ALU 0-29, node 3 ALU 30-69 (start 30, size 39 = 0 << 6 | 39), textures 20-39 (size 19).
  CHECK(p.code_addr[2] == (0u | 29u << 6 | 0u << 12 | 19u << 17));
  CHECK(p.code_addr[3] == (30u | 39u << 6 | 20u << 12 | 19u << 17 | 1u << 22));
  CHECK(p.code_ext == (1u << 3));
  // ALU size above 64 in one node: its extension bits.
  UsNode big[1] = {{0, 40, 0, 70}};
  d.nodes = ArrayView<const UsNode>(big, 1);
  CHECK(build_us_program(chip(kR420), d, &p) == FragmentStatus::Ok);
  CHECK(p.code_addr[3] == (0u | 5u << 6 | 0u << 12 | 7u << 17 | 1u << 22 | 1u << 28));
  CHECK(p.code_ext == (1u << 3 | 1u << (9 + 18)));

  // Upload: banks 0 and 1 (64 + 6 ALU, 32 + 8 texture), extension address words, then the bank reset with the enable bit kept.
  Out o;
  append_us_program(o.writer, p);
  CHECK(o.writer.ok());
  const R300Stream s = R300Stream::parse(o.words());
  CHECK(s.ok);
  std::vector<uint32_t> bank_writes;
  for (const R300StreamItem& i : s.items)
    if (i.reg == 0x46B8) bank_writes.push_back(i.value);
  CHECK((bank_writes == std::vector<uint32_t>{0x10, 0x11, 0x10}));
  R300UsModel model;
  model.apply(s);
  CHECK(model.ok && model.code_ext == p.code_ext);
  CHECK(model.rgb_addr[69] == p.alu[69].rgb_addr && model.ext_addr[5] == p.alu[5].ext_addr && model.ext_addr[5] == 1u << 3);
  CHECK(model.tex[39] == p.tex[39] && model.alpha_inst[64] == p.alu[64].alpha_inst);

  // Past the extended limits: 513 ALU instructions or temporaries above 63.
  std::vector<UsAluInstruction> huge(513, mov_rgba(1, {false, 2}, false));
  UsNode hn[1] = {{0, 0, 0, 513}};
  d.tex = ArrayView<const UsTexInstruction>();
  d.alu = ArrayView<const UsAluInstruction>(huge.data(), huge.size());
  d.nodes = ArrayView<const UsNode>(hn, 1);
  CHECK(build_us_program(chip(kR420), d, &p) == FragmentStatus::BadProgram);
  hn[0].alu_count = 512;
  d.alu = ArrayView<const UsAluInstruction>(huge.data(), 512);
  CHECK(build_us_program(chip(kR420), d, &p) == FragmentStatus::Ok && p.code_addr[3] == (63u << 6) && ((p.code_ext >> 27) & 7) == 7);
  d.highest_temporary = 64;
  CHECK(build_us_program(chip(kR420), d, &p) == FragmentStatus::BadProgram);
}

void test_constants() {
  const uint32_t v[8] = {fb(1), fb(-2), fb(0.5f), fb(0), fb(3), fb(4), fb(5), fb(6)};
  Out o;
  CHECK(append_us_constants(o.writer, 30, ArrayView<const uint32_t>(v, 8)) == FragmentStatus::Ok);
  const R300Stream s = R300Stream::parse(o.words());
  CHECK(s.ok && s.items.size() == 8);
  CHECK(s.items[0].reg == 0x4C00 + 16 * 30 && s.items[0].value == 0x3F0000);
  CHECK(s.items[1].reg == 0x4DE4 && s.items[1].value == 0xC00000);
  CHECK(s.items[3].value == 0 && s.items[7].reg == 0x4DFC);
  CHECK(append_us_constants(o.writer, 31, ArrayView<const uint32_t>(v, 8)) == FragmentStatus::BadConstants);
  CHECK(append_us_constants(o.writer, 32, ArrayView<const uint32_t>(v, 4)) == FragmentStatus::BadConstants);
  CHECK(append_us_constants(o.writer, 0, ArrayView<const uint32_t>(v, 5)) == FragmentStatus::BadConstants);
  CHECK(append_us_constants(o.writer, 0, ArrayView<const uint32_t>()) == FragmentStatus::BadConstants);
}

bool near(float a, float b) { return fabsf(a - b) < 1e-3f; }

// Programs run in the model: a pass-through colour (the trivial program of the triangle test), texture x colour with a constant
// bias, a dependent read in a second node, a dot product pair, CMP's operand order, and a kill.
void test_model_runs(uint16_t id) {
  DmaArena arena;
  const AmdR300Chip c = chip(id);
  UsProgram p(arena);
  const auto sampler = [](uint32_t unit, const R300UsVec& coord, uint32_t op) {
    R300UsVec r;
    const float q = op == 3 ? coord.v[3] : 1.0f;
    r.v[0] = coord.v[0] / q, r.v[1] = coord.v[1] / q, r.v[2] = static_cast<float>(unit) * 0.125f, r.v[3] = 0.5f;
    return r;
  };
  auto run = [&](const UsProgramDesc& d, std::vector<R300UsVec> inputs, const std::vector<uint32_t>& constants) {
    CHECK(build_us_program(c, d, &p) == FragmentStatus::Ok);
    Out o;
    append_us_program(o.writer, p);
    if (!constants.empty()) CHECK(append_us_constants(o.writer, 0, ArrayView<const uint32_t>(constants.data(), constants.size())) ==
                                  FragmentStatus::Ok);
    CHECK(o.writer.ok());
    R300UsModel model;
    model.apply(R300Stream::parse(o.words()));
    R300UsModel::Result r = model.run(inputs, sampler);
    CHECK(model.ok);
    return r;
  };
  std::vector<R300UsVec> in(2);
  in[0].v[0] = 0.25f, in[0].v[1] = 0.5f, in[0].v[2] = 0.75f, in[0].v[3] = 1.0f;   // colour in r0
  in[1].v[0] = 0.5f, in[1].v[1] = 0.25f, in[1].v[2] = 0.0f, in[1].v[3] = 2.0f;    // texture coordinate in r1

  // Pass-through.
  UsAluInstruction pass = mov_rgba(0, {false, 0}, true);
  UsNode n1[1] = {{0, 0, 0, 1}};
  UsProgramDesc d;
  d.alu = ArrayView<const UsAluInstruction>(&pass, 1);
  d.nodes = ArrayView<const UsNode>(n1, 1);
  R300UsModel::Result r = run(d, in, {});
  for (int k = 0; k < 4; ++k) CHECK(near(r.color[0].v[k], in[0].v[k]));

  // out = tex(unit 3, r1, projective) * r0 + const0.
  UsTexInstruction tex[1] = {UsTexInstruction{UsTexOp::Projective, 3, 1, 2}};
  UsAluInstruction mad;
  mad.rgb.src[0] = {false, 2}, mad.rgb.src[1] = {false, 0}, mad.rgb.src[2] = {true, 0};
  mad.alpha.src[0] = {false, 2}, mad.alpha.src[1] = {false, 0}, mad.alpha.src[2] = {true, 0};
  mad.rgb.arg[0].select = us_rgb_sel::kSrc0Rgb, mad.rgb.arg[1].select = us_rgb_sel::kSrc1Rgb, mad.rgb.arg[2].select = us_rgb_sel::kSrc2Rgb;
  mad.alpha.arg[0].select = us_alpha_sel::kSrc0A, mad.alpha.arg[1].select = us_alpha_sel::kSrc1A, mad.alpha.arg[2].select = us_alpha_sel::kSrc2A;
  mad.rgb.output_mask = 7, mad.alpha.output = true;
  UsNode n2[1] = {{0, 1, 0, 1}};
  d.tex = ArrayView<const UsTexInstruction>(tex, 1);
  d.alu = ArrayView<const UsAluInstruction>(&mad, 1);
  d.nodes = ArrayView<const UsNode>(n2, 1);
  r = run(d, in, {fb(0.125f), fb(0.25f), fb(-0.5f), fb(0.0f)});
  CHECK(near(r.color[0].v[0], 0.25f * 0.25f + 0.125f) && near(r.color[0].v[1], 0.125f * 0.5f + 0.25f));
  CHECK(near(r.color[0].v[2], 0.375f * 0.75f - 0.5f) && near(r.color[0].v[3], 0.5f));

  // Dependent read: node 1 samples r1 into r2, its ALU moves r2 into r3; node 2 samples with r3 as coordinates.
  UsTexInstruction dep[2] = {UsTexInstruction{UsTexOp::Sample, 1, 1, 2}, UsTexInstruction{UsTexOp::Sample, 2, 3, 4}};
  UsAluInstruction steps[2] = {mov_rgba(3, {false, 2}, false), mov_rgba(0, {false, 4}, true)};
  UsNode n3[2] = {{0, 1, 0, 1}, {1, 1, 1, 1}};
  d.tex = ArrayView<const UsTexInstruction>(dep, 2);
  d.alu = ArrayView<const UsAluInstruction>(steps, 2);
  d.nodes = ArrayView<const UsNode>(n3, 2);
  r = run(d, in, {});
  CHECK(near(r.color[0].v[0], 0.5f) && near(r.color[0].v[1], 0.25f) && near(r.color[0].v[2], 0.25f) && near(r.color[0].v[3], 0.5f));

  // DP3 / DP pair into colour, then CMP: out.rgb = r0.r - 0.5 < 0 ? r1 : r0 (C = srcp of 1 - 2 x src0 ... here C is src2).
  UsAluInstruction dot;
  dot.rgb.src[0] = {false, 0}, dot.rgb.src[1] = {false, 1};
  dot.alpha.src[0] = {false, 0}, dot.alpha.src[1] = {false, 1};
  dot.rgb.arg[0].select = us_rgb_sel::kSrc0Rgb, dot.rgb.arg[1].select = us_rgb_sel::kSrc1Rgb, dot.rgb.arg[2].select = us_rgb_sel::kZero;
  dot.alpha.arg[0].select = us_alpha_sel::kSrc0A, dot.alpha.arg[1].select = us_alpha_sel::kSrc1A, dot.alpha.arg[2].select = us_alpha_sel::kZero;
  dot.rgb.op = UsRgbOp::Dp3, dot.alpha.op = UsAlphaOp::Dp;
  dot.rgb.output_mask = 7, dot.alpha.output = true;
  dot.rgb.omod = UsOmod::Mul2, dot.alpha.clamp = true;
  d.tex = ArrayView<const UsTexInstruction>();
  d.alu = ArrayView<const UsAluInstruction>(&dot, 1);
  d.nodes = ArrayView<const UsNode>(n1, 1);
  r = run(d, in, {});
  const float dp3 = 0.25f * 0.5f + 0.5f * 0.25f;
  CHECK(near(r.color[0].v[0], 2 * dp3) && near(r.color[0].v[2], 2 * dp3) && near(r.color[0].v[3], dp3 > 1 ? 1 : dp3));

  UsAluInstruction cmp;
  cmp.rgb.src[0] = {false, 0}, cmp.rgb.src[1] = {false, 1}, cmp.rgb.src[2] = {true, 0};
  cmp.alpha.src[0] = {false, 0};
  cmp.rgb.arg[0].select = us_rgb_sel::kSrc0Rgb, cmp.rgb.arg[1].select = us_rgb_sel::kSrc1Rgb, cmp.rgb.arg[2].select = us_rgb_sel::kSrc2Rgb;
  cmp.rgb.op = UsRgbOp::Cmp;
  cmp.alpha.arg[0].select = us_alpha_sel::kZero, cmp.alpha.arg[1].select = us_alpha_sel::kZero, cmp.alpha.arg[2].select = us_alpha_sel::kZero;
  cmp.rgb.output_mask = 7;
  d.alu = ArrayView<const UsAluInstruction>(&cmp, 1);
  r = run(d, in, {fb(-1), fb(1), fb(-1), fb(0)});   // C < 0 picks B (r1), else A (r0)
  CHECK(near(r.color[0].v[0], 0.5f) && near(r.color[0].v[1], 0.5f) && near(r.color[0].v[2], 0.0f));

  // Kill on a negative coordinate component.
  UsTexInstruction kill[1] = {UsTexInstruction{UsTexOp::Kill, 0, 1, 0}};
  d.tex = ArrayView<const UsTexInstruction>(kill, 1);
  d.alu = ArrayView<const UsAluInstruction>(&pass, 1);
  d.nodes = ArrayView<const UsNode>(n2, 1);
  r = run(d, in, {});
  CHECK(!r.killed);
  in[1].v[2] = -0.001f;
  r = run(d, in, {});
  CHECK(r.killed);
}

}  // namespace

int main() {
  test_float24();
  test_tex_words();
  test_alu_words();
  test_selectors();
  test_nodes();
  test_upload_normal();
  test_extended();
  test_constants();
  test_model_runs(kR300);
  test_model_runs(kR420);
  test_model_runs(kRs690);
  if (g_failed) {
    printf("AmdR300FragmentTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300FragmentTest: all passed\n");
  return 0;
}
