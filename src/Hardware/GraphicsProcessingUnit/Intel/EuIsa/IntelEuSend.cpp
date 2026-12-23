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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

// Descriptor bits 31:29 a function may use: 30:29 before Gen12 (bit 31 is EOT), all three from Gen12.
uint32_t high_bits_mask(Generation g) { return g >= Generation::Gen12 ? 7u : 3u; }

}  // namespace

uint32_t max_extended_length(Generation g) {
  if (g < Generation::Gen9) return 0;
  return g >= Generation::Xe2 ? 31u : 15u;
}

Optional<uint32_t> make_descriptor(Generation g, const Descriptor& d) {
  if (g <= Generation::G45) {
    // Gen4 and G45: mlen 23:20, rlen 19:16, function control 15:0; no header bit (11.10.2).
    if (d.mlen > kMaxMessageLength || d.rlen > kMaxResponseLengthGen4 || d.header_present || d.function_control > 0xFFFFu ||
        d.high_bits != 0) [[unlikely]]
      return {};
    return (uint32_t(d.mlen) << 20) | (uint32_t(d.rlen) << 16) | d.function_control;
  }
  // Gen5 and later: mlen 28:25, rlen 24:20 (16 written as 16), header present 19, function control 18:0.
  if (d.mlen > kMaxMessageLength || d.rlen > kMaxResponseLength || d.function_control > 0x7FFFFu || d.high_bits > high_bits_mask(g))
      [[unlikely]]
    return {};
  return (uint32_t(d.high_bits) << 29) | (uint32_t(d.mlen) << 25) | (uint32_t(d.rlen) << 20) | (d.header_present ? 1u << 19 : 0u) |
         d.function_control;
}

Descriptor parse_descriptor(Generation g, uint32_t desc) {
  Descriptor d;
  if (g <= Generation::G45) {
    d.mlen = static_cast<uint8_t>((desc >> 20) & 0xFu);
    d.rlen = static_cast<uint8_t>((desc >> 16) & 0xFu);
    d.function_control = desc & 0xFFFFu;
    return d;
  }
  d.mlen = static_cast<uint8_t>((desc >> 25) & 0xFu);
  d.rlen = static_cast<uint8_t>((desc >> 20) & 0x1Fu);
  d.header_present = (desc >> 19) & 1u;
  d.function_control = desc & 0x7FFFFu;
  d.high_bits = static_cast<uint8_t>((desc >> 29) & high_bits_mask(g));
  return d;
}

Optional<uint32_t> make_ex_descriptor(Generation g, uint32_t ex_mlen, uint32_t function_bits) {
  if (g < Generation::Gen9) [[unlikely]]
    return {};
  // ex_mlen in 9:6 (10:6 from Xe2); the function-specific part above it (11.10.3).
  const uint32_t low_mask = g >= Generation::Xe2 ? 0x7FFu : 0xFFFu;
  if (ex_mlen > max_extended_length(g) || (function_bits & low_mask) != 0) [[unlikely]]
    return {};
  return function_bits | (ex_mlen << 6);
}

uint32_t ex_descriptor_length(Generation g, uint32_t ex_desc) { return (ex_desc >> 6) & (g >= Generation::Xe2 ? 0x1Fu : 0xFu); }

Mnemonic split_send_opcode(Generation g, bool conditional) {
  if (has_split_send_opcodes(g)) return conditional ? Mnemonic::Sendsc : Mnemonic::Sends;
  return conditional ? Mnemonic::Sendc : Mnemonic::Send;
}

