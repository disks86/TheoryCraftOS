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

// The operand number space of GcnShaderIsa.md 5.1 per generation, decode/encode round trips over every field value, and the inline and
// packed constants of 5.3.
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaOperands.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;

static uint16_t code_of(GfxLevel lv, const Operand& op, Slot slot = Slot::VectorSrc) {
  EncodedOperand e;
  const OperandStatus st = encode_operand(level(lv), op, slot, &e);
  return st == OperandStatus::Ok ? e.code : 0xFFFF;
}
static OperandStatus status_of(GfxLevel lv, const Operand& op, Slot slot = Slot::VectorSrc) {
  EncodedOperand e;
  return encode_operand(level(lv), op, slot, &e);
}

static void test_number_space() {
  CHECK(code_of(GfxLevel::Gfx9, sgpr(0)) == 0 && code_of(GfxLevel::Gfx9, sgpr(101)) == 101);
  CHECK(code_of(GfxLevel::Gfx9, vcc()) == 106 && code_of(GfxLevel::Gfx9, vcc_hi()) == 107);
  CHECK(code_of(GfxLevel::Gfx9, exec()) == 126 && code_of(GfxLevel::Gfx9, exec_hi()) == 127);
  // M0 and NULL swapped on GFX11 (5.1); NULL does not exist before GFX10.
  CHECK(code_of(GfxLevel::Gfx10, m0()) == 124 && code_of(GfxLevel::Gfx10, null()) == 125);
  CHECK(code_of(GfxLevel::Gfx11, m0()) == 125 && code_of(GfxLevel::Gfx11, null()) == 124);
  CHECK(code_of(GfxLevel::Gfx8, m0()) == 124);
  CHECK(status_of(GfxLevel::Gfx9, null()) == OperandStatus::NotOnTarget);
  // TTMP base 112 before GFX9, 108 from GFX9; TBA/TMA only GFX6-8.
  CHECK(code_of(GfxLevel::Gfx8, ttmp(0)) == 112 && code_of(GfxLevel::Gfx9, ttmp(0)) == 108 && code_of(GfxLevel::Gfx9, ttmp(15)) == 123);
  CHECK(status_of(GfxLevel::Gfx8, ttmp(12)) == OperandStatus::OutOfRange);
  CHECK(code_of(GfxLevel::Gfx8, special(OperandKind::TbaLo)) == 108 && code_of(GfxLevel::Gfx7, special(OperandKind::TmaHi)) == 111);
  CHECK(status_of(GfxLevel::Gfx9, special(OperandKind::TbaLo)) == OperandStatus::NotOnTarget);
  // FLAT_SCRATCH 102/103 on GFX8/9 only.
  CHECK(code_of(GfxLevel::Gfx9, special(OperandKind::FlatScratchLo)) == 102);
  CHECK(status_of(GfxLevel::Gfx10, special(OperandKind::FlatScratchLo)) == OperandStatus::NotOnTarget);
  // Apertures 235-238 from GFX9; POPS 239 GFX9 to GFX10.3; flat scratch base 230/231 on GFX12.5/13.
  CHECK(code_of(GfxLevel::Gfx9, special(OperandKind::SharedBase)) == 235 && code_of(GfxLevel::Gfx9, special(OperandKind::PrivateLimit)) == 238);
  CHECK(status_of(GfxLevel::Gfx8, special(OperandKind::SharedBase)) == OperandStatus::NotOnTarget);
  CHECK(code_of(GfxLevel::Gfx10_3, special(OperandKind::PopsExitingWaveId)) == 239);
  CHECK(status_of(GfxLevel::Gfx11, special(OperandKind::PopsExitingWaveId)) == OperandStatus::NotOnTarget);
  CHECK(code_of(GfxLevel::Gfx12_5, special(OperandKind::FlatScratchBaseLo)) == 230);
  CHECK(status_of(GfxLevel::Gfx12, special(OperandKind::FlatScratchBaseLo)) == OperandStatus::NotOnTarget);
  // VCCZ/EXECZ/SCC, LDS_DIRECT (GFX6 to GFX10.3), literal.
  CHECK(code_of(GfxLevel::Gfx6, special(OperandKind::Vccz)) == 251 && code_of(GfxLevel::Gfx6, scc()) == 253);
  CHECK(code_of(GfxLevel::Gfx10_3, special(OperandKind::LdsDirect)) == 254);
  CHECK(status_of(GfxLevel::Gfx11, special(OperandKind::LdsDirect)) == OperandStatus::NotOnTarget);
  CHECK(code_of(GfxLevel::Gfx9, literal(5)) == 255);
  // Inline integers 128-208 and floats 240-248 (1/(2*pi) from GFX8).
  CHECK(code_of(GfxLevel::Gfx9, inline_int(0)) == 128 && code_of(GfxLevel::Gfx9, inline_int(64)) == 192);
  CHECK(code_of(GfxLevel::Gfx9, inline_int(-1)) == 193 && code_of(GfxLevel::Gfx9, inline_int(-16)) == 208);
  CHECK(status_of(GfxLevel::Gfx9, inline_int(65)) == OperandStatus::OutOfRange);
  CHECK(code_of(GfxLevel::Gfx9, inline_float(0)) == 240 && code_of(GfxLevel::Gfx9, inline_float(7)) == 247);
  CHECK(code_of(GfxLevel::Gfx8, inline_float(8)) == 248);
  CHECK(status_of(GfxLevel::Gfx7, inline_float(8)) == OperandStatus::NotOnTarget);
  // VGPRs: +256 in a 9-bit field, the plain number in a VGPR-only field; true16 high half +128 on GFX11+.
  CHECK(code_of(GfxLevel::Gfx9, vgpr(7)) == 263 && code_of(GfxLevel::Gfx9, vgpr(7), Slot::VgprOnly) == 7);
  CHECK(code_of(GfxLevel::Gfx11, vgpr(7, true), Slot::VgprOnly) == 135);
  CHECK(status_of(GfxLevel::Gfx10, vgpr(7, true), Slot::VgprOnly) != OperandStatus::Ok);
  CHECK(status_of(GfxLevel::Gfx9, vgpr(256)) == OperandStatus::OutOfRange);
  CHECK(code_of(GfxLevel::Gfx12_5, vgpr(256 + 9)) == 265 && vgpr_msb(vgpr(256 + 9)) == 1 && vgpr_msb(vgpr(1023)) == 3);
  // Slots: no VGPR in a scalar field, no constant in a destination.
  CHECK(status_of(GfxLevel::Gfx9, vgpr(1), Slot::ScalarSrc) == OperandStatus::WrongSlot);
  CHECK(status_of(GfxLevel::Gfx9, inline_int(1), Slot::ScalarDst) == OperandStatus::WrongSlot);
  CHECK(status_of(GfxLevel::Gfx9, sgpr(1), Slot::VgprOnly) == OperandStatus::WrongSlot);
  // SGPR count: 104 on GFX6/7, 106 from GFX8.
  CHECK(status_of(GfxLevel::Gfx7, sgpr(104)) == OperandStatus::OutOfRange && code_of(GfxLevel::Gfx8, sgpr(105)) == 105);
  // 64-bit literals on GFX12.5/13 only.
  CHECK(code_of(GfxLevel::Gfx12_5, literal64(0x10abcdef12345678ull)) == 254);
  CHECK(status_of(GfxLevel::Gfx12, literal64(0x10abcdef12345678ull)) == OperandStatus::NotOnTarget);
  CHECK(operand_status_name(OperandStatus::Ok) != nullptr && operand_status_name(static_cast<OperandStatus>(99)) != nullptr);
}

