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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLegacyMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;
using LOp = LegacyDataPortOp;

bool gen4_to_6(Generation g) { return g <= Generation::Gen6; }

// --- Math --------------------------------------------------------------------------------------------------------------------------

bool math_two_operands(uint8_t f) {
  return f == e::kElkMathFunctionPow || f == e::kElkMathFunctionIntDivQuotientAndRemainder || f == e::kElkMathFunctionIntDivQuotient ||
         f == e::kElkMathFunctionIntDivRemainder;
}
bool math_two_results(uint8_t f) { return f == e::kElkMathFunctionSincos || f == e::kElkMathFunctionIntDivQuotientAndRemainder; }
bool math_integer(uint8_t f) { return f >= e::kElkMathFunctionIntDivQuotientAndRemainder && f <= e::kElkMathFunctionIntDivRemainder; }
bool math_function_ok(uint8_t f) {
  return (f >= e::kElkMathFunctionInv && f <= e::kElkMathFunctionSincos) || f == e::kElkMathFunctionPow || math_integer(f);
}

// --- Data port field positions (Encoding companion, dp_* rows; instruction bit - 96) ---------------------------------------------------

struct Fields {
  uint8_t read_type_shift, read_type_bits, read_control_bits;
  uint8_t write_type_shift, write_type_bits, write_control_bits;
  uint8_t commit_bit;
};
Fields fields_of(Generation g) {
  if (g == Generation::Gen4) return {12, 2, 4, 12, 3, 4, 15};
  if (g <= Generation::Gen5) return {11, 3, 3, 12, 3, 4, 15};
  return {13, 4, 5, 13, 4, 5, 17};
}
constexpr uint32_t kReadCacheShift = 14;   // Gen4 and Gen5: bits 15:14

bool is_read(LOp op) { return op <= LOp::DwordScatteredRead; }

Optional<uint8_t> message_type(Generation g, LOp op) {
  const bool gen4 = g == Generation::Gen4, gen6 = g == Generation::Gen6;
  switch (op) {
    case LOp::OwordBlockRead: return static_cast<uint8_t>(e::kElkDataportReadMessageOwordBlockRead);
    case LOp::UnalignedOwordBlockRead:
      if (!gen6) [[unlikely]]
        return {};
      return static_cast<uint8_t>(e::kGfx6DataportReadMessageOwordUnalignBlockRead);
    case LOp::OwordDualBlockRead:
      return static_cast<uint8_t>(gen4 ? e::kElkDataportReadMessageOwordDualBlockRead
                                       : (gen6 ? e::kGfx6DataportReadMessageOwordDualBlockRead : e::kG45DataportReadMessageOwordDualBlockRead));
    case LOp::DwordScatteredRead:
      return static_cast<uint8_t>(gen4 ? e::kElkDataportReadMessageDwordScatteredRead
                                       : (gen6 ? e::kGfx6DataportReadMessageDwordScatteredRead : e::kG45DataportReadMessageDwordScatteredRead));
    case LOp::OwordBlockWrite:
      return static_cast<uint8_t>(gen6 ? e::kGfx6DataportWriteMessageOwordBlockWrite : e::kElkDataportWriteMessageOwordBlockWrite);
    case LOp::OwordDualBlockWrite:
      return static_cast<uint8_t>(gen6 ? e::kGfx6DataportWriteMessageOwordDualBlockWrite : e::kElkDataportWriteMessageOwordDualBlockWrite);
    case LOp::DwordScatteredWrite:
      return static_cast<uint8_t>(gen6 ? e::kGfx6DataportWriteMessageDwordScatteredWrite : e::kElkDataportWriteMessageDwordScatteredWrite);
    case LOp::StreamedVertexBufferWrite:
      if (!gen6) [[unlikely]]
        return {};
      return static_cast<uint8_t>(e::kGfx6DataportWriteMessageStreamedVbWrite);
  }
  return {};
}

