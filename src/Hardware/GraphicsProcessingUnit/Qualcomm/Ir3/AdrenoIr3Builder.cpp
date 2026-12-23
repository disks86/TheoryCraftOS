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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Builder.hpp"

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Hazards.hpp"

namespace hardware::adreno_ir3 {
namespace {

// The field values of one instruction, collected before encode(). 24 is more than any encoding has fields.
class FieldSet {
 public:
  void add(Field f, int64_t value) {
    if (count_ < kMax) {
      values_[count_++] = {f, value};
    } else {
      overflow_ = true;
    }
  }
  bool overflow() const { return overflow_; }
  ArrayView<const FieldValue> view() const { return ArrayView<const FieldValue>(values_, count_); }

 private:
  static constexpr uint32_t kMax = 24;
  FieldValue values_[kMax] = {};
  uint32_t count_ = 0;
  bool overflow_ = false;
};

uint32_t category_of_encoding(Encoding e) {
  const uint32_t index = static_cast<uint16_t>(e);
  return index < kEncodingCount ? static_cast<uint32_t>(kEncodingValue[index] >> 61) : 8;
}

bool has(Encoding e, Field f) { return find_field(e, f, false) != nullptr; }

// The common checks: the category and the generation.
BuildStatus check_encoding(const ChipInfo& chip, Encoding e, uint32_t category) {
  if (category_of_encoding(e) != category) [[unlikely]] return BuildStatus::WrongCategory;
  if (!exists_on(e, chip.gen())) [[unlikely]] return BuildStatus::WrongGeneration;
  return BuildStatus::Ok;
}

BuildStatus add_flags(Encoding e, const InstrFlags& flags, uint8_t max_repeat, FieldSet& out) {
  if (flags.sy) {
    if (!has(e, Field::Sy)) [[unlikely]] return BuildStatus::BadOperand;
    out.add(Field::Sy, 1);
  }
  if (flags.ss) {
    if (!has(e, Field::Ss)) [[unlikely]] return BuildStatus::BadOperand;
    out.add(Field::Ss, 1);
  }
  if (flags.jp) {
    if (!has(e, Field::Jp)) [[unlikely]] return BuildStatus::BadOperand;
    out.add(Field::Jp, 1);
  }
  if (flags.ul) {
    if (!has(e, Field::Ul)) [[unlikely]] return BuildStatus::BadOperand;
    out.add(Field::Ul, 1);
  }
  if (flags.repeat != 0) {
    if (!has(e, Field::Repeat)) [[unlikely]] return BuildStatus::BadOperand;
    if (flags.repeat > max_repeat) [[unlikely]] return BuildStatus::OutOfRange;
    out.add(Field::Repeat, flags.repeat);
  }
  return BuildStatus::Ok;
}

BuildStatus finish(const ChipInfo& chip, Encoding e, const FieldSet& fields, uint64_t* word) {
  if (fields.overflow()) [[unlikely]] return BuildStatus::NotEncodable;
  switch (encode(e, chip.gen(), fields.view(), word)) {
    case EncodeStatus::Ok:
      return BuildStatus::Ok;
    case EncodeStatus::WrongGeneration:
      return BuildStatus::WrongGeneration;
    case EncodeStatus::OutOfRange:
      return BuildStatus::OutOfRange;
    case EncodeStatus::UnknownField:
      return BuildStatus::BadOperand;
    case EncodeStatus::DuplicateField:
    case EncodeStatus::NotDecodable:
    case EncodeStatus::VariantViolation:
      return BuildStatus::NotEncodable;
  }
  return BuildStatus::NotEncodable;
}

bool reg_ok(const ChipInfo& chip, uint8_t id) { return regid_valid(chip, id); }

// A register operand that is a GPR or shared register (no a0/a1/p0), as the data operands of cat5 and cat6 must be.
bool data_reg_ok(const ChipInfo& chip, uint8_t id) {
  const RegClass c = reg_class(id);
  return (c == RegClass::Gpr || c == RegClass::Shared) && regid_valid(chip, id);
}

// A source operand's registers on the chip (GPR class registers by regid; relative and constant operands have none to check here).
BuildStatus check_source(const ChipInfo& chip, const Source& src) {
  if (src.kind == SrcKind::Gpr && (src.reg > 0xff || !reg_ok(chip, static_cast<uint8_t>(src.reg)))) [[unlikely]] return BuildStatus::BadRegister;
  if (src.last && chip.generation < Generation::A7xx) [[unlikely]] return BuildStatus::MissingFeature;   // (last) is A7xx+
  return BuildStatus::Ok;
}

constexpr bool is_compare(Encoding e) {
  return e == Encoding::CmpsF || e == Encoding::CmpsU || e == Encoding::CmpsS || e == Encoding::CmpvF || e == Encoding::CmpvU ||
         e == Encoding::CmpvS;
}

// (sat) on cat2: the float clamp on the float arithmetic opcodes, the saturating integer add/sub (11.1).
constexpr bool cat2_accepts_sat(Encoding e) {
  switch (e) {
    case Encoding::AddF: case Encoding::MinF: case Encoding::MaxF: case Encoding::MulF: case Encoding::SignF: case Encoding::AbsnegF:
    case Encoding::FloorF: case Encoding::CeilF: case Encoding::RndneF: case Encoding::RndazF: case Encoding::TruncF:
    case Encoding::MulFMul2: case Encoding::AddFMul2: case Encoding::MulFDiv2: case Encoding::AddFDiv2:
    case Encoding::AddU: case Encoding::SubU: case Encoding::AddS: case Encoding::SubS:
      return true;
    default:
      return false;
  }
}

constexpr bool cat3_float(Encoding e) {
  switch (e) {
    case Encoding::MadF16: case Encoding::MadF32: case Encoding::SelF16: case Encoding::SelF32:
    case Encoding::MadF16Mul2: case Encoding::MadF32Mul2: case Encoding::MadF16Div2: case Encoding::MadF32Div2:
      return true;
    default:
      return false;
  }
}

constexpr bool cat3_alternate_bitwise(Encoding e) {
  return e == Encoding::Shrm || e == Encoding::Shlm || e == Encoding::Shrg || e == Encoding::Shlg || e == Encoding::Andg;
}

// The cat3 opcodes whose modifier bits are negation and that accept it (11.2.4: sel.b*, sel.s*, madsh.u16 take no modifiers; the
// integer mad forms are not documented with one).
constexpr bool cat3_mods_are_negate(Encoding e) { return cat3_float(e); }
constexpr bool cat3_mods_are_hilo_or_signed(Encoding e) {
  return e == Encoding::Mad32U16 || e == Encoding::Dp2acc || e == Encoding::Dp4acc;
}
constexpr bool cat3_accepts_sat(Encoding e) { return cat3_float(e) || e == Encoding::Dp4acc || e == Encoding::Dp2acc; }

}  // namespace

const char* build_status_name(BuildStatus status) {
  switch (status) {
    case BuildStatus::Ok: return "ok";
    case BuildStatus::WrongCategory: return "wrong category";
    case BuildStatus::WrongGeneration: return "wrong generation";
    case BuildStatus::MissingFeature: return "missing feature";
    case BuildStatus::Quirk: return "chip quirk";
    case BuildStatus::BadRegister: return "bad register";
    case BuildStatus::BadOperand: return "bad operand";
    case BuildStatus::OutOfRange: return "out of range";
    case BuildStatus::NotEncodable: return "not encodable";
  }
  return "unknown";
}

bool is_float_alu(Encoding e) {
  switch (e) {
    case Encoding::AddF: case Encoding::MinF: case Encoding::MaxF: case Encoding::MulF: case Encoding::SignF: case Encoding::CmpsF:
    case Encoding::AbsnegF: case Encoding::CmpvF: case Encoding::FloorF: case Encoding::CeilF: case Encoding::RndneF:
    case Encoding::RndazF: case Encoding::TruncF: case Encoding::MulFMul2: case Encoding::AddFMul2: case Encoding::MulFDiv2:
    case Encoding::AddFDiv2:
    case Encoding::Rcp: case Encoding::Rsq: case Encoding::Log2: case Encoding::Exp2: case Encoding::Sin: case Encoding::Cos:
    case Encoding::Sqrt: case Encoding::Hrsq: case Encoding::Hlog2: case Encoding::Hexp2:
      return true;
    default:
      return cat3_float(e);
  }
}

bool cat2_has_src2(Encoding e) { return category_of_encoding(e) == 2 && has(e, Field::Src2); }

bool is_branch(Encoding e) {
  switch (e) {
    case Encoding::Br: case Encoding::Brao: case Encoding::Braa: case Encoding::Bany: case Encoding::Ball: case Encoding::Brac:
    case Encoding::Brax: case Encoding::Jump: case Encoding::Call: case Encoding::Getone: case Encoding::Getlast: case Encoding::Shps:
    case Encoding::Bkt:
      return true;
    default:
      return false;
  }
}

uint8_t cat0_condition_components(Encoding e, uint64_t word) {
  int64_t comp = 0;
  uint8_t mask = 0;
  if (e == Encoding::Predt) return 1;   // latches p0.x
  if (read_field(e, word, Field::Comp1, &comp)) mask |= static_cast<uint8_t>(1u << (comp & 3));
  if (read_field(e, word, Field::Comp2, &comp)) mask |= static_cast<uint8_t>(1u << (comp & 3));
  return mask;
}

// --- category 0 ----------------------------------------------------------------------------------------------------------------------------

BuildStatus build_cat0(const ChipInfo& chip, const Cat0& spec, uint64_t* word) {
  const Encoding e = spec.op;
  if (const BuildStatus s = check_encoding(chip, e, 0); s != BuildStatus::Ok) [[unlikely]] return s;
  if (spec.flags.ul) [[unlikely]] return BuildStatus::BadOperand;
  if (spec.flags.repeat != 0 && e != Encoding::Nop) [[unlikely]] return BuildStatus::BadOperand;   // (rptN) is the nop's slot count
  FieldSet f;
  if (const BuildStatus s = add_flags(e, spec.flags, 7, f); s != BuildStatus::Ok) [[unlikely]] return s;
  if (is_branch(e)) {
    if (!fits_signed(spec.offset, chip.branch_immediate_bits)) [[unlikely]] return BuildStatus::OutOfRange;
    f.add(Field::Immed, spec.offset);
  } else if (spec.offset != 0) [[unlikely]] {
    return BuildStatus::BadOperand;
  }
  const bool cond1 = has(e, Field::Comp1), cond2 = has(e, Field::Comp2);
  if ((!cond1 && (spec.comp1 != 0 || spec.inv1)) || (!cond2 && (spec.comp2 != 0 || spec.inv2))) [[unlikely]] return BuildStatus::BadOperand;
  if (cond1) {
    if (spec.comp1 >= chip.predicate_count) [[unlikely]] return BuildStatus::BadRegister;
    f.add(Field::Comp1, spec.comp1);
    f.add(Field::Inv1, spec.inv1);
  }
  if (cond2) {
    if (spec.comp2 >= chip.predicate_count) [[unlikely]] return BuildStatus::BadRegister;
    f.add(Field::Comp2, spec.comp2);
    f.add(Field::Inv2, spec.inv2);
  }
  if (e == Encoding::Brac) {
    f.add(Field::Index, spec.index);
  } else if (spec.index != 0) [[unlikely]] {
    return BuildStatus::BadOperand;
  }
  if (e == Encoding::Getlast) {
    f.add(Field::W, spec.cluster);
  } else if (spec.cluster != 0) [[unlikely]] {
    return BuildStatus::BadOperand;
  }
  if (spec.eq) {
    if (!chip.has(kFeatureA6xxBase)) [[unlikely]] return BuildStatus::MissingFeature;   // (eq) is used from A6xx only (6.3)
    f.add(Field::Eq, 1);
  }
  if (spec.eolm || spec.eogm || spec.eostsc) {
    if (!chip.has(kFeatureA7xx)) [[unlikely]] return BuildStatus::MissingFeature;
    if (!has(e, Field::Eolm)) [[unlikely]] return BuildStatus::BadOperand;
    if (spec.eolm) f.add(Field::Eolm, 1);
    if (spec.eogm) f.add(Field::Eogm, 1);
    if (spec.eostsc) f.add(Field::Eostsc, 1);
  }
  return finish(chip, e, f, word);
}

// --- category 1 ----------------------------------------------------------------------------------------------------------------------------

BuildStatus build_mov(const ChipInfo& chip, const Cat1Mov& spec, uint64_t* word) {
  if (spec.src_type > 7 || spec.dst_type > 7 || spec.round > 3) [[unlikely]] return BuildStatus::OutOfRange;
  Encoding e = Encoding::MovGpr;
  int64_t src_field = 0;
  if (!cat1_source_field(spec.src, spec.src_type, &e, &src_field)) [[unlikely]] {
    return spec.src.kind == SrcKind::FloatLookup || spec.src.absneg != 0 ? BuildStatus::BadOperand : BuildStatus::OutOfRange;
  }
  if (const BuildStatus s = check_encoding(chip, e, 1); s != BuildStatus::Ok) [[unlikely]] return s;
  if (const BuildStatus s = check_source(chip, spec.src); s != BuildStatus::Ok) [[unlikely]] return s;
  if (spec.src.last && e != Encoding::MovGpr) [[unlikely]] return BuildStatus::BadOperand;
  if (!spec.dst_relative) {
    if (!reg_ok(chip, spec.dst)) [[unlikely]] return BuildStatus::BadRegister;
    // a0.x and a1.x are written only by mova (s16) and mova1 (u16).
    if (spec.dst == kRegA0 && !(spec.src_type == kTypeS16 && spec.dst_type == kTypeS16)) [[unlikely]] return BuildStatus::BadOperand;
    if (spec.dst == kRegA1 && !(spec.src_type == kTypeU16 && spec.dst_type == kTypeU16)) [[unlikely]] return BuildStatus::BadOperand;
    // A8xx: integer narrowing from a GPR into a shared register saturates instead of truncating (has_salu_int_narrowing_quirk).
    if (chip.quirk(kQuirkSaluIntNarrowing) && reg_class(spec.dst) == RegClass::Shared && spec.src.kind == SrcKind::Gpr &&
        reg_class(static_cast<uint8_t>(spec.src.reg)) == RegClass::Gpr && (spec.src_type == kTypeU32 || spec.src_type == kTypeS32) &&
        (spec.dst_type == kTypeU16 || spec.dst_type == kTypeS16 || spec.dst_type == kTypeU8)) [[unlikely]] {
      return BuildStatus::Quirk;
    }
  }
  FieldSet f;
  if (const BuildStatus s = add_flags(e, spec.flags, 3, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src, src_field);
  if (spec.src.last) f.add(Field::Last, 1);
  f.add(Field::Dst, spec.dst);
  if (spec.dst_relative) f.add(Field::DstRel, 1);
  f.add(Field::SrcType, spec.src_type);
  f.add(Field::DstType, spec.dst_type);
  if (spec.round) f.add(Field::Round, spec.round);
  if (spec.saturate) f.add(Field::Dm, 1);
  if (spec.src_r) f.add(Field::SrcR, 1);
  return finish(chip, e, f, word);
}

BuildStatus build_mova(const ChipInfo& chip, const Source& src, const InstrFlags& flags, uint64_t* word) {
  Cat1Mov m;
  m.dst = kRegA0;
  m.src = src;
  m.src_type = m.dst_type = kTypeS16;
  m.flags = flags;
  return build_mov(chip, m, word);
}

BuildStatus build_mova1(const ChipInfo& chip, const Source& src, const InstrFlags& flags, uint64_t* word) {
  Cat1Mov m;
  m.dst = kRegA1;
  m.src = src;
  m.src_type = m.dst_type = kTypeU16;
  m.flags = flags;
  return build_mov(chip, m, word);
}

BuildStatus build_movs(const ChipInfo& chip, const Cat1Movs& spec, uint64_t* word) {
  const Encoding e = spec.from_a0 ? Encoding::MovsA0 : Encoding::MovsImmed;
  if (!chip.has(kFeatureA6xxGen4)) [[unlikely]] return BuildStatus::MissingFeature;
  if (spec.src_type > 7 || spec.dst_type > 7 || spec.invocation > 127) [[unlikely]] return BuildStatus::OutOfRange;
  // movs.u8... does not work on any generation; on A6xx a half source is always converted to full (QCTDD06363318).
  if (spec.src_type == kTypeU8 || spec.dst_type == kTypeU8 || spec.src_type == kTypeU8In32 || spec.dst_type == kTypeU8In32) [[unlikely]] {
    return BuildStatus::Quirk;
  }
  if (chip.quirk(kQuirkMovsHalfToFull) && type_is_half(spec.src_type) && type_is_half(spec.dst_type)) [[unlikely]] return BuildStatus::Quirk;
  if (!data_reg_ok(chip, spec.dst) || !data_reg_ok(chip, spec.src)) [[unlikely]] return BuildStatus::BadRegister;
  if (spec.from_a0 && spec.invocation != 0) [[unlikely]] return BuildStatus::BadOperand;
  FieldSet f;
  if (const BuildStatus s = add_flags(e, spec.flags, 3, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src, spec.src);
  if (!spec.from_a0) f.add(Field::Invocation, spec.invocation);
  f.add(Field::Dst, spec.dst);
  f.add(Field::SrcType, spec.src_type);
  f.add(Field::DstType, spec.dst_type);
  return finish(chip, e, f, word);
}

BuildStatus build_mova_r(const ChipInfo& chip, const Source& src, uint16_t r0, uint16_t r1, bool saturate, const InstrFlags& flags,
                         uint64_t* word) {
  if (!chip.has(kFeatureA8xx)) [[unlikely]] return BuildStatus::MissingFeature;
  Encoding e;
  int64_t src_field = 0;
  if (src.kind == SrcKind::Gpr) {
    if (src.reg > 0xff || !data_reg_ok(chip, static_cast<uint8_t>(src.reg)) || src.last) [[unlikely]] return BuildStatus::BadRegister;
    e = Encoding::MovaRGpr;
    src_field = src.reg;
  } else if (src.kind == SrcKind::Immediate) {
    if (!fits_unsigned(src.value, 14)) [[unlikely]] return BuildStatus::OutOfRange;
    e = Encoding::MovaRImmed;
    src_field = src.value;
  } else [[unlikely]] {
    return BuildStatus::BadOperand;
  }
  if (r0 > 0x1ff || r1 > 0x1ff) [[unlikely]] return BuildStatus::OutOfRange;
  FieldSet f;
  if (const BuildStatus s = add_flags(e, flags, 3, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src, src_field);
  f.add(Field::R0, r0);
  f.add(Field::R1, r1);
  f.add(Field::SrcType, kTypeS16);
  f.add(Field::DstType, kTypeS16);
  if (saturate) f.add(Field::Dm, 1);
  return finish(chip, e, f, word);
}

BuildStatus build_movmsk(const ChipInfo& chip, uint8_t dst, const InstrFlags& flags, uint64_t* word) {
  if (!data_reg_ok(chip, dst)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = add_flags(Encoding::Movmsk, flags, 3, f); s != BuildStatus::Ok) [[unlikely]] return s;
  // (repeat + 1) consecutive registers must stay inside the file.
  if (reg_class(static_cast<uint8_t>(dst + flags.repeat)) != reg_class(dst)) [[unlikely]] return BuildStatus::BadRegister;
  f.add(Field::Dst, dst);
  return finish(chip, Encoding::Movmsk, f, word);
}

BuildStatus build_cat1_multi(const ChipInfo& chip, const Cat1Multi& spec, uint64_t* word) {
  const Encoding e = spec.op;
  if (e != Encoding::Swz && e != Encoding::Gat && e != Encoding::Sct) [[unlikely]] return BuildStatus::WrongCategory;
  if (!exists_on(e, chip.gen())) [[unlikely]] return BuildStatus::WrongGeneration;
  if (spec.src_type > 7 || spec.dst_type > 7) [[unlikely]] return BuildStatus::OutOfRange;
  if (spec.flags.repeat != 0) [[unlikely]] return BuildStatus::BadOperand;
  static constexpr Field kSrcFields[4] = {Field::Src0, Field::Src1, Field::Src2, Field::Src3};
  static constexpr Field kDstFields[4] = {Field::Dst0, Field::Dst1, Field::Dst2, Field::Dst3};
  const uint32_t srcs = e == Encoding::Swz ? 2 : e == Encoding::Gat ? 4 : 1;
  const uint32_t dsts = e == Encoding::Swz ? 2 : e == Encoding::Gat ? 1 : 4;
  FieldSet f;
  if (const BuildStatus s = add_flags(e, spec.flags, 0, f); s != BuildStatus::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < srcs; ++i) {
    if (!data_reg_ok(chip, spec.src[i])) [[unlikely]] return BuildStatus::BadRegister;
    f.add(kSrcFields[i], spec.src[i]);
  }
  for (uint32_t i = 0; i < dsts; ++i) {
    if (!data_reg_ok(chip, spec.dst[i])) [[unlikely]] return BuildStatus::BadRegister;
    f.add(kDstFields[i], spec.dst[i]);
  }
  f.add(Field::SrcType, spec.src_type);
  f.add(Field::DstType, spec.dst_type);
  return finish(chip, e, f, word);
}

// --- category 2 ----------------------------------------------------------------------------------------------------------------------------

namespace {

// A multisrc operand of a cat2/cat4 instruction: the register, and the immediate kind against the opcode's arithmetic.
BuildStatus multisrc_field(const ChipInfo& chip, Encoding e, const Source& src, int64_t* field) {
  if (const BuildStatus s = check_source(chip, src); s != BuildStatus::Ok) [[unlikely]] return s;
  const bool fl = is_float_alu(e);
  if (src.kind == SrcKind::Immediate && fl) [[unlikely]] return BuildStatus::BadOperand;     // floats only through the table (11.1.1)
  if (src.kind == SrcKind::FloatLookup && !fl) [[unlikely]] return BuildStatus::BadOperand;
  uint16_t bits = 0;
  if (!encode_multisrc(src, &bits)) [[unlikely]] return BuildStatus::OutOfRange;
  *field = bits;
  return BuildStatus::Ok;
}

}  // namespace

BuildStatus build_cat2(const ChipInfo& chip, const Cat2& spec, uint64_t* word) {
  const Encoding e = spec.op;
  if (const BuildStatus s = check_encoding(chip, e, 2); s != BuildStatus::Ok) [[unlikely]] return s;
  if (e == Encoding::MgenB && chip.quirk(kQuirkBitfieldMaskBroken)) [[unlikely]] return BuildStatus::Quirk;
  // The dummy varying fetch of 6.2, (ss)bary.f (ei)r63.x, 0, r0.x, writes the "not used" register.
  const bool dummy_fetch = spec.dst == kRegNotUsed && (e == Encoding::BaryF || e == Encoding::FlatB);
  if (!reg_ok(chip, spec.dst) && !dummy_fetch) [[unlikely]] return BuildStatus::BadRegister;
  const RegClass dst_class = reg_class(spec.dst);
  if (dst_class == RegClass::A0 || dst_class == RegClass::A1) [[unlikely]] return BuildStatus::BadOperand;
  if (dst_class == RegClass::Predicate && !is_compare(e)) [[unlikely]] return BuildStatus::BadOperand;
  if (spec.cond != 0 && !is_compare(e)) [[unlikely]] return BuildStatus::BadOperand;
  if (spec.cond > kCondNe) [[unlikely]] return BuildStatus::OutOfRange;
  if (spec.saturate && !cat2_accepts_sat(e)) [[unlikely]] return BuildStatus::BadOperand;
  if (spec.ei && e != Encoding::BaryF && e != Encoding::FlatB) [[unlikely]] return BuildStatus::BadOperand;
  if (spec.nop != 0 && (spec.flags.repeat != 0 || spec.src1_r || spec.src2_r)) [[unlikely]] return BuildStatus::BadOperand;
  if (spec.nop > 3) [[unlikely]] return BuildStatus::OutOfRange;
  if (spec.nop != 0 && !chip.has(kFeatureA6xxBase)) [[unlikely]] return BuildStatus::MissingFeature;
  FieldSet f;
  if (const BuildStatus s = add_flags(e, spec.flags, 3, f); s != BuildStatus::Ok) [[unlikely]] return s;
  int64_t src = 0;
  if (const BuildStatus s = multisrc_field(chip, e, spec.src1, &src); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src1, src);
  const bool two = has(e, Field::Src2);
  if (two) {
    if (const BuildStatus s = multisrc_field(chip, e, spec.src2, &src); s != BuildStatus::Ok) [[unlikely]] return s;
    f.add(Field::Src2, src);
  } else if (spec.src2_r) [[unlikely]] {
    return BuildStatus::BadOperand;
  }
  f.add(Field::Dst, spec.dst);
  // 5.1: the destination is half when FULL == DST_CONV; DST_CONV says the destination has the other size than the sources.
  f.add(Field::Full, spec.half ? 0 : 1);
  if (spec.dst_convert) f.add(Field::DstConv, 1);
  if (spec.cond != 0) f.add(Field::Cond, spec.cond);
  if (spec.saturate) f.add(Field::Sat, 1);
  if (spec.ei) f.add(Field::Ei, 1);
  if (spec.src1_r) f.add(Field::Src1R, 1);
  if (spec.src2_r) f.add(Field::Src2R, 1);
  const BuildStatus s = finish(chip, e, f, word);
  if (s != BuildStatus::Ok || spec.nop == 0) return s;
  return set_nop_modifier(chip, e, spec.nop, word) ? BuildStatus::Ok : BuildStatus::NotEncodable;
}

// --- category 3 ----------------------------------------------------------------------------------------------------------------------------

BuildStatus build_cat3(const ChipInfo& chip, const Cat3& spec, uint64_t* word) {
  const Encoding e = spec.op;
  if (const BuildStatus s = check_encoding(chip, e, 3); s != BuildStatus::Ok) [[unlikely]] return s;
  if (e == Encoding::Dp2acc && !chip.has(kFeatureDp2acc)) [[unlikely]] return BuildStatus::MissingFeature;
  if (e == Encoding::Dp4acc && !chip.has(kFeatureA6xxGen4)) [[unlikely]] return BuildStatus::MissingFeature;
  if (e == Encoding::Dp4acc && spec.mod1 && spec.mod2 && !chip.has(kFeatureDp4accSigned)) [[unlikely]] return BuildStatus::MissingFeature;
  if (e == Encoding::Mad32Bf16 && !chip.has(kFeatureA7xxGen2)) [[unlikely]] return BuildStatus::MissingFeature;
  if ((e == Encoding::Wmm || e == Encoding::WmmAccu) && !chip.has(kFeatureA6xxBase)) [[unlikely]] return BuildStatus::MissingFeature;
  if (!data_reg_ok(chip, spec.dst) || !data_reg_ok(chip, spec.src2)) [[unlikely]] return BuildStatus::BadRegister;
  const bool mods = spec.mod1 || spec.mod2 || spec.mod3;
  if (mods && !cat3_mods_are_negate(e) && !cat3_mods_are_hilo_or_signed(e)) [[unlikely]] return BuildStatus::BadOperand;
  if (e == Encoding::Dp2acc || e == Encoding::Dp4acc) {
    if (spec.mod3) [[unlikely]] return BuildStatus::BadOperand;   // bit 31 is a plain negate slot without a documented meaning there
  }
  if (spec.saturate && !cat3_accepts_sat(e)) [[unlikely]] return BuildStatus::BadOperand;
  // (sat) on dp4acc works for the signed forms only (Mesa adds a separate (sat)add.u for the unsigned one).
  if (spec.saturate && e == Encoding::Dp4acc && !spec.mod1 && !spec.mod2) [[unlikely]] return BuildStatus::Quirk;
  if (spec.nop != 0 && (spec.flags.repeat != 0 || spec.src1_r || spec.src2_r || spec.src3_r)) [[unlikely]] return BuildStatus::BadOperand;
  if (spec.nop > 3) [[unlikely]] return BuildStatus::OutOfRange;
  if (spec.nop != 0 && !chip.has(kFeatureA6xxBase)) [[unlikely]] return BuildStatus::MissingFeature;
  // A3xx-A5xx: a cat3 instruction whose source 3 is relative with offset 0 does not work (cat3_rel_offset_0_quirk).
  if (chip.quirk(kQuirkCat3RelOffset0) && (spec.src3.kind == SrcKind::RelativeGpr || spec.src3.kind == SrcKind::RelativeConst) &&
      spec.src3.value == 0) [[unlikely]] {
    return BuildStatus::Quirk;
  }
  if (const BuildStatus s = check_source(chip, spec.src1); s != BuildStatus::Ok) [[unlikely]] return s;
  if (const BuildStatus s = check_source(chip, spec.src3); s != BuildStatus::Ok) [[unlikely]] return s;
  const bool fl = cat3_float(e);
  if ((spec.src1.kind == SrcKind::Immediate || spec.src3.kind == SrcKind::Immediate) && fl) [[unlikely]] return BuildStatus::BadOperand;
  if ((spec.src1.kind == SrcKind::FloatLookup || spec.src3.kind == SrcKind::FloatLookup) && !fl) [[unlikely]] return BuildStatus::BadOperand;
  uint16_t s1 = 0, s3 = 0;
  if (!encode_cat3_src(chip.gen(), spec.src1, &s1) || !encode_cat3_src(chip.gen(), spec.src3, &s3)) [[unlikely]] {
    // The A8xx-only forms on an older generation, a value that does not fit, a modifier in the Source.
    const bool a8xx_form = spec.src1.kind == SrcKind::FloatLookup || spec.src1.kind == SrcKind::Immediate ||
                           spec.src3.kind == SrcKind::FloatLookup || spec.src3.kind == SrcKind::Immediate;
    if (spec.src1.absneg != 0 || spec.src3.absneg != 0) return BuildStatus::BadOperand;
    return a8xx_form && chip.generation < Generation::A8xx ? BuildStatus::MissingFeature : BuildStatus::OutOfRange;
  }
  FieldSet f;
  if (const BuildStatus s = add_flags(e, spec.flags, 3, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src1, s1);
  f.add(Field::Src2, spec.src2);
  f.add(Field::Src3, s3);
  f.add(Field::Dst, spec.dst);
  if (spec.mod1) f.add(Field::Src1Mod, 1);
  if (spec.mod2) f.add(Field::Src2Mod, 1);
  if (spec.mod3) f.add(Field::Src3Mod, 1);
  if (e == Encoding::Wmm || e == Encoding::WmmAccu) {
    f.add(Field::Full, spec.half ? 0 : 1);
    f.add(Field::DstFull, spec.half == spec.dst_convert ? 1 : 0);
  } else {
    if (cat3_alternate_bitwise(e)) {
      f.add(Field::Full, spec.half ? 0 : 1);
    } else if (spec.half) [[unlikely]] {
      return BuildStatus::BadOperand;   // the size is the opcode's (.f16/.u16/.s16/.b16)
    }
    if (spec.dst_convert) {
      if (!has(e, Field::DstConv)) [[unlikely]] return BuildStatus::BadOperand;
      f.add(Field::DstConv, 1);
    }
  }
  if (spec.saturate) f.add(Field::Sat, 1);
  if (spec.src1_r) f.add(Field::Src1R, 1);
  if (spec.src2_r) f.add(Field::Src2R, 1);
  if (spec.src3_r) f.add(Field::Src3R, 1);
  const BuildStatus s = finish(chip, e, f, word);
  if (s != BuildStatus::Ok || spec.nop == 0) return s;
  return set_nop_modifier(chip, e, spec.nop, word) ? BuildStatus::Ok : BuildStatus::NotEncodable;
}

// --- category 4 ----------------------------------------------------------------------------------------------------------------------------

BuildStatus build_cat4(const ChipInfo& chip, const Cat4& spec, uint64_t* word) {
  const Encoding e = spec.op;
  if (const BuildStatus s = check_encoding(chip, e, 4); s != BuildStatus::Ok) [[unlikely]] return s;
  if (spec.saturate && chip.quirk(kQuirkNoSatOnCat4)) [[unlikely]] return BuildStatus::Quirk;
  if (!data_reg_ok(chip, spec.dst)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = add_flags(e, spec.flags, 3, f); s != BuildStatus::Ok) [[unlikely]] return s;
  int64_t src = 0;
  if (const BuildStatus s = multisrc_field(chip, e, spec.src, &src); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src, src);
  f.add(Field::Dst, spec.dst);
  f.add(Field::Full, spec.half ? 0 : 1);
  if (spec.dst_convert) f.add(Field::DstConv, 1);
  if (spec.saturate) f.add(Field::Sat, 1);
  if (spec.src_r) f.add(Field::SrcR, 1);
  return finish(chip, e, f, word);
}

// --- category 5 ----------------------------------------------------------------------------------------------------------------------------

BuildStatus build_cat5(const ChipInfo& chip, const Cat5& spec, uint64_t* word) {
  const Encoding e = spec.op;
  if (const BuildStatus s = check_encoding(chip, e, 5); s != BuildStatus::Ok) [[unlikely]] return s;
  if (e == Encoding::Tcinv || e == Encoding::ImgBindless || e == Encoding::ImgBindlessHof || e == Encoding::ImgBindlessPcmn) [[unlikely]] {
    return BuildStatus::WrongCategory;
  }
  if (spec.flags.ss || spec.flags.ul || spec.flags.repeat != 0) [[unlikely]] return BuildStatus::BadOperand;   // no such bits in cat5
  if (spec.wrmask > 0xF || spec.type > 7) [[unlikely]] return BuildStatus::OutOfRange;
  if (spec.rck) {
    // The residency check: A6xx+, TYPE 7, one u32 code in x (11.2.6).
    if (!chip.has(kFeatureA6xxBase)) [[unlikely]] return BuildStatus::MissingFeature;
    if (spec.wrmask != 1) [[unlikely]] return BuildStatus::BadOperand;
  } else if (spec.type == kCat5TypeRck) [[unlikely]] {
    return BuildStatus::BadOperand;
  }
  if (spec.wrmask == 0 && e != Encoding::Rgetinfo) [[unlikely]] return BuildStatus::BadOperand;
  if (!data_reg_ok(chip, spec.dst)) [[unlikely]] return BuildStatus::BadRegister;
  if ((spec.has_src1 && !data_reg_ok(chip, spec.src1)) || (spec.has_src2 && !data_reg_ok(chip, spec.src2))) [[unlikely]] {
    return BuildStatus::BadRegister;
  }
  if (e == Encoding::Isam && spec.sv && !chip.has(kFeatureA6xxGen4)) [[unlikely]] return BuildStatus::MissingFeature;   // isam.v
  if (spec.select.s2en && desc_mode_is_bindless(spec.select.mode) && !chip.has(kFeatureA6xxBase)) [[unlikely]] {
    return BuildStatus::MissingFeature;
  }
  if (spec.select.s2en && desc_mode_is_register(spec.select.mode) && !data_reg_ok(chip, spec.select.src3_reg)) [[unlikely]] {
    return BuildStatus::BadRegister;
  }
  FieldSet f;
  if (const BuildStatus s = add_flags(e, spec.flags, 0, f); s != BuildStatus::Ok) [[unlikely]] return s;
  FieldValue sel[5];
  uint32_t sel_count = 0;
  if (!cat5_texture_fields(chip.gen(), spec.select, sel, &sel_count)) [[unlikely]] return BuildStatus::BadOperand;
  for (uint32_t i = 0; i < sel_count; ++i) {
    if (!find_field(e, sel[i].field, spec.select.s2en)) [[unlikely]] return BuildStatus::BadOperand;
    f.add(sel[i].field, sel[i].value);
  }
  if (has(e, Field::Dst)) f.add(Field::Dst, spec.dst);
  if (has(e, Field::Wrmask)) f.add(Field::Wrmask, spec.wrmask);
  if (has(e, Field::Type)) f.add(Field::Type, spec.rck ? kCat5TypeRck : spec.type);
  if (has(e, Field::Full)) f.add(Field::Full, spec.full);
  if (spec.has_src1) {
    if (!has(e, Field::Src1)) [[unlikely]] return BuildStatus::BadOperand;
    f.add(Field::Src1, spec.src1);
  }
  if (spec.has_src2) {
    if (!has(e, Field::Src2)) [[unlikely]] return BuildStatus::BadOperand;
    f.add(Field::Src2, spec.src2);
  }
  struct Flag {
    bool on;
    Field field;
    bool inverted;
  };
  const Flag flags[] = {
      {spec.is_3d, Field::Dim3D, false}, {spec.array, Field::A, false}, {spec.offset, Field::O, false},
      {spec.projected, Field::P, false}, {spec.sv, Field::Sv, false},   {spec.clp, Field::Clp, false},
  };
  for (const Flag& fl : flags) {
    if (!fl.on) continue;
    if (!has(e, fl.field)) [[unlikely]] return BuildStatus::BadOperand;
    f.add(fl.field, 1);
  }
  // isam's 1D bit is stored inverted (bool_inv): 1 means "not 1D".
  if (has(e, Field::Dim1D)) {
    f.add(Field::Dim1D, spec.one_d ? 0 : 1);
  } else if (spec.one_d) [[unlikely]] {
    return BuildStatus::BadOperand;
  }
  return finish(chip, e, f, word);
}

BuildStatus build_tcinv(const ChipInfo& chip, const InstrFlags& flags, uint64_t* word) {
  if (flags.ss || flags.ul || flags.repeat) [[unlikely]] return BuildStatus::BadOperand;
  FieldSet f;
  if (const BuildStatus s = add_flags(Encoding::Tcinv, flags, 0, f); s != BuildStatus::Ok) [[unlikely]] return s;
  return finish(chip, Encoding::Tcinv, f, word);
}

// --- category 6 ----------------------------------------------------------------------------------------------------------------------------

namespace {

BuildStatus cat6_flags(Encoding e, const InstrFlags& flags, FieldSet& f) {
  if (flags.ss || flags.ul || flags.repeat) [[unlikely]] return BuildStatus::BadOperand;   // cat6 has none of these (6.1)
  return add_flags(e, flags, 0, f);
}

// A run of `count` registers from `first` must stay inside the register file of `first`.
bool run_ok(const ChipInfo& chip, uint8_t first, uint32_t count) {
  if (!data_reg_ok(chip, first) || count == 0) return false;
  const uint32_t last = first + count - 1;
  return last <= 0xff && reg_class(static_cast<uint8_t>(last)) == reg_class(first);
}

}  // namespace

BuildStatus build_ldg(const ChipInfo& chip, uint8_t dst, uint8_t address, int32_t offset, uint8_t type, uint8_t components,
                      const InstrFlags& flags, uint64_t* word) {
  if (components < 1 || components > 4 || type > 7) [[unlikely]] return BuildStatus::OutOfRange;
  if (!run_ok(chip, dst, components) || !run_ok(chip, address, 2)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = cat6_flags(Encoding::Ldg, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Off, offset);
  f.add(Field::Src1, address);
  f.add(Field::Size, components);
  f.add(Field::Dst, dst);
  f.add(Field::Type, type);
  return finish(chip, Encoding::Ldg, f, word);
}

BuildStatus build_stg(const ChipInfo& chip, uint8_t address, int32_t offset, uint8_t src, uint8_t type, uint8_t components,
                      const InstrFlags& flags, uint64_t* word) {
  if (components < 1 || components > 4 || type > 7) [[unlikely]] return BuildStatus::OutOfRange;
  if (!fits_signed(offset, 13)) [[unlikely]] return BuildStatus::OutOfRange;   // OFF_HI (signed 5) << 8 | OFF_LO (8)
  if (!run_ok(chip, src, components) || !run_ok(chip, address, 2)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = cat6_flags(Encoding::Stg, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src3, src);
  f.add(Field::OffHi, offset >> 8);
  f.add(Field::OffLo, offset & 0xff);
  f.add(Field::Size, components);
  f.add(Field::Src1, address);
  f.add(Field::Type, type);
  return finish(chip, Encoding::Stg, f, word);
}

BuildStatus build_local_load(const ChipInfo& chip, Encoding op, uint8_t dst, uint8_t address, int32_t offset, uint8_t type,
                             uint8_t components, const InstrFlags& flags, uint64_t* word) {
  if (op != Encoding::Ldl && op != Encoding::Ldp && op != Encoding::Ldlw) [[unlikely]] return BuildStatus::WrongCategory;
  if (components < 1 || components > 4 || type > 7) [[unlikely]] return BuildStatus::OutOfRange;
  if (!run_ok(chip, dst, components) || !data_reg_ok(chip, address)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = cat6_flags(op, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Off, offset);
  f.add(Field::Src, address);
  f.add(Field::Size, components);
  f.add(Field::Dst, dst);
  f.add(Field::Type, type);
  return finish(chip, op, f, word);
}

BuildStatus build_local_store(const ChipInfo& chip, Encoding op, uint8_t address, int32_t offset, uint8_t src, uint8_t type,
                              uint8_t components, const InstrFlags& flags, uint64_t* word) {
  if (op != Encoding::Stl && op != Encoding::Stp && op != Encoding::Stlw) [[unlikely]] return BuildStatus::WrongCategory;
  if (components < 1 || components > 4 || type > 7) [[unlikely]] return BuildStatus::OutOfRange;
  if (!fits_signed(offset, 13)) [[unlikely]] return BuildStatus::OutOfRange;
  if (!run_ok(chip, src, components) || !data_reg_ok(chip, address)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = cat6_flags(op, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src, src);
  f.add(Field::OffHi, offset >> 8);
  f.add(Field::OffLo, offset & 0xff);
  f.add(Field::Size, components);
  f.add(Field::Dst, address);
  f.add(Field::Type, type);
  return finish(chip, op, f, word);
}

BuildStatus build_ldlv(const ChipInfo& chip, uint8_t dst, uint16_t offset, uint8_t type, uint8_t components, const InstrFlags& flags,
                       uint64_t* word) {
  if (components < 1 || components > 4 || type > 7) [[unlikely]] return BuildStatus::OutOfRange;
  if (!run_ok(chip, dst, components)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = cat6_flags(Encoding::Ldlv, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Off, offset);
  f.add(Field::Size, components);
  f.add(Field::Dst, dst);
  f.add(Field::Type, type);
  return finish(chip, Encoding::Ldlv, f, word);
}

BuildStatus build_ldc(const ChipInfo& chip, const Cat6Ldc& spec, uint64_t* word) {
  const Encoding e = spec.to_constants ? Encoding::LdcK : Encoding::LdcA6p;
  if (!chip.has(kFeatureA6xxBase)) [[unlikely]] return BuildStatus::WrongGeneration;
  if (spec.mode > 2 || spec.base > 7 || spec.component > 3 || spec.components < 1 || spec.components > 4) [[unlikely]] {
    return BuildStatus::OutOfRange;
  }
  if (spec.offset_shared && !chip.has(kFeatureA8xx)) [[unlikely]] return BuildStatus::MissingFeature;   // the SP bit (A8xx)
  if (!spec.bindless && spec.base != 0) [[unlikely]] return BuildStatus::BadOperand;
  if (spec.mode != 0 && !data_reg_ok(chip, spec.ubo)) [[unlikely]] return BuildStatus::BadRegister;
  if (!spec.offset_immediate) {
    if (!data_reg_ok(chip, spec.offset)) [[unlikely]] return BuildStatus::BadRegister;
    if (spec.offset_shared != (reg_class(spec.offset) == RegClass::Shared)) [[unlikely]] return BuildStatus::BadOperand;
  } else if (spec.offset_shared) [[unlikely]] {
    return BuildStatus::BadOperand;
  }
  FieldSet f;
  if (const BuildStatus s = cat6_flags(e, spec.flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Base, spec.base);
  f.add(Field::Mode, spec.mode);
  if (spec.bindless) f.add(Field::Bindless, 1);
  f.add(Field::TypeSizeMinusOne, spec.to_constants ? 3 : spec.components - 1);
  if (spec.offset_shared) f.add(Field::Sp, 1);
  if (spec.offset_immediate) f.add(Field::Src1Im, 1);
  f.add(Field::Src1, spec.offset);
  f.add(Field::Ubo, spec.ubo);
  if (spec.to_constants) {
    if (spec.load_size < 1) [[unlikely]] return BuildStatus::OutOfRange;
    f.add(Field::LoadSizeMinusOne, spec.load_size - 1);
  } else {
    if (!run_ok(chip, spec.dst, spec.components)) [[unlikely]] return BuildStatus::BadRegister;
    f.add(Field::Offset, spec.component);
    if (spec.uniform) f.add(Field::U, 1);
    f.add(Field::Dst, spec.dst);
  }
  return finish(chip, e, f, word);
}

BuildStatus build_ldg_k(const ChipInfo& chip, const ConstDst& dst, uint8_t address, int32_t offset, uint8_t load_size,
                        const InstrFlags& flags, uint64_t* word) {
  if (!chip.has(kFeatureA6xxBase)) [[unlikely]] return BuildStatus::WrongGeneration;
  if (load_size < 1) [[unlikely]] return BuildStatus::OutOfRange;
  if (!run_ok(chip, address, 2)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = cat6_flags(Encoding::LdgK, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Off, offset);
  f.add(Field::Src1, address);
  f.add(Field::LoadSizeIm, 1);
  f.add(Field::LoadSize, load_size - 1);
  f.add(Field::Dst, const_dst_field(dst));
  f.add(Field::Type, kTypeU32);
  return finish(chip, Encoding::LdgK, f, word);
}

BuildStatus build_stc(const ChipInfo& chip, const ConstDst& dst, uint8_t src, uint8_t type, uint8_t components, const InstrFlags& flags,
                      uint64_t* word) {
  if (!chip.has(kFeatureA6xxBase)) [[unlikely]] return BuildStatus::WrongGeneration;
  if (components < 1 || components > 4 || type > 7) [[unlikely]] return BuildStatus::OutOfRange;
  if (!run_ok(chip, src, components)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = cat6_flags(Encoding::Stc, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src, src);
  f.add(Field::Size, components);
  f.add(Field::Dst, const_dst_field(dst));
  f.add(Field::Type, type);
  return finish(chip, Encoding::Stc, f, word);
}

BuildStatus build_stsc(const ChipInfo& chip, uint16_t dst, uint8_t src, uint8_t type, uint8_t size, const InstrFlags& flags, uint64_t* word) {
  if (!chip.has(kFeatureA7xx)) [[unlikely]] return BuildStatus::WrongGeneration;
  if (dst > 0x1fff || type > 7 || size < 1) [[unlikely]] return BuildStatus::OutOfRange;
  if (!data_reg_ok(chip, src)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = cat6_flags(Encoding::Stsc, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src, src);
  f.add(Field::DstHi, dst >> 8);
  f.add(Field::DstLo, dst & 0xff);
  f.add(Field::Size, size);
  f.add(Field::Type, type);
  return finish(chip, Encoding::Stsc, f, word);
}

BuildStatus build_shfl(const ChipInfo& chip, uint8_t dst, uint8_t src1, uint8_t src2, bool src2_immediate, uint8_t mode, uint8_t type,
                       const InstrFlags& flags, uint64_t* word) {
  if (!chip.has(kFeatureA6xxBase)) [[unlikely]] return BuildStatus::WrongGeneration;
  if (!(mode == 1 || mode == 2 || mode == 3 || mode == 6 || mode == 7) || type > 7) [[unlikely]] return BuildStatus::OutOfRange;
  if (!data_reg_ok(chip, dst) || !data_reg_ok(chip, src1) || (!src2_immediate && !data_reg_ok(chip, src2))) [[unlikely]] {
    return BuildStatus::BadRegister;
  }
  FieldSet f;
  if (const BuildStatus s = cat6_flags(Encoding::Shfl, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src1, src1);
  if (src2_immediate) f.add(Field::Src2Im, 1);
  f.add(Field::Src2, src2);
  f.add(Field::Dst, dst);
  f.add(Field::Mode, mode);
  f.add(Field::Type, type);
  return finish(chip, Encoding::Shfl, f, word);
}

BuildStatus build_get_id(const ChipInfo& chip, Encoding op, uint8_t dst, const InstrFlags& flags, uint64_t* word) {
  if (op != Encoding::Getspid && op != Encoding::Getwid && op != Encoding::Getfiberid) [[unlikely]] return BuildStatus::WrongCategory;
  if (!exists_on(op, chip.gen())) [[unlikely]] return BuildStatus::WrongGeneration;
  if (op == Encoding::Getfiberid && !chip.has(kFeatureA6xxGen4)) [[unlikely]] return BuildStatus::MissingFeature;
  if (!data_reg_ok(chip, dst)) [[unlikely]] return BuildStatus::BadRegister;
  FieldSet f;
  if (const BuildStatus s = cat6_flags(op, flags, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Dst, dst);
  f.add(Field::Type, kTypeU32);
  return finish(chip, op, f, word);
}

// --- category 7 ----------------------------------------------------------------------------------------------------------------------------

BuildStatus build_cat7(const ChipInfo& chip, const Cat7& spec, uint64_t* word) {
  const Encoding e = spec.op;
  if (e == Encoding::Alias) [[unlikely]] return BuildStatus::WrongCategory;   // build_alias
  if (const BuildStatus s = check_encoding(chip, e, 7); s != BuildStatus::Ok) [[unlikely]] return s;
  if (spec.flags.ul || spec.flags.repeat) [[unlikely]] return BuildStatus::BadOperand;
  const bool barrier = e == Encoding::Bar || e == Encoding::Fence;
  if (!barrier && (spec.w || spec.r || spec.l || spec.g)) [[unlikely]] return BuildStatus::BadOperand;
  if (e != Encoding::Sleep && spec.long_sleep) [[unlikely]] return BuildStatus::BadOperand;
  const bool cache = e == Encoding::Dccln || e == Encoding::Dcinv || e == Encoding::Dcflu;
  if (!cache && spec.all) [[unlikely]] return BuildStatus::BadOperand;
  FieldSet f;
  if (const BuildStatus s = add_flags(e, spec.flags, 0, f); s != BuildStatus::Ok) [[unlikely]] return s;
  if (spec.w) f.add(Field::W, 1);
  if (spec.r) f.add(Field::R, 1);
  if (spec.l) f.add(Field::L, 1);
  if (spec.g) f.add(Field::G, 1);
  if (spec.long_sleep) f.add(Field::Duration, 1);
  if (spec.all) f.add(Field::Type, 1);
  return finish(chip, e, f, word);
}

BuildStatus build_alias(const ChipInfo& chip, const Alias& spec, uint64_t* word) {
  if (!chip.has(kFeatureA7xx)) [[unlikely]] return BuildStatus::WrongGeneration;
  if (spec.scope > 3 || spec.table_size < 1 || spec.table_size > 16) [[unlikely]] return BuildStatus::OutOfRange;
  if (spec.scope == 1 && !chip.has(kFeatureA7xxGen3)) [[unlikely]] return BuildStatus::MissingFeature;   // alias.rt
  if (spec.flags.ul || spec.flags.repeat) [[unlikely]] return BuildStatus::BadOperand;
  uint32_t reg_type = 0;
  int64_t src = 0;
  switch (spec.src.kind) {
    case SrcKind::Gpr:
      if (spec.src.reg > 0xff || !data_reg_ok(chip, static_cast<uint8_t>(spec.src.reg))) [[unlikely]] return BuildStatus::BadRegister;
      reg_type = 0;
      src = spec.src.reg;
      break;
    case SrcKind::Const:
      if (spec.src.reg >= kConstRegidLimit) [[unlikely]] return BuildStatus::OutOfRange;
      reg_type = 1;
      src = spec.src.reg;
      break;
    case SrcKind::Immediate:
      reg_type = 2;
      src = spec.size32 ? static_cast<int64_t>(static_cast<uint32_t>(spec.src.value)) : static_cast<int64_t>(spec.src.value & 0xffff);
      if (!spec.size32 && (spec.src.value < -32768 || spec.src.value > 65535)) [[unlikely]] return BuildStatus::OutOfRange;
      break;
    default:
      return BuildStatus::BadOperand;
  }
  if (spec.src.absneg != 0 || spec.src.last) [[unlikely]] return BuildStatus::BadOperand;
  if (spec.scope == 1) {
    if (spec.dst > 0x1f) [[unlikely]] return BuildStatus::OutOfRange;   // RT[4:2] and the component
  } else if (!data_reg_ok(chip, spec.dst)) [[unlikely]] {
    return BuildStatus::BadRegister;
  }
  FieldSet f;
  if (const BuildStatus s = add_flags(Encoding::Alias, spec.flags, 0, f); s != BuildStatus::Ok) [[unlikely]] return s;
  f.add(Field::Src, src);
  f.add(Field::Dst, spec.dst);
  f.add(Field::TableSizeMinusOne, spec.table_size - 1);
  f.add(Field::ScopeLo, spec.scope & 1);
  f.add(Field::ScopeHi, spec.scope >> 1);
  f.add(Field::Type, spec.bits ? 1 : 0);
  f.add(Field::TypeSize, spec.size32 ? 1 : 0);
  f.add(Field::SrcRegType, reg_type);
  return finish(chip, Encoding::Alias, f, word);
}

// --- raw ------------------------------------------------------------------------------------------------------------------------------------

BuildStatus build_raw(const ChipInfo& chip, Encoding e, ArrayView<const FieldValue> values, uint64_t* word) {
  if (static_cast<uint16_t>(e) >= kEncodingCount) [[unlikely]] return BuildStatus::WrongCategory;
  if (!exists_on(e, chip.gen())) [[unlikely]] return BuildStatus::WrongGeneration;
  // Register fields: reg-gpr and dst-gpr-cat2 always; the cat6 SRC1/SRC2 register sources unless their immediate flag is given. UAV
  // holds a descriptor index or a register depending on the descriptor mode and is not checked here.
  bool src1_im = false, src2_im = false, bindless = false;
  for (const FieldValue& v : values) {
    src1_im |= v.field == Field::Src1Im && v.value != 0;
    src2_im |= v.field == Field::Src2Im && v.value != 0;
    bindless |= v.field == Field::S2enBindless && v.value != 0;
  }
  for (const FieldValue& v : values) {
    const FieldInfo* info = find_field(e, v.field, bindless);
    if (!info) [[unlikely]] return BuildStatus::BadOperand;
    bool is_reg = info->type == FieldType::RegGpr || info->type == FieldType::DstGprCat2;
    if (info->type == FieldType::Cat6Src || info->type == FieldType::Cat6SrcSp) {
      is_reg = (v.field == Field::Src1 && !src1_im) || (v.field == Field::Src2 && !src2_im);
    }
    if (is_reg && (v.value < 0 || v.value > 0xff || !reg_ok(chip, static_cast<uint8_t>(v.value)))) [[unlikely]] return BuildStatus::BadRegister;
  }
  FieldSet f;
  for (const FieldValue& v : values) f.add(v.field, v.value);
  return finish(chip, e, f, word);
}

}  // namespace hardware::adreno_ir3