static void test_round_trip() {
  // Every 9-bit field value that decodes on a level encodes back to itself (literals aside: their value is the caller's).
  for (const GfxLevel lv : amdisatest::kAllLevels) {
    uint32_t decoded = 0;
    for (uint32_t code = 0; code < 512; ++code) {
      Operand op;
      if (!decode_operand(level(lv), static_cast<uint16_t>(code), true, &op)) continue;
      ++decoded;
      if (op.kind == OperandKind::Literal || op.kind == OperandKind::Literal64) continue;
      EncodedOperand e;
      const OperandStatus st = encode_operand(level(lv), op, Slot::VectorSrc, &e);
      CHECK(st == OperandStatus::Ok);
      if (st == OperandStatus::Ok) CHECK(e.code == code);
      if (st != OperandStatus::Ok || e.code != code) printf("  level %s code %u\n", level_name(lv), code);
    }
    CHECK(decoded > 256 + 100);   // all VGPRs and at least the SGPRs
    // 8-bit fields never decode a VGPR.
    Operand op;
    if (decode_operand(level(lv), 1, false, &op)) CHECK(op.kind == OperandKind::Sgpr);
  }
  Operand op;
  CHECK(!decode_operand(level(GfxLevel::Gfx9), 512, true, &op));
  CHECK(!decode_operand(level(GfxLevel::Gfx9), 256, false, &op));
}