Optional<uint8_t> read_sfid(Generation g, LegacyReadCache cache) {
  if (g <= Generation::Gen5) {
    if (cache == LegacyReadCache::Constant) [[unlikely]]
      return {};
    return static_cast<uint8_t>(e::kElkSfidDataportRead);
  }
  switch (cache) {
    case LegacyReadCache::Render: return static_cast<uint8_t>(e::kGfx6SfidDataportRenderCache);
    case LegacyReadCache::Sampler: return static_cast<uint8_t>(e::kGfx6SfidDataportSamplerCache);
    case LegacyReadCache::Constant: return static_cast<uint8_t>(e::kGfx6SfidDataportConstantCache);
    default: return {};
  }
}

LegacyDataPortMessage canonical(const LegacyDataPortMessage& m) {
  LegacyDataPortMessage c;
  c.op = m.op;
  c.binding_table_index = m.binding_table_index;
  if (is_read(m.op)) c.cache = m.cache;
  else c.commit = m.commit;
  switch (m.op) {
    case LOp::OwordBlockRead: case LOp::UnalignedOwordBlockRead: case LOp::OwordBlockWrite:
      c.owords = m.owords;
      c.high_oword = m.high_oword;
      break;
    case LOp::OwordDualBlockRead: case LOp::OwordDualBlockWrite:
      c.owords = m.owords;
      break;
    case LOp::DwordScatteredRead: case LOp::DwordScatteredWrite:
      c.dwords = m.dwords;
      break;
    case LOp::StreamedVertexBufferWrite:
      break;
  }
  return c;
}

struct Encoded {
  DataPortLayout layout;
  uint32_t function_control = 0;
};

Optional<Encoded> encode(Generation g, const LegacyDataPortMessage& m) {
  if (!gen4_to_6(g) || static_cast<uint8_t>(m.op) >= kLegacyDataPortOpCount || static_cast<uint8_t>(m.cache) > 3 || !(canonical(m) == m)) [[unlikely]]
    return {};
  const Optional<uint8_t> type = message_type(g, m.op);
  if (!type.has_value()) [[unlikely]]
    return {};
  const bool read = is_read(m.op);
  const Optional<uint8_t> sfid = read ? read_sfid(g, m.cache) : Optional<uint8_t>(static_cast<uint8_t>(e::kElkSfidDataportWrite));
  if (!sfid.has_value()) [[unlikely]]
    return {};
  Encoded out;
  DataPortLayout& l = out.layout;
  l.sfid = sfid.value();
  l.message_type = type.value();
  l.header = 1;
  uint32_t control = 0;
  switch (m.op) {
    case LOp::OwordBlockRead: case LOp::UnalignedOwordBlockRead: case LOp::OwordBlockWrite: {
      if (m.high_oword && m.owords != 1) [[unlikely]]
        return {};
      switch (m.owords) {
        case 1: control = m.high_oword ? e::kElkDataportOwordBlock1Owordhigh : e::kElkDataportOwordBlock1Owordlow; break;
        case 2: control = e::kElkDataportOwordBlock2Owords; break;
        case 4: control = e::kElkDataportOwordBlock4Owords; break;
        case 8: control = e::kElkDataportOwordBlock8Owords; break;
        default: return {};
      }
      const uint8_t regs = static_cast<uint8_t>(m.owords <= 2 ? 1 : m.owords / 2);
      (read ? l.response : l.data_registers) = regs;
      break;
    }
    case LOp::OwordDualBlockRead: case LOp::OwordDualBlockWrite:
      // 11.11.10 gives the lengths of the one-OWord form only.
      if (m.owords != 1) [[unlikely]]
        return {};
      control = e::kElkDataportOwordDualBlock1oword;
      l.address_registers = 1;
      (read ? l.response : l.data_registers) = 1;
      break;
    case LOp::DwordScatteredRead: case LOp::DwordScatteredWrite:
      if (m.dwords != 8 && m.dwords != 16) [[unlikely]]
        return {};
      control = m.dwords == 8 ? e::kElkDataportDwordScatteredBlock8dwords : e::kElkDataportDwordScatteredBlock16dwords;
      l.address_registers = static_cast<uint8_t>(m.dwords / 8);
      (read ? l.response : l.data_registers) = static_cast<uint8_t>(m.dwords / 8);
      break;
    case LOp::StreamedVertexBufferWrite:
      break;   // message control is ignored: 0
  }
  if (!read) l.response = m.commit ? 1 : 0;
  const Fields f = fields_of(g);
  uint32_t fc = m.binding_table_index | (control << 8);
  if (read) {
    fc |= uint32_t(type.value()) << f.read_type_shift;
    if (g <= Generation::Gen5) fc |= uint32_t(m.cache) << kReadCacheShift;
  } else {
    fc |= (uint32_t(type.value()) << f.write_type_shift) | (m.commit ? 1u << f.commit_bit : 0u);
  }
  out.function_control = fc;
  return out;
}

