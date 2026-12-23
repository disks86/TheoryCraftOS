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

// The shader instruction encoder and decoder (VivGcIsa.hpp, GCSeries.md section 11 and GCSeries.Isa.md): instructions worked by hand from
// the document's bit positions; the real instructions of the PPU flop-reset shader (section 7); every form of the opcode table encoded
// with random field values and decoded back; every single-bit flip of those encodings (decode either refuses or gives back exactly the
// flipped word up to don't-care bits); truncated views; every refusal; the immediate kinds.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIsa.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using isa::IsaField;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint16_t form(const char* name) {
  const Optional<uint16_t> f = isa_find_form(name);
  CHECK(f.has_value());
  return f.has_value() ? f.value() : 0;
}

uint32_t bit_of(const uint32_t* w, uint32_t bit) { return (w[bit / 32] >> (bit % 32)) & 1; }
uint32_t bits_of(const uint32_t* w, uint32_t low, uint32_t width) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < width; ++i) v |= bit_of(w, low + i) << i;
  return v;
}

// The "x" bits of a form's fixed patterns: decoding drops them.
void dont_care(uint16_t f, uint32_t* mask) {
  memset(mask, 0, 16);
  const isa::IsaFormat& format = isa::kIsaFormats[isa::kIsaOpcodes[f].format];
  for (uint32_t i = 0; i < format.range_count; ++i) {
    const isa::IsaRange& r = isa::kIsaRanges[format.first_range + i];
    if (r.field != IsaField::Fixed) continue;
    for (uint32_t b = 0; b < r.width; ++b)
      if (!((r.fixed_mask >> b) & 1)) mask[(r.low + b) / 32] |= 1u << ((r.low + b) % 32);
  }
}

void test_hand_encodings() {
  // mov t1.xyzw, t2.xyzw: OPC 0x09; DST_USE (bit 12); DST = AMODE 0 | REG 1 << 3 | COMPS 0xF << 10 at bit 13; SRC2: USE bit 99,
  // REG 2 at 108:100, SWIZ 0xE4 at 117:110, AMODE 0, RGROUP temp.
  VivGcInstruction mov = isa_instruction(form("mov"));
  mov.set_dest(1, 0xF);
  mov.set_source(2, kIsaRegGroupTemp, 2);
  uint32_t w[4];
  CHECK(isa_encode(mov, ArrayView<uint32_t>(w)));
  CHECK(w[0] == (0x09u | (1u << 12) | ((8u | (0xFu << 10)) << 13)));
  CHECK(w[1] == 0 && w[2] == 0);
  CHECK(w[3] == ((1u << 3) | (2u << 4) | (0xE4u << 14)));
  // add t0.x, -t3.yyyy, |u5|: OPC 1, SRC0 at 44 (REG), 54 (SWIZ, NEG 62, ABS 63), SRC2 uniform group 2 at 124.
  VivGcInstruction add = isa_instruction(form("add"));
  add.set_dest(0, 0x1);
  add.set_source(0, kIsaRegGroupTemp, 3, 0x55, true, false);
  add.set_source(2, kIsaRegGroupUniform0, 5, kIsaSwizzleIdentity, false, true);
  add.set_type(IsaType::F32);
  CHECK(isa_encode(add, ArrayView<uint32_t>(w)));
  CHECK(bits_of(w, 0, 6) == 1 && bit_of(w, 80) == 0);
  CHECK(bit_of(w, 43) == 1 && bits_of(w, 44, 9) == 3 && bits_of(w, 54, 8) == 0x55 && bit_of(w, 62) == 1 && bit_of(w, 63) == 0);
  CHECK(bit_of(w, 70) == 0);                                // SRC1 unused
  CHECK(bit_of(w, 99) == 1 && bits_of(w, 100, 9) == 5 && bits_of(w, 110, 8) == 0xE4 && bit_of(w, 119) == 1 && bits_of(w, 124, 3) == 2);
  // div (opcode 0x64): OPC 0x24 and OPCODE_BIT6.
  VivGcInstruction div = isa_instruction(form("div"));
  div.set_dest(4, 0xF);
  div.set_source(1, kIsaRegGroupTemp, 1);
  div.set_source(2, kIsaRegGroupTemp, 2);
  div.set_type(IsaType::U32);
  CHECK(isa_encode(div, ArrayView<uint32_t>(w)));
  CHECK(bits_of(w, 0, 6) == 0x24 && bit_of(w, 80) == 1);
  CHECK(bit_of(w, 53) == 1 && bits_of(w, 94, 2) == 2);      // TYPE u32 = 6
  const Optional<VivGcInstruction> back = isa_decode(ArrayView<const uint32_t>(w));
  CHECK(back.has_value() && back.value().form == form("div") && back.value().type() == IsaType::U32);
  // An extended instruction: opcode 0x7F, sub-opcode 0x00B (bit_findlsb) in SRC2_REG of a u20 immediate SRC2.
  VivGcInstruction lsb = isa_instruction(form("bit_findlsb"));
  lsb.set_dest(2, 0x1);
  lsb.set_source(0, kIsaRegGroupTemp, 7);
  CHECK(isa_encode(lsb, ArrayView<uint32_t>(w)));
  CHECK(bits_of(w, 0, 6) == 0x3F && bit_of(w, 80) == 1);
  CHECK(bit_of(w, 99) == 1 && bits_of(w, 100, 9) == 0x00B && bits_of(w, 121, 3) == 4 && bits_of(w, 124, 3) == 7);
  const Optional<VivGcInstruction> ext = isa_decode(ArrayView<const uint32_t>(w));
  CHECK(ext.has_value() && ext.value().form == form("bit_findlsb"));
  w[3] ^= 1u << (100 - 96 + 2);                              // sub-opcode 0x00F: none in the table
  CHECK(!isa_decode(ArrayView<const uint32_t>(w)).has_value());
  // A branch: TARGET at 117:103.
  VivGcInstruction b = isa_instruction(form("branch"));
  b.set(IsaField::Target, 0x1234);
  CHECK(isa_encode(b, ArrayView<uint32_t>(w)));
  CHECK(bits_of(w, 0, 6) == 0x16 && bits_of(w, 103, 15) == 0x1234);
  b.set(IsaField::Target, 0x8000);
  CHECK(!isa_encode(b, ArrayView<uint32_t>(w)));              // 15 bits
}

