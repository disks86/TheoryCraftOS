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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstructionInternal.hpp"

namespace hardware::intel_eu {

const char* encode_status_name(EncodeStatus status) {
  switch (status) {
    case EncodeStatus::Ok: return "ok";
    case EncodeStatus::NotInGeneration: return "not in generation";
    case EncodeStatus::NeedsMessageEncoder: return "needs message encoder";
    case EncodeStatus::NotSupportedYet: return "not supported yet";
    case EncodeStatus::BadExecSize: return "bad execution size";
    case EncodeStatus::BadType: return "bad type";
    case EncodeStatus::BadRegion: return "bad region";
    case EncodeStatus::BadOperand: return "bad operand";
    case EncodeStatus::BadImmediate: return "bad immediate";
    case EncodeStatus::BadControl: return "bad control";
    case EncodeStatus::BadBranchOffset: return "bad branch offset";
  }
  return "?";
}

const char* decode_status_name(DecodeStatus status) {
  switch (status) {
    case DecodeStatus::Ok: return "ok";
    case DecodeStatus::Compacted: return "compacted";
    case DecodeStatus::UnknownOpcode: return "unknown opcode";
    case DecodeStatus::NeedsMessageDecoder: return "needs message decoder";
    case DecodeStatus::NotSupportedYet: return "not supported yet";
    case DecodeStatus::BadType: return "bad type";
    case DecodeStatus::BadRegion: return "bad region";
    case DecodeStatus::BadField: return "bad field";
  }
  return "?";
}

uint32_t source_count(Generation g, const Instruction& inst) {
  switch (format_of(inst.op)) {
    case Format::OneSource:
      return 1;
    case Format::TwoSources:
      return 2;
    case Format::ThreeSources:
    case Format::Dpas:
      return 3;
    case Format::BranchOneSource:
    case Format::BranchTwoSources:
    case Format::Send:
      return g >= Generation::Gen12 ? 1u : 2u;
    case Format::Nop:
    case Format::Illegal:
      return 0;
  }
  return 0;
}

namespace detail {

EncodeStatus common_checks(const DeviceTraits& device, const Instruction& inst, uint8_t& opcode, uint8_t& exec_code) {
  const Generation g = device.generation;
  const Optional<uint8_t> op = opcode_of(g, inst.op);
  if (!op.has_value()) [[unlikely]]
    return EncodeStatus::NotInGeneration;
  opcode = op.value();
  const Optional<uint8_t> es = exec_size_code(inst.exec_size);
  if (!es.has_value()) [[unlikely]]
    return EncodeStatus::BadExecSize;
  exec_code = es.value();
  // Flag register count and condition modifier codes (6.5).
  if (inst.flag_nr >= flag_register_count(g) || inst.flag_subnr > 1) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.cond_modifier > 9 || (inst.cond_modifier == 7 && g > Generation::Gen5)) [[unlikely]]
    return EncodeStatus::BadControl;
  // The pop count is a field of the Gen4 and Gen5 branch encoding only (11.6.2).
  if (inst.pop_count != 0 && (g > Generation::Gen5 || !is_branch(inst.op) || inst.pop_count > 15)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (is_send(inst.op)) return send_checks(device, inst);
  // The SEND fields belong to the SEND family only: anything else must leave them zero, or the decoder could not give them back.
  if (!(inst.send == SendFields{})) [[unlikely]]
    return EncodeStatus::BadControl;
  return EncodeStatus::Ok;
}

EncodeStatus send_checks(const DeviceTraits& device, const Instruction& inst) {
  const Generation g = device.generation;
  const SendFields& m = inst.send;
  const bool sendg = inst.op == Mnemonic::Sendg || inst.op == Mnemonic::Sendgc;
  // 11.10.1 rule 3: no condition modifier (the field holds the SFID or the base MRF before Gen12), no saturate, no accumulator write.
  // The fields of the other formats stay zero.
  if (inst.cond_modifier != 0 || inst.saturate || inst.acc_wr_control || inst.branch_control || inst.math_function != 0 ||
      inst.sync_function != 0 || inst.bfn_function != 0 || inst.jip != 0 || inst.uip != 0) [[unlikely]]
    return EncodeStatus::BadControl;
  if (inst.dpas_repeat != 1 || inst.dpas_depth != 8 || inst.dpas_src1_subbyte != 0 || inst.dpas_src2_subbyte != 0) [[unlikely]]
    return EncodeStatus::BadControl;
  if (!(inst.src[2] == Operand{})) [[unlikely]]
    return EncodeStatus::BadOperand;
  if (m.sfid > 15) [[unlikely]]
    return EncodeStatus::BadControl;
  // Operands are plain register numbers (rule 2).
  const Operand* ops[3] = {&inst.dst, &inst.src[0], &inst.src[1]};
  for (const Operand* o : ops) {
    if (o->indirect || o->negate || o->abs || o->file == RegFile::Immediate) [[unlikely]]
      return EncodeStatus::BadOperand;
  }
  // Fields that exist on some generations only.
  const bool split_ex = g >= Generation::Gen9 && !sendg;
  if (m.base_mrf != 0 && (g > Generation::Gen5 || m.base_mrf > 15)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (m.desc_is_reg && (g < Generation::Gen7 || sendg)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (!split_ex && (m.ex_desc != 0 || m.ex_desc_is_reg || m.ex_desc_subnr != 0)) [[unlikely]]
    return EncodeStatus::BadControl;
  // The register extended descriptor names a0.n in dwords, 3 bits (11.10.3).
  if (m.ex_desc_is_reg ? (m.ex_desc != 0 || (m.ex_desc_subnr & 3u) != 0 || m.ex_desc_subnr > 28) : m.ex_desc_subnr != 0) [[unlikely]]
    return EncodeStatus::BadControl;
  // The SFID is never part of the extended descriptor value here (bits 3:0), and bit 5, the legacy EOT, is refused (IGA refuses it on
  // Gen12 to Xe3; no source says the Gen9-to-Gen11 hardware honours it, and EOT has its own bit on every generation).
  if ((m.ex_desc & 0x3Fu) != 0) [[unlikely]]
    return EncodeStatus::BadImmediate;
  if (m.ex_desc_extra != 0 && (g < Generation::Xe2 || !m.ex_desc_is_reg || sendg)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (m.ex_bso && (g < Generation::Gen12_5 || !m.ex_desc_is_reg || sendg)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (m.fusion_control && g != Generation::Gen12 && g != Generation::Gen12_5) [[unlikely]]
    return EncodeStatus::BadControl;
  if (!sendg && (m.desc64 != 0 || m.src0_len != 0 || m.ind_desc_present[0] || m.ind_desc_present[1] || m.ind_desc_index[0] != 0 ||
                 m.ind_desc_index[1] != 0)) [[unlikely]]
    return EncodeStatus::BadControl;
  if (sendg && m.desc != 0) [[unlikely]]
    return EncodeStatus::BadImmediate;
  // Before Gen12 the EOT bit is bit 31 of the descriptor word: the descriptor value must not carry it.
  if (g < Generation::Gen12 && (m.desc & 0x80000000u) != 0) [[unlikely]]
    return EncodeStatus::BadImmediate;
  // A register descriptor is the whole value (11.10.2); only Gen9 still takes bits 31:29 from the instruction (11.10.3).
  if (m.desc_is_reg && (m.desc & (g == Generation::Gen9 ? ~0x60000000u : ~0u)) != 0) [[unlikely]]
    return EncodeStatus::BadImmediate;
  return EncodeStatus::Ok;
}

namespace {

bool diverge_register_ok(Generation g, const Operand& o) {
  const Type t = g < Generation::Gen8 ? Type::W : Type::D;
  return o.file == RegFile::Grf && o.type == t && !o.indirect && !o.negate && !o.abs;
}

}  // namespace

EncodeStatus subroutine_wire(Generation g, bool simplified, const Instruction& inst, SubroutineWire& out) {
  const Mnemonic op = inst.op;
  // Gen6 CALL and RET: the document gives no operand form or offset unit for them.
  if (g < Generation::Gen7) [[unlikely]]
    return EncodeStatus::NotSupportedYet;
  if (inst.branch_control || inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control || inst.align16 || inst.pop_count != 0) [[unlikely]]
    return EncodeStatus::BadControl;
  const Operand& s0 = inst.src[0];
  const bool reg = !(s0 == Operand{});
  if ((op != Mnemonic::Brc && inst.uip != 0) || (reg && (inst.jip != 0 || inst.uip != 0))) [[unlikely]]
    return EncodeStatus::BadBranchOffset;
  Instruction x = inst;
  x.jip = x.uip = 0;
  x.src[0] = x.src[1] = x.src[2] = Operand{};
  out = SubroutineWire{};
  if (op == Mnemonic::Ret) {
    if (!return_register_ok(s0) || inst.jip != 0) [[unlikely]]
      return inst.jip != 0 ? EncodeStatus::BadBranchOffset : EncodeStatus::BadOperand;
    x.dst = null_operand(Type::UD);
    x.src[0] = s0;
    out.x = x;
    return EncodeStatus::Ok;
  }
  Operand target;
  if (reg) {
    const bool ok = op == Mnemonic::Call ? jmpi_register_ok(g, s0) : (is_diverge_branch(op) && diverge_register_ok(simplified ? Generation::Gen12 : g, s0));
    if (!ok) [[unlikely]]
      return EncodeStatus::BadOperand;
    target = s0;
  } else {
    const int32_t unit = simplified ? 1 : subroutine_unit(g, op);
    if ((inst.jip & 7) != 0 || (inst.uip & 7) != 0 || (op == Mnemonic::Calla && inst.jip < 0)) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
    const int32_t jip = inst.jip / unit, uip = inst.uip / unit;
    if (unit == 8 && (jip < -32768 || jip > 32767 || uip < -32768 || uip > 32767)) [[unlikely]]
      return EncodeStatus::BadBranchOffset;
    // Before Gen8 the BRD/BRC immediate is a W (one 16-bit JIP); the D form holds the JIP whole.
    target = unit == 8 ? immediate(Type::W, static_cast<uint16_t>(jip)) : immediate(Type::D, static_cast<uint32_t>(jip));
    out.immediate = true;
    out.uip_stored = uip;
  }
  if (op == Mnemonic::Call || op == Mnemonic::Calla) {
    if (!return_register_ok(inst.dst)) [[unlikely]]
      return EncodeStatus::BadOperand;
    if (simplified) {
      x.src[0] = target;
    } else {
      x.src[0] = call_source0(g, op);
      x.src[1] = target;
      out.two_sources = true;
    }
  } else {
    x.dst = simplified ? null_operand(Type::UD) : ip_destination_d();
    x.src[0] = target;
  }
  out.x = x;
  return EncodeStatus::Ok;
}

DecodeStatus subroutine_logical(Generation g, bool simplified, int32_t uip_stored, Instruction& inst) {
  const Mnemonic op = inst.op;
  if (inst.saturate || inst.cond_modifier != 0 || inst.acc_wr_control || inst.align16) [[unlikely]]
    return DecodeStatus::BadField;
  if (op == Mnemonic::Ret) {
    if (!same_register(inst.dst, null_operand(Type::UD), true) || !return_register_ok(inst.src[0])) [[unlikely]]
      return DecodeStatus::BadField;
    inst.dst = Operand{};
    return DecodeStatus::Ok;
  }
  const bool call = op == Mnemonic::Call || op == Mnemonic::Calla;
  Operand target;
  if (call) {
    if (!return_register_ok(inst.dst)) [[unlikely]]
      return DecodeStatus::BadField;
    if (simplified) {
      target = inst.src[0];
    } else {
      if (!same_register(inst.src[0], call_source0(g, op), false)) [[unlikely]]
        return DecodeStatus::BadField;
      target = inst.src[1];
    }
  } else {
    if (!same_register(inst.dst, simplified ? null_operand(Type::UD) : ip_destination_d(), true)) [[unlikely]]
      return DecodeStatus::BadField;
    inst.dst = Operand{};
    target = inst.src[0];
  }
  inst.src[0] = inst.src[1] = Operand{};
  if (target.file == RegFile::Immediate) {
    const int32_t unit = simplified ? 1 : subroutine_unit(g, op);
    const Type t = unit == 8 ? Type::W : Type::D;
    if (target.type != t) [[unlikely]]
      return DecodeStatus::BadField;
    const int32_t stored = unit == 8 ? sign_extend(target.imm, 16) : static_cast<int32_t>(static_cast<uint32_t>(target.imm));
    inst.jip = stored * unit;
    inst.uip = op == Mnemonic::Brc ? uip_stored * unit : 0;
    if ((inst.jip & 7) != 0 || (inst.uip & 7) != 0 || (op == Mnemonic::Calla && inst.jip < 0)) [[unlikely]]
      return DecodeStatus::BadField;
    return DecodeStatus::Ok;
  }
  const bool ok = op == Mnemonic::Call ? jmpi_register_ok(g, target)
                                       : (is_diverge_branch(op) && diverge_register_ok(simplified ? Generation::Gen12 : g, target));
  if (!ok || uip_stored != 0) [[unlikely]]
    return DecodeStatus::BadField;
  inst.src[0] = target;
  return DecodeStatus::Ok;
}

bool branch_with_offsets(Mnemonic m) {
  switch (m) {
    case Mnemonic::If:
    case Mnemonic::Else:
    case Mnemonic::Endif:
    case Mnemonic::While:
    case Mnemonic::Break:
    case Mnemonic::Continue:
    case Mnemonic::Halt:
    case Mnemonic::Goto:
    case Mnemonic::Join:
      return true;
    default:
      return false;
  }
}

}  // namespace detail

EncodeStatus encode(const DeviceTraits& device, const Instruction& inst, Word128& out) {
  out = Word128{};
  switch (encoding_family(device.generation)) {
    case EncodingFamily::Legacy:
      return detail::encode_legacy(device, inst, out);
    case EncodingFamily::PreXe:
      if (inst.compression != 0) [[unlikely]]
        return EncodeStatus::BadControl;
      return detail::encode_prexe(device, inst, out);
    default:
      if (inst.compression != 0) [[unlikely]]
        return EncodeStatus::BadControl;
      return detail::encode_xe(device, inst, out);
  }
}

DecodeStatus decode(const DeviceTraits& device, const Word128& word, Instruction& out) {
  out = Instruction{};
  if (word.compacted()) return DecodeStatus::Compacted;
  switch (encoding_family(device.generation)) {
    case EncodingFamily::Legacy:
      return detail::decode_legacy(device, word, out);
    case EncodingFamily::PreXe:
      return detail::decode_prexe(device, word, out);
    default:
      return detail::decode_xe(device, word, out);
  }
}

}  // namespace hardware::intel_eu