Operand r0_dword(uint32_t dword) { return grf(0, static_cast<uint8_t>(dword * 4), Type::UD, kScalarRegion); }
Operand ud(uint32_t v) { return immediate(Type::UD, v); }

}  // namespace

// --- Math ------------------------------------------------------------------------------------------------------------------------------

Optional<Descriptor> gen4_math_descriptor(Generation g, const Gen4MathMessage& m) {
  if (!has_math_shared_function(g) || !math_function_ok(m.function) || (m.signed_int && !math_integer(m.function))) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = math_two_operands(m.function) ? 2 : 1;
  d.rlen = math_two_results(m.function) ? 2 : 1;
  d.function_control = m.function | (m.signed_int ? 1u << 4 : 0u) | (m.partial_precision ? 1u << 5 : 0u) | (m.saturate ? 1u << 6 : 0u) |
                       (m.scalar ? 1u << 7 : 0u);
  return d;
}

Optional<Gen4MathMessage> parse_gen4_math_descriptor(Generation g, uint32_t desc) {
  if (!has_math_shared_function(g)) [[unlikely]]
    return {};
  const Descriptor d = parse_descriptor(g, desc);
  Gen4MathMessage m;
  m.function = static_cast<uint8_t>(d.function_control & 0xFu);
  m.signed_int = (d.function_control >> 4) & 1u;
  m.partial_precision = (d.function_control >> 5) & 1u;
  m.saturate = (d.function_control >> 6) & 1u;
  m.scalar = (d.function_control >> 7) & 1u;
  const Optional<Descriptor> again = gen4_math_descriptor(g, m);
  if (!again.has_value() || !(again.value() == d)) [[unlikely]]
    return {};
  return m;
}

Optional<InstructionSequence> gen4_math_sends(const DeviceTraits& device, const Gen4MathSend& send) {
  const Generation g = device.generation;
  Gen4MathMessage m = send.message;
  m.scalar = send.src.region == kScalarRegion;
  const Optional<Descriptor> desc = gen4_math_descriptor(g, m);
  if (!desc.has_value() || send.dst.file != RegFile::Grf || send.src.file != RegFile::Grf || (send.exec_size != 8 && send.exec_size != 16) ||
      send.base_mrf + (send.exec_size == 16 ? 1u : 0u) + (desc.value().mlen - 1u) > 15u) [[unlikely]]
    return {};
  if (send.exec_size == 16 && (desc.value().mlen != 1 || desc.value().rlen != 1)) [[unlikely]]
    return {};
  SendRequest req;
  req.sfid = static_cast<uint8_t>(e::kElkSfidMath);
  req.desc = desc.value();
  req.payload.src0 = send.src;
  req.response = send.dst;
  req.exec_size = 8;
  req.base_mrf = send.base_mrf;
  InstructionSequence s;
  if (!s.push(build_send(device, req))) [[unlikely]]
    return {};
  if (send.exec_size == 16) {
    req.payload.src0.nr = static_cast<uint16_t>(send.src.nr + (m.scalar ? 0u : 1u));
    req.response.nr = static_cast<uint16_t>(send.dst.nr + 1u);
    req.base_mrf = static_cast<uint8_t>(send.base_mrf + 1u);
    Optional<Instruction> second = build_send(device, req);
    if (!second.has_value()) [[unlikely]]
      return {};
    Instruction half = second.value();
    half.compression = 1;   // second half
    if (!s.push(if_encodable(device, half))) [[unlikely]]
      return {};
  }
  return s;
}