// The PPU flop-reset shader (section 7, compiled by the vendor): two img_load, a dp2x8 and an img_store. The tables (from Mesa's isaspec)
// disagree with it in two ways, both recorded as open gaps: there is no dp2x8 (opcode 0x45), and img_load / img_store set bits 10:6 and
// 31:27, which the load and store formats declare fixed zero. So all four are refused; with those bits cleared, the img_load and
// img_store decode, carry the registers the shader uses, and encode back to the same words.
void test_flop_shader() {
  static const uint32_t shader[16] = {0x78011779, 0x39000804, 0x00A90050, 0x00000000, 0x78021779, 0x39000804, 0x00A90050, 0x00000000,
                                      0xB8017145, 0x390018FC, 0x01C90140, 0x40390028, 0x380007BA, 0x39001804, 0x00A90050, 0x00390018};
  const char* expect[4] = {"img_load", "img_load", nullptr, "img_store"};
  const uint32_t dest_reg[4] = {1, 2, 0, 0};
  for (uint32_t i = 0; i < 4; ++i) {
    const ArrayView<const uint32_t> words = ArrayView<const uint32_t>(shader).subview(4 * i, 4);
    CHECK(!isa_decode(words).has_value());
    if (!expect[i]) {
      CHECK(bits_of(words.data(), 0, 6) == 0x05 && bit_of(words.data(), 80) == 1);   // opcode 0x45
      continue;
    }
    uint32_t cleared[4];
    memcpy(cleared, words.data(), 16);
    cleared[0] &= ~((0x1Fu << 6) | (0x1Fu << 27));
    const Optional<VivGcInstruction> d = isa_decode(ArrayView<const uint32_t>(cleared));
    CHECK(d.has_value());
    if (!d.has_value()) continue;
    CHECK(strcmp(d.value().opcode().mnemonic, expect[i]) == 0);
    if (dest_reg[i] != 0) CHECK(isa::kInstructionDst_Reg.take(d.value().get(IsaField::Dst)) == dest_reg[i]);
    // Source 0 is the image descriptor: uniform 0 (SH_HALTI5_UNIFORMS 0..3, the input) for the loads, uniform 1 (4..7, the output) for
    // the store.
    CHECK(d.value().get(IsaField::Src0Reg) == (i == 3 ? 1u : 0u) && d.value().get(IsaField::Src0Rgroup) == kIsaRegGroupUniform0);
    uint32_t again[4];
    CHECK(isa_encode(d.value(), ArrayView<uint32_t>(again)));
    CHECK(memcmp(again, cleared, 16) == 0);
  }
}

