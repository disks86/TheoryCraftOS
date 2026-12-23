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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;

constexpr uint32_t kSimd8OffsetLimit = 2047;   // bits 14:4
constexpr uint32_t kFfSyncMaxSoVertices = 3066, kFfSyncMaxPrimitives = 1024;

uint32_t block_offset_limit(Generation g) { return g <= Generation::Gen6 ? 63u : 2047u; }

// The opcodes of the block form per generation (11.11.4 "Opcodes").
bool block_opcode_ok(Generation g, uint8_t op) {
  if (g <= Generation::Gen6) return op == e::kElkUrbOpcodeWriteHword || op == e::kElkUrbOpcodeWriteOword;   // 1 is FF_SYNC there
  if (op <= e::kGfx7UrbOpcodeAtomicInc) return true;
  return op == e::kGfx8UrbOpcodeAtomicAdd && g >= Generation::Gen8;
}

}  // namespace

// --- SIMD8 ------------------------------------------------------------------------------------------------------------------------

uint32_t urb_simd8_write_slot_limit(bool per_slot_offset, bool channel_mask) {
  return (kMaxMessageLength - 1u - (per_slot_offset ? 1u : 0u) - (channel_mask ? 1u : 0u)) / 4u;
}

Optional<Descriptor> urb_simd8_descriptor(Generation g, const UrbSimd8Message& m) {
  if (g < Generation::Gen8 || g > Generation::Gen12_5 || m.global_offset > kSimd8OffsetLimit) [[unlikely]]
    return {};
  Descriptor d;
  d.header_present = true;
  uint32_t opcode;
  switch (m.op) {
    case UrbSimd8Op::Write:
      if (m.slots == 0 || m.slots > urb_simd8_write_slot_limit(m.per_slot_offset, m.channel_mask)) [[unlikely]]
        return {};
      opcode = e::kUrbOpcodeSimd8Write;
      d.mlen = static_cast<uint8_t>(1u + (m.per_slot_offset ? 1u : 0u) + (m.channel_mask ? 1u : 0u) + 4u * m.slots);
      break;
    case UrbSimd8Op::Read:
      if (m.channel_mask || m.slots == 0 || m.slots > kUrbSimd8ReadSlotLimit) [[unlikely]]
        return {};
      opcode = e::kUrbOpcodeSimd8Read;
      d.mlen = static_cast<uint8_t>(1u + (m.per_slot_offset ? 1u : 0u));
      d.rlen = static_cast<uint8_t>(4u * m.slots);
      break;
    case UrbSimd8Op::Fence:
      if (g != Generation::Gen12_5 || m.channel_mask || m.per_slot_offset || m.global_offset != 0) [[unlikely]]
        return {};
      opcode = e::kGfx125UrbOpcodeFence;
      d.mlen = 1;
      d.rlen = 1;
      break;
    default:
      return {};
  }
  d.function_control = opcode | (uint32_t(m.global_offset) << 4) | (m.channel_mask ? 1u << 15 : 0u) | (m.per_slot_offset ? 1u << 17 : 0u);
  return d;
}

Optional<uint32_t> urb_channel_mask_dword(uint8_t mask) {
  if (mask > 15) [[unlikely]]
    return {};
  return uint32_t(mask) << 16;
}

uint32_t urb_simd8_write_part_count(uint32_t slots, bool per_slot_offset, bool channel_mask) {
  const uint32_t limit = urb_simd8_write_slot_limit(per_slot_offset, channel_mask);
  return (slots + limit - 1) / limit;
}

Optional<UrbWritePart> urb_simd8_write_part(uint32_t slots, uint32_t global_offset, bool per_slot_offset, bool channel_mask, uint32_t index) {
  const uint32_t limit = urb_simd8_write_slot_limit(per_slot_offset, channel_mask);
  const uint32_t parts = urb_simd8_write_part_count(slots, per_slot_offset, channel_mask);
  if (index >= parts) [[unlikely]]
    return {};
  const uint32_t first = index * limit;
  const uint32_t count = slots - first < limit ? slots - first : limit;
  if (global_offset > kSimd8OffsetLimit || first > kSimd8OffsetLimit - global_offset) [[unlikely]]
    return {};
  UrbWritePart p;
  p.global_offset = static_cast<uint16_t>(global_offset + first);
  p.first = static_cast<uint16_t>(first);
  p.count = static_cast<uint8_t>(count);
  p.mlen = static_cast<uint8_t>(1u + (per_slot_offset ? 1u : 0u) + (channel_mask ? 1u : 0u) + 4u * count);
  p.last = index + 1 == parts;
  return p;
}