// --- Data port -------------------------------------------------------------------------------------------------------------------------

Optional<DataPortLayout> legacy_data_port_layout(Generation g, const LegacyDataPortMessage& m) {
  const Optional<Encoded> enc = encode(g, m);
  if (!enc.has_value()) [[unlikely]]
    return {};
  return enc.value().layout;
}

Optional<Descriptor> legacy_data_port_descriptor(Generation g, const LegacyDataPortMessage& m) {
  const Optional<Encoded> enc = encode(g, m);
  if (!enc.has_value()) [[unlikely]]
    return {};
  const DataPortLayout& l = enc.value().layout;
  Descriptor d;
  d.mlen = static_cast<uint8_t>(l.header + l.address_registers + l.data_registers);
  d.rlen = l.response;
  d.header_present = g >= Generation::Gen5;
  d.function_control = enc.value().function_control;
  if (!make_descriptor(g, d).has_value()) [[unlikely]]
    return {};
  return d;
}

Optional<LegacyDataPortMessage> parse_legacy_data_port_descriptor(Generation g, uint8_t sfid, uint32_t desc) {
  if (!gen4_to_6(g)) [[unlikely]]
    return {};
  const Descriptor d = parse_descriptor(g, desc);
  const Fields f = fields_of(g);
  const uint32_t fc = d.function_control;
  LegacyDataPortMessage m;
  m.binding_table_index = static_cast<uint8_t>(fc & 0xFFu);
  // Read or write: by SFID, and on Gen6's render cache by type (the read and write types do not overlap).
  bool read;
  if (g <= Generation::Gen5) {
    if (sfid != e::kElkSfidDataportRead && sfid != e::kElkSfidDataportWrite) [[unlikely]]
      return {};
    read = sfid == e::kElkSfidDataportRead;
  } else {
    if (sfid != e::kGfx6SfidDataportRenderCache && sfid != e::kGfx6SfidDataportSamplerCache && sfid != e::kGfx6SfidDataportConstantCache) [[unlikely]]
      return {};
    const uint32_t t = (fc >> f.read_type_shift) & ((1u << f.read_type_bits) - 1u);
    read = sfid != e::kGfx6SfidDataportRenderCache || t < e::kGfx6DataportWriteMessageDwordAtomicWrite;
  }
  const uint32_t type = read ? (fc >> f.read_type_shift) & ((1u << f.read_type_bits) - 1u) : (fc >> f.write_type_shift) & ((1u << f.write_type_bits) - 1u);
  const uint32_t control = (fc >> 8) & ((1u << (read ? f.read_control_bits : f.write_control_bits)) - 1u);
  if (read) {
    if (g <= Generation::Gen5) {
      const uint32_t cache = (fc >> kReadCacheShift) & 3u;
      if (cache > 2) [[unlikely]]
        return {};
      m.cache = static_cast<LegacyReadCache>(cache);
    } else {
      m.cache = sfid == e::kGfx6SfidDataportRenderCache ? LegacyReadCache::Render
                                                        : (sfid == e::kGfx6SfidDataportSamplerCache ? LegacyReadCache::Sampler : LegacyReadCache::Constant);
    }
  } else {
    m.commit = (fc >> f.commit_bit) & 1u;
  }
  bool found = false;
  for (uint32_t i = 0; i < kLegacyDataPortOpCount && !found; ++i) {
    const LOp op = static_cast<LOp>(i);
    if (is_read(op) != read) continue;
    const Optional<uint8_t> t = message_type(g, op);
    if (t.has_value() && t.value() == type) {
      m.op = op;
      found = true;
    }
  }
  if (!found) [[unlikely]]
    return {};
  switch (m.op) {
    case LOp::OwordBlockRead: case LOp::UnalignedOwordBlockRead: case LOp::OwordBlockWrite: {
      static constexpr uint8_t kOwords[8] = {1, 1, 2, 4, 8, 0, 0, 0};
      if (control > 7) [[unlikely]]
        return {};
      m.owords = kOwords[control];
      m.high_oword = control == e::kElkDataportOwordBlock1Owordhigh;
      break;
    }
    case LOp::OwordDualBlockRead: case LOp::OwordDualBlockWrite:
      m.owords = control == e::kElkDataportOwordDualBlock1oword ? 1 : 0;
      break;
    case LOp::DwordScatteredRead: case LOp::DwordScatteredWrite:
      m.dwords = control == e::kElkDataportDwordScatteredBlock8dwords ? 8 : (control == e::kElkDataportDwordScatteredBlock16dwords ? 16 : 0);
      break;
    case LOp::StreamedVertexBufferWrite:
      break;
  }
  // The rest of the descriptor (unused bits, lengths, the header bit) must be exactly what this message has.
  const Optional<Descriptor> again = legacy_data_port_descriptor(g, m);
  const Optional<Encoded> enc = encode(g, m);
  if (!again.has_value() || !enc.has_value() || !(again.value() == d) || enc.value().layout.sfid != sfid) [[unlikely]]
    return {};
  return m;
}