uint64_t g_seed = 0x15A15A15A15A15Aull;
uint32_t next() {
  g_seed ^= g_seed << 13, g_seed ^= g_seed >> 7, g_seed ^= g_seed << 17;
  return static_cast<uint32_t>(g_seed);
}

// A random instruction of `f`: every field the format defines gets a random value of its width.
VivGcInstruction random_instruction(uint16_t f) {
  VivGcInstruction i = isa_instruction(f);
  const isa::IsaFormat& format = isa::kIsaFormats[isa::kIsaOpcodes[f].format];
  for (uint32_t k = 0; k < format.range_count; ++k) {
    const isa::IsaRange& r = isa::kIsaRanges[format.first_range + k];
    if (r.field == IsaField::Fixed) continue;
    const uint32_t mask = r.width >= 32 ? ~0u : (1u << r.width) - 1;
    i.set(r.field, next() & mask);
  }
  return i;
}

void test_every_form_round_trip_and_bit_flips() {
  uint32_t refused_flips = 0, accepted_flips = 0;
  for (uint16_t f = 0; f < kIsaFormCount; ++f) {
    for (int round = 0; round < 8; ++round) {
      const VivGcInstruction i = random_instruction(f);
      uint32_t w[4];
      CHECK(isa_encode(i, ArrayView<uint32_t>(w)));
      const Optional<VivGcInstruction> d = isa_decode(ArrayView<const uint32_t>(w));
      CHECK(d.has_value());
      if (!d.has_value()) {
        printf("  form %s does not decode\n", isa::kIsaOpcodes[f].mnemonic);
        continue;
      }
      CHECK(d.value().opcode().opcode == isa::kIsaOpcodes[f].opcode);
      uint32_t again[4];
      CHECK(isa_encode(d.value(), ArrayView<uint32_t>(again)));
      CHECK(memcmp(again, w, 16) == 0);
      if (d.value().form == f) CHECK(memcmp(d.value().fields, i.fields, sizeof i.fields) == 0);
      // Every single-bit flip.
      for (uint32_t bit = 0; bit < 128; ++bit) {
        uint32_t flipped[4];
        memcpy(flipped, w, 16);
        flipped[bit / 32] ^= 1u << (bit % 32);
        const Optional<VivGcInstruction> fd = isa_decode(ArrayView<const uint32_t>(flipped));
        if (!fd.has_value()) {
          ++refused_flips;
          continue;
        }
        ++accepted_flips;
        uint32_t re[4], care[4];
        CHECK(isa_encode(fd.value(), ArrayView<uint32_t>(re)));
        dont_care(fd.value().form, care);
        bool same = true;
        for (uint32_t k = 0; k < 4; ++k) same &= re[k] == (flipped[k] & ~care[k]);
        CHECK(same);
      }
    }
  }
  CHECK(refused_flips > 0 && accepted_flips > 0);
}

void test_refusals_and_truncation() {
  uint32_t w[4];
  VivGcInstruction add = isa_instruction(form("add"));
  add.set_dest(1, 0xF);
  CHECK(isa_encode(add, ArrayView<uint32_t>(w)));
  // Views of the wrong size.
  uint32_t three[3];
  CHECK(!isa_encode(add, ArrayView<uint32_t>(three)));
  CHECK(!isa_decode(ArrayView<const uint32_t>(w, 3)).has_value());
  CHECK(!isa_decode(ArrayView<const uint32_t>()).has_value());
  uint32_t five[5] = {w[0], w[1], w[2], w[3], 0};
  CHECK(!isa_decode(ArrayView<const uint32_t>(five)).has_value());
  // A field the format does not define.
  VivGcInstruction bad = add;
  bad.set(IsaField::Target, 1);
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  bad = add, bad.set(IsaField::TexId, 1);
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  bad = add, bad.set(IsaField::Cond, 1);                     // add is not a conditional form
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  // Values wider than their ranges.
  bad = add, bad.set_dest(0x80, 0xF);
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  bad = add, bad.set_dest(1, 0x10);
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  bad = add, bad.set_dest(1, 0xF, 8);
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  bad = add, bad.set_source(0, 8, 1);                        // RGROUP is 3 bits
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  bad = add, bad.set_source(0, 0, 0x200);                    // REG is 9 bits
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  bad = add, bad.set(IsaField::Rmode, 4);
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  bad = add, bad.form = kIsaFormCount;
  CHECK(!isa_encode(bad, ArrayView<uint32_t>(w)));
  CHECK(!isa_find_form("frobnicate").has_value() && !isa_find_form(nullptr).has_value() && !isa_find_form("ad").has_value());
  // Decode: an opcode not in the table, a set bit in a fixed-zero range, a set bit outside every range.
  CHECK(isa_encode(add, ArrayView<uint32_t>(w)));
  uint32_t x[4];
  memcpy(x, w, 16), x[0] = (x[0] & ~0x3Fu) | 0x04;          // opcode 0x04: none
  CHECK(!isa_decode(ArrayView<const uint32_t>(x)).has_value());
  memcpy(x, w, 16), x[0] |= 1u << 28;                       // 31:28 fixed 0000
  CHECK(!isa_decode(ArrayView<const uint32_t>(x)).has_value());
  memcpy(x, w, 16), x[2] |= 1u << (70 - 64);                // SRC1 USE: add has no source 1
  CHECK(!isa_decode(ArrayView<const uint32_t>(x)).has_value());
}

