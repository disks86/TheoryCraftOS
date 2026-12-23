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


#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

Optional<Instruction> if_encodable(const DeviceTraits& device, const Instruction& inst) {
  Word128 word;
  if (encode(device, inst, word) != EncodeStatus::Ok) [[unlikely]]
    return {};
  return inst;
}

uint8_t register_channels(Generation g) { return static_cast<uint8_t>(grf_bytes(g) / 4u); }

bool header_register_ok(Generation g, const Operand& header) {
  if (header.indirect || header.subnr != 0) return false;
  return header.file == RegFile::Grf || (header.file == RegFile::Mrf && has_message_registers(g));
}

bool is_grf_scalar(const Operand& o) {
  return o.file == RegFile::Grf && !o.indirect && (o.type == Type::UD || o.type == Type::D) && (o.subnr & 3u) == 0 && !o.negate && !o.abs;
}

Operand scalar_source(const Operand& o) { return grf(o.nr, o.subnr, Type::UD, kScalarRegion); }

Operand a0_descriptor_destination() {
  Operand o = arf_reg(arf::kAddress, 0, Type::UD);
  o.hstride = 1;
  return o;
}

Optional<Instruction> scalar_op(const DeviceTraits& device, Mnemonic op, const Operand& dst, const Operand& src0, const Operand& src1) {
  Instruction inst;
  inst.op = op;
  inst.exec_size = 1;
  inst.no_mask = true;
  inst.dst = dst;
  inst.dst.type = Type::UD;
  inst.dst.hstride = 1;
  inst.src[0] = src0;
  inst.src[1] = src1;
  return if_encodable(device, inst);
}

Optional<Instruction> header_scalar_op(const DeviceTraits& device, Mnemonic op, const Operand& header, uint32_t dword, const Operand& src0,
                                       const Operand& src1) {
  const Generation g = device.generation;
  if (!header_register_ok(g, header) || dword >= register_channels(g)) [[unlikely]]
    return {};
  Operand dst = header;
  dst.subnr = static_cast<uint8_t>(dword * 4);
  return scalar_op(device, op, dst, src0, src1);
}

Operand header_dword_source(const Operand& header, uint32_t dword) {
  return grf(header.nr, static_cast<uint8_t>(dword * 4), Type::UD, kScalarRegion);
}

Optional<Instruction> zero_register(const DeviceTraits& device, const Operand& reg) {
  const Generation g = device.generation;
  if (!header_register_ok(g, reg)) [[unlikely]]
    return {};
  Instruction inst;
  inst.op = Mnemonic::Mov;
  inst.exec_size = register_channels(g);
  inst.no_mask = true;
  inst.dst = reg;
  inst.dst.type = Type::UD;
  inst.dst.hstride = 1;
  inst.src[0] = immediate(Type::UD, 0);
  return if_encodable(device, inst);
}

bool is_dword_value(const Operand& value) {
  if (value.file == RegFile::Immediate) return value.type == Type::UD || value.type == Type::D;
  return is_grf_scalar(value);
}

Optional<Instruction> set_header_dword_from(const DeviceTraits& device, const Operand& header, uint32_t dword, const Operand& value) {
  if (!is_dword_value(value)) [[unlikely]]
    return {};
  const Operand src = value.file == RegFile::Immediate ? immediate(Type::UD, value.imm & 0xFFFFFFFFu) : scalar_source(value);
  return header_scalar_op(device, Mnemonic::Mov, header, dword, src, null_operand());
}

}  // namespace hardware::intel_eu
