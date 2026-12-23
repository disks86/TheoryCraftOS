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

// Native encoding and decoding for Gen12, Gen12.5, Xe2, Xe3 and Xe3P (docs/Hardware/Intel/ExecutionUnitIsa.md 11.1, 11.2.2, 11.3, 11.6;
// field positions from the Encoding companion through the generated XeFields tables). Checklist items C7, C8, C9, C10 (Gen12 and later),
// C11, C12, C13.
//
// Facts the document leaves open and this file settles from the reference encoder (status file, open gaps): on Xe2 and later only the
// destination and source 0 of one- and two-source instructions have an "extra" bit for the low bit of the byte subregister; source 1
// and every three-source operand keep only byte offset >> 1, so an odd byte offset there cannot be encoded.

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstructionInternal.hpp"

namespace hardware::intel_eu::detail {

namespace {

using fields::XeFields;

const XeFields& layout(Generation g) {
  switch (g) {
    case Generation::Gen12:
    case Generation::Gen12_5:
      return fields::kGen12Fields;
    case Generation::Xe3P:
      return fields::kXe3pFields;
    default:
      return fields::kXe2Fields;
  }
}

bool xe2_or_later(Generation g) { return g >= Generation::Xe2; }

// The 14-bit operand of a direct register (11.2.2). `extra` is the field for the low subregister bit on Xe2 and later (absent: the
// byte offset must be even).
EncodeStatus put_direct(const DeviceTraits& device, Writer& w, const Field& operand, const Field& extra, const Operand& o) {
  const Generation g = device.generation;
  if (o.file != RegFile::Grf && o.file != RegFile::Arf) [[unlikely]]
    return EncodeStatus::BadOperand;
  if (o.nr > 255 || (o.file == RegFile::Grf && o.nr >= register_limit(g, device.registers_per_thread))) [[unlikely]]
    return EncodeStatus::BadOperand;
  uint32_t sub = o.subnr;
  if (xe2_or_later(g)) {
    if (sub > 63) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (extra.present()) {
      if (!w.put(extra, sub & 1u)) [[unlikely]]
        return EncodeStatus::BadOperand;
    } else if (sub & 1u) [[unlikely]] {
      return EncodeStatus::BadOperand;
    }
    sub >>= 1;
  } else if (sub > 31) [[unlikely]] {
    return EncodeStatus::BadOperand;
  }
  const uint64_t value = uint64_t(o.file == RegFile::Grf ? 1u : 0u) | (uint64_t(sub) << 1) | (uint64_t(o.nr) << 6);
  if (!w.put(operand, value)) [[unlikely]]
    return EncodeStatus::BadOperand;
  return EncodeStatus::Ok;
}

EncodeStatus put_indirect(Generation g, Writer& w, const Field& operand, const Field& extra, const Operand& o) {
  if (o.subnr > 15) [[unlikely]]
    return EncodeStatus::BadOperand;
  uint32_t raw;
  if (xe2_or_later(g)) {
    if (o.addr_imm < -1024 || o.addr_imm > 1023) [[unlikely]]
      return EncodeStatus::BadOperand;
    const uint32_t imm11 = static_cast<uint32_t>(o.addr_imm) & 0x7FFu;
    if (extra.present()) {
      if (!w.put(extra, imm11 & 1u)) [[unlikely]]
        return EncodeStatus::BadOperand;
    } else if (imm11 & 1u) [[unlikely]] {
      return EncodeStatus::BadOperand;
    }
    raw = imm11 >> 1;
  } else {
    if (o.addr_imm < -512 || o.addr_imm > 511) [[unlikely]]
      return EncodeStatus::BadOperand;
    raw = static_cast<uint32_t>(o.addr_imm) & 0x3FFu;
  }
  if (!w.put(operand, (uint64_t(o.subnr) << 10) | raw)) [[unlikely]]
    return EncodeStatus::BadOperand;
  return EncodeStatus::Ok;
}

void get_direct(Generation g, const Word128& word, const Field& operand, const Field& extra, Operand& o) {
  const uint64_t v = get_field(word, operand);
  o.file = (v & 1u) ? RegFile::Grf : RegFile::Arf;
  o.nr = static_cast<uint16_t>((v >> 6) & 0xFFu);
  uint32_t sub = static_cast<uint32_t>((v >> 1) & 0x1Fu);
  if (xe2_or_later(g)) sub = (sub << 1) | static_cast<uint32_t>(get_field(word, extra));
  o.subnr = static_cast<uint8_t>(sub);
}

void get_indirect(Generation g, const Word128& word, const Field& operand, const Field& extra, Operand& o) {
  const uint64_t v = get_field(word, operand);
  o.indirect = true;
  o.file = RegFile::Grf;
  o.subnr = static_cast<uint8_t>((v >> 10) & 0xFu);
  if (xe2_or_later(g)) {
    const uint64_t imm11 = ((v & 0x3FFu) << 1) | get_field(word, extra);
    o.addr_imm = static_cast<int16_t>(sign_extend(imm11, 11));
  } else {
    o.addr_imm = static_cast<int16_t>(sign_extend(v & 0x3FFu, 10));
  }
}

// The full 4-bit type code of a register or immediate operand.
EncodeStatus type_code(const DeviceTraits& device, const Operand& o, uint8_t& code) {
  const bool imm = o.file == RegFile::Immediate;
  if (imm ? !immediate_type_supported(device, o.type) : !register_type_supported(device, o.type)) [[unlikely]]
    return EncodeStatus::BadType;
  code = (imm ? immediate_type_code(device.generation, o.type) : register_type_code(device.generation, o.type)).value();
  return EncodeStatus::Ok;
}

// The immediate bits as stored: 16-bit types replicated, 64-bit types whole, the rest in the low doubleword.
EncodeStatus immediate_bits(const Operand& o, uint64_t& bits) {
  const uint32_t size = type_size(o.type);
  if (size == 8) {
    bits = o.imm;
    return EncodeStatus::Ok;
  }
  if (size == 2 && !type_is_vector_immediate(o.type)) {
    if (o.imm > 0xFFFFu) [[unlikely]]
      return EncodeStatus::BadImmediate;
    bits = replicate16(static_cast<uint16_t>(o.imm));
    return EncodeStatus::Ok;
  }
  if (o.imm > 0xFFFFFFFFu) [[unlikely]]
    return EncodeStatus::BadImmediate;
  bits = o.imm;
  return EncodeStatus::Ok;
}

EncodeStatus put_region(Generation g, Writer& w, const Field& vs, const Field& wd, const Field& hs, const Region& r) {
  const Optional<uint8_t> v = vstride_code(g, r.vstride);
  const Optional<uint8_t> wi = width_code(r.width);
  const Optional<uint8_t> h = hstride_code(r.hstride);
  if (!v.has_value() || !wi.has_value() || !h.has_value()) [[unlikely]]
    return EncodeStatus::BadRegion;
  if (!w.put(vs, v.value()) || !w.put(wd, wi.value()) || !w.put(hs, h.value())) [[unlikely]]
    return EncodeStatus::BadRegion;
  return EncodeStatus::Ok;
}

DecodeStatus get_region(Generation g, const Word128& word, const Field& vs, const Field& wd, const Field& hs, Region& r) {
  const Optional<uint32_t> v = vstride_from_code(g, static_cast<uint8_t>(get_field(word, vs)));
  const uint32_t wi = width_from_code(static_cast<uint8_t>(get_field(word, wd)));
  if (!v.has_value() || wi == 0) [[unlikely]]
    return DecodeStatus::BadRegion;
  r.vstride = static_cast<uint8_t>(v.value());
  r.width = static_cast<uint8_t>(wi);
  r.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, hs))));
  return DecodeStatus::Ok;
}