static void test_inline_constants() {
  const IsaTarget gfx9 = level(GfxLevel::Gfx9), gfx7 = level(GfxLevel::Gfx7), gfx125 = level(GfxLevel::Gfx12_5), gfx12 = level(GfxLevel::Gfx12);
  Optional<Operand> c = inline_constant(gfx9, 0x3F800000u, OperandSize::Bits32, true);
  CHECK(c.has_value() && c.value().kind == OperandKind::InlineFloat && c.value().index == 2);
  c = inline_constant(gfx9, 0x3C00u, OperandSize::Bits16, true);
  CHECK(c.has_value() && c.value().kind == OperandKind::InlineFloat && c.value().index == 2);
  c = inline_constant(gfx9, 0x3FF0000000000000ull, OperandSize::Bits64, true);
  CHECK(c.has_value() && c.value().kind == OperandKind::InlineFloat && c.value().index == 2);
  c = inline_constant(gfx9, 0xC010000000000000ull, OperandSize::Bits64, true);   // -4.0
  CHECK(c.has_value() && c.value().kind == OperandKind::InlineFloat && c.value().index == 7);
  c = inline_constant(gfx9, 0x3E22F983u, OperandSize::Bits32, true);             // 1/(2*pi)
  CHECK(c.has_value() && c.value().kind == OperandKind::InlineFloat && c.value().index == 8);
  CHECK(!inline_constant(gfx7, 0x3E22F983u, OperandSize::Bits32, true).has_value());
  c = inline_constant(gfx9, 0xFFFFFFFFFFFFFFF0ull, OperandSize::Bits64, false);  // -16
  CHECK(c.has_value() && c.value().kind == OperandKind::InlineInt && static_cast<int32_t>(c.value().value) == -16);
  c = inline_constant(gfx9, 0xFFFFFFF0u, OperandSize::Bits32, false);
  CHECK(c.has_value() && static_cast<int32_t>(c.value().value) == -16);
  CHECK(!inline_constant(gfx9, 0x00000000FFFFFFF0ull, OperandSize::Bits64, false).has_value());   // not sign-extended
  c = inline_constant(gfx9, 0, OperandSize::Bits32, true);
  CHECK(c.has_value() && c.value().kind == OperandKind::InlineInt && c.value().value == 0);
  // constant_operand: literal fallbacks.
  c = constant_operand(gfx9, 0x12345678u, OperandSize::Bits32, false, false);
  CHECK(c.has_value() && c.value().kind == OperandKind::Literal && c.value().value == 0x12345678u);
  c = constant_operand(gfx9, 0x400921FB00000000ull, OperandSize::Bits64, true, false);   // double with zero low half
  CHECK(c.has_value() && c.value().kind == OperandKind::Literal && c.value().value == 0x400921FBu);
  CHECK(!constant_operand(gfx12, 0x10abcdef12345678ull, OperandSize::Bits64, false, true).has_value());
  c = constant_operand(gfx125, 0x10abcdef12345678ull, OperandSize::Bits64, false, true);
  CHECK(c.has_value() && c.value().kind == OperandKind::Literal64 && c.value().value == 0x12345678u && c.value().value_hi == 0x10abcdefu);
  CHECK(!constant_operand(gfx125, 0x10abcdef12345678ull, OperandSize::Bits64, false, false).has_value());
  c = constant_operand(gfx9, 0x7FFFFFFFull, OperandSize::Bits64, false, false);
  CHECK(c.has_value() && c.value().kind == OperandKind::Literal);
  // Float bit patterns.
  CHECK(inline_float_bits(2, OperandSize::Bits32) == 0x3F800000u && inline_float_bits(2, OperandSize::Bits16) == 0x3C00u);
  CHECK(inline_float_bits(8, OperandSize::Bits32) == 0x3E22F983u && inline_float_bits(8, OperandSize::Bits16) == 0x3118u);
  CHECK(inline_bf16_bits(2) == 0x3F80u);
}

