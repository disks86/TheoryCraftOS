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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGateway.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;
using F = GatewayFunction;

constexpr uint32_t kNotifyBit = 1u << 15;          // Gen4 to Gen8 gateway_notify, the low bit (instruction bit 111)
constexpr uint32_t kActiveOnlyBit = 1u << 11;      // Xe2 barrier
constexpr uint32_t kTcsBarrierBit = 1u << 15;      // tessellation-control barrier payload DW2 bit 15
constexpr uint32_t kXe2ActiveOnlyPayload = 1u << 8;

bool legacy_root_child(Generation g) { return g <= Generation::Gen5; }

uint32_t code_mask(Generation g) {
  if (g <= Generation::Gen5) return 0x3u;           // gateway_subfuncid 97:96
  if (g <= Generation::Gen7) return 0x7u;           // 98:96
  return 0xFu;                                      // IGA: bits 3:0, bit 3 zero before Xe2
}

Operand r0_dword(uint32_t dword) { return grf(0, static_cast<uint8_t>(dword * 4), Type::UD, kScalarRegion); }
Operand ud(uint32_t v) { return immediate(Type::UD, v); }

}  // namespace

Optional<uint8_t> gateway_function_code(Generation g, GatewayFunction f) {
  if (legacy_root_child(g)) {
    switch (f) {
      case F::OpenGateway: return static_cast<uint8_t>(e::kElkMessageGatewaySfidOpenGateway);
      case F::CloseGateway: return static_cast<uint8_t>(e::kElkMessageGatewaySfidCloseGateway);
      case F::ForwardMessage: return static_cast<uint8_t>(e::kElkMessageGatewaySfidForwardMsg);
      default: return {};
    }
  }
  if (g == Generation::Gen6) [[unlikely]]
    return {};
  if (f == F::Barrier) return static_cast<uint8_t>(e::kMessageGatewaySfidBarrierMsg);
  if (g == Generation::Gen7) [[unlikely]]
    return {};
  switch (f) {
    case F::SignalEvent: return uint8_t(1);
    case F::MonitorEvent: return uint8_t(2);
    case F::MonitorNoEvent: return uint8_t(3);
    case F::WaitForEvent: return uint8_t(6);
    case F::EndOfThread:
      if (g < Generation::Gen12_5) [[unlikely]]
        return {};
      return static_cast<uint8_t>(e::kMessageGateway64bitSfidSignalEot);
    case F::SaveBarrierState: case F::RestoreBarrierState: case F::EndOfRestore: case F::RestoreBtdStack: case F::SystemRoutineBarrier:
      if (g < Generation::Xe2) [[unlikely]]
        return {};
      return static_cast<uint8_t>(8u + (static_cast<uint32_t>(f) - static_cast<uint32_t>(F::SaveBarrierState)));
    default: return {};
  }
}

Optional<Descriptor> gateway_descriptor(Generation g, const GatewayMessage& m) {
  const Optional<uint8_t> code = gateway_function_code(g, m.function);
  if (!code.has_value() || static_cast<uint8_t>(m.function) >= kGatewayFunctionCount) [[unlikely]]
    return {};
  if (m.notify && !(legacy_root_child(g) && m.function == F::ForwardMessage)) [[unlikely]]
    return {};
  if (m.active_threads_only && !(g >= Generation::Xe2 && m.function == F::Barrier)) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = 1;
  d.rlen = (m.function == F::SaveBarrierState || m.function == F::SystemRoutineBarrier) ? 1 : 0;
  d.function_control = code.value() | (m.notify ? kNotifyBit : 0u) | (m.active_threads_only ? kActiveOnlyBit : 0u);
  return d;
}

