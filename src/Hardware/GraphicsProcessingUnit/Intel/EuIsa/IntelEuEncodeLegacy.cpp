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

// Native encoding and decoding for Gen4, G45, Gen5, Gen6, Gen7, Gen7.5 and Gen8 (docs/Hardware/Intel/ExecutionUnitIsa.md 11.1, 11.2.1,
// 11.3, 11.6; field positions from the Gen4-to-Gen8 tables of the Encoding companion, one column per generation). Checklist items C5,
// C10 (Align16 Gen6 to Gen8), C11, C12, C13.
//
// Register-indirect immediates (Encoding companion, after the Gen4-to-Gen8 table): before Gen8 ten bits directly below the address
// subregister (57:48, 73:64, 105:96); on Gen8 nine bits there plus a sign bit (47, 95, 121), and in Align16 mode bits 8:4 of the immediate
// in the top five of those nine bits. Align16 register-indirect operands before Gen8, whose layout no source gives, are refused.

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstructionInternal.hpp"

namespace hardware::intel_eu::detail {

namespace {

namespace L = fields::legacy;
using fields::LegacyColumn;
using fields::LegacyField;

constexpr uint8_t kFileArf = 0, kFileGrf = 1, kFileMrf = 2, kFileImm = 3;

struct Ctx {
  Generation g;
  LegacyColumn col;
  bool gen8;
  const Field& operator()(const LegacyField& f) const { return f.at(col); }
};

Ctx context(Generation g) { return Ctx{g, generation_info(g).legacy_column, g == Generation::Gen8}; }

bool file_code(Generation g, const Operand& o, bool destination, uint8_t& code) {
  switch (o.file) {
    case RegFile::Arf: code = kFileArf; return true;
    case RegFile::Grf: code = kFileGrf; return true;
    case RegFile::Immediate: code = kFileImm; return !destination;
    case RegFile::Mrf: code = kFileMrf; return destination && has_message_registers(g);
  }
  return false;
}

bool file_of(uint64_t code, RegFile& f) {
  switch (code) {
    case kFileArf: f = RegFile::Arf; return true;
    case kFileGrf: f = RegFile::Grf; return true;
    case kFileMrf: f = RegFile::Mrf; return true;
    default: f = RegFile::Immediate; return true;
  }
}

EncodeStatus check_register(const DeviceTraits& device, const Operand& o) {
  const Generation g = device.generation;
  if (o.file == RegFile::Mrf) {
    // m0 to m15; bit 7 is COMPR4 on Gen4 and Gen5 (11.2.1).
    const uint32_t m = o.nr & 0x7Fu;
    const bool compr4 = (o.nr & 0x80u) != 0;
    if (o.nr > 255 || m > 15 || (compr4 && g > Generation::Gen5)) [[unlikely]]
      return EncodeStatus::BadOperand;
    return EncodeStatus::Ok;
  }
  if (o.nr > 255 || (o.file == RegFile::Grf && o.nr >= register_limit(g, device.registers_per_thread))) [[unlikely]]
    return EncodeStatus::BadOperand;
  return EncodeStatus::Ok;
}

// The register-indirect immediate: 10 bits directly below the address subregister before Gen8, 9 bits plus a sign bit from Gen8.
struct Indirect {
  Field low;
  Field sign;
  uint32_t shift;   // 4 in Gen8 Align16 mode: the field holds bits 8:4 of the immediate
};
Indirect indirect_fields(const Ctx& c, const Field& ia_subreg, uint32_t operand_base, uint32_t gen8_sign_bit, bool a16) {
  Indirect r;
  const uint32_t sub_lo = ia_subreg.parts[0].lo;
  r.shift = a16 ? 4 : 0;
  r.low.count = 1;
  r.low.parts[0] = {static_cast<uint8_t>(c.gen8 ? operand_base + 8 : sub_lo - 1), static_cast<uint8_t>(operand_base + r.shift)};
  if (c.gen8) {
    r.sign.count = 1;
    r.sign.parts[0] = {static_cast<uint8_t>(gen8_sign_bit), static_cast<uint8_t>(gen8_sign_bit)};
  }
  return r;
}

EncodeStatus put_addr_imm(Writer& w, const Indirect& f, int32_t imm) {
  if (imm < -512 || imm > 511 || (imm & ((1 << f.shift) - 1)) != 0) [[unlikely]]
    return EncodeStatus::BadOperand;
  const uint32_t raw = static_cast<uint32_t>(imm) & 0x3FFu;
  const bool ok = f.sign.present() ? w.put(f.low, (raw & 0x1FFu) >> f.shift) && w.put(f.sign, raw >> 9) : w.put(f.low, raw);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadOperand;
  return EncodeStatus::Ok;
}

int16_t get_addr_imm(const Word128& word, const Indirect& f) {
  const uint64_t raw = f.sign.present() ? (get_field(word, f.sign) << 9) | (get_field(word, f.low) << f.shift) : get_field(word, f.low);
  return static_cast<int16_t>(sign_extend(raw, 10));
}

struct SourceFields {
  const LegacyField &file, &type, &nr, &a1_subnr, &a16_subnr, &hstride, &width, &vstride, &mode, &neg, &abs, &ia_subnr, &swz_x, &swz_y, &swz_z, &swz_w;
  uint32_t operand_base, sign_bit;
};
const SourceFields kSrc0{L::kSrc0RegFile, L::kSrc0RegHwType, L::kSrc0DaRegNr, L::kSrc0Da1SubregNr, L::kSrc0Da16SubregNr, L::kSrc0Hstride,
                         L::kSrc0Width,   L::kSrc0Vstride,   L::kSrc0AddressMode, L::kSrc0Negate, L::kSrc0Abs, L::kSrc0IaSubregNr,
                         L::kSrc0Da16SwizX, L::kSrc0Da16SwizY, L::kSrc0Da16SwizZ, L::kSrc0Da16SwizW, 64, 95};
const SourceFields kSrc1{L::kSrc1RegFile, L::kSrc1RegHwType, L::kSrc1DaRegNr, L::kSrc1Da1SubregNr, L::kSrc1Da16SubregNr, L::kSrc1Hstride,
                         L::kSrc1Width,   L::kSrc1Vstride,   L::kSrc1AddressMode, L::kSrc1Negate, L::kSrc1Abs, L::kSrc1IaSubregNr,
                         L::kSrc1Da16SwizX, L::kSrc1Da16SwizY, L::kSrc1Da16SwizZ, L::kSrc1Da16SwizW, 96, 121};

EncodeStatus put_source(const DeviceTraits& device, const Ctx& c, Writer& w, const SourceFields& S, const Operand& o, bool a16) {
  EncodeStatus s;
  if (!w.put(c(S.abs), o.abs) || !w.put(c(S.neg), o.negate) || !w.put(c(S.mode), o.indirect)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if (o.indirect) {
    if (a16 && !c.gen8) [[unlikely]]
      return EncodeStatus::NotSupportedYet;   // Align16 register-indirect before Gen8: layout not given
    if (!w.put(c(S.ia_subnr), o.subnr)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = put_addr_imm(w, indirect_fields(c, c(S.ia_subnr), S.operand_base, S.sign_bit, a16), o.addr_imm)) != EncodeStatus::Ok) [[unlikely]]
      return s;
  } else {
    if ((s = check_register(device, o)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (!w.put(c(S.nr), o.nr)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (a16) {
      if ((o.subnr != 0 && o.subnr != 16) || !w.put(c(S.a16_subnr), o.subnr >> 4)) [[unlikely]]
        return EncodeStatus::BadOperand;
    } else if (o.subnr > 31 || !w.put(c(S.a1_subnr), o.subnr)) [[unlikely]] {
      return EncodeStatus::BadOperand;
    }
  }
  const Optional<uint8_t> v = vstride_code(c.g, o.region.vstride);
  if (!v.has_value() || !w.put(c(S.vstride), v.value())) [[unlikely]]
    return EncodeStatus::BadRegion;
  if (a16) {
    // Vertical stride 0 or 4, and 2 from Gen7.5 for 64-bit types (6.2).
    const bool ok = o.region.vstride == 0 || o.region.vstride == 4 || (o.region.vstride == 2 && c.g >= Generation::Gen7_5);
    if (!ok || !w.put(c(S.swz_x), o.swizzle & 3u) || !w.put(c(S.swz_y), (o.swizzle >> 2) & 3u) || !w.put(c(S.swz_z), (o.swizzle >> 4) & 3u) ||
        !w.put(c(S.swz_w), (o.swizzle >> 6) & 3u)) [[unlikely]]
      return EncodeStatus::BadRegion;
    return EncodeStatus::Ok;
  }
  const Optional<uint8_t> wd = width_code(o.region.width);
  const Optional<uint8_t> h = hstride_code(o.region.hstride);
  if (!wd.has_value() || !h.has_value() || !w.put(c(S.width), wd.value()) || !w.put(c(S.hstride), h.value())) [[unlikely]]
    return EncodeStatus::BadRegion;
  return EncodeStatus::Ok;
}

DecodeStatus get_source(const Ctx& c, const Word128& word, const SourceFields& S, Operand& o, bool a16) {
  o.abs = get_field(word, c(S.abs)) != 0;
  o.negate = get_field(word, c(S.neg)) != 0;
  o.indirect = get_field(word, c(S.mode)) != 0;
  if (o.indirect) {
    if (a16 && !c.gen8) [[unlikely]]
      return DecodeStatus::NotSupportedYet;
    o.subnr = static_cast<uint8_t>(get_field(word, c(S.ia_subnr)));
    o.addr_imm = get_addr_imm(word, indirect_fields(c, c(S.ia_subnr), S.operand_base, S.sign_bit, a16));
  } else {
    o.nr = static_cast<uint16_t>(get_field(word, c(S.nr)));
    o.subnr = static_cast<uint8_t>(a16 ? get_field(word, c(S.a16_subnr)) << 4 : get_field(word, c(S.a1_subnr)));
  }
  const Optional<uint32_t> v = vstride_from_code(c.g, static_cast<uint8_t>(get_field(word, c(S.vstride))));
  if (!v.has_value()) [[unlikely]]
    return DecodeStatus::BadRegion;
  o.region.vstride = static_cast<uint8_t>(v.value());
  if (a16) {
    o.swizzle = static_cast<uint8_t>(get_field(word, c(S.swz_x)) | (get_field(word, c(S.swz_y)) << 2) | (get_field(word, c(S.swz_z)) << 4) |
                                     (get_field(word, c(S.swz_w)) << 6));
    o.region.width = 1;
    o.region.hstride = 0;
    return DecodeStatus::Ok;
  }
  const uint32_t wd = width_from_code(static_cast<uint8_t>(get_field(word, c(S.width))));
  if (wd == 0) [[unlikely]]
    return DecodeStatus::BadRegion;
  o.region.width = static_cast<uint8_t>(wd);
  o.region.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, c(S.hstride)))));
  return DecodeStatus::Ok;
}

// The two bits 13:12 (and the Gen7/Gen8 nibble bit): compression control on Gen4 to Gen6, quarter and nibble control from Gen7 (5.5).
EncodeStatus put_channel_control(const Ctx& c, Writer& w, const Instruction& inst, const LegacyField& qtr, const LegacyField& nib) {
  if (c.g <= Generation::Gen6) {
    if (inst.channel_offset != 0 || inst.compression > 2 || (inst.compression == 2 && inst.exec_size != 16)) [[unlikely]]
      return EncodeStatus::BadControl;
    if (!w.put(c(qtr), inst.compression)) [[unlikely]]
      return EncodeStatus::BadControl;
    return EncodeStatus::Ok;
  }
  if (inst.compression != 0 || inst.channel_offset % 4 != 0 || inst.channel_offset >= 32) [[unlikely]]
    return EncodeStatus::BadControl;
  if (!w.put(c(qtr), inst.channel_offset / 8) || !w.put(c(nib), (inst.channel_offset / 4) & 1u)) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

void get_channel_control(const Ctx& c, const Word128& word, Instruction& inst, const LegacyField& qtr, const LegacyField& nib) {
  const uint8_t q = static_cast<uint8_t>(get_field(word, c(qtr)));
  if (c.g <= Generation::Gen6) inst.compression = q;
  else inst.channel_offset = static_cast<uint8_t>(q * 8 + get_field(word, c(nib)) * 4);
}

EncodeStatus put_controls(const Ctx& c, Writer& w, const Instruction& inst, uint8_t opcode, uint8_t exec_code) {
  if (inst.atomic || inst.swsb != 0) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.thread_control > 2 || inst.pred_control > (inst.align16 ? 7 : 13)) [[unlikely]]
    return EncodeStatus::BadControl;
  // The accumulator write control bit exists from Gen6 (on G45 and Gen5 bit 28 is "mask control ex", which this encoder leaves 0).
  if (inst.acc_wr_control && c.g < Generation::Gen6) [[unlikely]]
    return EncodeStatus::BadControl;
  const bool ok = w.put(c(L::kHwOpcode), opcode) && w.put(c(L::kAccessMode), inst.align16) && w.put(c(L::kNoDdClear), inst.no_dd_clear) &&
                  w.put(c(L::kNoDdCheck), inst.no_dd_check) && w.put(c(L::kThreadControl), inst.thread_control) &&
                  w.put(c(L::kPredControl), inst.pred_control) && w.put(c(L::kPredInv), inst.pred_inv) && w.put(c(L::kExecSize), exec_code) &&
                  w.put(c(L::kDebugControl), inst.debug) && w.put(c(L::kMaskControl), inst.no_mask) && w.put(c(L::kFlagSubregNr), inst.flag_subnr) &&
                  w.put(c(L::kFlagRegNr), inst.flag_nr);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadControl;
  return put_channel_control(c, w, inst, L::kQtrControl, L::kNibControl);
}

void get_controls(const Ctx& c, const Word128& word, Instruction& inst) {
  inst.align16 = get_field(word, c(L::kAccessMode)) != 0;
  inst.no_dd_clear = get_field(word, c(L::kNoDdClear)) != 0;
  inst.no_dd_check = get_field(word, c(L::kNoDdCheck)) != 0;
  inst.thread_control = static_cast<uint8_t>(get_field(word, c(L::kThreadControl)));
  inst.pred_control = static_cast<uint8_t>(get_field(word, c(L::kPredControl)));
  inst.pred_inv = get_field(word, c(L::kPredInv)) != 0;
  inst.exec_size = static_cast<uint8_t>(exec_size_from_code(static_cast<uint8_t>(get_field(word, c(L::kExecSize)))));
  inst.debug = get_field(word, c(L::kDebugControl)) != 0;
  inst.no_mask = get_field(word, c(L::kMaskControl)) != 0;
  inst.flag_subnr = static_cast<uint8_t>(get_field(word, c(L::kFlagSubregNr)));
  inst.flag_nr = static_cast<uint8_t>(get_field(word, c(L::kFlagRegNr)));
  get_channel_control(c, word, inst, L::kQtrControl, L::kNibControl);
}

EncodeStatus type_code(const DeviceTraits& device, const Operand& o, uint8_t& code) {
  const bool imm = o.file == RegFile::Immediate;
  if (imm ? !immediate_type_supported(device, o.type) : !register_type_supported(device, o.type)) [[unlikely]]
    return EncodeStatus::BadType;
  code = (imm ? immediate_type_code(device.generation, o.type) : register_type_code(device.generation, o.type)).value();
  return EncodeStatus::Ok;
}

const Field kImm32{1, {{127, 96}}};
const Field kImm64{1, {{127, 64}}};

EncodeStatus encode_basic(const DeviceTraits& device, const Ctx& c, Writer& w, const Instruction& inst, bool two_sources) {
  const bool a16 = inst.align16;
  EncodeStatus s;
  const Operand& d = inst.dst;
  uint8_t file = 0, code = 0;
  if (!file_code(c.g, d, true, file)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if ((s = type_code(device, d, code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (!w.put(c(L::kDstRegFile), file) || !w.put(c(L::kDstRegHwType), code) || !w.put(c(L::kDstAddressMode), d.indirect)) [[unlikely]]
    return EncodeStatus::BadOperand;
  const Optional<uint8_t> dhs = hstride_code(d.hstride);
  if (!dhs.has_value() || d.hstride == 0 || (a16 && d.hstride != 1) || !w.put(c(L::kDstHstride), dhs.value())) [[unlikely]]
    return EncodeStatus::BadRegion;
  if (d.indirect) {
    if (a16 && !c.gen8) [[unlikely]]
      return EncodeStatus::NotSupportedYet;
    if (!w.put(c(L::kDstIaSubregNr), d.subnr) || (a16 && !w.put(c(L::kDa16Writemask), d.writemask))) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = put_addr_imm(w, indirect_fields(c, c(L::kDstIaSubregNr), 48, 47, a16), d.addr_imm)) != EncodeStatus::Ok) [[unlikely]]
      return s;
  } else {
    if ((s = check_register(device, d)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (!w.put(c(L::kDstDaRegNr), d.nr)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (a16) {
      if ((d.subnr != 0 && d.subnr != 16) || !w.put(c(L::kDstDa16SubregNr), d.subnr >> 4) || !w.put(c(L::kDa16Writemask), d.writemask)) [[unlikely]]
        return EncodeStatus::BadOperand;
    } else if (d.subnr > 31 || !w.put(c(L::kDstDa1SubregNr), d.subnr)) [[unlikely]] {
      return EncodeStatus::BadOperand;
    }
  }
  if ((inst.saturate && !w.put(c(L::kSaturate), 1)) || (inst.acc_wr_control && !w.put(c(L::kAccWrControl), 1))) [[unlikely]]
    return EncodeStatus::BadControl;

  const Operand& s0 = inst.src[0];
  // DIM (Gen7.5): a DF immediate written with the F type code and filling bits 127:64 (11.4).
  const bool dim = inst.op == Mnemonic::Dim;
  if (dim) {
    // The immediate covers bits 95:64 and with them the flag subregister bits 89 and 90 (Gen7.5): DIM cannot be predicated on f0.1 or f1.
    if (inst.flag_nr != 0 || inst.flag_subnr != 0) [[unlikely]]
      return EncodeStatus::BadControl;
    if (s0.file != RegFile::Immediate || s0.type != Type::DF || d.type != Type::DF) [[unlikely]]
      return EncodeStatus::BadImmediate;
    if (!w.put(c(L::kSrc0RegFile), kFileImm) || !w.put(c(L::kSrc0RegHwType), immediate_type_code(c.g, Type::F).value()) || !w.put(kImm64, s0.imm)) [[unlikely]]
      return EncodeStatus::BadImmediate;
    return EncodeStatus::Ok;
  }
  if (!file_code(c.g, s0, false, file)) [[unlikely]]
    return EncodeStatus::BadOperand;
  if ((s = type_code(device, s0, code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (!w.put(c(L::kSrc0RegFile), file) || !w.put(c(L::kSrc0RegHwType), code)) [[unlikely]]
    return EncodeStatus::BadOperand;
  const Operand* imm = nullptr;
  if (s0.file == RegFile::Immediate) {
    if (two_sources || s0.negate || s0.abs) [[unlikely]]
      return EncodeStatus::BadImmediate;
    imm = &s0;
    // Gen8: a 32-bit one-source immediate makes source 1 an ARF repeating source 0's type (11.2.1).
    if (c.gen8 && type_size(s0.type) != 8 && (!w.put(c(L::kSrc1RegFile), kFileArf) || !w.put(c(L::kSrc1RegHwType), code))) [[unlikely]]
      return EncodeStatus::BadImmediate;
  } else if ((s = put_source(device, c, w, kSrc0, s0, a16)) != EncodeStatus::Ok) [[unlikely]] {
    return s;
  }
  if (two_sources) {
    const Operand& s1 = inst.src[1];
    if (!file_code(c.g, s1, false, file)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = type_code(device, s1, code)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (!w.put(c(L::kSrc1RegFile), file) || !w.put(c(L::kSrc1RegHwType), code)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (s1.file == RegFile::Immediate) {
      if (s1.negate || s1.abs || type_size(s1.type) == 8) [[unlikely]]
        return EncodeStatus::BadImmediate;
      imm = &s1;
    } else if ((s = put_source(device, c, w, kSrc1, s1, a16)) != EncodeStatus::Ok) [[unlikely]] {
      return s;
    }
  }
  if (imm) {
    const uint32_t size = type_size(imm->type);
    uint64_t bits = imm->imm;
    if (size == 2 && !type_is_vector_immediate(imm->type)) {
      if (imm->imm > 0xFFFFu) [[unlikely]]
        return EncodeStatus::BadImmediate;
      bits = replicate16(static_cast<uint16_t>(imm->imm));
    } else if (size != 8 && imm->imm > 0xFFFFFFFFu) [[unlikely]] {
      return EncodeStatus::BadImmediate;
    }
    if (!w.put(size == 8 ? kImm64 : kImm32, bits)) [[unlikely]]
      return EncodeStatus::BadImmediate;
  }
  uint8_t cm = inst.cond_modifier;
  if (inst.op == Mnemonic::Math) {
    if (inst.cond_modifier != 0 || inst.math_function == 0 || inst.math_function > 15) [[unlikely]]
      return EncodeStatus::BadControl;
    cm = inst.math_function;
  }
  if (cm && !w.put(c(L::kCondModifier), cm)) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

DecodeStatus decode_basic(const Ctx& c, const Word128& word, Instruction& inst, bool two_sources) {
  const bool a16 = inst.align16;
  Operand& d = inst.dst;
  file_of(get_field(word, c(L::kDstRegFile)), d.file);
  if (d.file == RegFile::Immediate) [[unlikely]]
    return DecodeStatus::BadField;
  const Optional<Type> dt = register_type_from_code(c.g, static_cast<uint8_t>(get_field(word, c(L::kDstRegHwType))));
  if (!dt.has_value()) [[unlikely]]
    return DecodeStatus::BadType;
  d.type = dt.value();
  d.hstride = static_cast<uint8_t>(hstride_from_code(static_cast<uint8_t>(get_field(word, c(L::kDstHstride)))));
  d.indirect = get_field(word, c(L::kDstAddressMode)) != 0;
  if (d.indirect) {
    if (a16 && !c.gen8) [[unlikely]]
      return DecodeStatus::NotSupportedYet;
    d.subnr = static_cast<uint8_t>(get_field(word, c(L::kDstIaSubregNr)));
    d.addr_imm = get_addr_imm(word, indirect_fields(c, c(L::kDstIaSubregNr), 48, 47, a16));
    if (a16) d.writemask = static_cast<uint8_t>(get_field(word, c(L::kDa16Writemask)));
  } else {
    d.nr = static_cast<uint16_t>(get_field(word, c(L::kDstDaRegNr)));
    if (a16) {
      d.subnr = static_cast<uint8_t>(get_field(word, c(L::kDstDa16SubregNr)) << 4);
      d.writemask = static_cast<uint8_t>(get_field(word, c(L::kDa16Writemask)));
    } else {
      d.subnr = static_cast<uint8_t>(get_field(word, c(L::kDstDa1SubregNr)));
    }
  }
  inst.saturate = get_field(word, c(L::kSaturate)) != 0;
  if (c.g >= Generation::Gen6) inst.acc_wr_control = get_field(word, c(L::kAccWrControl)) != 0;

  Operand& s0 = inst.src[0];
  file_of(get_field(word, c(L::kSrc0RegFile)), s0.file);
  if (inst.op == Mnemonic::Dim) {
    if (s0.file != RegFile::Immediate || get_field(word, c(L::kSrc0RegHwType)) != immediate_type_code(c.g, Type::F).value() ||
        d.type != Type::DF) [[unlikely]]
      return DecodeStatus::BadType;
    s0.type = Type::DF;
    s0.imm = get_field(word, kImm64);
    inst.flag_nr = inst.flag_subnr = 0;   // those bits belong to the immediate
    return DecodeStatus::Ok;
  }
  const uint8_t code0 = static_cast<uint8_t>(get_field(word, c(L::kSrc0RegHwType)));
  const Optional<Type> t0 = s0.file == RegFile::Immediate ? immediate_type_from_code(c.g, code0) : register_type_from_code(c.g, code0);
  if (!t0.has_value() || s0.file == RegFile::Mrf) [[unlikely]]
    return t0.has_value() ? DecodeStatus::BadField : DecodeStatus::BadType;
  s0.type = t0.value();
  Operand* imm = nullptr;
  if (s0.file == RegFile::Immediate) {
    imm = &s0;
  } else {
    const DecodeStatus r = get_source(c, word, kSrc0, s0, a16);
    if (r != DecodeStatus::Ok) [[unlikely]]
      return r;
  }
  if (two_sources) {
    Operand& s1 = inst.src[1];
    file_of(get_field(word, c(L::kSrc1RegFile)), s1.file);
    const uint8_t code1 = static_cast<uint8_t>(get_field(word, c(L::kSrc1RegHwType)));
    const Optional<Type> t1 = s1.file == RegFile::Immediate ? immediate_type_from_code(c.g, code1) : register_type_from_code(c.g, code1);
    if (!t1.has_value() || s1.file == RegFile::Mrf) [[unlikely]]
      return t1.has_value() ? DecodeStatus::BadField : DecodeStatus::BadType;
    s1.type = t1.value();
    if (s1.file == RegFile::Immediate) {
      imm = &s1;
    } else {
      const DecodeStatus r = get_source(c, word, kSrc1, s1, a16);
      if (r != DecodeStatus::Ok) [[unlikely]]
        return r;
    }
  }
  if (imm) {
    const uint32_t size = type_size(imm->type);
    if (size == 8) imm->imm = get_field(word, kImm64);
    else if (size == 2 && !type_is_vector_immediate(imm->type)) imm->imm = get_field(word, kImm32) & 0xFFFFu;
    else imm->imm = get_field(word, kImm32);
  }
  const uint8_t cm = static_cast<uint8_t>(get_field(word, c(L::kCondModifier)));
  if (inst.op == Mnemonic::Math) inst.math_function = cm;
  else inst.cond_modifier = cm;
  return DecodeStatus::Ok;
}

// --- Align16 three sources, Gen6 to Gen8 ------------------------------------------------------------------------------------------------

struct ThreeFields {
  const LegacyField &nr, &subnr, &swizzle, &rep, &neg, &abs;
};
const ThreeFields kThree[3] = {
    {L::kThreeSrcSrc0RegNr, L::kThreeSrcA16Src0SubregNr, L::kThreeSrcA16Src0Swizzle, L::kThreeSrcA16Src0RepCtrl, L::kThreeSrcSrc0Negate, L::kThreeSrcSrc0Abs},
    {L::kThreeSrcSrc1RegNr, L::kThreeSrcA16Src1SubregNr, L::kThreeSrcA16Src1Swizzle, L::kThreeSrcA16Src1RepCtrl, L::kThreeSrcSrc1Negate, L::kThreeSrcSrc1Abs},
    {L::kThreeSrcSrc2RegNr, L::kThreeSrcA16Src2SubregNr, L::kThreeSrcA16Src2Swizzle, L::kThreeSrcA16Src2RepCtrl, L::kThreeSrcSrc2Negate, L::kThreeSrcSrc2Abs},
};

EncodeStatus encode_three(const DeviceTraits& device, const Ctx& c, Writer& w, const Instruction& inst, uint8_t opcode, uint8_t exec_code) {
  EncodeStatus s;
  if (!inst.align16 || inst.atomic || inst.swsb != 0 || inst.thread_control > 2 || inst.pred_control > 7) [[unlikely]]
    return EncodeStatus::BadControl;
  // Types: Gen6 is float only; Gen7 and later one shared source type and a destination type; Gen8 lets sources 1 and 2 be HF.
  const bool gen6 = c.g == Generation::Gen6;
  if (gen6 && (inst.dst.type != Type::F || inst.src[0].type != Type::F || inst.src[1].type != Type::F || inst.src[2].type != Type::F)) [[unlikely]]
    return EncodeStatus::BadType;
  if (!register_type_supported(device, inst.dst.type) || !register_type_supported(device, inst.src[0].type)) [[unlikely]]
    return EncodeStatus::BadType;
  if (!gen6) {
    const Optional<uint8_t> sc = three_source_type_code(c.g, inst.src[0].type), dc = three_source_type_code(c.g, inst.dst.type);
    if (!sc.has_value() || !dc.has_value() || !w.put(c(L::kThreeSrcA16SrcHwType), sc.value()) || !w.put(c(L::kThreeSrcA16DstHwType), dc.value())) [[unlikely]]
      return EncodeStatus::BadType;
  }
  // Destination: a GRF (an MRF on Gen6), dword-aligned.
  const Operand& d = inst.dst;
  const bool mrf = d.file == RegFile::Mrf;
  if ((d.file != RegFile::Grf && !(mrf && gen6)) || d.indirect || (d.subnr & 3) != 0 || d.subnr > 31) [[unlikely]]
    return EncodeStatus::BadOperand;
  if ((s = check_register(device, d)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  bool ok = w.put(c(L::kThreeSrcHwOpcode), opcode) && w.put(c(L::kThreeSrcAccessMode), 1) && w.put(c(L::kThreeSrcNoDdClear), inst.no_dd_clear) &&
            w.put(c(L::kThreeSrcNoDdCheck), inst.no_dd_check) && w.put(c(L::kThreeSrcThreadControl), inst.thread_control) &&
            w.put(c(L::kThreeSrcPredControl), inst.pred_control) && w.put(c(L::kThreeSrcPredInv), inst.pred_inv) &&
            w.put(c(L::kThreeSrcExecSize), exec_code) && w.put(c(L::kThreeSrcDebugControl), inst.debug) &&
            w.put(c(L::kThreeSrcMaskControl), inst.no_mask) && w.put(c(L::kThreeSrcA16FlagSubregNr), inst.flag_subnr) &&
            w.put(c(L::kThreeSrcA16FlagRegNr), inst.flag_nr) && w.put(c(L::kThreeSrcSaturate), inst.saturate) &&
            w.put(c(L::kThreeSrcAccWrControl), inst.acc_wr_control) && w.put(c(L::kThreeSrcCondModifier), inst.cond_modifier) &&
            w.put(c(L::kThreeSrcDstRegNr), d.nr) && w.put(c(L::kThreeSrcA16DstSubregNr), d.subnr >> 2) &&
            w.put(c(L::kThreeSrcA16DstWritemask), d.writemask) && w.put(c(L::kThreeSrcA16DstRegFile), mrf);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadControl;
  if ((s = put_channel_control(c, w, inst, L::kThreeSrcQtrControl, L::kThreeSrcA16NibCtrl)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  for (uint32_t i = 0; i < 3; ++i) {
    const Operand& o = inst.src[i];
    if (o.file != RegFile::Grf || o.indirect || (o.subnr & 3) != 0 || o.subnr > 31) [[unlikely]]
      return EncodeStatus::BadOperand;
    if ((s = check_register(device, o)) != EncodeStatus::Ok) [[unlikely]]
      return s;
    if (i > 0 && o.type != inst.src[0].type) {
      if (o.type != Type::HF || !c.gen8) [[unlikely]]
        return EncodeStatus::BadType;
    }
    if (i == 1 && !w.put(c(L::kThreeSrcA16Src1Type), o.type == Type::HF && c.gen8)) [[unlikely]]
      return EncodeStatus::BadType;
    if (i == 2 && !w.put(c(L::kThreeSrcA16Src2Type), o.type == Type::HF && c.gen8)) [[unlikely]]
      return EncodeStatus::BadType;
    const ThreeFields& T = kThree[i];
    ok = w.put(c(T.nr), o.nr) && w.put(c(T.subnr), o.subnr >> 2) && w.put(c(T.swizzle), o.swizzle) && w.put(c(T.rep), o.replicate) &&
         w.put(c(T.neg), o.negate) && w.put(c(T.abs), o.abs);
    if (!ok) [[unlikely]]
      return EncodeStatus::BadOperand;
  }
  return EncodeStatus::Ok;
}

DecodeStatus decode_three(const Ctx& c, const Word128& word, Instruction& inst) {
  inst.align16 = true;
  inst.no_dd_clear = get_field(word, c(L::kThreeSrcNoDdClear)) != 0;
  inst.no_dd_check = get_field(word, c(L::kThreeSrcNoDdCheck)) != 0;
  inst.thread_control = static_cast<uint8_t>(get_field(word, c(L::kThreeSrcThreadControl)));
  inst.pred_control = static_cast<uint8_t>(get_field(word, c(L::kThreeSrcPredControl)));
  inst.pred_inv = get_field(word, c(L::kThreeSrcPredInv)) != 0;
  inst.exec_size = static_cast<uint8_t>(exec_size_from_code(static_cast<uint8_t>(get_field(word, c(L::kThreeSrcExecSize)))));
  inst.debug = get_field(word, c(L::kThreeSrcDebugControl)) != 0;
  inst.no_mask = get_field(word, c(L::kThreeSrcMaskControl)) != 0;
  inst.flag_subnr = static_cast<uint8_t>(get_field(word, c(L::kThreeSrcA16FlagSubregNr)));
  inst.flag_nr = static_cast<uint8_t>(get_field(word, c(L::kThreeSrcA16FlagRegNr)));
  inst.saturate = get_field(word, c(L::kThreeSrcSaturate)) != 0;
  inst.acc_wr_control = get_field(word, c(L::kThreeSrcAccWrControl)) != 0;
  inst.cond_modifier = static_cast<uint8_t>(get_field(word, c(L::kThreeSrcCondModifier)));
  get_channel_control(c, word, inst, L::kThreeSrcQtrControl, L::kThreeSrcA16NibCtrl);
  Type src_type = Type::F, dst_type = Type::F;
  if (c.g != Generation::Gen6) {
    const Optional<Type> st = three_source_type_from_code(c.g, static_cast<uint8_t>(get_field(word, c(L::kThreeSrcA16SrcHwType))), false);
    const Optional<Type> dt = three_source_type_from_code(c.g, static_cast<uint8_t>(get_field(word, c(L::kThreeSrcA16DstHwType))), false);
    if (!st.has_value() || !dt.has_value()) [[unlikely]]
      return DecodeStatus::BadType;
    src_type = st.value();
    dst_type = dt.value();
  }
  Operand& d = inst.dst;
  d.file = get_field(word, c(L::kThreeSrcA16DstRegFile)) ? RegFile::Mrf : RegFile::Grf;
  d.type = dst_type;
  d.nr = static_cast<uint16_t>(get_field(word, c(L::kThreeSrcDstRegNr)));
  d.subnr = static_cast<uint8_t>(get_field(word, c(L::kThreeSrcA16DstSubregNr)) << 2);
  d.writemask = static_cast<uint8_t>(get_field(word, c(L::kThreeSrcA16DstWritemask)));
  for (uint32_t i = 0; i < 3; ++i) {
    Operand& o = inst.src[i];
    const ThreeFields& T = kThree[i];
    o.file = RegFile::Grf;
    o.type = src_type;
    if (c.gen8 && i == 1 && get_field(word, c(L::kThreeSrcA16Src1Type))) o.type = Type::HF;
    if (c.gen8 && i == 2 && get_field(word, c(L::kThreeSrcA16Src2Type))) o.type = Type::HF;
    o.nr = static_cast<uint16_t>(get_field(word, c(T.nr)));
    o.subnr = static_cast<uint8_t>(get_field(word, c(T.subnr)) << 2);
    o.swizzle = static_cast<uint8_t>(get_field(word, c(T.swizzle)));
    o.replicate = get_field(word, c(T.rep)) != 0;
    o.negate = get_field(word, c(T.neg)) != 0;
    o.abs = get_field(word, c(T.abs)) != 0;
  }
  return DecodeStatus::Ok;
}

// --- Branches, Gen7 to Gen8 (11.6) -------------------------------------------------------------------------------------------------------

const Field kGen7Jip{1, {{111, 96}}};
const Field kGen7Uip{1, {{127, 112}}};
const Field kGen8Jip{1, {{127, 96}}};
const Field kGen8Uip{1, {{95, 64}}};

EncodeStatus encode_branch(const Ctx& c, Writer& w, const Instruction& inst) {
  const uint8_t props = properties_of(inst.op);
  if ((inst.jip & 7) != 0 || (inst.uip & 7) != 0 || (!(props & kHasUip) && inst.uip != 0)) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  if ((inst.branch_control && (!(props & kBranchControl) || !c.gen8)) || inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control ||
      inst.align16) [[unlikely]]
    return EncodeStatus::BadControl;
  const uint8_t reg_d = register_type_code(c.g, Type::D).value();
  const uint8_t imm_d = immediate_type_code(c.g, Type::D).value();
  bool ok = w.put(c(L::kDstRegFile), kFileArf) && w.put(c(L::kDstRegHwType), reg_d) && w.put(c(L::kDstHstride), 1);
  if (c.gen8) {
    // Gen8: destination null D, source 0 an immediate D, JIP 127:96, UIP 95:64 in bytes (without UIP: source 1 ARF of type D).
    ok = ok && w.put(c(L::kSrc0RegFile), kFileImm) && w.put(c(L::kSrc0RegHwType), imm_d) && w.put(kGen8Jip, static_cast<uint32_t>(inst.jip)) &&
         w.put(c(L::kBranchControl), inst.branch_control);
    if (props & kHasUip) ok = ok && w.put(kGen8Uip, static_cast<uint32_t>(inst.uip));
    else ok = ok && w.put(c(L::kSrc1RegFile), kFileArf) && w.put(c(L::kSrc1RegHwType), reg_d);
  } else {
    // Gen7, Gen7.5: destination and source 0 null D, source 1 an immediate W; JIP 111:96, UIP 127:112, in 8-byte units.
    const int32_t jip = inst.jip / 8, uip = inst.uip / 8;
    if (jip < -32768 || jip > 32767 || uip < -32768 || uip > 32767) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
    ok = ok && w.put(c(L::kSrc0RegFile), kFileArf) && w.put(c(L::kSrc0RegHwType), reg_d) && w.put(c(L::kSrc1RegFile), kFileImm) &&
         w.put(c(L::kSrc1RegHwType), immediate_type_code(c.g, Type::W).value()) && w.put(kGen7Jip, static_cast<uint16_t>(jip)) &&
         w.put(kGen7Uip, static_cast<uint16_t>(uip));
  }
  if (!ok) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  return EncodeStatus::Ok;
}

void decode_branch(const Ctx& c, const Word128& word, Instruction& inst) {
  const uint8_t props = properties_of(inst.op);
  if (c.gen8) {
    inst.jip = static_cast<int32_t>(static_cast<uint32_t>(get_field(word, kGen8Jip)));
    inst.uip = (props & kHasUip) ? static_cast<int32_t>(static_cast<uint32_t>(get_field(word, kGen8Uip))) : 0;
    inst.branch_control = (props & kBranchControl) && get_field(word, c(L::kBranchControl)) != 0;
  } else {
    inst.jip = sign_extend(get_field(word, kGen7Jip), 16) * 8;
    inst.uip = (props & kHasUip) ? sign_extend(get_field(word, kGen7Uip), 16) * 8 : 0;
  }
  inst.dst = null_operand(Type::D);
}

// --- Gen4 and Gen5 mask-stack flow control (11.6.2) ---------------------------------------------------------------------------------------
//
// IF, IFF, ELSE, WHILE, BREAK, CONTINUE and HALT name ip as destination and source 0 and carry an immediate D source 1 whose bits 15:0
// (instruction bits 111:96) are the signed jump count, in 16-byte instructions on Gen4 and G45 and 8-byte units on Gen5, and bits 19:16
// (115:112) the pop count. ENDIF has null D operands and the immediate (count 0, pop count). DO has no operands: all three are null.

uint32_t gen4_jump_unit(Generation g) { return g <= Generation::G45 ? 16u : 8u; }

struct FlowOperands {
  Operand dst, src0, src1;
};
FlowOperands gen4_flow_operands(Mnemonic op) {
  if (op == Mnemonic::Do) return {null_operand(Type::UD), null_operand(Type::UD), null_operand(Type::UD)};
  if (op == Mnemonic::Endif) return {null_operand(Type::D), null_operand(Type::D), immediate(Type::D, 0)};
  return {ip_destination(), ip_source(), immediate(Type::D, 0)};
}

EncodeStatus encode_flow_gen4(const DeviceTraits& device, const Ctx& c, Writer& w, const Instruction& inst) {
  if (inst.uip != 0) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  if (inst.branch_control || inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control || inst.align16) [[unlikely]]
    return EncodeStatus::BadControl;
  const int32_t unit = static_cast<int32_t>(gen4_jump_unit(c.g));
  const int32_t count = inst.jip / unit;
  if (inst.jip % unit != 0 || count < -32768 || count > 32767) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  // ENDIF jumps nowhere; DO has neither count.
  if ((inst.op == Mnemonic::Endif || inst.op == Mnemonic::Do) && inst.jip != 0) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  if (inst.op == Mnemonic::Do && inst.pop_count != 0) [[unlikely]]
    return EncodeStatus::BadControl;
  const FlowOperands ops = gen4_flow_operands(inst.op);
  Instruction x = inst;
  x.dst = ops.dst;
  x.src[0] = ops.src0;
  x.src[1] = ops.src1;
  x.jip = 0;
  x.pop_count = 0;
  EncodeStatus s;
  if ((s = encode_basic(device, c, w, x, true)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (inst.op == Mnemonic::Do) return EncodeStatus::Ok;
  if (!w.put(c(L::kGfx4JumpCount), static_cast<uint16_t>(count)) || !w.put(c(L::kGfx4PopCount), inst.pop_count)) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  return EncodeStatus::Ok;
}

DecodeStatus decode_flow_gen4(const Ctx& c, const Word128& word, Instruction& inst) {
  const DecodeStatus r = decode_basic(c, word, inst, true);
  if (r != DecodeStatus::Ok) [[unlikely]]
    return r;
  const FlowOperands ops = gen4_flow_operands(inst.op);
  if (!same_register(inst.dst, ops.dst, true) || !same_register(inst.src[0], ops.src0, false) || inst.saturate || inst.cond_modifier != 0 ||
      inst.align16) [[unlikely]]
    return DecodeStatus::BadField;
  const Operand& s1 = inst.src[1];
  if (inst.op == Mnemonic::Do) {
    if (!same_register(s1, ops.src1, false)) [[unlikely]]
      return DecodeStatus::BadField;
  } else {
    // An immediate D whose bits above the pop count are zero.
    if (s1.file != RegFile::Immediate || s1.type != Type::D || (s1.imm >> 20) != 0) [[unlikely]]
      return DecodeStatus::BadField;
    inst.jip = sign_extend(s1.imm & 0xFFFFu, 16) * static_cast<int32_t>(gen4_jump_unit(c.g));
    inst.pop_count = static_cast<uint8_t>((s1.imm >> 16) & 0xFu);
    if (inst.op == Mnemonic::Endif && inst.jip != 0) [[unlikely]]
      return DecodeStatus::BadField;
  }
  inst.dst = null_operand(Type::D);
  inst.src[0] = inst.src[1] = Operand{};
  return DecodeStatus::Ok;
}

// --- Gen6 IF, ELSE, ENDIF, WHILE (11.6.1) -------------------------------------------------------------------------------------------------
//
// The jump count, in 8-byte units, replaces the destination: bits 63:48 hold it and the destination's file and type fields say "immediate
// W". Sources 0 and 1 are null D, or for an IF with a condition modifier the two operands it compares (the embedded comparison).

bool gen6_jump_count_form(Mnemonic op) {
  return op == Mnemonic::If || op == Mnemonic::Else || op == Mnemonic::Endif || op == Mnemonic::While;
}

EncodeStatus encode_flow_gen6(const DeviceTraits& device, const Ctx& c, Writer& w, const Instruction& inst) {
  if (inst.uip != 0) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  const bool compare = inst.op == Mnemonic::If && inst.cond_modifier != 0;
  if (inst.branch_control || inst.saturate || inst.acc_wr_control || inst.align16 || (inst.cond_modifier != 0 && !compare)) [[unlikely]]
    return EncodeStatus::BadControl;
  const int32_t count = inst.jip / 8;
  if ((inst.jip & 7) != 0 || count < -32768 || count > 32767) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  Instruction x = inst;
  x.dst = null_operand(Type::D);
  if (!compare) x.src[0] = x.src[1] = null_operand(Type::D);
  x.jip = 0;
  EncodeStatus s;
  if ((s = encode_basic(device, c, w, x, true)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (!w.put(c(L::kDstRegFile), kFileImm) || !w.put(c(L::kDstRegHwType), register_type_code(c.g, Type::W).value()) ||
      !w.put(c(L::kGfx6JumpCount), static_cast<uint16_t>(count))) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  return EncodeStatus::Ok;
}

DecodeStatus decode_flow_gen6(const Ctx& c, const Word128& word, Instruction& inst) {
  if (get_field(word, c(L::kDstRegFile)) != kFileImm || get_field(word, c(L::kDstRegHwType)) != register_type_code(c.g, Type::W).value()) [[unlikely]]
    return DecodeStatus::BadField;
  const int32_t count = sign_extend(get_field(word, c(L::kGfx6JumpCount)), 16);
  // Decode the rest with the destination put back to what the encoder starts from (null D).
  Word128 copy = word;
  if (!set_field(copy, c(L::kGfx6JumpCount), 0) || !set_field(copy, c(L::kDstRegFile), kFileArf) ||
      !set_field(copy, c(L::kDstRegHwType), register_type_code(c.g, Type::D).value()) || !set_field(copy, c(L::kDstHstride), 1)) [[unlikely]]
    return DecodeStatus::BadField;
  const DecodeStatus r = decode_basic(c, copy, inst, true);
  if (r != DecodeStatus::Ok) [[unlikely]]
    return r;
  const bool compare = inst.op == Mnemonic::If && inst.cond_modifier != 0;
  if (inst.saturate || inst.acc_wr_control || inst.align16 || (inst.cond_modifier != 0 && !compare)) [[unlikely]]
    return DecodeStatus::BadField;
  if (!compare) {
    if (!same_register(inst.src[0], null_operand(Type::D), false) || !same_register(inst.src[1], null_operand(Type::D), false)) [[unlikely]]
      return DecodeStatus::BadField;
    inst.src[0] = inst.src[1] = Operand{};
  }
  inst.dst = null_operand(Type::D);
  inst.jip = count * 8;
  return DecodeStatus::Ok;
}

// --- JMPI, Gen4 to Gen8 (11.6) ----------------------------------------------------------------------------------------------------------
//
// Destination and source 0 ip:UD; source 1 the distance: an immediate D (on Gen4 and Gen5 a 16-bit count in bits 111:96 with the upper
// half zero) or, from Gen7, a GRF of type D.

EncodeStatus encode_jmpi(const DeviceTraits& device, const Ctx& c, Writer& w, const Instruction& inst) {
  if (inst.uip != 0) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  if (inst.branch_control || inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control || inst.align16) [[unlikely]]
    return EncodeStatus::BadControl;
  Instruction x = inst;
  x.dst = ip_destination();
  x.src[0] = ip_source();
  x.jip = 0;
  if (inst.src[0].file == RegFile::Grf) {
    if (!jmpi_register_ok(c.g, inst.src[0])) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (inst.jip != 0) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
    x.src[1] = inst.src[0];
  } else {
    if (!(inst.src[0] == Operand{})) [[unlikely]]
      return EncodeStatus::BadOperand;
    int32_t stored = 0;
    if (!jmpi_stored_distance(c.g, inst.jip, stored)) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
    const uint32_t bits = c.g <= Generation::Gen5 ? static_cast<uint16_t>(stored) : static_cast<uint32_t>(stored);
    x.src[1] = immediate(Type::D, bits);
  }
  return encode_basic(device, c, w, x, true);
}

DecodeStatus decode_jmpi(const Ctx& c, const Word128& word, Instruction& inst) {
  const DecodeStatus r = decode_basic(c, word, inst, true);
  if (r != DecodeStatus::Ok) [[unlikely]]
    return r;
  if (!same_register(inst.dst, ip_destination(), true) || !same_register(inst.src[0], ip_source(), false) || inst.saturate ||
      inst.cond_modifier != 0 || inst.acc_wr_control || inst.align16) [[unlikely]]
    return DecodeStatus::BadField;
  const Operand s1 = inst.src[1];
  inst.dst = Operand{};
  inst.src[0] = inst.src[1] = Operand{};
  if (s1.file == RegFile::Immediate && s1.type == Type::D) {
    if (c.g <= Generation::Gen5 && (s1.imm >> 16) != 0) [[unlikely]]
      return DecodeStatus::BadField;
    const int32_t stored = c.g <= Generation::Gen5 ? sign_extend(s1.imm, 16) : static_cast<int32_t>(static_cast<uint32_t>(s1.imm));
    if (!jmpi_target_from_stored(c.g, stored, inst.jip)) [[unlikely]]
      return DecodeStatus::BadField;
    return DecodeStatus::Ok;
  }
  if (!jmpi_register_ok(c.g, s1)) [[unlikely]]
    return DecodeStatus::BadField;
  inst.src[0] = s1;
  return DecodeStatus::Ok;
}

// --- CALL, CALLA, RET, BRD, BRC, Gen7 to Gen8 (11.6) ------------------------------------------------------------------------------------
//
// The operands come from subroutine_wire(). BRC's UIP goes where the other branches keep it: bits 127:112 (the upper half of the W
// immediate, which otherwise repeats the lower half) on Gen7 and Gen7.5, bits 95:64 on Gen8; a BRD leaves those bits as every one-source
// immediate instruction has them.

EncodeStatus encode_subroutine(const DeviceTraits& device, const Ctx& c, Writer& w, const Instruction& inst) {
  SubroutineWire wire;
  EncodeStatus s = subroutine_wire(c.g, false, inst, wire);
  if (s != EncodeStatus::Ok) [[unlikely]]
    return s;
  if ((s = encode_basic(device, c, w, wire.x, wire.two_sources)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  if (inst.op == Mnemonic::Brc && wire.immediate) {
    const bool ok = c.gen8 ? w.put(kGen8Uip, static_cast<uint32_t>(wire.uip_stored)) : w.put(kGen7Uip, static_cast<uint16_t>(wire.uip_stored));
    if (!ok) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
  }
  return EncodeStatus::Ok;
}

DecodeStatus decode_subroutine(const Ctx& c, const Word128& word, Instruction& inst) {
  const bool two = inst.op == Mnemonic::Call || inst.op == Mnemonic::Calla;
  const DecodeStatus r = decode_basic(c, word, inst, two);
  if (r != DecodeStatus::Ok) [[unlikely]]
    return r;
  int32_t uip = 0;
  if (is_diverge_branch(inst.op) && inst.src[0].file == RegFile::Immediate) {
    const uint64_t high = c.gen8 ? get_field(word, kGen8Uip) : get_field(word, kGen7Uip);
    if (inst.op == Mnemonic::Brc) uip = c.gen8 ? static_cast<int32_t>(static_cast<uint32_t>(high)) : sign_extend(high, 16);
    else if (!c.gen8 && high != (inst.src[0].imm & 0xFFFFu)) [[unlikely]]
      return DecodeStatus::BadField;   // a Gen7 BRD whose W immediate is not replicated: not a word the encoder writes
  }
  return subroutine_logical(c.g, false, uip, inst);
}

// --- SEND, Gen4 to Gen8 (11.10.1, 11.10.2) ---------------------------------------------------------------------------------------------
//
// The SEND word is a two-source instruction whose source 1 is the descriptor: an immediate UD in bits 127:96 (bit 31 of it is the EOT bit
// 127), or from Gen7 the register a0.0 as an ordinary scalar source 1. Gen4 and G45 keep the SFID in descriptor bits 27:24 (instruction
// bits 123:120), Gen5 in bits 95:92, Gen6 and later in the condition-modifier field 27:24, which on Gen4 and Gen5 holds the first message
// register of the implied move instead. Gen6 sources the payload from an MRF (file code 2).

// The register files a SEND operand may have on Gen4 to Gen8: the destination a GRF or null; source 0 a GRF (Gen4/5: or null for no
// implied move), an MRF on Gen6.
EncodeStatus check_send_operands(Generation g, const Instruction& inst) {
  const Operand& d = inst.dst;
  const Operand& s0 = inst.src[0];
  const bool dst_ok = d.file == RegFile::Grf || (d.file == RegFile::Arf && d.nr == arf::kNull);
  bool src_ok;
  if (g <= Generation::Gen5) src_ok = s0.file == RegFile::Grf || (s0.file == RegFile::Arf && s0.nr == arf::kNull);
  else if (g == Generation::Gen6) src_ok = s0.file == RegFile::Mrf && s0.nr <= 15;
  else src_ok = s0.file == RegFile::Grf;
  if (!dst_ok || !src_ok || d.subnr != 0 || s0.subnr != 0 || !(inst.src[1] == Operand{})) [[unlikely]]
    return EncodeStatus::BadOperand;
  return EncodeStatus::Ok;
}

const Operand kA0Descriptor = arf_reg(arf::kAddress, 0, Type::UD, kScalarRegion);

EncodeStatus encode_send(const DeviceTraits& device, const Ctx& c, Writer& w, const Instruction& inst) {
  const SendFields& m = inst.send;
  EncodeStatus s;
  if (inst.align16) [[unlikely]]
    return EncodeStatus::BadControl;   // SEND operands are plain registers: the Align1 form
  if ((s = check_send_operands(c.g, inst)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  const bool gen4 = c.g <= Generation::G45;
  if (gen4 && (m.desc & 0x0F000000u) != 0) [[unlikely]]
    return EncodeStatus::BadImmediate;   // the SFID's bits
  // The descriptor becomes source 1; Gen6 writes its MRF source as a GRF and changes the file code afterwards.
  Instruction x = inst;
  x.send = SendFields{};
  if (c.g == Generation::Gen6) x.src[0].file = RegFile::Grf;
  uint32_t imm = m.desc | (m.eot ? 0x80000000u : 0u) | (gen4 ? uint32_t(m.sfid) << 24 : 0u);
  x.src[1] = m.desc_is_reg ? kA0Descriptor : immediate(Type::UD, imm);
  if ((s = encode_basic(device, c, w, x, true)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  bool ok = w.put(c(L::kEot), m.eot);
  if (c.g == Generation::Gen6) ok = ok && w.put(c(L::kSendSrc0RegFile), kFileMrf);
  if (c.g <= Generation::Gen5) ok = ok && w.put(c(L::kBaseMrf), m.base_mrf);
  if (!gen4) ok = ok && w.put(c(L::kSfid), m.sfid);
  if (!ok) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

DecodeStatus decode_send(const Ctx& c, const Word128& word, Instruction& inst) {
  if (inst.align16) [[unlikely]]
    return DecodeStatus::BadField;
  // Gen6 payloads are MRFs, which the two-source decoder does not take as a source: read them as a GRF and put the file back.
  Word128 copy = word;
  const bool mrf = get_field(word, c(L::kSendSrc0RegFile)) == kFileMrf;
  if (mrf != (c.g == Generation::Gen6)) [[unlikely]]
    return DecodeStatus::BadField;
  if (mrf && !set_field(copy, c(L::kSendSrc0RegFile), kFileGrf)) [[unlikely]]
    return DecodeStatus::BadField;
  const DecodeStatus r = decode_basic(c, copy, inst, true);
  if (r != DecodeStatus::Ok) [[unlikely]]
    return r;
  if (mrf) inst.src[0].file = RegFile::Mrf;
  SendFields& m = inst.send;
  m.eot = get_field(word, c(L::kEot)) != 0;
  const Operand d1 = inst.src[1];
  if (d1.file == RegFile::Immediate) {
    if (d1.type != Type::UD) [[unlikely]]
      return DecodeStatus::BadType;
    m.desc = static_cast<uint32_t>(d1.imm) & 0x7FFFFFFFu;
  } else if (d1 == kA0Descriptor && c.g >= Generation::Gen7) {
    m.desc_is_reg = true;
  } else [[unlikely]] {
    return DecodeStatus::BadField;
  }
  if (c.g <= Generation::G45) {
    m.sfid = static_cast<uint8_t>((m.desc >> 24) & 0xFu);
    m.desc &= ~0x0F000000u;
  } else {
    m.sfid = static_cast<uint8_t>(get_field(word, c(L::kSfid)));
  }
  if (c.g <= Generation::Gen5) m.base_mrf = static_cast<uint8_t>(get_field(word, c(L::kBaseMrf)));
  inst.cond_modifier = 0;
  inst.src[1] = Operand{};
  // Whatever the encoder could not have produced is refused, so that encode(decode(w)) == w.
  if (check_send_operands(c.g, inst) != EncodeStatus::Ok || inst.saturate || inst.acc_wr_control) [[unlikely]]
    return DecodeStatus::BadField;
  return DecodeStatus::Ok;
}

}  // namespace

EncodeStatus encode_legacy(const DeviceTraits& device, const Instruction& inst, Word128& out) {
  uint8_t opcode = 0, exec_code = 0;
  EncodeStatus s = common_checks(device, inst, opcode, exec_code);
  if (s != EncodeStatus::Ok) [[unlikely]]
    return s;
  const Ctx c = context(device.generation);
  Writer w{out};
  const Format f = format_of(inst.op);
  if (f == Format::ThreeSources) return encode_three(device, c, w, inst, opcode, exec_code);
  if ((s = put_controls(c, w, inst, opcode, exec_code)) != EncodeStatus::Ok) [[unlikely]]
    return s;
  switch (f) {
    case Format::OneSource:
      return encode_basic(device, c, w, inst, false);
    case Format::TwoSources:
      return encode_basic(device, c, w, inst, true);
    case Format::BranchOneSource:
    case Format::BranchTwoSources:
      if (inst.op == Mnemonic::Jmpi) return encode_jmpi(device, c, w, inst);
      if (c.g <= Generation::Gen5) return encode_flow_gen4(device, c, w, inst);
      if (c.g == Generation::Gen6 && gen6_jump_count_form(inst.op)) return encode_flow_gen6(device, c, w, inst);
      if (is_call_family(inst.op) || is_diverge_branch(inst.op)) return encode_subroutine(device, c, w, inst);
      // CALL, CALLA, RET, BRD and BRC: checklist item E5 (status file).
      if (!branch_with_offsets(inst.op)) return EncodeStatus::NotSupportedYet;
      return encode_branch(c, w, inst);
    case Format::Nop:
    case Format::Illegal:
      return EncodeStatus::Ok;
    case Format::Send:
      return encode_send(device, c, w, inst);
    default:
      return EncodeStatus::NotInGeneration;
  }
}

DecodeStatus decode_legacy(const DeviceTraits& device, const Word128& word, Instruction& out) {
  const Ctx c = context(device.generation);
  const Optional<Mnemonic> m = mnemonic_of(c.g, static_cast<uint8_t>(get_field(word, c(L::kHwOpcode))));
  if (!m.has_value()) [[unlikely]]
    return DecodeStatus::UnknownOpcode;
  out.op = m.value();
  const Format f = format_of(out.op);
  if (f == Format::ThreeSources) return decode_three(c, word, out);
  get_controls(c, word, out);
  switch (f) {
    case Format::OneSource:
      return decode_basic(c, word, out, false);
    case Format::TwoSources:
      return decode_basic(c, word, out, true);
    case Format::BranchOneSource:
    case Format::BranchTwoSources:
      if (out.op == Mnemonic::Jmpi) return decode_jmpi(c, word, out);
      if (c.g <= Generation::Gen5) return decode_flow_gen4(c, word, out);
      if (c.g == Generation::Gen6 && gen6_jump_count_form(out.op)) return decode_flow_gen6(c, word, out);
      if (is_call_family(out.op) || is_diverge_branch(out.op)) {
        if (c.g < Generation::Gen7) [[unlikely]]
          return DecodeStatus::NotSupportedYet;
        return decode_subroutine(c, word, out);
      }
      if (!branch_with_offsets(out.op)) return DecodeStatus::NotSupportedYet;
      decode_branch(c, word, out);
      return DecodeStatus::Ok;
    case Format::Nop:
    case Format::Illegal:
      return DecodeStatus::Ok;
    case Format::Send:
      return decode_send(c, word, out);
    default:
      return DecodeStatus::UnknownOpcode;
  }
}

}  // namespace hardware::intel_eu::detail