Optional<Instruction> build_send(const DeviceTraits& device, const SendRequest& request) {
  const Generation g = device.generation;
  const Optional<uint32_t> desc = make_descriptor(g, request.desc);
  if (!desc.has_value()) [[unlikely]]
    return {};
  const bool second_block = !(request.payload.src1.file == RegFile::Arf && request.payload.src1.nr == arf::kNull);
  if (!second_block && request.payload.ex_mlen != 0) [[unlikely]]
    return {};
  Instruction inst;
  inst.exec_size = request.exec_size;
  inst.no_mask = request.no_mask;
  inst.src[0] = request.payload.src0;
  inst.send.sfid = request.sfid;
  inst.send.desc = desc.value();
  inst.send.eot = request.eot;
  inst.send.base_mrf = request.base_mrf;
  // The destination is the first response register, or null without a response (11.10.1 rule 2).
  inst.dst = request.desc.rlen == 0 ? null_operand(request.response.type) : request.response;
  if (request.desc.rlen != 0 && request.response.file != RegFile::Grf) [[unlikely]]
    return {};
  if (g < Generation::Gen9) {
    if (second_block || request.ex_function_bits != 0) [[unlikely]]
      return {};
    inst.op = request.conditional ? Mnemonic::Sendc : Mnemonic::Send;
    return if_encodable(device, inst);
  }
  const Optional<uint32_t> ex = make_ex_descriptor(g, request.payload.ex_mlen, request.ex_function_bits);
  if (!ex.has_value()) [[unlikely]]
    return {};
  inst.send.ex_desc = ex.value();
  // Gen9 to Gen11: the one-block SEND has room for no extended length and few extended bits; use SENDS whenever there are any.
  const bool split = g >= Generation::Gen12 || second_block || ex.value() != 0;
  inst.op = split ? split_send_opcode(g, request.conditional) : (request.conditional ? Mnemonic::Sendc : Mnemonic::Send);
  if (split) {
    // Neither SENDS nor the Gen12 SEND stores source types or regions (nor, from Gen12, a destination type): give the decoder's
    // canonical form, so that a decoded copy compares equal.
    inst.src[1] = request.payload.src1;
    for (uint32_t i = 0; i < 2; ++i) {
      inst.src[i].type = Type::UD;
      inst.src[i].region = Region{};
      inst.src[i].hstride = 1;
    }
    inst.dst.region = Region{};
    if (g >= Generation::Gen12) inst.dst.type = Type::UD;
  }
  return if_encodable(device, inst);
}

Optional<MessageLengths> message_lengths(Generation g, const Instruction& send) {
  if (!is_send(send.op)) [[unlikely]]
    return {};
  const SendFields& m = send.send;
  MessageLengths l;
  if (send.op == Mnemonic::Sendg || send.op == Mnemonic::Sendgc) return {};   // the response length is implied by the function (11.10.4)
  if (m.desc_is_reg) return {};                                                 // known only at run time
  const Descriptor d = parse_descriptor(g, m.desc);
  l.mlen = d.mlen;
  l.rlen = d.rlen;
  const bool null_src1 = send.src[1].file == RegFile::Arf && send.src[1].nr == arf::kNull;
  if (null_src1) return l;
  if (m.ex_desc_is_reg) {
    if (!m.ex_bso) return {};
    l.ex_mlen = m.src1_len;
    return l;
  }
  l.ex_mlen = ex_descriptor_length(g, m.ex_desc);
  return l;
}

Optional<Instruction> end_of_thread(const DeviceTraits& device, const Operand& payload, bool use_sendg) {
  const Generation g = device.generation;
  if (g < Generation::Gen6 || (use_sendg && !has_sendg(g))) [[unlikely]]
    return {};
  Instruction inst;
  inst.exec_size = g >= Generation::Xe2 ? 16 : 8;
  inst.no_mask = true;
  inst.src[0] = payload;
  inst.dst = null_operand(Type::UD);
  inst.send.eot = true;
  if (use_sendg) {
    // The gateway's "signal EOT" opcode is 0: the descriptor is all zero, the lengths are in the instruction (11.10.4).
    inst.op = Mnemonic::Sendg;
    inst.send.sfid = static_cast<uint8_t>(enums::kSfidMessageGateway);
    inst.send.src0_len = 1;
  } else {
    inst.op = Mnemonic::Send;
    inst.send.sfid = static_cast<uint8_t>(g >= Generation::Gen12_5 ? enums::kSfidMessageGateway : enums::kSfidThreadSpawner);
    Descriptor d;
    d.mlen = 1;
    d.function_control = g < Generation::Gen11 ? 0x10u : 0u;   // bit 4: do not dereference the URB handle
    inst.send.desc = make_descriptor(g, d).value();
  }
  if (g >= Generation::Gen12) {
    inst.src[0].type = Type::UD;
    inst.src[0].region = Region{};
    inst.src[0].hstride = 1;
  }
  if (!eot_payload_ok(device, inst)) [[unlikely]]
    return {};
  return if_encodable(device, inst);
}

