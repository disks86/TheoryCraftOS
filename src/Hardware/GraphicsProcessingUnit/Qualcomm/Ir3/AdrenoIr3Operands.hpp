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

// The operands of ir3 instruction words, one level above the field table of AdrenoIr3Isa.hpp (docs/Hardware/Qualcomm/Ir3ShaderIsa.md
// sections 5.1, 5.2, 11.1.1, 11.1.2, 11.2.2, 11.2.6 and the "Operand sub-encodings" and "Variants" columns of the Encodings companion):
//
// - register numbers (`regid = num << 2 | comp`) and what each range names (GPR, shared, a0.x, a1.x, p0.c, the "not used" 0xfc);
// - the source forms: the 16-bit general source of cat2/cat4 ("multisrc"), the 13-bit cat3 source, the cat1 source (chosen by the
//   encoding: GPR, constant, immediate, relative) and the cat1 relative destination;
// - the float lookup table of 11.1.1 (index <-> IEEE bit pattern, negation through the absneg bits; no floating point is used);
// - which operands of a word are half registers (5.1), per category;
// - the cat5 texture/sampler selection (SAMP/TEX, or S2EN_BINDLESS with DESC_MODE and SRC3, whose layout depends on the generation);
// - the cat1 mova and mova1 forms of the companion's Variants column (the other variant rules are checked by encode(), AdrenoIr3Isa.hpp).
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_ir3 {

// --- 5.1 register numbers --------------------------------------------------------------------------------------------------------------

constexpr uint8_t regid(uint8_t num, uint8_t comp) { return static_cast<uint8_t>((num << 2) | (comp & 3)); }
constexpr uint8_t regid_num(uint8_t id) { return static_cast<uint8_t>(id >> 2); }
constexpr uint8_t regid_comp(uint8_t id) { return static_cast<uint8_t>(id & 3); }

inline constexpr uint8_t kRegA0 = 0xf4;        // a0.x, regid(61, 0)
inline constexpr uint8_t kRegA1 = 0xf5;        // a1.x, regid(61, 1), A5xx+
inline constexpr uint8_t kRegP0 = 0xf8;        // p0.x; p0.y-p0.w follow (A6xx+)
inline constexpr uint8_t kRegNotUsed = 0xfc;   // r63.x: "not used" in stage registers
inline constexpr uint8_t kRegSharedFirst = 0xc0;   // r48.x
inline constexpr uint8_t kGprCount = 48;           // r0-r47 (vec4)
inline constexpr uint8_t kSharedCount = 8;         // r48-r55 (vec4)

enum class RegClass : uint8_t {
  Gpr,        // 0x00-0xbf: r0.x-r47.w (hr0.x-hr47.w when half)
  Shared,     // 0xc0-0xdf: r48.x-r55.w, one value per wave (A5xx+)
  Reserved,   // 0xe0-0xf3, 0xf6, 0xf7, 0xfd-0xff: no meaning in any source; never emitted (section 19)
  A0,         // 0xf4
  A1,         // 0xf5
  Predicate,  // 0xf8-0xfb
  NotUsed,    // 0xfc
};

constexpr RegClass reg_class(uint8_t id) {
  return id < kRegSharedFirst ? RegClass::Gpr
         : id < 0xe0          ? RegClass::Shared
         : id == kRegA0       ? RegClass::A0
         : id == kRegA1       ? RegClass::A1
         : (id >= kRegP0 && id <= 0xfb) ? RegClass::Predicate
         : id == kRegNotUsed  ? RegClass::NotUsed
                              : RegClass::Reserved;
}

// Whether `id` may appear as a register operand on the chip: shared registers and a1.x from A5xx, p0.y-p0.w only where the chip has four
// predicates, never the reserved numbers or 0xfc.
bool regid_valid(const ChipInfo& chip, uint8_t id);

// 5.2: on chips with merged registers half regid h is the low (h even) or high (h odd) half of full regid h >> 1, within the GPR file
// and, counted from 0xc0, within the shared file. Returns the full regid; meaningless for the other classes.
constexpr uint8_t merged_full_regid(uint8_t half_id) {
  return half_id < kRegSharedFirst ? static_cast<uint8_t>(half_id >> 1)
                                   : static_cast<uint8_t>(kRegSharedFirst + ((half_id - kRegSharedFirst) >> 1));
}
constexpr bool merged_is_high_half(uint8_t half_id) { return ((half_id - (half_id < kRegSharedFirst ? 0 : kRegSharedFirst)) & 1) != 0; }

// --- source forms --------------------------------------------------------------------------------------------------------------------------

enum class SrcKind : uint8_t {
  Gpr,            // a register (regid), any class
  Const,          // c<n>.<c>: 11-bit constant regid, (vec4 << 2) | comp, vec4 0-511
  Immediate,      // an integer immediate (multisrc: signed 11 bits; cat1: 16 or 32 bits; cat3 A8xx: signed 8 bits)
  FloatLookup,    // an entry of the float table (index 0-11), `half` selects the 16-bit value
  RelativeGpr,    // r<a0.x + offset>, signed 10-bit offset in scalar components
  RelativeConst,  // c<a0.x + offset>
};

// Absolute/negate modifiers of a multisrc (11.1, enum absneg). On bitwise operations bit 0 means "not".
inline constexpr uint8_t kAbsnegNone = 0, kAbsnegNeg = 1, kAbsnegAbs = 2, kAbsnegAbsNeg = 3;

struct Source {
  SrcKind kind = SrcKind::Gpr;
  uint16_t reg = 0;        // regid (Gpr) or constant regid (Const)
  int32_t value = 0;       // immediate, relative offset or float-table index
  bool half = false;       // FloatLookup: the 16-bit table value
  bool last = false;       // (last), A7xx+, GPR only
  uint8_t absneg = 0;      // multisrc only (cat3 has separate negate bits)

  static constexpr Source gpr(uint8_t id) { Source s; s.reg = id; return s; }
  static constexpr Source constant(uint16_t const_regid) { Source s; s.kind = SrcKind::Const; s.reg = const_regid; return s; }
  static constexpr Source immediate(int32_t v) { Source s; s.kind = SrcKind::Immediate; s.value = v; return s; }
  static constexpr Source flut(uint8_t index, bool half16) {
    Source s; s.kind = SrcKind::FloatLookup; s.value = index; s.half = half16; return s;
  }
  static constexpr Source relative_gpr(int32_t offset) { Source s; s.kind = SrcKind::RelativeGpr; s.value = offset; return s; }
  static constexpr Source relative_const(int32_t offset) { Source s; s.kind = SrcKind::RelativeConst; s.value = offset; return s; }
};

constexpr bool operator==(const Source& a, const Source& b) {
  return a.kind == b.kind && a.reg == b.reg && a.value == b.value && a.half == b.half && a.last == b.last && a.absneg == b.absneg;
}

inline constexpr uint16_t kConstRegidLimit = 512 * 4;   // 11-bit constant regids name c0.x-c511.w

// 11.1.1: the 16-bit multisrc of cat2 and cat4. Encode fails for values that do not fit their form (an 11-bit signed immediate, a 10-bit
// signed relative offset, a float index above 11, a regid or constant out of range, (last) on a non-GPR, absneg above 3). Decode fails
// for the bit patterns no form matches ([13:11] = 011 or 111, a GPR with [9:8] set, a float index above 11).
[[nodiscard]] bool encode_multisrc(const Source& src, uint16_t* bits);
[[nodiscard]] bool decode_multisrc(uint16_t bits, Source* src);

// 11.1.2: the 13-bit cat3 source (sources 1 and 3). The A8xx forms (float lookup with index 0-15 of which 0-11 are defined, signed 8-bit
// immediate) only exist on generation 8. A constant is the 11-bit constant regid in [10:0] with bit 12 set; the 12-bit immediate of
// "some opcodes" is not encoded (the document does not say which opcodes, see the status file). No absneg: cat3 negates with its own bits.
[[nodiscard]] bool encode_cat3_src(uint8_t gen, const Source& src, uint16_t* bits);
[[nodiscard]] bool decode_cat3_src(uint8_t gen, uint16_t bits, Source* src);

// --- 11.1.1 float lookup table -------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kFlutCount = 12;
// The IEEE bit patterns of the table (index, 32-bit and 16-bit). No floating point is involved: the AArch64 kernel has no FP registers.
uint32_t flut_f32_bits(uint32_t index);
uint16_t flut_f16_bits(uint32_t index);

struct FlutMatch {
  uint8_t index = 0;
  bool negate = false;   // the value is the negated table entry: express with the absneg (neg) bit
};
// The table entry an f32 (or f16) bit pattern is, directly or negated. Empty when the value is not in the table: it goes to the
// constant file instead.
[[nodiscard]] Optional<FlutMatch> flut_find_f32(uint32_t bits);
[[nodiscard]] Optional<FlutMatch> flut_find_f16(uint16_t bits);

// --- 5.1 half and full operands --------------------------------------------------------------------------------------------------------

struct OperandSizes {
  bool dst_half = false;
  bool src_half = false;    // the register sources (cat5: the coordinates; cat6: the data)
};

// Type codes (enum type) that name 16-bit (half) register values: f16, u16, s16, u8.
constexpr bool type_is_half(uint32_t type) { return type == 0 || type == 2 || type == 4 || type == 6; }

// Which operands of a word of encoding `e` are half (5.1): cat1 by SRC_TYPE/DST_TYPE; cat2 and cat4 sources by FULL = 0 and the
// destination by FULL == DST_CONV unless it is p0.c or any regid above 0xf7; cat3 sources by the opcode's size (.f16/.u16/.s16/.b16,
// the alternate bitwise forms by their FULL bit 42, wmm by bit 31) and the destination converted by DST_CONV; cat5 sources by FULL = 0
// and the destination by TYPE; cat6 by TYPE. cat0 and cat7 have no register operand sizes (all false).
OperandSizes operand_sizes(Encoding e, uint64_t word);

// --- 11.2.2 cat1 forms -------------------------------------------------------------------------------------------------------------------

enum class Cat1Form : uint8_t {
  NotCat1,
  Mov,     // same source and destination type
  Cov,     // conversion
  Mova,    // DST = a0.x, both types s16
  Mova1,   // DST = a1.x, both types u16
  MovaR,   // A8xx mova.r
  Movs,    // A6xx gen4+: read from another fiber
  Swz, Gat, Sct, Movmsk,
};
Cat1Form cat1_form(Encoding e, uint64_t word);

// The source of a cat1 mov/cov/mova word in the form its encoding has (immediates: 16 bits for half source types, else 32).
[[nodiscard]] bool cat1_source(Encoding e, uint64_t word, Source* src);
// The encoding a cat1 move with that source kind takes (MovGpr, MovConst, MovImmed, MovRelgpr, MovRelconst), and the SRC field value.
// Fails when the value does not fit (a half-type immediate wider than 16 bits, a constant regid above 2047, an offset outside 10 bits).
[[nodiscard]] bool cat1_source_field(const Source& src, uint32_t src_type, Encoding* e, int64_t* field_value);

// --- 11.2.7 cat6 constant destination (ldg.k, stc: the 9-bit const-dst field) ---------------------------------------------------------

struct ConstDst {
  bool a1_relative = false;   // bit 8: c[a1.x + offset] (const-dst-a1) instead of an immediate constant (const-dst-imm)
  uint8_t offset = 0;         // bits 7:0
};
constexpr uint16_t const_dst_field(const ConstDst& d) { return static_cast<uint16_t>((d.a1_relative ? 0x100u : 0u) | d.offset); }
constexpr ConstDst const_dst_of(uint16_t field) {
  ConstDst d;
  d.a1_relative = (field & 0x100) != 0;
  d.offset = static_cast<uint8_t>(field);
  return d;
}

// --- 11.2.6 cat5 texture and sampler -------------------------------------------------------------------------------------------------------

enum class DescMode : uint8_t {
  Uniform = 0, BindlessA1Uniform = 1, BindlessNonuniform = 2, BindlessA1Nonuniform = 3,
  Nonuniform = 4, BindlessUniform = 5, BindlessImmediate = 6, BindlessA1Immediate = 7,
};
constexpr bool desc_mode_is_bindless(DescMode m) { return m != DescMode::Uniform && m != DescMode::Nonuniform; }
constexpr bool desc_mode_uses_a1(DescMode m) {
  return m == DescMode::BindlessA1Uniform || m == DescMode::BindlessA1Nonuniform || m == DescMode::BindlessA1Immediate;
}
constexpr bool desc_mode_is_register(DescMode m) { return static_cast<uint8_t>(m) < 6; }

struct TextureSelect {
  bool s2en = false;            // S2EN_BINDLESS: sampler/texture from DESC_MODE and SRC3
  // Without s2en: the immediate indices.
  uint8_t samp = 0;             // 4 bits
  uint8_t tex = 0;              // 7 bits
  // With s2en:
  DescMode mode = DescMode::Uniform;
  uint8_t base = 0;             // bindless descriptor set (BASE_HI << 1 | BASE_LO), 0-7
  bool src3_is_register = false;// modes 0-5: SRC3 names a register (pair)
  uint8_t src3_reg = 0;         //   that register
  bool has_samp = false, has_tex = false;  // which of samp/tex SRC3 supplies in the immediate modes
};

// Reads the selection of a cat5 word on a generation (the a1 immediate mode puts the 8-bit sampler in SRC3 on A6xx and the 8-bit
// texture on A7xx+; the bindless immediate mode the sampler in [3:0] and the texture in [7:4]).
[[nodiscard]] bool cat5_texture_select(Encoding e, uint8_t gen, uint64_t word, TextureSelect* out);
// Field values for a selection (to pass to encode()). Fails when a value does not fit or the mode needs what the selection lacks.
// Writes at most 5 values; returns the count through `count`.
[[nodiscard]] bool cat5_texture_fields(uint8_t gen, const TextureSelect& select, FieldValue (&out)[5], uint32_t* count);

}  // namespace hardware::adreno_ir3