static void test_packed_constants() {
  const IsaTarget gfx9 = level(GfxLevel::Gfx9), gfx8 = level(GfxLevel::Gfx8), gfx11 = level(GfxLevel::Gfx11), gfx10 = level(GfxLevel::Gfx10);
  CHECK(!packed_constant(gfx8, 0, PackedType::F16).has_value());
  Optional<PackedConstant> p = packed_constant(gfx9, 0x3C003C00u, PackedType::F16);   // (1.0, 1.0): the low half twice
  CHECK(p.has_value() && p.value().operand.kind == OperandKind::InlineFloat && p.value().operand.index == 2 && p.value().high_reads_low);
  p = packed_constant(gfx9, 0x00003C00u, PackedType::F16);                              // (1.0, 0)
  CHECK(p.has_value() && p.value().operand.index == 2 && !p.value().high_reads_low);
  p = packed_constant(gfx9, 0xFFFFFFFFu, PackedType::I16);                              // (-1, -1)
  CHECK(p.has_value() && p.value().operand.kind == OperandKind::InlineInt && !p.value().high_reads_low);
  p = packed_constant(gfx9, 0x00010001u, PackedType::I16);                              // (1, 1)
  CHECK(p.has_value() && p.value().operand.kind == OperandKind::InlineInt && p.value().operand.value == 1 && p.value().high_reads_low);
  CHECK(!packed_constant(gfx9, 0x0000FFFFu, PackedType::I16).has_value());
  p = packed_constant(gfx9, 0x3F803F80u, PackedType::Bf16);
  CHECK(p.has_value() && p.value().operand.kind == OperandKind::InlineFloat && p.value().operand.index == 2);
  p = packed_constant(gfx9, 0x3F800000u, PackedType::I16);                              // an i16 pair sees the f32 1.0 pattern
  CHECK(p.has_value() && p.value().operand.kind == OperandKind::InlineFloat && !p.value().high_reads_low);
  // The VOP2 v_pk_fmac_f16 of GFX11: f16 constants in both halves only.
  p = packed_constant(gfx11, 0x3C003C00u, PackedType::F16, true);
  CHECK(p.has_value() && p.value().operand.index == 2 && !p.value().high_reads_low);
  CHECK(!packed_constant(gfx11, 0x00003C00u, PackedType::F16, true).has_value());
  CHECK(!packed_constant(gfx11, 0x00010001u, PackedType::F16, true).has_value());
  CHECK(!packed_constant(gfx10, 0x3C003C00u, PackedType::F16, true).has_value());
}

int main() {
  test_number_space();
  test_round_trip();
  test_inline_constants();
  test_packed_constants();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaOperandTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaOperandTest: all passed\n");
  return 0;
}