Optional<Instruction> build_legacy_data_port_send(const DeviceTraits& device, const LegacyDataPortSend& send) {
  const Generation g = device.generation;
  const Optional<Encoded> enc = encode(g, send.message);
  const Optional<Descriptor> desc = legacy_data_port_descriptor(g, send.message);
  if (!enc.has_value() || !desc.has_value()) [[unlikely]]
    return {};
  const bool has_response = !(send.response.file == RegFile::Arf && send.response.nr == arf::kNull);
  if (has_response != (desc.value().rlen != 0)) [[unlikely]]
    return {};
  SendRequest req;
  req.sfid = enc.value().layout.sfid;
  req.desc = desc.value();
  req.payload.src0 = send.payload;
  req.response = send.response;
  req.exec_size = send.exec_size;
  req.no_mask = send.no_mask;
  req.base_mrf = send.base_mrf;
  return build_send(device, req);
}

Optional<InstructionSequence> legacy_block_header_code(const DeviceTraits& device, const Operand& header, const Operand& dw2) {
  if (!gen4_to_6(device.generation)) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(copy_r0_header(device, header)) || !s.push(set_header_dword_from(device, header, 2, dw2))) [[unlikely]]
    return {};
  return s;
}

Optional<LegacyDataPortMessage> legacy_scratch_message(Generation g, bool write, uint8_t registers, bool commit) {
  if (!gen4_to_6(g) || (registers != 1 && registers != 2) || (commit && !write)) [[unlikely]]
    return {};
  LegacyDataPortMessage m;
  m.op = write ? LOp::OwordBlockWrite : LOp::OwordBlockRead;
  m.binding_table_index = static_cast<uint8_t>(e::kElkBtiStateless);
  m.owords = static_cast<uint8_t>(registers * 2);
  if (write) m.commit = commit;
  else m.cache = g == Generation::Gen6 ? LegacyReadCache::Render : LegacyReadCache::Data;
  if (!encode(g, m).has_value()) [[unlikely]]
    return {};
  return m;
}

Optional<uint32_t> legacy_scratch_offset(Generation g, uint32_t byte_offset) {
  if (!gen4_to_6(g)) [[unlikely]]
    return {};
  if (g <= Generation::Gen5) return byte_offset;
  if ((byte_offset & 15u) != 0) [[unlikely]]
    return {};
  return byte_offset / 16u;
}