Optional<GatewayMessage> parse_gateway_descriptor(Generation g, uint32_t desc) {
  const Descriptor d = parse_descriptor(g, desc);
  const uint32_t code = d.function_control & code_mask(g);
  for (uint32_t i = 0; i < kGatewayFunctionCount; ++i) {
    GatewayMessage m;
    m.function = static_cast<F>(i);
    const Optional<uint8_t> c = gateway_function_code(g, m.function);
    if (!c.has_value() || c.value() != code) continue;
    m.notify = (d.function_control & kNotifyBit) != 0 && legacy_root_child(g);
    m.active_threads_only = (d.function_control & kActiveOnlyBit) != 0 && g >= Generation::Xe2;
    const Optional<Descriptor> again = gateway_descriptor(g, m);
    // Every other bit of the function control must be zero, the lengths those of the function.
    if (!again.has_value() || again.value().function_control != d.function_control || again.value().mlen != d.mlen ||
        again.value().rlen != d.rlen || d.header_present || d.high_bits != 0) [[unlikely]]
      return {};
    return m;
  }
  return {};
}

Optional<Instruction> build_gateway_send(const DeviceTraits& device, const GatewaySend& send) {
  const Generation g = device.generation;
  const Optional<Descriptor> desc = gateway_descriptor(g, send.message);
  if (!desc.has_value()) [[unlikely]]
    return {};
  const bool has_response = !(send.response.file == RegFile::Arf && send.response.nr == arf::kNull);
  const bool response_ok = desc.value().rlen != 0 ? has_response
                                                  : (!has_response || (legacy_root_child(g) && send.message.function == F::OpenGateway));
  if (!response_ok) [[unlikely]]
    return {};
  SendRequest req;
  req.sfid = static_cast<uint8_t>(e::kSfidMessageGateway);
  req.desc = desc.value();
  req.payload.src0 = send.payload;
  req.response = send.response;
  req.exec_size = g >= Generation::Xe2 ? 16 : 8;
  req.no_mask = true;
  req.eot = send.eot;
  req.base_mrf = send.base_mrf;
  return build_send(device, req);
}

// --- Barriers ---------------------------------------------------------------------------------------------------------------------------

Optional<InstructionSequence> barrier_payload_code(const DeviceTraits& device, const Operand& header, BarrierStage stage,
                                                   uint32_t instance_count, const Operand& temp) {
  const Generation g = device.generation;
  if (g < Generation::Gen7 || header.file != RegFile::Grf || !header_register_ok(g, header)) [[unlikely]]
    return {};
  if (stage == BarrierStage::Compute && g < Generation::Gen9) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(zero_register(device, header))) [[unlikely]]
    return {};
  const Operand dw2 = header_dword_source(header, 2);
  bool ok = true;
  if (g >= Generation::Gen12_5) {
    // The barrier ID byte in DW2 bits 31:24 and again in 23:16.
    if (!is_grf_scalar(temp) || instance_count != 0) [[unlikely]]
      return {};
    ok = s.push(header_scalar_op(device, Mnemonic::And, header, 2, r0_dword(2), ud(0xFF000000u)));
    ok = ok && s.push(scalar_op(device, Mnemonic::Shr, temp, dw2, ud(8)));
    ok = ok && s.push(header_scalar_op(device, Mnemonic::Or, header, 2, dw2, scalar_source(temp)));
    if (g >= Generation::Xe2) ok = ok && s.push(header_scalar_op(device, Mnemonic::Or, header, 2, dw2, ud(kXe2ActiveOnlyPayload)));
  } else if (stage == BarrierStage::Compute) {
    if (instance_count != 0) [[unlikely]]
      return {};
    const uint32_t mask = g == Generation::Gen9 ? 0x8F000000u : 0x7F000000u;
    ok = s.push(header_scalar_op(device, Mnemonic::And, header, 2, r0_dword(2), ud(mask)));
  } else if (g >= Generation::Gen11) {
    if (instance_count > 127) [[unlikely]]
      return {};
    ok = s.push(header_scalar_op(device, Mnemonic::And, header, 2, r0_dword(2), ud(0x7F000000u)));
    ok = ok && s.push(header_scalar_op(device, Mnemonic::Or, header, 2, dw2, ud((instance_count << 8) | kTcsBarrierBit)));
  } else {
    // Gen7: the 4-bit barrier ID in r0.2 bits 15:12; Gen7.5 to Gen9 in bits 16:13. Either way it lands in DW2 bits 27:24.
    if (instance_count > 63) [[unlikely]]
      return {};
    const bool ivb = g == Generation::Gen7;
    ok = s.push(header_scalar_op(device, Mnemonic::And, header, 2, r0_dword(2), ud(ivb ? 0x0000F000u : 0x0001E000u)));
    ok = ok && s.push(header_scalar_op(device, Mnemonic::Shl, header, 2, dw2, ud(ivb ? 12u : 11u)));
    ok = ok && s.push(header_scalar_op(device, Mnemonic::Or, header, 2, dw2, ud((instance_count << 9) | kTcsBarrierBit)));
  }
  if (!ok) [[unlikely]]
    return {};
  return s;
}

