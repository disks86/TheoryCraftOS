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

// Native encoding and decoding for Gen9 and Gen11, the "pre-Xe" layout (docs/Hardware/Intel/ExecutionUnitIsa.md 11.1, 11.2.1, 11.3, 11.6;
// field positions from the Encoding companion, generated namespace fields::gen9). Checklist items C6, C10 (Align16 Gen9, Align1 Gen11),
// C11, C12, C13.
//
// Facts settled outside the document (status file, open gaps): the one-bit source 1 and source 2 type fields of the Gen8/9 Align16
// three-source layout mean "this source is HF" (reference encoder); the Gen11 Align1 three-source destination subregister is stored
// divided by 4, as GED's math-macro description implies, where Mesa's encoder writes the byte offset unshifted.

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstructionInternal.hpp"

namespace hardware::intel_eu::detail {

namespace {

namespace F = fields::gen9;

constexpr uint8_t kFileArf = 0, kFileGrf = 1, kFileImm = 3;

// File code of a register operand (MRF ended with Gen6).
bool file_code(const Operand& o, uint8_t& code) {
  switch (o.file) {
    case RegFile::Arf: code = kFileArf; return true;
    case RegFile::Grf: code = kFileGrf; return true;
    case RegFile::Immediate: code = kFileImm; return true;
    default: return false;
  }
}

EncodeStatus check_register(const DeviceTraits& device, const Operand& o) {
  if (o.nr > 255 || (o.file == RegFile::Grf && o.nr >= register_limit(device.generation, device.registers_per_thread))) [[unlikely]]
    return EncodeStatus::BadOperand;
  return EncodeStatus::Ok;
}

// The 10-bit signed indirect offset: 9 bits in the operand, bit 9 in a separate sign bit (Gen8 and later, 11.2.1). Align16 stores bits
// 8:4 only, so the offset must be a multiple of 16 there.
EncodeStatus put_addr_imm(Writer& w, const Field& low, const Field& sign, int32_t imm, bool align16) {
  if (imm < -512 || imm > 511 || (align16 && (imm & 15) != 0)) [[unlikely]]
    return EncodeStatus::BadOperand;
  const uint32_t raw = static_cast<uint32_t>(imm) & 0x3FFu;
  const uint32_t low_bits = align16 ? (raw >> 4) & 0x1Fu : raw & 0x1FFu;
  if (!w.put(low, low_bits) || !w.put(sign, raw >> 9)) [[unlikely]]
    return EncodeStatus::BadOperand;
  return EncodeStatus::Ok;
}

int16_t get_addr_imm(const Word128& word, const Field& low, const Field& sign, bool align16) {
  const uint64_t l = get_field(word, low);
  const uint64_t raw = (get_field(word, sign) << 9) | (align16 ? (l << 4) : l);
  return static_cast<int16_t>(sign_extend(raw, 10));
}

struct SourceFields {
  const Field &nr, &abs, &negate, &address_mode, &vstride, &addr_subnr, &a1_addr_imm, &a1_subnr, &a1_hstride, &a1_width, &a16_swizzle,
      &a16_subnr, &a16_addr_imm, &addr_imm_sign;
};
const SourceFields kSrc0{F::kSrc0SrcNr,       F::kSrc0SrcAbs,     F::kSrc0SrcNegate,   F::kSrc0SrcAddressMode, F::kSrc0SrcVstride,
                         F::kSrc0SrcAddrSubnr, F::kSrc0SrcA1AddrImm, F::kSrc0SrcA1Subnr, F::kSrc0SrcA1Hstride,  F::kSrc0SrcA1Width,
                         F::kSrc0SrcA16Swizzle, F::kSrc0SrcA16Subnr, F::kSrc0SrcA16AddrImm, F::kSrc0AddrImmSign};
const SourceFields kSrc1{F::kSrc1SrcNr,       F::kSrc1SrcAbs,     F::kSrc1SrcNegate,   F::kSrc1SrcAddressMode, F::kSrc1SrcVstride,
                         F::kSrc1SrcAddrSubnr, F::kSrc1SrcA1AddrImm, F::kSrc1SrcA1Subnr, F::kSrc1SrcA1Hstride,  F::kSrc1SrcA1Width,
                         F::kSrc1SrcA16Swizzle, F::kSrc1SrcA16Subnr, F::kSrc1SrcA16AddrImm, F::kSrc1AddrImmSign};

EncodeStatus put_source(const DeviceTraits& device, Writer& w, const SourceFields& S, const Operand& o, bool align16) {
  const Generation g = device.generation;
  EncodeStatus s;
  if (!w.put(S.abs, o.abs) || !w.put(S.negate, o.negate) || !w.put(S.address_mode, o.indirect)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if (o.indirect) {
    if (o.subnr > 15 || !w.put(S.addr_subnr, o.subnr)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = put_addr_imm(w, align16 ? S.a16_addr_imm : S.a1_addr_imm, S.addr_imm_sign, o.addr_imm, align16)) != EncodeStatus::Ok) [[unlikely]]
      return s;
  } else {
    if ((s = check_register(device, o)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (!w.put(S.nr, o.nr)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (align16) {
      if ((o.subnr != 0 && o.subnr != 16) || !w.put(S.a16_subnr, o.subnr >> 4)) [[unlikely]]
        return EncodeStatus::BadOperand;
    } else if (o.subnr > 31 || !w.put(S.a1_subnr, o.subnr)) [[unlikely]] {
      return EncodeStatus::BadOperand;
    }
  }
  const Optional<uint8_t> v = vstride_code(g, o.region.vstride);
  if (!v.has_value() || !w.put(S.vstride, v.value())) [[unlikely]]
    return EncodeStatus::BadRegion;
  if (align16) {
    // Align16 vertical stride 0, 2 (64-bit types) or 4 (6.2).
    if (o.region.vstride != 0 && o.region.vstride != 2 && o.region.vstride != 4) [[unlikely]]
      return EncodeStatus::BadRegion;
    if (!w.put(S.a16_swizzle, o.swizzle)) [[unlikely]]
      return EncodeStatus::BadRegion;
    return EncodeStatus::Ok;
  }
  const Optional<uint8_t> wd = width_code(o.region.width);
  const Optional<uint8_t> h = hstride_code(o.region.hstride);
  if (!wd.has_value() || !h.has_value() || !w.put(S.a1_width, wd.value()) || !w.put(S.a1_hstride, h.value())) [[unlikely]]
    return EncodeStatus::BadRegion;
  return EncodeStatus::Ok;
}

DecodeStatus get_source(Generation g, const Word128& word, const SourceFields& S, Operand& o, bool align16) {
  o.abs = get_field(word, S.abs) != 0;
  o.negate = get_field(word, S.negate) != 0;
  o.indirect = get_field(word, S.address_mode) != 0;
  if (o.indirect) {
    o.subnr = static_cast<uint8_t>(get_field(word, S.addr_subnr));
    o.addr_imm = get_addr_imm(word, align16 ? S.a16_addr_imm : S.a1_addr_imm, S.addr_imm_sign, align16);
  } else {
    o.nr = static_cast<uint16_t>(get_field(word, S.nr));
    o.subnr = static_cast<uint8_t>(align16 ? get_field(word, S.a16_subnr) << 4 : get_field(word, S.a1_subnr));
  }
  const Optional<uint32_t> v = vstride_from_code(g, static_cast<uint8_t>(get_field(word, S.vstride)));
  if (!v.has_value()) [[unlikely]]
    return DecodeStatus::BadRegion;
  o.region.vstride = static_cast<uint8_t>(v.value());
  if (align16) {
    o.swizzle = static_cast<uint8_t>(get_field(word, S.a16_swizzle));
    o.region.width = 1;
    o.region.hstride = 0;
    return DecodeStatus::Ok;
  }
  const uint32_t wd = width_from_code(static_cast<uint8_t>(get_field(word, S.a1_width)));
  if (wd == 0) [[unlikely]]
    return DecodeStatus::BadRegion;
  o.region.width = static_cast<uint8_t>(wd);
  o.region.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, S.a1_hstride))));
  return DecodeStatus::Ok;
}

EncodeStatus put_controls(const DeviceTraits& device, Writer& w, const Instruction& inst, uint8_t opcode, uint8_t exec_code) {
  const Generation g = device.generation;
  if (inst.align16 && !has_align16(g)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.atomic || inst.swsb != 0) [[unlikely]]
    return EncodeStatus::BadControl;   // Gen12 fields
  // Thread control: 0 normal, 1 atomic, 2 switch; Gen11 adds 3 "no preempt" (11.8).
  if (inst.thread_control > (g == Generation::Gen11 ? 3 : 2)) [[unlikely]]
    return EncodeStatus::BadControl;
  // Predicate codes: 0 to 13 in Align1, 0 to 7 in Align16 (6.5).
  if (inst.pred_control > (inst.align16 ? 7 : 13)) [[unlikely]]
    return EncodeStatus::BadControl;
  // Quarter control = channel offset / 8, nibble control = (channel offset / 4) mod 2 (5.5).
  if (inst.channel_offset % 4 != 0 || inst.channel_offset >= 32) [[unlikely]]
    return EncodeStatus::BadControl;
  const bool ok = w.put(F::kHwOpcode, opcode) && w.put(F::kAccessMode, inst.align16) && w.put(F::kNoDdClear, inst.no_dd_clear) &&
                  w.put(F::kNoDdCheck, inst.no_dd_check) && w.put(F::kNibControl, (inst.channel_offset / 4) & 1u) &&
                  w.put(F::kQtrControl, inst.channel_offset / 8) && w.put(F::kThreadControl, inst.thread_control) &&
                  w.put(F::kPredControl, inst.pred_control) && w.put(F::kPredInv, inst.pred_inv) && w.put(F::kExecSize, exec_code) &&
                  w.put(F::kDebugControl, inst.debug) && w.put(F::kFlagSubnr, inst.flag_subnr) && w.put(F::kFlagNr, inst.flag_nr) &&
                  w.put(F::kNoMask, inst.no_mask);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

void get_controls(const Word128& word, Instruction& inst) {
  inst.align16 = get_field(word, F::kAccessMode) != 0;
  inst.no_dd_clear = get_field(word, F::kNoDdClear) != 0;
  inst.no_dd_check = get_field(word, F::kNoDdCheck) != 0;
  inst.channel_offset = static_cast<uint8_t>(get_field(word, F::kQtrControl) * 8 + get_field(word, F::kNibControl) * 4);
  inst.thread_control = static_cast<uint8_t>(get_field(word, F::kThreadControl));
  inst.pred_control = static_cast<uint8_t>(get_field(word, F::kPredControl));
  inst.pred_inv = get_field(word, F::kPredInv) != 0;
  inst.exec_size = static_cast<uint8_t>(exec_size_from_code(static_cast<uint8_t>(get_field(word, F::kExecSize))));
  inst.debug = get_field(word, F::kDebugControl) != 0;
  inst.flag_subnr = static_cast<uint8_t>(get_field(word, F::kFlagSubnr));
  inst.flag_nr = static_cast<uint8_t>(get_field(word, F::kFlagNr));
  inst.no_mask = get_field(word, F::kNoMask) != 0;
}

EncodeStatus immediate_bits(const Operand& o, uint64_t& bits) {
  const uint32_t size = type_size(o.type);
  if (size == 8) {
    bits = o.imm;
  } else if (size == 2 && !type_is_vector_immediate(o.type)) {
    if (o.imm > 0xFFFFu) [[unlikely]]
      return EncodeStatus::BadImmediate;
    bits = replicate16(static_cast<uint16_t>(o.imm));
  } else {
    if (o.imm > 0xFFFFFFFFu) [[unlikely]]
      return EncodeStatus::BadImmediate;
    bits = o.imm;
  }
  return EncodeStatus::Ok;
}

EncodeStatus type_code(const DeviceTraits& device, const Operand& o, uint8_t& code) {
  const bool imm = o.file == RegFile::Immediate;
  if (imm ? !immediate_type_supported(device, o.type) : !register_type_supported(device, o.type)) [[unlikely]]
    return EncodeStatus::BadType;
  code = (imm ? immediate_type_code(device.generation, o.type) : register_type_code(device.generation, o.type)).value();
  return EncodeStatus::Ok;
}

EncodeStatus encode_basic(const DeviceTraits& device, Writer& w, const Instruction& inst, bool two_sources) {
  const bool a16 = inst.align16;
  EncodeStatus s;
  // Destination.
  const Operand& d = inst.dst;
  uint8_t file = 0, code = 0;
  if (d.file == RegFile::Immediate || !file_code(d, file)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if ((s = type_code(device, d, code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (!w.put(F::kDstFile, file) || !w.put(F::kDstType, code) || !w.put(F::kDstAddrMode, d.indirect)) [[unlikely]]
    return EncodeStatus::BadOperand;
  const Optional<uint8_t> dhs = hstride_code(d.hstride);
  if (!dhs.has_value() || d.hstride == 0 || (a16 && d.hstride != 1) || !w.put(F::kDstA1Hstride, dhs.value())) [[unlikely]]
    return EncodeStatus::BadRegion;
  if (d.indirect) {
    if (d.subnr > 15 || !w.put(F::kDstAddrSubnr, d.subnr)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = put_addr_imm(w, a16 ? F::kDstA16AddrImm : F::kDstA1AddrImm, F::kDstAddrImmSign, d.addr_imm, a16)) != EncodeStatus::Ok) [[unlikely]]
      return s;
  } else {
    if ((s = check_register(device, d)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (!w.put(F::kDstNr, d.nr)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (a16) {
      if ((d.subnr != 0 && d.subnr != 16) || !w.put(F::kDstA16Subnr, d.subnr >> 4)) [[unlikely]]
        return EncodeStatus::BadOperand;
    } else if (d.subnr > 31 || !w.put(F::kDstA1Subnr, d.subnr)) [[unlikely]] {
      return EncodeStatus::BadOperand;
    }
  }
  if (a16 && !w.put(F::kDstA16Writemask, d.writemask)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if (inst.saturate && !w.put(F::kSaturate, 1)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.acc_wr_control && !w.put(F::kAccWrControl, 1)) [[unlikely]]
    return EncodeStatus::BadControl;

  // Source 0.
  const Operand& s0 = inst.src[0];
  if (!file_code(s0, file)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if ((s = type_code(device, s0, code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (!w.put(F::kSrc0File, file) || !w.put(F::kSrc0Type, code)) [[unlikely]]
    return EncodeStatus::BadOperand;
  const Operand* imm = nullptr;
  if (s0.file == RegFile::Immediate) {
    if (two_sources || s0.negate || s0.abs) [[unlikely]]
      return EncodeStatus::BadImmediate;
    imm = &s0;
    // One-source instruction with a 32-bit immediate: source 1 is ARF and repeats source 0's type (11.2.1).
    if (type_size(s0.type) != 8 && (!w.put(F::kSrc1File, kFileArf) || !w.put(F::kSrc1Type, code))) [[unlikely]]
      return EncodeStatus::BadImmediate;
  } else if ((s = put_source(device, w, kSrc0, s0, a16)) != EncodeStatus::Ok) [[unlikely]] {
    return s;
  }

  if (two_sources) {
    const Operand& s1 = inst.src[1];
    if (!file_code(s1, file)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = type_code(device, s1, code)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (!w.put(F::kSrc1File, file) || !w.put(F::kSrc1Type, code)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (s1.file == RegFile::Immediate) {
      if (s1.negate || s1.abs || type_size(s1.type) == 8) [[unlikely]]
        return EncodeStatus::BadImmediate;
      imm = &s1;
    } else if ((s = put_source(device, w, kSrc1, s1, a16)) != EncodeStatus::Ok) [[unlikely]] {
      return s;
    }
  }
  if (imm) {
    uint64_t bits = 0;
    if ((s = immediate_bits(*imm, bits)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (type_size(imm->type) == 8) {
      if (!w.put(F::kImm64, bits)) [[unlikely]]
        return EncodeStatus::BadImmediate;
    } else if (!w.put(F::kImm32, bits)) [[unlikely]] {
      return EncodeStatus::BadImmediate;
    }
  }
  uint8_t cm = inst.cond_modifier;
  if (inst.op == Mnemonic::Math) {
    if (inst.cond_modifier != 0 || inst.math_function == 0 || inst.math_function > 15) [[unlikely]]
      return EncodeStatus::BadControl;
    cm = inst.math_function;
  }
  if (cm && !w.put(F::kCondModifier, cm)) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

DecodeStatus decode_basic(Generation g, const Word128& word, Instruction& inst, bool two_sources) {
  const bool a16 = inst.align16;
  auto file_of = [](uint64_t code, RegFile& f) {
    switch (code) {
      case kFileArf: f = RegFile::Arf; return true;
      case kFileGrf: f = RegFile::Grf; return true;
      case kFileImm: f = RegFile::Immediate; return true;
      default: return false;
    }
  };
  Operand& d = inst.dst;
  if (!file_of(get_field(word, F::kDstFile), d.file) || d.file == RegFile::Immediate) [[unlikely]]
    return DecodeStatus::BadField;
  const Optional<Type> dt = register_type_from_code(g, static_cast<uint8_t>(get_field(word, F::kDstType)));
  if (!dt.has_value()) [[unlikely]]
    return DecodeStatus::BadType;
  d.type = dt.value();
  d.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, F::kDstA1Hstride))));
  d.indirect = get_field(word, F::kDstAddrMode) != 0;
  if (d.indirect) {
    d.subnr = static_cast<uint8_t>(get_field(word, F::kDstAddrSubnr));
    d.addr_imm = get_addr_imm(word, a16 ? F::kDstA16AddrImm : F::kDstA1AddrImm, F::kDstAddrImmSign, a16);
  } else {
    d.nr = static_cast<uint16_t>(get_field(word, F::kDstNr));
    d.subnr = static_cast<uint8_t>(a16 ? get_field(word, F::kDstA16Subnr) << 4 : get_field(word, F::kDstA1Subnr));
  }
  if (a16) d.writemask = static_cast<uint8_t>(get_field(word, F::kDstA16Writemask));
  inst.saturate = get_field(word, F::kSaturate) != 0;
  inst.acc_wr_control = get_field(word, F::kAccWrControl) != 0;

  Operand& s0 = inst.src[0];
  if (!file_of(get_field(word, F::kSrc0File), s0.file)) [[unlikely]]
    return DecodeStatus::BadField;
  const bool s0_imm = s0.file == RegFile::Immediate;
  const uint8_t s0_code = static_cast<uint8_t>(get_field(word, F::kSrc0Type));
  const Optional<Type> t0 = s0_imm ? immediate_type_from_code(g, s0_code) : register_type_from_code(g, s0_code);
  if (!t0.has_value()) [[unlikely]]
    return DecodeStatus::BadType;
  s0.type = t0.value();
  Operand* imm = nullptr;
  if (s0_imm) {
    imm = &s0;
  } else {
    const DecodeStatus r = get_source(g, word, kSrc0, s0, a16);
    if (r != DecodeStatus::Ok) [[unlikely]]
      return r;
  }
  if (two_sources) {
    Operand& s1 = inst.src[1];
    if (!file_of(get_field(word, F::kSrc1File), s1.file)) [[unlikely]]
      return DecodeStatus::BadField;
    const uint8_t code = static_cast<uint8_t>(get_field(word, F::kSrc1Type));
    const Optional<Type> t1 = s1.file == RegFile::Immediate ? immediate_type_from_code(g, code) : register_type_from_code(g, code);
    if (!t1.has_value()) [[unlikely]]
      return DecodeStatus::BadType;
    s1.type = t1.value();
    if (s1.file == RegFile::Immediate) {
      imm = &s1;
    } else {
      const DecodeStatus r = get_source(g, word, kSrc1, s1, a16);
      if (r != DecodeStatus::Ok) [[unlikely]]
        return r;
    }
  }
  if (imm) {
    const uint32_t size = type_size(imm->type);
    if (size == 8) imm->imm = get_field(word, F::kImm64);
    else if (size == 2 && !type_is_vector_immediate(imm->type)) imm->imm = get_field(word, F::kImm32) & 0xFFFFu;
    else imm->imm = get_field(word, F::kImm32);
  }
  const uint8_t cm = static_cast<uint8_t>(get_field(word, F::kCondModifier));
  if (inst.op == Mnemonic::Math) inst.math_function = cm;
  else inst.cond_modifier = cm;
  return DecodeStatus::Ok;
}

// --- Three sources: Align16 on Gen9, Align1 on Gen11 -------------------------------------------------------------------------------------

struct A16Fields {
  const Field &rep, &swizzle, &subnr, &nr, &extra;
};
const A16Fields kA16[3] = {
    {F::kA16Src0ThreeSrcRepCtrl, F::kA16Src0ThreeSrcSwizzle, F::kA16Src0ThreeSrcSubnr, F::kA16Src0ThreeSrcNr, F::kA16Src0ThreeSrcSubnrExtra},
    {F::kA16Src1ThreeSrcRepCtrl, F::kA16Src1ThreeSrcSwizzle, F::kA16Src1ThreeSrcSubnr, F::kA16Src1ThreeSrcNr, F::kA16Src1ThreeSrcSubnrExtra},
    {F::kA16Src2ThreeSrcRepCtrl, F::kA16Src2ThreeSrcSwizzle, F::kA16Src2ThreeSrcSubnr, F::kA16Src2ThreeSrcNr, F::kA16Src2ThreeSrcSubnrExtra},
};
const Field* const kThreeAbs[3] = {&F::kThreeSrc0Abs, &F::kThreeSrc1Abs, &F::kThreeSrc2Abs};
const Field* const kThreeNeg[3] = {&F::kThreeSrc0Negate, &F::kThreeSrc1Negate, &F::kThreeSrc2Negate};

EncodeStatus encode_three_a16(const DeviceTraits& device, Writer& w, const Instruction& inst) {
  const Generation g = device.generation;
  EncodeStatus s;
  if (!inst.align16) [[unlikely]]
    return EncodeStatus::BadControl;   // three-source instructions are Align16-only before Gen11 (6.2)
  const Optional<uint8_t> src_code = three_source_type_code(g, inst.src[0].type);
  const Optional<uint8_t> dst_code = three_source_type_code(g, inst.dst.type);
  if (!src_code.has_value() || !dst_code.has_value() || !register_type_supported(device, inst.dst.type) ||
      !register_type_supported(device, inst.src[0].type)) [[unlikely]]
    return EncodeStatus::BadType;
  if (inst.dst.file != RegFile::Grf || inst.dst.indirect || (inst.dst.subnr & 3) != 0 || inst.dst.subnr > 31) [[unlikely]]
    return EncodeStatus::BadOperand;
  if ((s = check_register(device, inst.dst)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  bool ok = w.put(F::kThreeSrcType, src_code.value()) && w.put(F::kThreeDstType, dst_code.value()) &&
            w.put(F::kThreeDstWritemask, inst.dst.writemask) && w.put(F::kThreeDstSubnr, inst.dst.subnr >> 2) &&
            w.put(F::kThreeDstNr, inst.dst.nr);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadOperand;
  for (uint32_t i = 0; i < 3; ++i) {
    const Operand& o = inst.src[i];
    if (o.file != RegFile::Grf || o.indirect || (o.subnr & 1) != 0 || o.subnr > 31) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = check_register(device, o)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    // Sources 1 and 2 take the shared type, or HF through their one-bit type field (Gen8 and later).
    if (i > 0 && o.type != inst.src[0].type && o.type != Type::HF) [[unlikely]]
      return EncodeStatus::BadType;
    if (i > 0 && o.type == Type::HF && g < Generation::Gen8) [[unlikely]]
      return EncodeStatus::BadType;
    if (i == 1 && !w.put(F::kThreeSrc1Type, o.type == Type::HF)) [[unlikely]]
      return EncodeStatus::BadType;
    if (i == 2 && !w.put(F::kThreeSrc2Type, o.type == Type::HF)) [[unlikely]]
      return EncodeStatus::BadType;
    const A16Fields& A = kA16[i];
    ok = w.put(A.rep, o.replicate) && w.put(A.swizzle, o.swizzle) && w.put(A.subnr, o.subnr >> 2) && w.put(A.nr, o.nr) &&
         w.put(A.extra, (o.subnr >> 1) & 1u) && w.put(*kThreeAbs[i], o.abs) && w.put(*kThreeNeg[i], o.negate);
    if (!ok) [[unlikely]]
      return EncodeStatus::BadOperand;
  }
  if (inst.saturate && !w.put(F::kSaturate, 1)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.acc_wr_control && !w.put(F::kAccWrControl, 1)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.cond_modifier && !w.put(F::kCondModifier, inst.cond_modifier)) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

DecodeStatus decode_three_a16(Generation g, const Word128& word, Instruction& inst) {
  const Optional<Type> st = three_source_type_from_code(g, static_cast<uint8_t>(get_field(word, F::kThreeSrcType)), false);
  const Optional<Type> dt = three_source_type_from_code(g, static_cast<uint8_t>(get_field(word, F::kThreeDstType)), false);
  if (!st.has_value() || !dt.has_value()) [[unlikely]]
    return DecodeStatus::BadType;
  inst.dst.file = RegFile::Grf;
  inst.dst.type = dt.value();
  inst.dst.writemask = static_cast<uint8_t>(get_field(word, F::kThreeDstWritemask));
  inst.dst.subnr = static_cast<uint8_t>(get_field(word, F::kThreeDstSubnr) << 2);
  inst.dst.nr = static_cast<uint16_t>(get_field(word, F::kThreeDstNr));
  for (uint32_t i = 0; i < 3; ++i) {
    Operand& o = inst.src[i];
    const A16Fields& A = kA16[i];
    o.file = RegFile::Grf;
    o.type = st.value();
    if (i == 1 && get_field(word, F::kThreeSrc1Type)) o.type = Type::HF;
    if (i == 2 && get_field(word, F::kThreeSrc2Type)) o.type = Type::HF;
    o.replicate = get_field(word, A.rep) != 0;
    o.swizzle = static_cast<uint8_t>(get_field(word, A.swizzle));
    o.subnr = static_cast<uint8_t>((get_field(word, A.subnr) << 2) | (get_field(word, A.extra) << 1));
    o.nr = static_cast<uint16_t>(get_field(word, A.nr));
    o.abs = get_field(word, *kThreeAbs[i]) != 0;
    o.negate = get_field(word, *kThreeNeg[i]) != 0;
  }
  inst.saturate = get_field(word, F::kSaturate) != 0;
  inst.acc_wr_control = get_field(word, F::kAccWrControl) != 0;
  inst.cond_modifier = static_cast<uint8_t>(get_field(word, F::kCondModifier));
  return DecodeStatus::Ok;
}

EncodeStatus encode_three_a1(const DeviceTraits& device, Writer& w, const Instruction& inst) {
  const Generation g = device.generation;
  const bool float_exec = type_is_float(inst.dst.type);
  EncodeStatus s;
  auto code_of = [&](const Operand& o, uint8_t& code) {
    if (type_is_float(o.type) != float_exec) return false;
    if (o.file != RegFile::Immediate && !register_type_supported(device, o.type)) return false;
    const Optional<uint8_t> c = three_source_type_code(g, o.type);
    if (!c.has_value()) return false;
    code = c.value();
    return true;
  };
  uint8_t code = 0;
  const Operand& d = inst.dst;
  // Destination: GRF, or an ARF (null or the accumulator); dword-aligned subregister stored / 4; stride 1 or 2.
  if ((d.file != RegFile::Grf && d.file != RegFile::Arf) || d.indirect || (d.subnr & 3) != 0 || d.subnr > 31) [[unlikely]]
    return EncodeStatus::BadOperand;
  if ((s = check_register(device, d)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (!code_of(d, code)) [[unlikely]]
    return EncodeStatus::BadType;
  if (d.hstride != 1 && d.hstride != 2) [[unlikely]]
    return EncodeStatus::BadRegion;
  bool ok = w.put(F::kThreeA1ExecutionType, float_exec) && w.put(F::kThreeA1DstFile, d.file == RegFile::Arf) && w.put(F::kThreeDstType, code) &&
            w.put(F::kThreeA1DstHstride, d.hstride == 2) && w.put(F::kThreeDstSubnr, d.subnr >> 2) && w.put(F::kThreeDstNr, d.nr);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadOperand;
  const Field* const types[3] = {&F::kThreeA1Src0Type, &F::kThreeA1Src1Type, &F::kThreeA1Src2Type};
  const Field* const subnrs[3] = {&F::kThreeA1Src0Subnr, &F::kThreeA1Src1Subnr, &F::kThreeA1Src2Subnr};
  const Field* const nrs[3] = {&F::kThreeA1Src0Nr, &F::kThreeA1Src1Nr, &F::kThreeA1Src2Nr};
  const Field* const hstrides[3] = {&F::kThreeA1Src0Hstride, &F::kThreeA1Src1Hstride, &F::kThreeA1Src2Hstride};
  for (uint32_t i = 0; i < 3; ++i) {
    const Operand& o = inst.src[i];
    if (o.indirect || o.file == RegFile::Mrf) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (!code_of(o, code) || !w.put(*types[i], code)) [[unlikely]]
      return EncodeStatus::BadType;
    if (!w.put(*kThreeAbs[i], o.abs) || !w.put(*kThreeNeg[i], o.negate)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (o.file == RegFile::Immediate) {
      // Sources 0 and 2 may be 16-bit immediates; source 1 never (11.2.1).
      if (i == 1 || o.negate || o.abs || type_size(o.type) != 2 || o.imm > 0xFFFFu) [[unlikely]]
        return EncodeStatus::BadImmediate;
      ok = i == 0 ? w.put(F::kThreeA1Src0File, 1) && w.put(F::kThreeA1Src0Imm, o.imm) : w.put(F::kThreeA1Src2File, 1) && w.put(F::kThreeA1Src2Imm, o.imm);
      if (!ok) [[unlikely]]
        return EncodeStatus::BadImmediate;
      continue;
    }
    // Source 1 may be an ARF (file bit 1); sources 0 and 2 only GRFs.
    if (o.file == RegFile::Arf && i != 1) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (i == 1 && !w.put(F::kThreeA1Src1File, o.file == RegFile::Arf)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = check_register(device, o)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (o.subnr > 31 || !w.put(*subnrs[i], o.subnr) || !w.put(*nrs[i], o.nr)) [[unlikely]]
      return EncodeStatus::BadOperand;
    const Optional<uint8_t> h = hstride_code(o.region.hstride);
    if (!h.has_value() || !w.put(*hstrides[i], h.value())) [[unlikely]]
      return EncodeStatus::BadRegion;
    if (i < 2) {
      const Optional<uint8_t> v = three_source_vstride_code(g, o.region.vstride, type_size(o.type));
      if (!v.has_value() || !w.put(i == 0 ? F::kThreeA1Src0Vstride : F::kThreeA1Src1Vstride, v.value())) [[unlikely]]
        return EncodeStatus::BadRegion;
    }
  }
  if (inst.saturate && !w.put(F::kSaturate, 1)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.acc_wr_control && !w.put(F::kAccWrControl, 1)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.cond_modifier && !w.put(F::kCondModifier, inst.cond_modifier)) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

DecodeStatus decode_three_a1(Generation g, const Word128& word, Instruction& inst) {
  const bool float_exec = get_field(word, F::kThreeA1ExecutionType) != 0;
  Operand& d = inst.dst;
  const Optional<Type> dt = three_source_type_from_code(g, static_cast<uint8_t>(get_field(word, F::kThreeDstType)), float_exec);
  if (!dt.has_value()) [[unlikely]]
    return DecodeStatus::BadType;
  d.type = dt.value();
  d.file = get_field(word, F::kThreeA1DstFile) ? RegFile::Arf : RegFile::Grf;
  d.hstride = get_field(word, F::kThreeA1DstHstride) ? 2 : 1;
  d.subnr = static_cast<uint8_t>(get_field(word, F::kThreeDstSubnr) << 2);
  d.nr = static_cast<uint16_t>(get_field(word, F::kThreeDstNr));
  const Field* const types[3] = {&F::kThreeA1Src0Type, &F::kThreeA1Src1Type, &F::kThreeA1Src2Type};
  const Field* const subnrs[3] = {&F::kThreeA1Src0Subnr, &F::kThreeA1Src1Subnr, &F::kThreeA1Src2Subnr};
  const Field* const nrs[3] = {&F::kThreeA1Src0Nr, &F::kThreeA1Src1Nr, &F::kThreeA1Src2Nr};
  const Field* const hstrides[3] = {&F::kThreeA1Src0Hstride, &F::kThreeA1Src1Hstride, &F::kThreeA1Src2Hstride};
  for (uint32_t i = 0; i < 3; ++i) {
    Operand& o = inst.src[i];
    const Optional<Type> t = three_source_type_from_code(g, static_cast<uint8_t>(get_field(word, *types[i])), float_exec);
    if (!t.has_value()) [[unlikely]]
      return DecodeStatus::BadType;
    o.type = t.value();
    o.abs = get_field(word, *kThreeAbs[i]) != 0;
    o.negate = get_field(word, *kThreeNeg[i]) != 0;
    const bool imm = (i == 0 && get_field(word, F::kThreeA1Src0File)) || (i == 2 && get_field(word, F::kThreeA1Src2File));
    if (imm) {
      o.file = RegFile::Immediate;
      o.imm = get_field(word, i == 0 ? F::kThreeA1Src0Imm : F::kThreeA1Src2Imm);
      continue;
    }
    o.file = (i == 1 && get_field(word, F::kThreeA1Src1File)) ? RegFile::Arf : RegFile::Grf;
    o.subnr = static_cast<uint8_t>(get_field(word, *subnrs[i]));
    o.nr = static_cast<uint16_t>(get_field(word, *nrs[i]));
    o.region.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, *hstrides[i]))));
    o.region.width = 1;
    o.region.vstride = i < 2 ? static_cast<uint8_t>(three_source_vstride_from_code(
                                   g, static_cast<uint8_t>(get_field(word, i == 0 ? F::kThreeA1Src0Vstride : F::kThreeA1Src1Vstride)), type_size(o.type)))
                             : 0;
  }
  inst.saturate = get_field(word, F::kSaturate) != 0;
  inst.acc_wr_control = get_field(word, F::kAccWrControl) != 0;
  inst.cond_modifier = static_cast<uint8_t>(get_field(word, F::kCondModifier));
  return DecodeStatus::Ok;
}

// --- Branches with JIP and UIP (11.6, Gen9 to Gen11 row) ---------------------------------------------------------------------------------

constexpr uint8_t kRegisterCodeD = 1, kImmediateCodeD = 1;   // D is code 1 in both tables on Gen8 to Gen11 (5.4)

EncodeStatus encode_branch(Writer& w, const Instruction& inst) {
  const uint8_t props = properties_of(inst.op);
  if ((inst.jip & 7) != 0 || (inst.uip & 7) != 0 || (!(props & kHasUip) && inst.uip != 0)) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  if ((inst.branch_control && !(props & kBranchControl)) || inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control || inst.align16) [[unlikely]]
    return EncodeStatus::BadControl;
  // Destination null D, source 0 an immediate D, JIP in 127:96 and UIP in 95:64; without UIP, source 1's file is ARF with type D.
  bool ok = w.put(F::kDstFile, kFileArf) && w.put(F::kDstType, kRegisterCodeD) && w.put(F::kDstA1Hstride, 1) && w.put(F::kSrc0File, kFileImm) &&
            w.put(F::kSrc0Type, kImmediateCodeD) && w.put(F::kBranchJip, static_cast<uint32_t>(inst.jip)) && w.put(F::kBranchControl, inst.branch_control);
  if (props & kHasUip) ok = ok && w.put(F::kBranchUip, static_cast<uint32_t>(inst.uip));
  else ok = ok && w.put(F::kBranchSrc1File, kFileArf) && w.put(F::kBranchSrc1Type, kRegisterCodeD);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  return EncodeStatus::Ok;
}

void decode_branch(const Word128& word, Instruction& inst) {
  const uint8_t props = properties_of(inst.op);
  inst.jip = static_cast<int32_t>(static_cast<uint32_t>(get_field(word, F::kBranchJip)));
  inst.uip = (props & kHasUip) ? static_cast<int32_t>(static_cast<uint32_t>(get_field(word, F::kBranchUip))) : 0;
  inst.branch_control = (props & kBranchControl) && get_field(word, F::kBranchControl) != 0;
  inst.dst = null_operand(Type::D);
}

// --- JMPI (11.6, Gen9 to Gen11 row) ----------------------------------------------------------------------------------------------------
//
// Destination ip:UD, source 0 ip:UD <4;1,0>, source 1 the distance in bytes from the next instruction: an immediate D or a GRF of type D.

EncodeStatus encode_jmpi(const DeviceTraits& device, Writer& w, const Instruction& inst) {
  const Generation g = device.generation;
  if (inst.uip != 0) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  if (inst.branch_control || inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control || inst.align16) [[unlikely]]
    return EncodeStatus::BadControl;
  Instruction x = inst;
  x.dst = ip_destination();
  x.src[0] = ip_source();
  x.jip = 0;
  if (inst.src[0].file == RegFile::Grf) {
    if (!jmpi_register_ok(g, inst.src[0])) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (inst.jip != 0) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
    x.src[1] = inst.src[0];
  } else {
    if (!(inst.src[0] == Operand{})) [[unlikely]]
      return EncodeStatus::BadOperand;
    int32_t stored = 0;
    if (!jmpi_stored_distance(g, inst.jip, stored)) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
    x.src[1] = immediate(Type::D, static_cast<uint32_t>(stored));
  }
  return encode_basic(device, w, x, true);
}

DecodeStatus decode_jmpi(Generation g, const Word128& word, Instruction& inst) {
  const DecodeStatus r = decode_basic(g, word, inst, true);
  if (r != DecodeStatus::Ok) [[unlikely]]
    return r;
  if (!same_register(inst.dst, ip_destination(), true) || !same_register(inst.src[0], ip_source(), false) || inst.saturate ||
      inst.cond_modifier != 0 || inst.acc_wr_control || inst.align16) [[unlikely]]
    return DecodeStatus::BadField;
  const Operand s1 = inst.src[1];
  inst.dst = Operand{};
  inst.src[0] = inst.src[1] = Operand{};
  if (s1.file == RegFile::Immediate && s1.type == Type::D) {
    if (!jmpi_target_from_stored(g, static_cast<int32_t>(static_cast<uint32_t>(s1.imm)), inst.jip)) [[unlikely]]
      return DecodeStatus::BadField;
    return DecodeStatus::Ok;
  }
  if (!jmpi_register_ok(g, s1)) [[unlikely]]
    return DecodeStatus::BadField;
  inst.src[0] = s1;
  return DecodeStatus::Ok;
}

// --- CALL, CALLA, RET, BRD, BRC (11.6, Gen9 to Gen11 row) -------------------------------------------------------------------------------
//
// Operands from subroutine_wire(); BRC's UIP in bits 95:64. A BRD keeps there what every one-source immediate has: source 1 written as ARF
// with source 0's type (11.2.1), which the decoder does not read back.

EncodeStatus encode_subroutine(const DeviceTraits& device, Writer& w, const Instruction& inst) {
  SubroutineWire wire;
  EncodeStatus s = subroutine_wire(device.generation, false, inst, wire);
  if (s != EncodeStatus::Ok) [[unlikely]]
    return s;
  if ((s = encode_basic(device, w, wire.x, wire.two_sources)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (inst.op == Mnemonic::Brc && wire.immediate && !w.put(F::kBranchUip, static_cast<uint32_t>(wire.uip_stored))) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  return EncodeStatus::Ok;
}

DecodeStatus decode_subroutine(Generation g, const Word128& word, Instruction& inst) {
  const DecodeStatus r = decode_basic(g, word, inst, inst.op == Mnemonic::Call || inst.op == Mnemonic::Calla);
  if (r != DecodeStatus::Ok) [[unlikely]]
    return r;
  int32_t uip = 0;
  if (is_diverge_branch(inst.op) && inst.src[0].file == RegFile::Immediate) {
    if (inst.op == Mnemonic::Brc) uip = static_cast<int32_t>(static_cast<uint32_t>(get_field(word, F::kBranchUip)));
  }
  return subroutine_logical(g, false, uip, inst);
}

// --- SEND, SENDC, SENDS, SENDSC (11.10.1 to 11.10.3) ----------------------------------------------------------------------------------
//
// Both forms keep the SFID in bits 27:24, the descriptor in 126:96 (or a0.0, marked by bit 77) and EOT in bit 127. The one-block SEND is
// laid out as a two-source instruction whose source 1 is the descriptor; its extended descriptor shares bits with the operand fields, so
// only bits 31:28 (in the source 1 type field, 94:91) and 19:16 (in the low source 0 subregister bits, 67:64) can be stored, source 0 has
// subregister 0, and a register extended descriptor is refused (IGA: "unary send forbids register ExDesc"). The split SENDS has its own
// operand fields: one-bit files, register numbers, 16-byte subregisters for the destination and source 0, no source types.

const Field kSendExHi{1, {{94, 91}}};      // SEND: ex_desc[31:28]
const Field kSendExLo{1, {{67, 64}}};      // SEND: ex_desc[19:16]
const Field kSendsExHi{1, {{95, 80}}};     // SENDS: ex_desc[31:16]
const Field kSendsExMlen{1, {{67, 64}}};   // SENDS: ex_desc[9:6]
const Field kSendsExReg{1, {{82, 80}}};    // SENDS: the a0 subregister of a register extended descriptor, in dwords
constexpr uint32_t kSendExMask = 0xF00F0000u;
constexpr uint32_t kSendsExMask = 0xFFFF03C0u;

bool is_split(Mnemonic m) { return m == Mnemonic::Sends || m == Mnemonic::Sendsc; }

bool null_or_grf(const Operand& o) { return o.file == RegFile::Grf || (o.file == RegFile::Arf && o.nr == arf::kNull); }

EncodeStatus put_message(Writer& w, const SendFields& m) {
  if (!w.put(F::kSendEot, m.eot) || !w.put(F::kSendSfid, m.sfid) || !w.put(F::kSendDescIsReg, m.desc_is_reg) || !w.put(F::kSendDescImm, m.desc)) [[unlikely]]
    return EncodeStatus::BadImmediate;
  return EncodeStatus::Ok;
}

void get_message(const Word128& word, SendFields& m) {
  m.eot = get_field(word, F::kSendEot) != 0;
  m.sfid = static_cast<uint8_t>(get_field(word, F::kSendSfid));
  m.desc_is_reg = get_field(word, F::kSendDescIsReg) != 0;
  m.desc = static_cast<uint32_t>(get_field(word, F::kSendDescImm));
}

EncodeStatus encode_send(const DeviceTraits& device, Writer& w, const Instruction& inst) {
  const SendFields& m = inst.send;
  const Operand& d = inst.dst;
  const Operand& s0 = inst.src[0];
  EncodeStatus s;
  if (inst.align16) [[unlikely]]
    return EncodeStatus::BadControl;
  if ((s = put_message(w, m)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (is_split(inst.op)) {
    const Operand& s1 = inst.src[1];
    if (!null_or_grf(d) || s0.file != RegFile::Grf || !null_or_grf(s1)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((d.subnr != 0 && d.subnr != 16) || (s0.subnr != 0 && s0.subnr != 16) || s1.subnr != 0) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = check_register(device, d)) != EncodeStatus::Ok || (s = check_register(device, s0)) != EncodeStatus::Ok ||
        (s = check_register(device, s1)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    uint8_t code = 0;
    if ((s = type_code(device, d, code)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    bool ok = w.put(F::kSendsDstFile, d.file == RegFile::Grf) && w.put(F::kSendsDstType, code) && w.put(F::kSendsDstNr, d.nr) &&
              w.put(F::kSendsDstSubnr, d.subnr >> 4) && w.put(F::kSendsSrc0Nr, s0.nr) && w.put(F::kSendsSrc0Subnr, s0.subnr >> 4) &&
              w.put(F::kSendsSrc1File, s1.file == RegFile::Grf) && w.put(F::kSendsSrc1Nr, s1.nr);
    if (!ok) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (m.ex_desc_is_reg) {
      ok = w.put(F::kSendExDescIsReg, 1) && w.put(kSendsExReg, m.ex_desc_subnr / 4u);
    } else {
      if ((m.ex_desc & ~kSendsExMask) != 0) [[unlikely]]
        return EncodeStatus::BadImmediate;
      ok = w.put(kSendsExHi, m.ex_desc >> 16) && w.put(kSendsExMlen, (m.ex_desc >> 6) & 0xFu);
    }
    if (!ok) [[unlikely]]
      return EncodeStatus::BadImmediate;
    return EncodeStatus::Ok;
  }
  // One block.
  if (!null_or_grf(d) || s0.file != RegFile::Grf || !(inst.src[1] == Operand{}) || d.subnr != 0 || s0.subnr != 0) [[unlikely]]
    return EncodeStatus::BadOperand;
  if (m.ex_desc_is_reg) [[unlikely]]
    return EncodeStatus::BadControl;
  if ((m.ex_desc & ~kSendExMask) != 0) [[unlikely]]
    return EncodeStatus::BadImmediate;
  if ((s = check_register(device, d)) != EncodeStatus::Ok || (s = check_register(device, s0)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  uint8_t dcode = 0, scode = 0;
  if ((s = type_code(device, d, dcode)) != EncodeStatus::Ok || (s = type_code(device, s0, scode)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  const Optional<uint8_t> dhs = hstride_code(d.hstride);
  if (!dhs.has_value() || d.hstride == 0) [[unlikely]]
    return EncodeStatus::BadRegion;
  bool ok = w.put(F::kDstFile, d.file == RegFile::Grf ? kFileGrf : kFileArf) && w.put(F::kDstType, dcode) && w.put(F::kDstA1Hstride, dhs.value()) &&
            w.put(F::kDstNr, d.nr) && w.put(F::kSrc0File, kFileGrf) && w.put(F::kSrc0Type, scode) && w.put(F::kSrc0SrcNr, s0.nr) &&
            w.put(F::kSrc1File, m.desc_is_reg ? kFileArf : kFileImm);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadOperand;
  const Optional<uint8_t> v = vstride_code(device.generation, s0.region.vstride);
  const Optional<uint8_t> wd = width_code(s0.region.width);
  const Optional<uint8_t> h = hstride_code(s0.region.hstride);
  if (!v.has_value() || !wd.has_value() || !h.has_value() || s0.region.vstride == kVxH) [[unlikely]]
    return EncodeStatus::BadRegion;
  ok = w.put(F::kSrc0SrcVstride, v.value()) && w.put(F::kSrc0SrcA1Width, wd.value()) && w.put(F::kSrc0SrcA1Hstride, h.value()) &&
       w.put(kSendExHi, m.ex_desc >> 28) && w.put(kSendExLo, (m.ex_desc >> 16) & 0xFu);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadRegion;
  return EncodeStatus::Ok;
}

DecodeStatus decode_send(const DeviceTraits& device, const Word128& word, Instruction& inst) {
  const Generation g = device.generation;
  SendFields& m = inst.send;
  if (inst.align16 || get_field(word, F::kSaturate) != 0 || get_field(word, F::kAccWrControl) != 0) [[unlikely]]
    return DecodeStatus::BadField;
  get_message(word, m);
  if (m.desc_is_reg && (m.desc & (g == Generation::Gen9 ? ~0x60000000u : ~0u)) != 0) [[unlikely]]
    return DecodeStatus::BadField;
  Operand& d = inst.dst;
  Operand& s0 = inst.src[0];
  Operand& s1 = inst.src[1];
  if (is_split(inst.op)) {
    // Bits no field of the split form uses: the indirect controls and the one-block form's region and modifiers.
    if (get_field(word, F::kSendsDstAddrMode) != 0 || get_field(word, F::kSendsSrc0AddrMode) != 0 || get_field(word, F::kSendsDstAddrImmSign) != 0 ||
        get_field(word, F::kSendsSrc0AddrImmSign) != 0) [[unlikely]]
      return DecodeStatus::BadField;
    d.file = get_field(word, F::kSendsDstFile) ? RegFile::Grf : RegFile::Arf;
    const Optional<Type> dt = register_type_from_code(g, static_cast<uint8_t>(get_field(word, F::kSendsDstType)));
    if (!dt.has_value()) [[unlikely]]
      return DecodeStatus::BadType;
    d.type = dt.value();
    d.nr = static_cast<uint16_t>(get_field(word, F::kSendsDstNr));
    d.subnr = static_cast<uint8_t>(get_field(word, F::kSendsDstSubnr) << 4);
    s0.file = RegFile::Grf;
    s0.nr = static_cast<uint16_t>(get_field(word, F::kSendsSrc0Nr));
    s0.subnr = static_cast<uint8_t>(get_field(word, F::kSendsSrc0Subnr) << 4);
    s1.file = get_field(word, F::kSendsSrc1File) ? RegFile::Grf : RegFile::Arf;
    s1.nr = static_cast<uint16_t>(get_field(word, F::kSendsSrc1Nr));
    if (!null_or_grf(d) || !null_or_grf(s1) || (d.file == RegFile::Arf && d.subnr != 0)) [[unlikely]]
      return DecodeStatus::BadField;
    m.ex_desc_is_reg = get_field(word, F::kSendExDescIsReg) != 0;
    if (m.ex_desc_is_reg) {
      m.ex_desc_subnr = static_cast<uint8_t>(get_field(word, kSendsExReg) * 4);
      if ((get_field(word, kSendsExHi) & ~uint64_t(7)) != 0 || get_field(word, kSendsExMlen) != 0) [[unlikely]]
        return DecodeStatus::BadField;
    } else {
      m.ex_desc = static_cast<uint32_t>((get_field(word, kSendsExHi) << 16) | (get_field(word, kSendsExMlen) << 6));
    }
    return DecodeStatus::Ok;
  }
  // One block: destination and source 0 as in a two-source instruction, without modifiers or address modes.
  if (get_field(word, F::kDstAddrMode) != 0 || get_field(word, F::kSrc0SrcAddressMode) != 0 || get_field(word, F::kSrc0SrcNegate) != 0 ||
      get_field(word, F::kDstAddrImmSign) != 0 || get_field(word, F::kSrc0AddrImmSign) != 0) [[unlikely]]
    return DecodeStatus::BadField;
  const uint64_t dfile = get_field(word, F::kDstFile), sfile = get_field(word, F::kSrc0File), dscfile = get_field(word, F::kSrc1File);
  if ((dfile != kFileGrf && dfile != kFileArf) || sfile != kFileGrf || dscfile != (m.desc_is_reg ? kFileArf : kFileImm)) [[unlikely]]
    return DecodeStatus::BadField;
  d.file = dfile == kFileGrf ? RegFile::Grf : RegFile::Arf;
  const Optional<Type> dt = register_type_from_code(g, static_cast<uint8_t>(get_field(word, F::kDstType)));
  const Optional<Type> st = register_type_from_code(g, static_cast<uint8_t>(get_field(word, F::kSrc0Type)));
  if (!dt.has_value() || !st.has_value()) [[unlikely]]
    return DecodeStatus::BadType;
  d.type = dt.value();
  d.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, F::kDstA1Hstride))));
  d.nr = static_cast<uint16_t>(get_field(word, F::kDstNr));
  if (get_field(word, F::kDstA1Subnr) != 0 || d.hstride == 0 || (d.file == RegFile::Arf && d.nr != arf::kNull)) [[unlikely]]
    return DecodeStatus::BadField;
  s0.file = RegFile::Grf;
  s0.type = st.value();
  s0.nr = static_cast<uint16_t>(get_field(word, F::kSrc0SrcNr));
  if (word.bit(68)) [[unlikely]]
    return DecodeStatus::BadField;   // source 0 subregister bit 4 (bits 3:0 are the extended descriptor's)
  const Optional<uint32_t> v = vstride_from_code(g, static_cast<uint8_t>(get_field(word, F::kSrc0SrcVstride)));
  const uint32_t wd = width_from_code(static_cast<uint8_t>(get_field(word, F::kSrc0SrcA1Width)));
  if (!v.has_value() || v.value() == kVxH || wd == 0) [[unlikely]]
    return DecodeStatus::BadRegion;
  s0.region = Region{static_cast<uint8_t>(v.value()), static_cast<uint8_t>(wd),
                     static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, F::kSrc0SrcA1Hstride))))};
  m.ex_desc = static_cast<uint32_t>((get_field(word, kSendExHi) << 28) | (get_field(word, kSendExLo) << 16));
  return DecodeStatus::Ok;
}

}  // namespace

EncodeStatus encode_prexe(const DeviceTraits& device, const Instruction& inst, Word128& out) {
  uint8_t opcode = 0, exec_code = 0;
  EncodeStatus s = common_checks(device, inst, opcode, exec_code);
  if (s != EncodeStatus::Ok) [[unlikely]]
    return s;
  Writer w{out};
  if ((s = put_controls(device, w, inst, opcode, exec_code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  switch (format_of(inst.op)) {
    case Format::OneSource:
      return encode_basic(device, w, inst, false);
    case Format::TwoSources:
      return encode_basic(device, w, inst, true);
    case Format::ThreeSources:
      return device.generation >= Generation::Gen11 ? encode_three_a1(device, w, inst) : encode_three_a16(device, w, inst);
    case Format::BranchOneSource:
    case Format::BranchTwoSources:
      if (inst.op == Mnemonic::Jmpi) return encode_jmpi(device, w, inst);
      if (is_call_family(inst.op) || is_diverge_branch(inst.op)) return encode_subroutine(device, w, inst);
      if (!branch_with_offsets(inst.op)) [[unlikely]]
        return EncodeStatus::NotSupportedYet;
      return encode_branch(w, inst);
    case Format::Nop:
    case Format::Illegal:
      return EncodeStatus::Ok;
    case Format::Dpas:
      return EncodeStatus::NotInGeneration;
    case Format::Send:
      return encode_send(device, w, inst);
  }
  return EncodeStatus::NotSupportedYet;
}

DecodeStatus decode_prexe(const DeviceTraits& device, const Word128& word, Instruction& out) {
  const Generation g = device.generation;
  const Optional<Mnemonic> m = mnemonic_of(g, static_cast<uint8_t>(get_field(word, F::kHwOpcode)));
  if (!m.has_value()) [[unlikely]]
    return DecodeStatus::UnknownOpcode;
  out.op = m.value();
  get_controls(word, out);
  switch (format_of(out.op)) {
    case Format::OneSource:
      return decode_basic(g, word, out, false);
    case Format::TwoSources:
      return decode_basic(g, word, out, true);
    case Format::ThreeSources:
      return g >= Generation::Gen11 ? decode_three_a1(g, word, out) : decode_three_a16(g, word, out);
    case Format::BranchOneSource:
    case Format::BranchTwoSources:
      if (out.op == Mnemonic::Jmpi) return decode_jmpi(g, word, out);
      if (is_call_family(out.op) || is_diverge_branch(out.op)) return decode_subroutine(g, word, out);
      if (!branch_with_offsets(out.op)) [[unlikely]]
        return DecodeStatus::NotSupportedYet;
      decode_branch(word, out);
      return DecodeStatus::Ok;
    case Format::Nop:
    case Format::Illegal:
      return DecodeStatus::Ok;
    case Format::Dpas:
      return DecodeStatus::UnknownOpcode;
    case Format::Send:
      return decode_send(device, word, out);
  }
  return DecodeStatus::NotSupportedYet;
}

}  // namespace hardware::intel_eu::detail