// Xe3P source 1: a full vector <1;1,0> or a scalar <0;1,0>, chosen by one bit (11.2.2).
EncodeStatus put_scalar_bit(Writer& w, const Field& bit, const Region& r) {
  const bool scalar = r == kScalarRegion;
  const bool vector = r == Region{1, 1, 0};
  if (!scalar && !vector) [[unlikely]]
    return EncodeStatus::BadRegion;
  if (!w.put(bit, scalar ? 1u : 0u)) [[unlikely]]
    return EncodeStatus::BadRegion;
  return EncodeStatus::Ok;
}

EncodeStatus put_controls(const DeviceTraits& device, const XeFields& F, Writer& w, const Instruction& inst, uint8_t opcode, uint8_t exec_code) {
  const Generation g = device.generation;
  if (inst.align16 || inst.thread_control != 0 || inst.no_dd_check || inst.no_dd_clear) [[unlikely]]
    return EncodeStatus::BadControl;
  // Channel offset: / 4 in 3 bits on Gen12 and Gen12.5, / 8 in 2 bits from Xe2 (5.5).
  const uint32_t unit = xe2_or_later(g) ? 8u : 4u;
  if (inst.channel_offset % unit != 0) [[unlikely]]
    return EncodeStatus::BadControl;
  bool ok = w.put(F.HwOpcode, opcode) && w.put(F.ExecSize, exec_code) && w.put(F.ChanOffset, inst.channel_offset / unit) &&
            w.put(F.FlagSubnr, inst.flag_subnr) && w.put(F.FlagNr, inst.flag_nr) && w.put(F.PredControl, inst.pred_control) &&
            w.put(F.PredInv, inst.pred_inv) && w.put(F.DebugControl, inst.debug) && w.put(F.NoMask, inst.no_mask) &&
            w.put(F.AtomicControl, inst.atomic) && w.put(F.Swsb, inst.swsb);
  // Predicate codes 0 to 13 before Xe2 (6.5); the 2-bit field of Xe2 holds 0 to 3.
  ok = ok && inst.pred_control <= 13;
  if (!ok) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.acc_wr_control) {
    if (!has_acc_wr_control(g) || !w.put(F.AccWrControl, 1)) [[unlikely]]
      return EncodeStatus::BadControl;
  }
  return EncodeStatus::Ok;
}

void get_controls(Generation g, const XeFields& F, const Word128& word, Instruction& inst) {
  const uint32_t unit = xe2_or_later(g) ? 8u : 4u;
  inst.exec_size = static_cast<uint8_t>(exec_size_from_code(static_cast<uint8_t>(get_field(word, F.ExecSize))));
  inst.channel_offset = static_cast<uint8_t>(get_field(word, F.ChanOffset) * unit);
  inst.flag_subnr = static_cast<uint8_t>(get_field(word, F.FlagSubnr));
  inst.flag_nr = static_cast<uint8_t>(get_field(word, F.FlagNr));
  inst.pred_control = static_cast<uint8_t>(get_field(word, F.PredControl));
  inst.pred_inv = get_field(word, F.PredInv) != 0;
  inst.debug = get_field(word, F.DebugControl) != 0;
  inst.no_mask = get_field(word, F.NoMask) != 0;
  inst.atomic = get_field(word, F.AtomicControl) != 0;
  inst.swsb = static_cast<uint16_t>(get_field(word, F.Swsb));
}

// --- One and two sources ---------------------------------------------------------------------------------------------------------------