void test_immediates() {
  CHECK(immediate_f20(0x3F800000).value() == 0x3F800);       // 1.0
  CHECK(!immediate_f20(0x3F8CCCCD).has_value());             // 1.1: low bits set
  CHECK(immediate_value(IsaImmediate::F20, 0x3F800) == 0x3F800000);
  CHECK(immediate_s20(-1).value() == 0xFFFFF && immediate_value(IsaImmediate::S20, 0xFFFFF) == 0xFFFFFFFF);
  CHECK(immediate_s20(-(1 << 19)).value() == 0x80000 && !immediate_s20(-(1 << 19) - 1).has_value());
  CHECK(immediate_s20((1 << 19) - 1).value() == 0x7FFFF && !immediate_s20(1 << 19).has_value());
  CHECK(immediate_value(IsaImmediate::S20, 0x7FFFF) == 0x7FFFF);
  CHECK(immediate_u20(0xFFFFF).value() == 0xFFFFF && !immediate_u20(0x100000).has_value());
  CHECK(immediate_f16(0x3C00) == 0x3C00 && immediate_value(IsaImmediate::F16, 0xF3C00) == 0x3C00);

  // mov t0, 1.0 (an f20 immediate in SRC2): RGROUP 7, the 20 bits spread over REG, SWIZ, NEG, ABS and AMODE bit 0.
  const IsaImmediate kinds[4] = {IsaImmediate::F20, IsaImmediate::S20, IsaImmediate::U20, IsaImmediate::F16};
  const uint32_t values[4] = {0x3F800, 0xFFFFF, 0x80001, 0x03C00};
  for (uint32_t k = 0; k < 4; ++k) {
    VivGcInstruction mov = isa_instruction(form("mov"));
    mov.set_dest(0, 0xF);
    mov.set_immediate(2, kinds[k], values[k]);
    uint32_t w[4];
    CHECK(isa_encode(mov, ArrayView<uint32_t>(w)));
    CHECK(bits_of(w, 124, 3) == 7);
    CHECK(bits_of(w, 100, 9) == (values[k] & 0x1FF) && bits_of(w, 110, 8) == ((values[k] >> 9) & 0xFF));
    CHECK(bit_of(w, 118) == ((values[k] >> 17) & 1) && bit_of(w, 119) == ((values[k] >> 18) & 1));
    CHECK(bits_of(w, 121, 3) == ((uint32_t(kinds[k]) << 1) | (values[k] >> 19)));
    const Optional<VivGcInstruction> d = isa_decode(ArrayView<const uint32_t>(w));
    CHECK(d.has_value());
    if (!d.has_value()) continue;
    const Optional<IsaImmediateOperand> imm = isa_source_immediate(d.value(), 2);
    CHECK(imm.has_value() && imm.value().kind == kinds[k] && imm.value().bits == values[k]);
    CHECK(!isa_source_immediate(d.value(), 0).has_value());   // mov has no source 0
  }
  VivGcInstruction wide = isa_instruction(form("mov"));
  wide.set_immediate(2, IsaImmediate::U20, 0x100000);
  uint32_t w[4];
  CHECK(!isa_encode(wide, ArrayView<uint32_t>(w)));          // 21 bits
  VivGcInstruction reg = isa_instruction(form("mov"));
  reg.set_source(2, kIsaRegGroupTemp, 3);
  CHECK(!isa_source_immediate(reg, 2).has_value() && !isa_source_immediate(reg, 3).has_value());
}

}  // namespace

int main() {
  test_hand_encodings();
  test_flop_shader();
  test_every_form_round_trip_and_bit_flips();
  test_refusals_and_truncation();
  test_immediates();
  if (g_failed == 0) printf("VivGcIsaTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