bool eot_payload_ok(const DeviceTraits& device, const Instruction& send) {
  const Generation g = device.generation;
  if (!is_send(send.op) || !send.send.eot || g < Generation::Gen6) return true;
  const SendFields& m = send.send;
  const uint32_t limit = register_limit(g, device.registers_per_thread);
  const uint32_t first = limit - 16;
  // A gather list names its registers at run time: nothing here proves where they are.
  if (send.src[0].file != RegFile::Grf) return g == Generation::Gen6 && send.src[0].file == RegFile::Mrf;
  uint32_t mlen = 1, ex_mlen = 0;
  if (send.op == Mnemonic::Sendg || send.op == Mnemonic::Sendgc) {
    mlen = m.src0_len;
    ex_mlen = m.src1_len;
  } else if (const Optional<MessageLengths> l = message_lengths(g, send); l.has_value()) {
    mlen = l.value().mlen;
    ex_mlen = l.value().ex_mlen;
  }
  const uint32_t s0 = send.src[0].nr;
  if (s0 < first || mlen > limit - s0) return false;
  const Operand& s1 = send.src[1];
  if (s1.file == RegFile::Grf && (s1.nr < first || ex_mlen > limit - s1.nr)) return false;
  return true;
}

Optional<Instruction> copy_r0_header(const DeviceTraits& device, const Operand& header) {
  const Generation g = device.generation;
  if (!header_register_ok(g, header)) [[unlikely]]
    return {};
  Instruction inst;
  inst.op = Mnemonic::Mov;
  inst.exec_size = register_channels(g);
  inst.no_mask = true;
  inst.dst = header;
  inst.dst.type = Type::UD;
  inst.dst.hstride = 1;
  inst.src[0] = grf(0, 0, Type::UD, Region{8, 8, 1});
  return if_encodable(device, inst);
}

Optional<Instruction> zero_header(const DeviceTraits& device, const Operand& header) {
  const Generation g = device.generation;
  if (g < Generation::Gen11 || !header_register_ok(g, header)) [[unlikely]]
    return {};
  Instruction inst;
  inst.op = Mnemonic::Mov;
  inst.exec_size = register_channels(g);
  inst.no_mask = true;
  inst.dst = header;
  inst.dst.type = Type::UD;
  inst.dst.hstride = 1;
  inst.src[0] = immediate(Type::UD, 0);
  return if_encodable(device, inst);
}

Optional<Instruction> set_header_dword(const DeviceTraits& device, const Operand& header, uint32_t dword, uint32_t value) {
  const Generation g = device.generation;
  if (!header_register_ok(g, header) || dword >= register_channels(g)) [[unlikely]]
    return {};
  Instruction inst;
  inst.op = Mnemonic::Mov;
  inst.exec_size = 1;
  inst.no_mask = true;
  inst.dst = header;
  inst.dst.type = Type::UD;
  inst.dst.subnr = static_cast<uint8_t>(dword * 4);
  inst.dst.hstride = 1;
  inst.src[0] = immediate(Type::UD, value);
  return if_encodable(device, inst);
}

Optional<Instruction> mask_header_dword(const DeviceTraits& device, const Operand& header, uint32_t dword, uint32_t mask) {
  const Generation g = device.generation;
  // An MRF cannot be read: the masking has to happen in a GRF.
  if (header.file != RegFile::Grf || !header_register_ok(g, header) || dword >= register_channels(g)) [[unlikely]]
    return {};
  Instruction inst;
  inst.op = Mnemonic::And;
  inst.exec_size = 1;
  inst.no_mask = true;
  inst.dst = header;
  inst.dst.type = Type::UD;
  inst.dst.subnr = static_cast<uint8_t>(dword * 4);
  inst.dst.hstride = 1;
  inst.src[0] = grf(header.nr, static_cast<uint8_t>(dword * 4), Type::UD, kScalarRegion);
  inst.src[1] = immediate(Type::UD, mask);
  return if_encodable(device, inst);
}

}  // namespace hardware::intel_eu