// --- Block messages --------------------------------------------------------------------------------------------------------------------

Optional<Descriptor> urb_block_descriptor(Generation g, const UrbBlockMessage& m) {
  if (g > Generation::Gen8 || m.global_offset > block_offset_limit(g) || m.mlen == 0 || m.mlen > kMaxMessageLength ||
      m.rlen > (g <= Generation::G45 ? kMaxResponseLengthGen4 : kMaxResponseLength)) [[unlikely]]
    return {};
  const bool legacy = g <= Generation::Gen6;
  const bool ff_sync = legacy && m.opcode == e::kElkUrbOpcodeWriteOword;
  if (!block_opcode_ok(g, m.opcode)) [[unlikely]]
    return {};
  // Fields each generation has.
  if ((!legacy && (m.allocate || m.used)) || (m.complete && g >= Generation::Gen8) || (m.per_slot_offset && g < Generation::Gen7) ||
      (m.swizzle == UrbSwizzle::Transpose && !legacy) || static_cast<uint8_t>(m.swizzle) > 2) [[unlikely]]
    return {};
  // FF_SYNC: allocate, the header alone, one response register. "allocate" always returns the new handle.
  if ((ff_sync && (!m.allocate || m.mlen != 1 || m.rlen != 1)) || (m.allocate && m.rlen != 1)) [[unlikely]]
    return {};
  const bool write = m.opcode == e::kElkUrbOpcodeWriteHword || (!legacy && m.opcode == e::kElkUrbOpcodeWriteOword);
  if (write && !m.allocate && m.rlen != 0) [[unlikely]]
    return {};
  // Rule 2: from Gen6 an HWORD write carries an even number of data registers.
  if (m.opcode == e::kElkUrbOpcodeWriteHword && g >= Generation::Gen6 && ((m.mlen - 1u) & 1u) != 0) [[unlikely]]
    return {};
  const bool reads = !legacy && (m.opcode == e::kElkUrbOpcodeReadHword || m.opcode == e::kElkUrbOpcodeReadOword);
  if (reads && m.rlen == 0) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = m.mlen;
  d.rlen = m.rlen;
  d.header_present = g >= Generation::Gen5;
  const uint32_t swz = static_cast<uint32_t>(m.swizzle);
  uint32_t fc;
  if (legacy) {
    fc = m.opcode | (uint32_t(m.global_offset) << 4) | (swz << 10) | (m.allocate ? 1u << 13 : 0u) | (m.used ? 1u << 14 : 0u) |
         (m.complete ? 1u << 15 : 0u);
  } else if (g <= Generation::Gen7_5) {
    fc = m.opcode | (uint32_t(m.global_offset) << 3) | (swz << 14) | (m.complete ? 1u << 15 : 0u) | (m.per_slot_offset ? 1u << 16 : 0u);
  } else {
    fc = m.opcode | (uint32_t(m.global_offset) << 4) | (swz << 15) | (m.per_slot_offset ? 1u << 17 : 0u);
  }
  d.function_control = fc;
  return d;
}