EncodeStatus encode_basic(const DeviceTraits& device, const XeFields& F, Writer& w, const Instruction& inst, bool two_sources) {
  const Generation g = device.generation;
  const bool xe3p = g >= Generation::Xe3P;
  EncodeStatus s;
  // Destination (11.2.2). Instructions without a destination (SYNC) still carry the operand, normally null.
  const Operand& d = inst.dst;
  if (d.file == RegFile::Immediate) [[unlikely]]
    return EncodeStatus::BadOperand;
  uint8_t dst_code = 0;
  if ((s = type_code(device, d, dst_code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  const Optional<uint8_t> dhs = hstride_code(d.hstride);
  if (!dhs.has_value() || d.hstride == 0) [[unlikely]]
    return EncodeStatus::BadRegion;
  if (!w.put(F.DstType, dst_code) || !w.put(F.DstHstride, dhs.value()) || !w.put(F.DstAddressMode, d.indirect)) [[unlikely]]
    return EncodeStatus::BadOperand;
  s = d.indirect ? put_indirect(g, w, F.DstOperand, F.DstOperandExtra, d) : put_direct(device, w, F.DstOperand, F.DstOperandExtra, d);
  if (s != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (inst.saturate && !w.put(F.Saturate, 1)) [[unlikely]]
    return EncodeStatus::BadControl;

  // Source 0: register, or an immediate for one-source instructions.
  const Operand& s0 = inst.src[0];
  uint8_t s0_code = 0;
  if ((s = type_code(device, s0, s0_code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (xe3p && two_sources) {
    // Xe3P two-source: a 3-bit source 0 code qualified by the execution-type bit, which is the float bit of the destination code.
    if (s0.file == RegFile::Immediate || (s0_code >> 3) != (dst_code >> 3)) [[unlikely]]
      return EncodeStatus::BadType;
    if (!w.put(F.TwoSrc0Type, s0_code & 7u)) [[unlikely]]
      return EncodeStatus::BadType;
  } else if (!w.put(F.Src0Type, s0_code)) [[unlikely]] {
    return EncodeStatus::BadType;
  }
  const Operand* imm = nullptr;
  if (s0.file == RegFile::Immediate) {
    if (two_sources || s0.negate || s0.abs) [[unlikely]]
      return EncodeStatus::BadImmediate;
    if (!w.put(F.Src0IsImm, 1)) [[unlikely]]
      return EncodeStatus::BadImmediate;
    imm = &s0;
  } else {
    if (!w.put(F.Src0AddressMode, s0.indirect) || !w.put(F.Src0Negate, s0.negate) || !w.put(F.Src0Abs, s0.abs)) [[unlikely]]
      return EncodeStatus::BadOperand;
    s = s0.indirect ? put_indirect(g, w, F.Src0Operand, F.Src0OperandExtra, s0) : put_direct(device, w, F.Src0Operand, F.Src0OperandExtra, s0);
    if (s != EncodeStatus::Ok) [[unlikely]]
      return s;
    if ((s = put_region(g, w, F.Src0Vstride, F.Src0Width, F.Src0Hstride, s0.region)) != EncodeStatus::Ok) [[unlikely]]
      return s;
  }

  if (two_sources) {
    const Operand& s1 = inst.src[1];
    uint8_t s1_code = 0;
    if ((s = type_code(device, s1, s1_code)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (!w.put(F.Src1Type, s1_code)) [[unlikely]]
      return EncodeStatus::BadType;
    if (s1.file == RegFile::Immediate) {
      if (s1.negate || s1.abs || !w.put(F.Src1IsImm, 1)) [[unlikely]]
        return EncodeStatus::BadImmediate;
      imm = &s1;
    } else {
      if (!w.put(F.Src1AddressMode, s1.indirect) || !w.put(F.Src1Negate, s1.negate) || !w.put(F.Src1Abs, s1.abs)) [[unlikely]]
        return EncodeStatus::BadOperand;
      const Field none{};
      s = s1.indirect ? put_indirect(g, w, F.Src1Operand, none, s1) : put_direct(device, w, F.Src1Operand, none, s1);
      if (s != EncodeStatus::Ok) [[unlikely]]
        return s;
      s = xe3p ? put_scalar_bit(w, F.TwoSrc1Scalar, s1.region) : put_region(g, w, F.Src1Vstride, F.Src1Width, F.Src1Hstride, s1.region);
      if (s != EncodeStatus::Ok) [[unlikely]]
        return s;
    }
  }

  if (imm) {
    uint64_t bits = 0;
    if ((s = immediate_bits(*imm, bits)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    // A 64-bit immediate fills bits 127:64 and only fits a one-source instruction (11.1 rule 4); it leaves no room for the condition
    // modifier (6.5).
    if (type_size(imm->type) == 8 && (two_sources || inst.cond_modifier != 0)) [[unlikely]]
      return EncodeStatus::BadImmediate;
    if (!w.put(F.ImmLo32, bits & 0xFFFFFFFFu)) [[unlikely]]
      return EncodeStatus::BadImmediate;
    if (type_size(imm->type) == 8 && !w.put(F.ImmHi32, bits >> 32)) [[unlikely]]
      return EncodeStatus::BadImmediate;
  }

  // The condition-modifier field: MATH function, SYNC function or condition (11.5, 11.8, 6.5).
  uint8_t cm = inst.cond_modifier;
  if (inst.op == Mnemonic::Math) {
    if (inst.cond_modifier != 0 || inst.math_function == 0 || inst.math_function > 15) [[unlikely]]
      return EncodeStatus::BadControl;
    cm = inst.math_function;
  } else if (inst.op == Mnemonic::Sync) {
    if (inst.cond_modifier != 0 || inst.sync_function > 15) [[unlikely]]
      return EncodeStatus::BadControl;
    cm = inst.sync_function;
  }
  if (cm && !w.put(F.CondModifier, cm)) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

DecodeStatus decode_basic(const DeviceTraits& device, const XeFields& F, const Word128& word, Instruction& inst, bool two_sources) {
  const Generation g = device.generation;
  const bool xe3p = g >= Generation::Xe3P;
  Operand& d = inst.dst;
  const uint8_t dst_code = static_cast<uint8_t>(get_field(word, F.DstType));
  const Optional<Type> dt = register_type_from_code(g, dst_code);
  if (!dt.has_value()) [[unlikely]]
    return DecodeStatus::BadType;
  d.type = dt.value();
  d.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, F.DstHstride))));
  if (get_field(word, F.DstAddressMode)) get_indirect(g, word, F.DstOperand, F.DstOperandExtra, d);
  else get_direct(g, word, F.DstOperand, F.DstOperandExtra, d);
  inst.saturate = get_field(word, F.Saturate) != 0;

  const bool s0_imm = get_field(word, F.Src0IsImm) != 0;
  const bool s1_imm = two_sources && get_field(word, F.Src1IsImm) != 0;
  Operand& s0 = inst.src[0];
  if (xe3p && two_sources) {
    const uint8_t code = static_cast<uint8_t>((dst_code & 8u) | get_field(word, F.TwoSrc0Type));
    const Optional<Type> t = register_type_from_code(g, code);
    if (!t.has_value()) [[unlikely]]
      return DecodeStatus::BadType;
    s0.type = t.value();
  } else {
    const uint8_t code = static_cast<uint8_t>(get_field(word, F.Src0Type));
    const Optional<Type> t = s0_imm ? immediate_type_from_code(g, code) : register_type_from_code(g, code);
    if (!t.has_value()) [[unlikely]]
      return DecodeStatus::BadType;
    s0.type = t.value();
  }
  const Operand* imm = nullptr;
  if (s0_imm) {
    s0.file = RegFile::Immediate;
    imm = &s0;
  } else {
    s0.negate = get_field(word, F.Src0Negate) != 0;
    s0.abs = get_field(word, F.Src0Abs) != 0;
    if (get_field(word, F.Src0AddressMode)) get_indirect(g, word, F.Src0Operand, F.Src0OperandExtra, s0);
    else get_direct(g, word, F.Src0Operand, F.Src0OperandExtra, s0);
    const DecodeStatus r = get_region(g, word, F.Src0Vstride, F.Src0Width, F.Src0Hstride, s0.region);
    if (r != DecodeStatus::Ok) [[unlikely]]
      return r;
  }
  if (two_sources) {
    Operand& s1 = inst.src[1];
    const uint8_t code = static_cast<uint8_t>(get_field(word, F.Src1Type));
    const Optional<Type> t = s1_imm ? immediate_type_from_code(g, code) : register_type_from_code(g, code);
    if (!t.has_value()) [[unlikely]]
      return DecodeStatus::BadType;
    s1.type = t.value();
    if (s1_imm) {
      s1.file = RegFile::Immediate;
      imm = &s1;
    } else {
      s1.negate = get_field(word, F.Src1Negate) != 0;
      s1.abs = get_field(word, F.Src1Abs) != 0;
      const Field none{};
      if (get_field(word, F.Src1AddressMode)) get_indirect(g, word, F.Src1Operand, none, s1);
      else get_direct(g, word, F.Src1Operand, none, s1);
      if (xe3p) {
        s1.region = get_field(word, F.TwoSrc1Scalar) ? kScalarRegion : Region{1, 1, 0};
      } else {
        const DecodeStatus r = get_region(g, word, F.Src1Vstride, F.Src1Width, F.Src1Hstride, s1.region);
        if (r != DecodeStatus::Ok) [[unlikely]]
          return r;
      }
    }
  }
  if (imm) {
    Operand& o = s0_imm ? inst.src[0] : inst.src[1];
    const uint32_t size = type_size(o.type);
    const uint64_t lo = get_field(word, F.ImmLo32);
    if (size == 8) o.imm = lo | (get_field(word, F.ImmHi32) << 32);
    else if (size == 2 && !type_is_vector_immediate(o.type)) o.imm = lo & 0xFFFFu;
    else o.imm = lo;
  }
  const uint8_t cm = static_cast<uint8_t>(get_field(word, F.CondModifier));
  if (inst.op == Mnemonic::Math) inst.math_function = cm;
  else if (inst.op == Mnemonic::Sync) inst.sync_function = cm;
  else if (!(imm && type_size(imm->type) == 8)) inst.cond_modifier = cm;
  if (has_acc_wr_control(g)) inst.acc_wr_control = get_field(word, F.AccWrControl) != 0;
  return DecodeStatus::Ok;
}

// --- Three sources and DPAS ------------------------------------------------------------------------------------------------------------

EncodeStatus short_code(const DeviceTraits& device, const Operand& o, bool float_exec, uint8_t& code) {
  if (o.file != RegFile::Immediate && !register_type_supported(device, o.type)) [[unlikely]]
    return EncodeStatus::BadType;
  if (o.file == RegFile::Immediate && (type_size(o.type) != 2 || type_is_vector_immediate(o.type))) [[unlikely]]
    return EncodeStatus::BadImmediate;   // only 16-bit immediates fit sources 0 and 2 (11.2.2)
  if (type_is_float(o.type) != float_exec) [[unlikely]]
    return EncodeStatus::BadType;
  const Optional<uint8_t> c = three_source_type_code(device.generation, o.type);
  if (!c.has_value()) [[unlikely]]
    return EncodeStatus::BadType;
  code = c.value();
  return EncodeStatus::Ok;
}

EncodeStatus encode_three(const DeviceTraits& device, const XeFields& F, Writer& w, const Instruction& inst, bool dpas) {
  const Generation g = device.generation;
  const bool xe3p = g >= Generation::Xe3P;
  const bool float_exec = type_is_float(inst.dst.type);
  const Field none{};
  EncodeStatus s;
  uint8_t code = 0;
  if (inst.dst.file == RegFile::Immediate || inst.dst.indirect) [[unlikely]]
    return EncodeStatus::BadOperand;
  if ((s = short_code(device, inst.dst, float_exec, code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (!w.put(F.ThreeExecDataType, float_exec) || !w.put(F.ThreeDstType, code)) [[unlikely]]
    return EncodeStatus::BadType;
  if ((s = put_direct(device, w, F.ThreeDstOperand, none, inst.dst)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (inst.saturate && !w.put(F.Saturate, 1)) [[unlikely]]
    return EncodeStatus::BadControl;
  const Field* type_fields[3] = {&F.ThreeSrc0Type, &F.ThreeSrc1Type, &F.ThreeSrc2Type};
  const Field* operand_fields[3] = {&F.ThreeSrc0Operand, &F.ThreeSrc1Operand, &F.ThreeSrc2Operand};
  for (uint32_t i = 0; i < 3; ++i) {
    const Operand& o = inst.src[i];
    if (o.indirect || (o.file == RegFile::Immediate && (i == 1 || dpas))) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = short_code(device, o, float_exec, code)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (!w.put(*type_fields[i], code)) [[unlikely]]
      return EncodeStatus::BadType;
    if (o.file == RegFile::Immediate) {
      if (o.negate || o.abs || o.imm > 0xFFFFu) [[unlikely]]
        return EncodeStatus::BadImmediate;
      const bool ok = i == 0 ? w.put(F.Src0IsImm, 1) && w.put(F.ThreeSrc0Imm, o.imm) : w.put(F.ThreeSrc2IsImm, 1) && w.put(F.ThreeSrc2Imm, o.imm);
      if (!ok) [[unlikely]]
        return EncodeStatus::BadImmediate;
      continue;
    }
    if ((s = put_direct(device, w, *operand_fields[i], none, o)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (dpas) continue;   // DPAS operands have no region fields
    switch (i) {
      case 0: {
        const Optional<uint8_t> v = three_source_vstride_code(g, o.region.vstride, type_size(o.type));
        const Optional<uint8_t> h = hstride_code(o.region.hstride);
        if (!v.has_value() || !h.has_value() || !w.put(F.ThreeSrc0Vstride, v.value()) || !w.put(F.ThreeSrc0Hstride, h.value())) [[unlikely]]
          return EncodeStatus::BadRegion;
        break;
      }
      case 1: {
        if (xe3p) {
          if ((s = put_scalar_bit(w, F.ThreeSrc1Scalar, o.region)) != EncodeStatus::Ok) [[unlikely]]
            return s;
          break;
        }
        const Optional<uint8_t> v = three_source_vstride_code(g, o.region.vstride, type_size(o.type));
        const Optional<uint8_t> h = hstride_code(o.region.hstride);
        if (!v.has_value() || !h.has_value() || !w.put(F.ThreeSrc1Vstride, v.value()) || !w.put(F.ThreeSrc1Hstride, h.value())) [[unlikely]]
          return EncodeStatus::BadRegion;
        break;
      }
      default: {
        // Source 2 has only a horizontal stride; its region is <H*W;W,H> implicitly, the caller writes vstride and width as it likes.
        const Optional<uint8_t> h = hstride_code(o.region.hstride);
        if (!h.has_value() || !w.put(F.ThreeSrc2Hstride, h.value())) [[unlikely]]
          return EncodeStatus::BadRegion;
        break;
      }
    }
  }
  if (dpas) {
    // Repeat count - 1 in 3 bits; systolic depth 2, 4, 8 or 16 as log2 mod 4 (11.4).
    const uint32_t depth = inst.dpas_depth;
    const bool depth_ok = depth == 2 || depth == 4 || depth == 8 || depth == 16;
    if (inst.dpas_repeat < 1 || inst.dpas_repeat > 8 || !depth_ok) [[unlikely]]
      return EncodeStatus::BadControl;
    const uint32_t depth_code = static_cast<uint32_t>(__builtin_ctz(depth)) & 3u;
    for (const Operand& o : inst.src)
      if (o.negate || o.abs) [[unlikely]]
        return EncodeStatus::BadOperand;
    if (!w.put(F.DpasRcount, inst.dpas_repeat - 1u) || !w.put(F.DpasSdepth, depth_code) || !w.put(F.DpasSrc1Subbyte, inst.dpas_src1_subbyte) ||
        !w.put(F.DpasSrc2Subbyte, inst.dpas_src2_subbyte)) [[unlikely]]
      return EncodeStatus::BadControl;
    if (inst.cond_modifier != 0) [[unlikely]]
      return EncodeStatus::BadControl;
    return EncodeStatus::Ok;
  }
  // The destination horizontal stride bit: 0 = 1, 1 = 2 (5.5).
  if (inst.dst.hstride != 1 && inst.dst.hstride != 2) [[unlikely]]
    return EncodeStatus::BadRegion;
  if (!w.put(F.ThreeDstHstride, inst.dst.hstride == 2)) [[unlikely]]
    return EncodeStatus::BadRegion;
  if (inst.op == Mnemonic::Bfn) {
    // BFN: no source modifiers; the truth table in the split function field, a 2-bit condition (11.4).
    for (const Operand& o : inst.src)
      if (o.negate || o.abs) [[unlikely]]
        return EncodeStatus::BadOperand;
    if (inst.cond_modifier > 3 || !w.put(F.BfnFuncControl, inst.bfn_function) || !w.put(F.BfnCondModifier, inst.cond_modifier)) [[unlikely]]
      return EncodeStatus::BadControl;
    return EncodeStatus::Ok;
  }
  if (!w.put(F.Src0Negate, inst.src[0].negate) || !w.put(F.Src0Abs, inst.src[0].abs) || !w.put(F.ThreeSrc1Negate, inst.src[1].negate) ||
      !w.put(F.ThreeSrc1Abs, inst.src[1].abs) || !w.put(F.ThreeSrc2Negate, inst.src[2].negate) || !w.put(F.ThreeSrc2Abs, inst.src[2].abs)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if (inst.cond_modifier && !w.put(F.CondModifier, inst.cond_modifier)) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

DecodeStatus decode_three(const DeviceTraits& device, const XeFields& F, const Word128& word, Instruction& inst, bool dpas) {
  const Generation g = device.generation;
  const bool xe3p = g >= Generation::Xe3P;
  const bool float_exec = get_field(word, F.ThreeExecDataType) != 0;
  const Field none{};
  const Optional<Type> dt = three_source_type_from_code(g, static_cast<uint8_t>(get_field(word, F.ThreeDstType)), float_exec);
  if (!dt.has_value()) [[unlikely]]
    return DecodeStatus::BadType;
  inst.dst.type = dt.value();
  get_direct(g, word, F.ThreeDstOperand, none, inst.dst);
  inst.saturate = get_field(word, F.Saturate) != 0;
  const Field* type_fields[3] = {&F.ThreeSrc0Type, &F.ThreeSrc1Type, &F.ThreeSrc2Type};
  const Field* operand_fields[3] = {&F.ThreeSrc0Operand, &F.ThreeSrc1Operand, &F.ThreeSrc2Operand};
  for (uint32_t i = 0; i < 3; ++i) {
    Operand& o = inst.src[i];
    const Optional<Type> t = three_source_type_from_code(g, static_cast<uint8_t>(get_field(word, *type_fields[i])), float_exec);
    if (!t.has_value()) [[unlikely]]
      return DecodeStatus::BadType;
    o.type = t.value();
    const bool imm = !dpas && (i == 0 ? get_field(word, F.Src0IsImm) != 0 : i == 2 ? get_field(word, F.ThreeSrc2IsImm) != 0 : false);
    if (imm) {
      o.file = RegFile::Immediate;
      o.imm = get_field(word, i == 0 ? F.ThreeSrc0Imm : F.ThreeSrc2Imm);
      continue;
    }
    get_direct(g, word, *operand_fields[i], none, o);
    if (dpas) continue;
    if (i == 0) {
      o.region.vstride = static_cast<uint8_t>(three_source_vstride_from_code(g, static_cast<uint8_t>(get_field(word, F.ThreeSrc0Vstride)), type_size(o.type)));
      o.region.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, F.ThreeSrc0Hstride))));
      o.region.width = 1;
    } else if (i == 1) {
      if (xe3p) {
        o.region = get_field(word, F.ThreeSrc1Scalar) ? kScalarRegion : Region{1, 1, 0};
      } else {
        o.region.vstride = static_cast<uint8_t>(three_source_vstride_from_code(g, static_cast<uint8_t>(get_field(word, F.ThreeSrc1Vstride)), type_size(o.type)));
        o.region.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, F.ThreeSrc1Hstride))));
        o.region.width = 1;
      }
    } else {
      o.region.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, F.ThreeSrc2Hstride))));
      o.region.vstride = 0;
      o.region.width = 1;
    }
  }
  if (has_acc_wr_control(g)) inst.acc_wr_control = get_field(word, F.AccWrControl) != 0;
  if (dpas) {
    inst.dpas_repeat = static_cast<uint8_t>(get_field(word, F.DpasRcount) + 1);
    const uint32_t code = static_cast<uint32_t>(get_field(word, F.DpasSdepth));
    inst.dpas_depth = static_cast<uint8_t>(code == 0 ? 16u : 1u << code);
    inst.dpas_src1_subbyte = static_cast<uint8_t>(get_field(word, F.DpasSrc1Subbyte));
    inst.dpas_src2_subbyte = static_cast<uint8_t>(get_field(word, F.DpasSrc2Subbyte));
    return DecodeStatus::Ok;
  }
  inst.dst.hstride = get_field(word, F.ThreeDstHstride) ? 2 : 1;
  if (inst.op == Mnemonic::Bfn) {
    inst.bfn_function = static_cast<uint8_t>(get_field(word, F.BfnFuncControl));
    inst.cond_modifier = static_cast<uint8_t>(get_field(word, F.BfnCondModifier));
    return DecodeStatus::Ok;
  }
  inst.src[0].negate = get_field(word, F.Src0Negate) != 0 && inst.src[0].file != RegFile::Immediate;
  inst.src[0].abs = get_field(word, F.Src0Abs) != 0 && inst.src[0].file != RegFile::Immediate;
  inst.src[1].negate = get_field(word, F.ThreeSrc1Negate) != 0;
  inst.src[1].abs = get_field(word, F.ThreeSrc1Abs) != 0;
  inst.src[2].negate = get_field(word, F.ThreeSrc2Negate) != 0 && inst.src[2].file != RegFile::Immediate;
  inst.src[2].abs = get_field(word, F.ThreeSrc2Abs) != 0 && inst.src[2].file != RegFile::Immediate;
  inst.cond_modifier = static_cast<uint8_t>(get_field(word, F.CondModifier));
  return DecodeStatus::Ok;
}

// --- Branches ---------------------------------------------------------------------------------------------------------------------------

EncodeStatus encode_branch(const XeFields& F, Writer& w, const Instruction& inst) {
  // Gen12 and later: both "is immediate" bits set, JIP in the low immediate doubleword, UIP in the high one, offsets in bytes from the
  // branch itself (11.6). Offsets are multiples of 8 (compacted instructions are 8 bytes).
  const uint8_t props = properties_of(inst.op);
  if ((inst.jip & 7) != 0 || (inst.uip & 7) != 0) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  if (!(props & kHasUip) && inst.uip != 0) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  if (inst.branch_control && !(props & kBranchControl)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control) [[unlikely]]
    return EncodeStatus::BadControl;
  const bool ok = w.put(F.Src0IsImm, 1) && w.put(F.Src1IsImm, 1) && w.put(F.ImmLo32, static_cast<uint32_t>(inst.jip)) &&
                  w.put(F.ImmHi32, static_cast<uint32_t>(inst.uip)) && w.put(F.BranchControl, inst.branch_control);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  return EncodeStatus::Ok;
}

void decode_branch(const XeFields& F, const Word128& word, Instruction& inst) {
  inst.jip = static_cast<int32_t>(static_cast<uint32_t>(get_field(word, F.ImmLo32)));
  inst.uip = (properties_of(inst.op) & kHasUip) ? static_cast<int32_t>(static_cast<uint32_t>(get_field(word, F.ImmHi32))) : 0;
  inst.branch_control = (properties_of(inst.op) & kBranchControl) && get_field(word, F.BranchControl) != 0;
  inst.dst = null_operand(Type::UD);
}

// --- JMPI (11.6, Gen12 and later row) ----------------------------------------------------------------------------------------------------
//
// No ip operands: source 0 is the distance in bytes from the JMPI itself, an immediate D or a GRF of type D; the destination is null.

EncodeStatus encode_jmpi(const DeviceTraits& device, const XeFields& F, Writer& w, const Instruction& inst) {
  if (inst.uip != 0) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  if (inst.branch_control || inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control) [[unlikely]]
    return EncodeStatus::BadControl;
  Instruction x = inst;
  x.dst = null_operand(Type::UD);
  x.jip = 0;
  if (inst.src[0].file == RegFile::Grf) {
    if (!jmpi_register_ok(device.generation, inst.src[0])) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (inst.jip != 0) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
  } else {
    if (!(inst.src[0] == Operand{})) [[unlikely]]
      return EncodeStatus::BadOperand;
    int32_t stored = 0;
    if (!jmpi_stored_distance(device.generation, inst.jip, stored)) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
    x.src[0] = immediate(Type::D, static_cast<uint32_t>(stored));
  }
  return encode_basic(device, F, w, x, false);
}

DecodeStatus decode_jmpi(const DeviceTraits& device, const XeFields& F, const Word128& word, Instruction& inst) {
  const DecodeStatus r = decode_basic(device, F, word, inst, false);
  if (r != DecodeStatus::Ok) [[unlikely]]
    return r;
  if (!same_register(inst.dst, null_operand(Type::UD), true) || inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control) [[unlikely]]
    return DecodeStatus::BadField;
  const Operand s0 = inst.src[0];
  inst.dst = Operand{};
  inst.src[0] = Operand{};
  if (s0.file == RegFile::Immediate && s0.type == Type::D) {
    if (!jmpi_target_from_stored(device.generation, static_cast<int32_t>(static_cast<uint32_t>(s0.imm)), inst.jip)) [[unlikely]]
      return DecodeStatus::BadField;
    return DecodeStatus::Ok;
  }
  if (!jmpi_register_ok(device.generation, s0)) [[unlikely]]
    return DecodeStatus::BadField;
  inst.src[0] = s0;
  return DecodeStatus::Ok;
}

// --- CALL, CALLA, RET, BRD, BRC (11.6, Gen12 and later row) -----------------------------------------------------------------------------
//
// One source: the target (an immediate D in bytes, from the branch itself or for CALLA from the heap start) or the register. CALL and CALLA
// keep their destination; the others have a null one. A BRC with an immediate also sets "source 1 is immediate" and holds UIP in the high
// immediate doubleword.

EncodeStatus encode_subroutine(const DeviceTraits& device, const XeFields& F, Writer& w, const Instruction& inst) {
  SubroutineWire wire;
  EncodeStatus s = subroutine_wire(device.generation, true, inst, wire);
  if (s != EncodeStatus::Ok) [[unlikely]]
    return s;
  if ((s = encode_basic(device, F, w, wire.x, false)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (inst.op == Mnemonic::Brc && wire.immediate && (!w.put(F.Src1IsImm, 1) || !w.put(F.ImmHi32, static_cast<uint32_t>(wire.uip_stored)))) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  return EncodeStatus::Ok;
}

DecodeStatus decode_subroutine(const DeviceTraits& device, const XeFields& F, const Word128& word, Instruction& inst) {
  const DecodeStatus r = decode_basic(device, F, word, inst, false);
  if (r != DecodeStatus::Ok) [[unlikely]]
    return r;
  int32_t uip = 0;
  const bool src1_imm = get_field(word, F.Src1IsImm) != 0;
  if (inst.op == Mnemonic::Brc && inst.src[0].file == RegFile::Immediate) {
    if (!src1_imm) [[unlikely]]
      return DecodeStatus::BadField;
    uip = static_cast<int32_t>(static_cast<uint32_t>(get_field(word, F.ImmHi32)));
  } else if (src1_imm) [[unlikely]] {
    return DecodeStatus::BadField;
  }
  return subroutine_logical(device.generation, true, uip, inst);
}

// --- SEND, SENDC (Gen12 to Xe3P) and SENDG, SENDGC (Xe3P) (11.10.1, 11.10.3, 11.10.4) ------------------------------------------------
//
// SEND operands keep only their file bit and register number; the subregister bits of the 14-bit operand fields and the type and region
// fields carry pieces of the descriptors instead. The scatter tables of 11.10.3 and 11.10.4 are spelled out below as (value bits,
// instruction bits) pairs.

struct Scatter {
  uint8_t value_hi, value_lo, inst_hi, inst_lo;
};
constexpr Scatter kDesc[] = {{31, 30, 123, 122}, {29, 25, 71, 67}, {24, 20, 55, 51}, {19, 11, 121, 113}, {10, 0, 91, 81}};
constexpr Scatter kExDesc[] = {{31, 28, 127, 124}, {27, 26, 97, 96}, {25, 24, 65, 64}, {23, 11, 47, 35}};
constexpr Scatter kExDescMlen = {10, 6, 103, 99};
// Xe2 and later, register extended descriptor: the LSC base offset immediate in the bits the immediate form would use.
constexpr Scatter kExDescExtra[] = {{31, 28, 127, 124}, {27, 26, 97, 96}, {25, 24, 65, 64}, {23, 19, 47, 43}, {15, 12, 39, 36}};
constexpr uint32_t kExDescExtraMask = 0xFFF8F000u;
constexpr Scatter kDesc64[] = {{15, 0, 127, 112}, {27, 16, 91, 80}, {29, 28, 97, 96}, {31, 30, 65, 64},
                               {39, 32, 55, 48},  {41, 40, 37, 36}, {46, 42, 42, 38}};
const Field kExDescRegSubnr{1, {{42, 40}}};
const Field kSendLength{1, {{103, 99}}};   // source 1 length, ex_desc[10:6], or the s0 offset of a gather send
constexpr uint32_t kSfidUgm = enums::kSfidUgm;

template <size_t N>
void scatter(Word128& w, const Scatter (&map)[N], uint64_t value) {
  for (const Scatter& m : map) w.set_bits(m.inst_hi, m.inst_lo, value >> m.value_lo);
}
template <size_t N>
uint64_t gather_bits(const Word128& w, const Scatter (&map)[N]) {
  uint64_t value = 0;
  for (const Scatter& m : map) value |= w.bits(m.inst_hi, m.inst_lo) << m.value_lo;
  return value;
}

// The file bit and the register number of a 14-bit operand field.
Field operand_part(const Field& operand, uint32_t hi, uint32_t lo) {
  const uint32_t base = operand.parts[0].lo;
  return Field{1, {{static_cast<uint8_t>(base + hi), static_cast<uint8_t>(base + lo)}}};
}

bool is_sendg(Mnemonic m) { return m == Mnemonic::Sendg || m == Mnemonic::Sendgc; }
bool null_or_grf(const Operand& o) { return o.file == RegFile::Grf || (o.file == RegFile::Arf && o.nr == arf::kNull); }
bool is_gather_source(Generation g, const Operand& o) { return g >= Generation::Xe3 && o.file == RegFile::Arf && o.nr == arf::kScalar; }

EncodeStatus put_send_register(const DeviceTraits& device, Writer& w, const Field& operand, const Operand& o, bool file_in_operand) {
  if (o.file == RegFile::Grf && o.nr >= register_limit(device.generation, device.registers_per_thread)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if ((file_in_operand && !w.put(operand_part(operand, 0, 0), o.file == RegFile::Grf)) || !w.put(operand_part(operand, 13, 6), o.nr)) [[unlikely]]
    return EncodeStatus::BadOperand;
  return EncodeStatus::Ok;
}

Operand get_send_register(const Word128& word, const Field& operand, bool grf) {
  Operand o;
  o.file = grf ? RegFile::Grf : RegFile::Arf;
  o.nr = static_cast<uint16_t>(get_field(word, operand_part(operand, 13, 6)));
  return o;
}

EncodeStatus encode_send(const DeviceTraits& device, const XeFields& F, Writer& w, const Instruction& inst) {
  const Generation g = device.generation;
  const SendFields& m = inst.send;
  const Operand& d = inst.dst;
  const Operand& s0 = inst.src[0];
  const Operand& s1 = inst.src[1];
  const bool sendg = is_sendg(inst.op);
  const bool gather = is_gather_source(g, s0);
  EncodeStatus s;
  if (!null_or_grf(d) || !null_or_grf(s1) || (s0.file != RegFile::Grf && !gather)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if (d.subnr != 0 || s1.subnr != 0 || (!gather && s0.subnr != 0)) [[unlikely]]
    return EncodeStatus::BadOperand;
  // Gather send (11.10.3, 6.8): source 1 null, the list offset (even, inside s0's 64 bytes) in the source 1 length bits.
  if (gather && ((s0.subnr & 1u) != 0 || s0.subnr > 62 || s1.file != RegFile::Arf || m.src1_len != 0 || (m.ex_desc & 0x7C0u) != 0)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if (!w.put(F.SendEot, m.eot) || !w.put(F.SendSfid, m.sfid) || (m.fusion_control && !w.put(F.SendFusionControl, 1))) [[unlikely]]
    return EncodeStatus::BadControl;
  if ((s = put_send_register(device, w, F.DstOperand, d, !sendg)) != EncodeStatus::Ok ||
      (s = put_send_register(device, w, F.Src0Operand, s0, true)) != EncodeStatus::Ok ||
      (s = put_send_register(device, w, F.Src1Operand, s1, true)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (gather && !w.put(kSendLength, s0.subnr >> 1)) [[unlikely]]
    return EncodeStatus::BadOperand;

  if (sendg) {
    // The atomic control bit is the EOT bit (32) in this layout.
    if (inst.atomic) [[unlikely]]
      return EncodeStatus::BadControl;
    // SENDG: lengths in the instruction, one 64-bit descriptor of 47 bits, up to two indirect descriptors from s0 (11.10.4).
    if (m.src0_len > 31 || m.src1_len > 31 || (m.desc64 >> 47) != 0) [[unlikely]]
      return EncodeStatus::BadImmediate;
    for (uint32_t i = 0; i < 2; ++i)
      if (m.ind_desc_index[i] > 7 || (!m.ind_desc_present[i] && m.ind_desc_index[i] != 0)) [[unlikely]]
        return EncodeStatus::BadControl;
    // The second indirect descriptor's index (bits 40:38) shares bits with descriptor bits 44:42 (11.10.4, scatter table): with it
    // present those descriptor bits cannot be stored.
    if (m.ind_desc_present[1] && ((m.desc64 >> 42) & 7u) != 0) [[unlikely]]
      return EncodeStatus::BadImmediate;
    if (gather && m.src1_len != 0) [[unlikely]]
      return EncodeStatus::BadOperand;
    scatter(w.word, kDesc64, m.desc64);
    bool ok = w.put(F.SendgDstRegFile, d.file == RegFile::Grf) && w.put(F.SendgSrc0Len, m.src0_len) &&
              w.put(F.SendgIndmsgdesc0Ispresent, m.ind_desc_present[0]) && w.put(F.SendgIndmsgdesc1Ispresent, m.ind_desc_present[1]);
    if (m.ind_desc_present[0]) ok = ok && w.put(F.SendgIndmsgdesc0Addr, m.ind_desc_index[0]);
    if (m.ind_desc_present[1]) ok = ok && w.put(F.SendgIndmsgdesc1Addr, m.ind_desc_index[1]);
    if (!gather) ok = ok && w.put(kSendLength, m.src1_len);
    if (!ok) [[unlikely]]
      return EncodeStatus::BadControl;
    return EncodeStatus::Ok;
  }

  // Message descriptor: immediate, scattered, or a0.0 (bit 48; Gen12 and later have no field for another subregister).
  if (m.desc_is_reg) {
    if (!w.put(F.SendDescIsReg, 1)) [[unlikely]]
      return EncodeStatus::BadControl;
  } else {
    scatter(w.word, kDesc, m.desc);
  }
  // Extended descriptor.
  const bool xe2 = g >= Generation::Xe2;
  const bool ugm_xe2 = xe2 && m.sfid == kSfidUgm;
  if (m.ex_desc_is_reg) {
    // Xe2 UGM always behaves as with ExBSO and has no ExBSO bit (11.10.3).
    if (ugm_xe2 && !m.ex_bso) [[unlikely]]
      return EncodeStatus::BadControl;
    const bool bso_bit = m.ex_bso && !ugm_xe2;
    // Base offset bit 15 shares bit 39 with ExBSO for every SFID but UGM (11.10.3), so only a UGM message can carry it.
    if ((m.ex_desc_extra & ~kExDescExtraMask) != 0 || (!ugm_xe2 && (m.ex_desc_extra & 0x8000u) != 0)) [[unlikely]]
      return EncodeStatus::BadImmediate;
    if (!m.ex_bso && m.src1_len != 0) [[unlikely]]
      return EncodeStatus::BadControl;   // without ExBSO the register supplies the extended length
    if (m.src1_len > 31 || !w.put(F.SendExDescIsReg, 1) || !w.put(kExDescRegSubnr, m.ex_desc_subnr / 4u)) [[unlikely]]
      return EncodeStatus::BadControl;
    scatter(w.word, kExDescExtra, m.ex_desc_extra);
    if (bso_bit && !w.put(F.SendExBso, 1)) [[unlikely]]
      return EncodeStatus::BadControl;
    if (m.ex_bso && !gather && !w.put(kSendLength, m.src1_len)) [[unlikely]]
      return EncodeStatus::BadControl;
    if (gather && m.src1_len != 0) [[unlikely]]
      return EncodeStatus::BadOperand;
    return EncodeStatus::Ok;
  }
  // Immediate: ex_mlen (bits 10:6) is the source 1 length field; ExBSO and a separate source 1 length do not apply.
  if (m.src1_len != 0 || (!xe2 && (m.ex_desc & 0x400u) != 0)) [[unlikely]]
    return EncodeStatus::BadImmediate;   // before Xe2 the extended length has four bits (9:6)
  scatter(w.word, kExDesc, m.ex_desc);
  if (!gather) w.word.set_bits(kExDescMlen.inst_hi, kExDescMlen.inst_lo, m.ex_desc >> kExDescMlen.value_lo);
  return EncodeStatus::Ok;
}

DecodeStatus decode_send(const DeviceTraits& device, const XeFields& F, const Word128& word, Instruction& inst) {
  const Generation g = device.generation;
  SendFields& m = inst.send;
  const bool sendg = is_sendg(inst.op);
  m.eot = get_field(word, F.SendEot) != 0;
  m.sfid = static_cast<uint8_t>(get_field(word, F.SendSfid));
  m.fusion_control = F.SendFusionControl.present() && get_field(word, F.SendFusionControl) != 0;
  inst.dst = get_send_register(word, F.DstOperand, get_field(word, sendg ? F.SendgDstRegFile : operand_part(F.DstOperand, 0, 0)) != 0);
  inst.src[0] = get_send_register(word, F.Src0Operand, get_field(word, operand_part(F.Src0Operand, 0, 0)) != 0);
  inst.src[1] = get_send_register(word, F.Src1Operand, get_field(word, operand_part(F.Src1Operand, 0, 0)) != 0);
  const bool gather = is_gather_source(g, inst.src[0]);
  if (gather) inst.src[0].subnr = static_cast<uint8_t>(get_field(word, kSendLength) << 1);
  if (sendg) {
    inst.atomic = false;   // bit 32 is EOT here
    m.desc64 = gather_bits(word, kDesc64);
    m.src0_len = static_cast<uint8_t>(get_field(word, F.SendgSrc0Len));
    if (!gather) m.src1_len = static_cast<uint8_t>(get_field(word, kSendLength));
    for (uint32_t i = 0; i < 2; ++i) {
      m.ind_desc_present[i] = get_field(word, i ? F.SendgIndmsgdesc1Ispresent : F.SendgIndmsgdesc0Ispresent) != 0;
      if (m.ind_desc_present[i]) m.ind_desc_index[i] = static_cast<uint8_t>(get_field(word, i ? F.SendgIndmsgdesc1Addr : F.SendgIndmsgdesc0Addr));
    }
    // With the second indirect descriptor present, bits 40:38 are its index, not descriptor bits 44:42.
    if (m.ind_desc_present[1]) m.desc64 &= ~(uint64_t(7) << 42);
    return DecodeStatus::Ok;
  }
  m.desc_is_reg = get_field(word, F.SendDescIsReg) != 0;
  if (!m.desc_is_reg) m.desc = static_cast<uint32_t>(gather_bits(word, kDesc));
  m.ex_desc_is_reg = get_field(word, F.SendExDescIsReg) != 0;
  const bool ugm_xe2 = g >= Generation::Xe2 && m.sfid == kSfidUgm;
  if (m.ex_desc_is_reg) {
    m.ex_desc_subnr = static_cast<uint8_t>(get_field(word, kExDescRegSubnr) * 4);
    m.ex_bso = ugm_xe2 || (F.SendExBso.present() && g >= Generation::Gen12_5 && get_field(word, F.SendExBso) != 0);
    if (g >= Generation::Xe2) {
      m.ex_desc_extra = static_cast<uint32_t>(gather_bits(word, kExDescExtra));
      if (!ugm_xe2) m.ex_desc_extra &= ~0x8000u;   // bit 39 is the ExBSO bit, not base offset bit 15
    }
    if (m.ex_bso && !gather) m.src1_len = static_cast<uint8_t>(get_field(word, kSendLength));
  } else {
    m.ex_desc = static_cast<uint32_t>(gather_bits(word, kExDesc));
    if (!gather) m.ex_desc |= static_cast<uint32_t>(get_field(word, kSendLength) << 6);
    m.ex_desc &= ~0x7FFu | 0x7C0u;   // bits 10:0 of the scattered value hold only ex_mlen (11.10.3)
  }
  return DecodeStatus::Ok;
}

}  // namespace

EncodeStatus encode_xe(const DeviceTraits& device, const Instruction& inst, Word128& out) {
  uint8_t opcode = 0, exec_code = 0;
  EncodeStatus s = common_checks(device, inst, opcode, exec_code);
  if (s != EncodeStatus::Ok) [[unlikely]]
    return s;
  const XeFields& F = is_sendg(inst.op) ? fields::kXe3pSendgFields : layout(device.generation);
  Writer w{out};
  if ((s = put_controls(device, F, w, inst, opcode, exec_code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  switch (format_of(inst.op)) {
    case Format::OneSource:
      return encode_basic(device, F, w, inst, false);
    case Format::TwoSources:
      return encode_basic(device, F, w, inst, true);
    case Format::ThreeSources:
      return encode_three(device, F, w, inst, false);
    case Format::Dpas:
      return encode_three(device, F, w, inst, true);
    case Format::BranchOneSource:
    case Format::BranchTwoSources:
      if (inst.op == Mnemonic::Jmpi) return encode_jmpi(device, F, w, inst);
      if (is_call_family(inst.op) || is_diverge_branch(inst.op)) return encode_subroutine(device, F, w, inst);
      if (!branch_with_offsets(inst.op)) [[unlikely]]
        return EncodeStatus::NotSupportedYet;
      return encode_branch(F, w, inst);
    case Format::Nop:
    case Format::Illegal:
      return EncodeStatus::Ok;
    case Format::Send:
      return encode_send(device, F, w, inst);
  }
  return EncodeStatus::NotSupportedYet;
}

DecodeStatus decode_xe(const DeviceTraits& device, const Word128& word, Instruction& out) {
  const Generation g = device.generation;
  const uint8_t opcode = static_cast<uint8_t>(get_field(word, layout(g).HwOpcode));
  const Optional<Mnemonic> m = mnemonic_of(g, opcode);
  if (!m.has_value()) [[unlikely]]
    return DecodeStatus::UnknownOpcode;
  out.op = m.value();
  const XeFields& F = is_sendg(out.op) ? fields::kXe3pSendgFields : layout(g);
  get_controls(g, F, word, out);
  switch (format_of(out.op)) {
    case Format::OneSource:
      return decode_basic(device, F, word, out, false);
    case Format::TwoSources:
      return decode_basic(device, F, word, out, true);
    case Format::ThreeSources:
      return decode_three(device, F, word, out, false);
    case Format::Dpas:
      return decode_three(device, F, word, out, true);
    case Format::BranchOneSource:
    case Format::BranchTwoSources:
      if (out.op == Mnemonic::Jmpi) return decode_jmpi(device, F, word, out);
      if (is_call_family(out.op) || is_diverge_branch(out.op)) return decode_subroutine(device, F, word, out);
      if (!branch_with_offsets(out.op)) [[unlikely]]
        return DecodeStatus::NotSupportedYet;
      decode_branch(F, word, out);
      return DecodeStatus::Ok;
    case Format::Nop:
    case Format::Illegal:
      return DecodeStatus::Ok;
    case Format::Send:
      return decode_send(device, F, word, out);
  }
  return DecodeStatus::NotSupportedYet;
}

}  // namespace hardware::intel_eu::detail