Optional<uint32_t> dual_block_next_offset(Generation g, uint32_t offset) {
  if (g > Generation::Gen7_5) [[unlikely]]
    return {};
  const uint32_t step = g <= Generation::Gen5 ? 16u : 1u;
  if (offset > 0xFFFFFFFFu - step) [[unlikely]]
    return {};
  return offset + step;
}

Optional<InstructionSequence> dual_block_offsets_code(const DeviceTraits& device, const Operand& offsets, const Operand& offset0,
                                                      const Operand& offset1) {
  if (device.generation > Generation::Gen7_5) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(set_header_dword_from(device, offsets, 0, offset0)) || !s.push(set_header_dword_from(device, offsets, 4, offset1))) [[unlikely]]
    return {};
  return s;
}

Optional<InstructionSequence> svb_write_header_code(const DeviceTraits& device, const Operand& header, const Operand& data,
                                                    const Operand& destination_index) {
  const Generation g = device.generation;
  if (g != Generation::Gen6 || !header_register_ok(g, header) || data.file != RegFile::Grf || data.indirect || (data.subnr & 15u) != 0) [[unlikely]]
    return {};
  Instruction mov;
  mov.op = Mnemonic::Mov;
  mov.exec_size = 4;
  mov.no_mask = true;
  mov.dst = header;
  mov.dst.type = Type::UD;
  mov.dst.hstride = 1;
  mov.src[0] = grf(data.nr, data.subnr, Type::UD, Region{4, 4, 1});
  InstructionSequence s;
  if (!s.push(if_encodable(device, mov)) || !s.push(set_header_dword_from(device, header, 5, destination_index))) [[unlikely]]
    return {};
  return s;
}

// --- Thread spawner --------------------------------------------------------------------------------------------------------------------

Optional<Descriptor> thread_spawner_descriptor(Generation g, const ThreadSpawnerMessage& m) {
  if (g > Generation::Gen8 || (g > Generation::Gen5 && (m.spawn || m.child || m.interrupted))) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = 1;
  d.function_control = (m.spawn ? 1u : 0u) | (m.child ? 2u : 0u) | (m.interrupted ? 4u : 0u) | (m.no_dereference ? 0x10u : 0u);
  return d;
}

Optional<ThreadSpawnerMessage> parse_thread_spawner_descriptor(Generation g, uint32_t desc) {
  const Descriptor d = parse_descriptor(g, desc);
  ThreadSpawnerMessage m;
  m.spawn = d.function_control & 1u;
  m.child = (d.function_control >> 1) & 1u;
  m.interrupted = (d.function_control >> 2) & 1u;
  m.no_dereference = (d.function_control >> 4) & 1u;
  const Optional<Descriptor> again = thread_spawner_descriptor(g, m);
  if (!again.has_value() || !(again.value() == d)) [[unlikely]]
    return {};
  return m;
}

Optional<InstructionSequence> spawn_child_code(const DeviceTraits& device, const Operand& header, uint32_t descriptor_offset, uint32_t urb_length,
                                               uint32_t urb_offset, const Operand& child_id) {
  const Generation g = device.generation;
  if (g > Generation::Gen5 || urb_length > 63 || urb_offset > 1023 || header.file != RegFile::Grf) [[unlikely]]
    return {};
  InstructionSequence s;
  bool ok = s.push(copy_r0_header(device, header));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::Add, header, 2, r0_dword(2), ud(descriptor_offset)));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::And, header, 3, arf_reg(arf::kState, 0, Type::UD), ud(0xFFFFu)));
  ok = ok && s.push(set_header_dword(device, header, 4, (urb_length << 10) | urb_offset));
  ok = ok && s.push(set_header_dword_from(device, header, 6, child_id));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::And, header, 7, r0_dword(6), ud(0x00FFFFFFu)));
  if (!ok) [[unlikely]]
    return {};
  return s;
}

}  // namespace hardware::intel_eu