UrbBlockMessage parse_urb_block_descriptor(Generation g, uint32_t desc) {
  const Descriptor d = parse_descriptor(g, desc);
  UrbBlockMessage m;
  m.mlen = d.mlen;
  m.rlen = d.rlen;
  const uint32_t fc = d.function_control;
  if (g <= Generation::Gen6) {
    m.opcode = static_cast<uint8_t>(fc & 0xFu);
    m.global_offset = static_cast<uint16_t>((fc >> 4) & 0x3Fu);
    m.swizzle = static_cast<UrbSwizzle>((fc >> 10) & 3u);
    m.allocate = (fc >> 13) & 1u;
    m.used = (fc >> 14) & 1u;
    m.complete = (fc >> 15) & 1u;
  } else if (g <= Generation::Gen7_5) {
    m.opcode = static_cast<uint8_t>(fc & 7u);
    m.global_offset = static_cast<uint16_t>((fc >> 3) & 0x7FFu);
    m.swizzle = static_cast<UrbSwizzle>((fc >> 14) & 1u);
    m.complete = (fc >> 15) & 1u;
    m.per_slot_offset = (fc >> 16) & 1u;
  } else {
    m.opcode = static_cast<uint8_t>(fc & 0xFu);
    m.global_offset = static_cast<uint16_t>((fc >> 4) & 0x7FFu);
    m.swizzle = static_cast<UrbSwizzle>((fc >> 15) & 1u);
    m.per_slot_offset = (fc >> 17) & 1u;
  }
  return m;
}

uint32_t urb_block_write_part_count(uint32_t data_registers) { return (data_registers + kUrbBlockMaxData - 1) / kUrbBlockMaxData; }

Optional<UrbWritePart> urb_block_write_part(Generation g, uint32_t data_registers, uint32_t global_offset, bool interleaved, uint32_t index) {
  const uint32_t parts = urb_block_write_part_count(data_registers);
  if (g > Generation::Gen8 || index >= parts) [[unlikely]]
    return {};
  const uint32_t first = index * kUrbBlockMaxData;
  uint32_t count = data_registers - first < kUrbBlockMaxData ? data_registers - first : kUrbBlockMaxData;
  const bool pad = g >= Generation::Gen6 && (count & 1u) != 0;
  count += pad ? 1u : 0u;
  // Interleaved: one 256-bit row per two registers (rule 3); otherwise one per register.
  const uint32_t advance = interleaved ? first / 2u : first;
  const uint32_t limit = block_offset_limit(g);
  if (global_offset > limit || advance > limit - global_offset) [[unlikely]]
    return {};
  UrbWritePart p;
  p.global_offset = static_cast<uint16_t>(global_offset + advance);
  p.first = static_cast<uint16_t>(first);
  p.count = static_cast<uint8_t>(count);
  p.mlen = static_cast<uint8_t>(1u + count);
  p.padded = pad;
  p.last = index + 1 == parts;
  return p;
}

Optional<Instruction> urb_all_channels_code(const DeviceTraits& device, const Operand& header) {
  const Generation g = device.generation;
  if (g < Generation::Gen7 || g > Generation::Gen8) [[unlikely]]
    return {};
  return header_scalar_op(device, Mnemonic::Or, header, 5, grf(0, 20, Type::UD, kScalarRegion), immediate(Type::UD, 0xFF00u));
}

// --- FF_SYNC -----------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> ff_sync_header_dw0(const FfSyncHeader& h) {
  if (h.so_vertices > kFfSyncMaxSoVertices || h.so_primitives > kFfSyncMaxPrimitives) [[unlikely]]
    return {};
  return (uint32_t(h.so_vertices) << 16) | h.so_primitives;
}

Optional<uint32_t> ff_sync_header_dw1(const FfSyncHeader& h) {
  if (h.primitives > kFfSyncMaxPrimitives) [[unlikely]]
    return {};
  return h.primitives;
}

Optional<Descriptor> ff_sync_descriptor(Generation g) {
  if (g > Generation::Gen6) [[unlikely]]
    return {};
  UrbBlockMessage m;
  m.opcode = e::kElkUrbOpcodeWriteOword;   // FF_SYNC shares the number 1 on Gen4 to Gen6
  m.allocate = true;
  m.mlen = 1;
  m.rlen = 1;
  return urb_block_descriptor(g, m);
}

FfSyncResponse parse_ff_sync_response(uint32_t dw0) {
  FfSyncResponse r;
  r.handle_valid = (dw0 >> 31) & 1u;
  r.handle_id = static_cast<uint8_t>((dw0 >> 16) & 0xFFu);
  r.handle = static_cast<uint16_t>(dw0 & 0xFFFu);
  return r;
}

