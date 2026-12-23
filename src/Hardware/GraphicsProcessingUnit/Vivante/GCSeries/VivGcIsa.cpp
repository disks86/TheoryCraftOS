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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIsa.hpp"

namespace hardware::viv_gc {

namespace {

using isa::IsaField;
using isa::IsaFormat;
using isa::IsaRange;

constexpr uint32_t kFormatCount = sizeof(isa::kIsaFormats) / sizeof(isa::kIsaFormats[0]);
constexpr uint32_t kOpcLow = 0, kOpcWidth = 6, kOpcodeBit6 = 80;
constexpr uint32_t kSubOpcodeLow = 100, kSubOpcodeWidth = 9;
constexpr uint32_t kImmediateBits = 20;
static_assert(isa::kIsaFieldCount <= 64, "the field-presence mask is 64 bits");

// The 128-bit instruction as four words; ranges may cross a word boundary.
struct Bits128 {
  uint32_t w[kIsaInstructionWords] = {};

  uint32_t get(uint32_t low, uint32_t width) const {
    uint32_t value = 0;
    for (uint32_t i = 0; i < width; ++i) {
      const uint32_t bit = low + i;
      value |= ((w[bit / 32] >> (bit % 32)) & 1u) << i;
    }
    return value;
  }
  void put(uint32_t low, uint32_t width, uint32_t value) {
    for (uint32_t i = 0; i < width; ++i) {
      const uint32_t bit = low + i;
      const uint32_t mask = 1u << (bit % 32);
      w[bit / 32] = ((value >> i) & 1u) ? (w[bit / 32] | mask) : (w[bit / 32] & ~mask);
    }
  }
  void cover(uint32_t low, uint32_t width) { put(low, width, width >= 32 ? ~0u : (1u << width) - 1); }
};

constexpr uint32_t width_mask(uint32_t width) { return width >= 32 ? ~0u : (1u << width) - 1; }

ArrayView<const IsaRange> ranges_of(const IsaFormat& format) {
  return ArrayView<const IsaRange>(isa::kIsaRanges).subview(format.first_range, format.range_count);
}

const IsaFormat& format_of(uint16_t form) { return isa::kIsaFormats[isa::kIsaOpcodes[form].format]; }

uint64_t fields_present(const IsaFormat& format) {
  uint64_t present = 0;
  for (const IsaRange& r : ranges_of(format)) {
    if (r.field != IsaField::Fixed) present |= uint64_t{1} << static_cast<uint32_t>(r.field);
  }
  return present;
}

bool is_extended(const isa::IsaOpcode& op) { return op.extended >= 0; }

// Every bit some part of the encoding owns: OPC, OPCODE_BIT6, the sub-opcode of extended forms, and every range of the format.
Bits128 covered_bits(uint16_t form) {
  Bits128 covered;
  covered.cover(kOpcLow, kOpcWidth);
  covered.cover(kOpcodeBit6, 1);
  if (is_extended(isa::kIsaOpcodes[form])) covered.cover(kSubOpcodeLow, kSubOpcodeWidth);
  for (const IsaRange& r : ranges_of(format_of(form))) covered.cover(r.low, r.width);
  return covered;
}

// Whether `bits` matches the fixed patterns and has nothing outside the covered bits of `form`.
bool matches(uint16_t form, const Bits128& bits) {
  for (const IsaRange& r : ranges_of(format_of(form))) {
    if (r.field == IsaField::Fixed && (bits.get(r.low, r.width) & r.fixed_mask) != r.fixed_value) return false;
  }
  const isa::IsaOpcode& op = isa::kIsaOpcodes[form];
  if (is_extended(op) && bits.get(kSubOpcodeLow, kSubOpcodeWidth) != static_cast<uint32_t>(op.extended)) return false;
  const Bits128 covered = covered_bits(form);
  for (uint32_t i = 0; i < kIsaInstructionWords; ++i) {
    if (bits.w[i] & ~covered.w[i]) return false;
  }
  return true;
}

constexpr IsaField kSourceUse[3] = {IsaField::Src0Use, IsaField::Src1Use, IsaField::Src2Use};
constexpr IsaField kSourceReg[3] = {IsaField::Src0Reg, IsaField::Src1Reg, IsaField::Src2Reg};
constexpr IsaField kSourceSub[3] = {IsaField::Src0, IsaField::Src1, IsaField::Src2};
constexpr IsaField kSourceAmode[3] = {IsaField::Src0Amode, IsaField::Src1Amode, IsaField::Src2Amode};
constexpr IsaField kSourceGroup[3] = {IsaField::Src0Rgroup, IsaField::Src1Rgroup, IsaField::Src2Rgroup};

}  // namespace

IsaType VivGcInstruction::type() const {
  return static_cast<IsaType>(((get(IsaField::TypeBit2) & 1) << 2) | (get(IsaField::TypeBit01) & 3));
}

void VivGcInstruction::set_type(IsaType type) {
  set(IsaField::TypeBit2, (uint32_t(type) >> 2) & 1);
  set(IsaField::TypeBit01, uint32_t(type) & 3);
}

void VivGcInstruction::set_dest(uint32_t reg, uint32_t write_mask, uint32_t amode) {
  set(IsaField::DstUse, 1);
  set(IsaField::Dst, isa::kInstructionDst_Amode.place(amode) | isa::kInstructionDst_Reg.place(reg) | isa::kInstructionDst_Comps.place(write_mask));
  // A value beyond its sub-field must not be cut silently: make the field too wide, so isa_encode refuses the instruction.
  if (amode > 7 || reg > 0x7F || write_mask > 0xF) set(IsaField::Dst, ~0u);
}

void VivGcInstruction::set_source(uint32_t slot, uint32_t group, uint32_t reg, uint8_t swizzle, bool negate, bool absolute, uint32_t amode) {
  if (slot >= 3) [[unlikely]] return;
  // USE is a field in some formats and a fixed 1 in the others.
  if (form < kIsaFormCount && (fields_present(format_of(form)) & (uint64_t{1} << static_cast<uint32_t>(kSourceUse[slot])))) {
    set(kSourceUse[slot], 1);
  }
  set(kSourceReg[slot], reg);   // REG, AMODE and RGROUP keep wider values: isa_encode refuses them
  set(kSourceSub[slot], isa::kInstructionSrc_SrcSwiz.place(swizzle) | isa::kInstructionSrc_SrcNeg.place(negate) |
                            isa::kInstructionSrc_SrcAbs.place(absolute));
  set(kSourceAmode[slot], amode);
  set(kSourceGroup[slot], group);
}

void VivGcInstruction::set_immediate(uint32_t slot, IsaImmediate kind, uint32_t bits) {
  if (slot >= 3) [[unlikely]] return;
  // value = (AMODE bit 0) << 19 | ABS << 18 | NEG << 17 | SWIZ << 9 | REG
  set_source(slot, kIsaRegGroupImmediate, bits & 0x1FF, static_cast<uint8_t>((bits >> 9) & 0xFF), (bits >> 17) & 1, (bits >> 18) & 1,
             (uint32_t(kind) << 1) | ((bits >> 19) & 1));
  if (bits >> kImmediateBits) set(kSourceReg[slot], ~0u);   // wider than 20 bits: let the encoder refuse it
}

Optional<uint16_t> isa_find_form(const char* mnemonic) {
  if (!mnemonic) [[unlikely]] return {};
  for (uint32_t i = 0; i < kIsaFormCount; ++i) {
    const char* a = isa::kIsaOpcodes[i].mnemonic;
    const char* b = mnemonic;
    while (*a && *a == *b) ++a, ++b;
    if (*a == 0 && *b == 0) return static_cast<uint16_t>(i);
  }
  return {};
}

VivGcInstruction isa_instruction(uint16_t form) {
  VivGcInstruction i;
  i.form = form;
  return i;
}

bool isa_encode(const VivGcInstruction& instruction, ArrayView<uint32_t> out) {
  if (out.size() != kIsaInstructionWords || instruction.form >= kIsaFormCount) [[unlikely]] return false;
  const isa::IsaOpcode& op = instruction.opcode();
  if (op.format >= kFormatCount) [[unlikely]] return false;
  const IsaFormat& format = format_of(instruction.form);
  const uint64_t present = fields_present(format);
  for (uint32_t f = 0; f < isa::kIsaFieldCount; ++f) {
    if (!(present & (uint64_t{1} << f)) && instruction.fields[f] != 0) [[unlikely]] return false;
  }
  Bits128 bits;
  bits.put(kOpcLow, kOpcWidth, op.opc);
  bits.put(kOpcodeBit6, 1, op.bit6);
  if (is_extended(op)) bits.put(kSubOpcodeLow, kSubOpcodeWidth, static_cast<uint32_t>(op.extended));
  for (const IsaRange& r : ranges_of(format)) {
    if (r.field == IsaField::Fixed) {
      bits.put(r.low, r.width, r.fixed_value);
      continue;
    }
    const uint32_t value = instruction.get(r.field);
    if (value & ~width_mask(r.width)) [[unlikely]] return false;
    bits.put(r.low, r.width, value);
  }
  for (uint32_t i = 0; i < kIsaInstructionWords; ++i) out[i] = bits.w[i];
  return true;
}

Optional<VivGcInstruction> isa_decode(ArrayView<const uint32_t> words) {
  if (words.size() != kIsaInstructionWords) [[unlikely]] return {};
  Bits128 bits;
  for (uint32_t i = 0; i < kIsaInstructionWords; ++i) bits.w[i] = words[i];
  const uint32_t opcode = bits.get(kOpcLow, kOpcWidth) | (bits.get(kOpcodeBit6, 1) << 6);
  for (uint32_t form = 0; form < kIsaFormCount; ++form) {
    const isa::IsaOpcode& op = isa::kIsaOpcodes[form];
    if (op.opcode != opcode || op.format >= kFormatCount) continue;
    if (!matches(static_cast<uint16_t>(form), bits)) continue;
    VivGcInstruction decoded;
    decoded.form = static_cast<uint16_t>(form);
    for (const IsaRange& r : ranges_of(format_of(decoded.form))) {
      if (r.field != IsaField::Fixed) decoded.set(r.field, bits.get(r.low, r.width));
    }
    return decoded;
  }
  return {};
}

Optional<uint32_t> immediate_f20(uint32_t float_bits) {
  if (float_bits & 0xFFF) return {};
  return float_bits >> 12;
}

Optional<uint32_t> immediate_s20(int32_t value) {
  if (value < -(int32_t{1} << 19) || value >= (int32_t{1} << 19)) return {};
  return static_cast<uint32_t>(value) & width_mask(kImmediateBits);
}

Optional<uint32_t> immediate_u20(uint32_t value) {
  if (value >> kImmediateBits) return {};
  return value;
}

uint32_t immediate_f16(uint16_t half_bits) { return half_bits; }

uint32_t immediate_value(IsaImmediate kind, uint32_t bits) {
  bits &= width_mask(kImmediateBits);
  switch (kind) {
    case IsaImmediate::F20:
      return bits << 12;
    case IsaImmediate::S20:
      return (bits & (1u << 19)) ? (bits | ~width_mask(kImmediateBits)) : bits;
    case IsaImmediate::U20:
      return bits;
    case IsaImmediate::F16:
      return bits & 0xFFFF;
  }
  return bits;
}

Optional<IsaImmediateOperand> isa_source_immediate(const VivGcInstruction& instruction, uint32_t slot) {
  if (slot >= 3 || instruction.form >= kIsaFormCount) [[unlikely]] return {};
  if (!(fields_present(format_of(instruction.form)) & (uint64_t{1} << static_cast<uint32_t>(kSourceGroup[slot])))) return {};
  if (instruction.get(kSourceGroup[slot]) != kIsaRegGroupImmediate) return {};
  const uint32_t sub = instruction.get(kSourceSub[slot]), amode = instruction.get(kSourceAmode[slot]);
  const uint32_t bits = (instruction.get(kSourceReg[slot]) & 0x1FF) | (isa::kInstructionSrc_SrcSwiz.take(sub) << 9) |
                        (isa::kInstructionSrc_SrcNeg.take(sub) << 17) | (isa::kInstructionSrc_SrcAbs.take(sub) << 18) | ((amode & 1) << 19);
  return IsaImmediateOperand{static_cast<IsaImmediate>((amode >> 1) & 3), bits};
}

}  // namespace hardware::viv_gc