Optional<Instruction> barrier_send(const DeviceTraits& device, const Operand& payload, bool active_threads_only) {
  GatewaySend s;
  s.message.function = F::Barrier;
  s.message.active_threads_only = active_threads_only;
  s.payload = payload;
  return build_gateway_send(device, s);
}

Optional<Instruction> barrier_wait(const DeviceTraits& device) {
  const Generation g = device.generation;
  if (g < Generation::Gen7) [[unlikely]]
    return {};
  Instruction inst;
  inst.exec_size = 1;
  inst.no_mask = true;
  if (g >= Generation::Gen12) {
    inst.op = Mnemonic::Sync;
    inst.sync_function = static_cast<uint8_t>(e::kSyncBar);
    inst.dst = null_operand(Type::UD);
    inst.src[0] = null_operand(Type::UD);
  } else {
    inst.op = Mnemonic::Wait;
    inst.dst = arf_reg(arf::kNotification, 0, Type::UD);
    inst.dst.hstride = 1;
    inst.src[0] = arf_reg(arf::kNotification, 0, Type::UD);
  }
  return if_encodable(device, inst);
}

// --- Gen4 and Gen5 root/child messages ----------------------------------------------------------------------------------------------

Optional<InstructionSequence> open_gateway_code(const DeviceTraits& device, const Operand& header, uint8_t first_register, uint8_t size_code,
                                                uint16_t key) {
  const Generation g = device.generation;
  if (!legacy_root_child(g) || header.file != RegFile::Grf || size_code > 7) [[unlikely]]
    return {};
  InstructionSequence s;
  const uint32_t dw5 = (uint32_t(first_register) << 21) | (uint32_t(size_code) << 8);
  bool ok = s.push(copy_r0_header(device, header));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::And, header, 5, r0_dword(5), ud(0xFFu)));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::Or, header, 5, header_dword_source(header, 5), ud(dw5)));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::And, header, 4, r0_dword(4), ud(0xFFFF0000u)));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::Or, header, 4, header_dword_source(header, 4), ud(key)));
  if (!ok) [[unlikely]]
    return {};
  return s;
}

Optional<InstructionSequence> forward_message_code(const DeviceTraits& device, const Operand& header, uint8_t data, uint16_t key,
                                                   const Operand& recipient, uint16_t byte_offset, uint8_t length_code, const Operand& temp) {
  const Generation g = device.generation;
  if (!legacy_root_child(g) || header.file != RegFile::Grf || byte_offset > 0x1FFFu || length_code > 7 || !is_grf_scalar(recipient) ||
      !is_grf_scalar(temp)) [[unlikely]]
    return {};
  InstructionSequence s;
  bool ok = s.push(copy_r0_header(device, header));
  ok = ok && s.push(set_header_dword(device, header, 0, uint32_t(data) * 0x01010101u));
  ok = ok && s.push(scalar_op(device, Mnemonic::Shl, temp, scalar_source(recipient), ud(16)));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::Or, header, 4, scalar_source(temp), ud(key)));
  ok = ok && s.push(set_header_dword(device, header, 5, (uint32_t(byte_offset) << 16) | (uint32_t(length_code) << 8)));
  if (!ok) [[unlikely]]
    return {};
  return s;
}

}  // namespace hardware::intel_eu