Optional<uint32_t> urb_ff_header_dw2(Generation g, uint8_t topology, bool start, bool end, uint16_t so_primitives, bool final_write) {
  if (g > Generation::Gen6 || topology > 31 || (so_primitives != 0 && (g != Generation::Gen6 || !final_write))) [[unlikely]]
    return {};
  return (end ? 1u : 0u) | (start ? 2u : 0u) | (uint32_t(topology) << 2) | (uint32_t(so_primitives) << 16);
}

Optional<uint32_t> urb_vec4_channel_masks_dw5(uint8_t mask0, uint8_t mask1) {
  if (mask0 > 15 || mask1 > 15) [[unlikely]]
    return {};
  return (uint32_t(mask0) | (uint32_t(mask1) << 4)) << 8;
}

// --- Xe2 and later --------------------------------------------------------------------------------------------------------------------

Optional<LscMessage> urb_lsc_message(Generation g, const UrbLscMessage& u) {
  if (!has_urb_through_lsc(g)) [[unlikely]]
    return {};
  LscMessage m;
  m.sfid = e::kSfidUrb;
  m.addr_size = e::kLscAddrSizeA32;
  m.data_size = e::kLscDataSizeD32;
  m.surface_type = e::kLscAddrSurftypeFlat;
  m.channels = u.channels;
  switch (u.op) {
    case UrbLscOp::Load:
      m.opcode = e::kLscOpLoad;
      m.elements = u.components;
      m.cache = e::kXe2LscCacheLoadL1ucL3uc;
      break;
    case UrbLscOp::Store:
      m.opcode = e::kLscOpStore;
      m.elements = u.components;
      m.cache = e::kXe2LscCacheStoreL1ucL3uc;
      break;
    case UrbLscOp::StoreCmask:
      m.opcode = e::kLscOpStoreCmask;
      m.cmask = u.components;
      m.cache = e::kXe2LscCacheStoreL1ucL3uc;
      break;
    default:
      return {};
  }
  return m;
}

Optional<Descriptor> urb_lsc_descriptor(Generation g, const UrbLscMessage& u) {
  const Optional<LscMessage> m = urb_lsc_message(g, u);
  if (!m.has_value()) [[unlikely]]
    return {};
  return lsc_descriptor(g, m.value());
}

Optional<uint32_t> urb_lsc_ex_bits(Generation g, const UrbLscMessage& u) {
  if (!has_urb_through_lsc(g) || u.global_offset_slots > (1u << 15)) [[unlikely]]
    return {};
  return lsc_ex_flat(g, static_cast<int32_t>(u.global_offset_slots * kUrbSlotBytes));
}

Optional<uint64_t> urb_lsc_descriptor64(Generation g, const UrbLscMessage& u) {
  const Optional<LscMessage> m = urb_lsc_message(g, u);
  if (!m.has_value() || u.global_offset_slots >= (1u << 19)) [[unlikely]]
    return {};
  LscDescriptor64 d;
  d.opcode = m.value().opcode;
  d.elements = m.value().elements;
  d.cmask = m.value().cmask;
  d.data_size = m.value().data_size;
  d.addr_type_size = e::kLscUrbAddrTypeSizeA32A32Index;
  d.cache = m.value().cache;
  d.global_offset = static_cast<int32_t>(u.global_offset_slots * (kUrbSlotBytes / 4u));   // 4-byte elements with SENDG
  return lsc_descriptor64(g, e::kSfidUrb, d);
}

Optional<InstructionSequence> urb_lsc_dynamic_cmask_code(const DeviceTraits& device, uint32_t static_desc, const Operand& mask,
                                                        const Operand& temp) {
  if (!has_urb_through_lsc(device.generation) || (static_desc & 0xF000u) != 0 || !is_grf_scalar(mask) || !is_grf_scalar(temp)) [[unlikely]]
    return {};
  InstructionSequence s;
  bool ok = s.push(scalar_op(device, Mnemonic::Shl, temp, scalar_source(mask), immediate(Type::UD, 12u)));
  ok = ok && s.push(scalar_op(device, Mnemonic::Or, a0_descriptor_destination(), scalar_source(temp), immediate(Type::UD, static_desc)));
  if (!ok) [[unlikely]]
    return {};
  return s;
}

}  // namespace hardware::intel_eu
