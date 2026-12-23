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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuDataPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;
using Op = DataPortOp;

constexpr uint32_t kScratchOffsetLimit = 4095;   // bits 11:0
constexpr uint32_t kScratchCategory = 1u << 18, kScratchWrite = 1u << 17, kScratchDword = 1u << 16, kScratchInvalidate = 1u << 15;

enum class Kind : uint8_t { Untyped, UntypedAtomic, A64Untyped, A64Atomic, Typed, TypedAtomic, Scattered, Block, Fence, Scratch };

Kind kind_of(Op op) {
  switch (op) {
    case Op::UntypedRead: case Op::UntypedWrite: return Kind::Untyped;
    case Op::UntypedAtomic: case Op::UntypedFloatAtomic: return Kind::UntypedAtomic;
    case Op::A64UntypedRead: case Op::A64UntypedWrite: return Kind::A64Untyped;
    case Op::A64UntypedAtomic: case Op::A64UntypedFloatAtomic: return Kind::A64Atomic;
    case Op::TypedRead: case Op::TypedWrite: return Kind::Typed;
    case Op::TypedAtomic: return Kind::TypedAtomic;
    case Op::ByteScatteredRead: case Op::ByteScatteredWrite: case Op::DwordScatteredRead: case Op::DwordScatteredWrite:
    case Op::A64ScatteredRead: case Op::A64ScatteredWrite: case Op::ConstantDwordScatteredRead:
      return Kind::Scattered;
    case Op::OwordBlockRead: case Op::UnalignedOwordBlockRead: case Op::OwordBlockWrite: case Op::A64OwordBlockRead:
    case Op::A64UnalignedOwordBlockRead: case Op::A64OwordBlockWrite: case Op::ConstantOwordBlockRead:
    case Op::ConstantUnalignedOwordBlockRead:
      return Kind::Block;
    case Op::MemoryFence: case Op::RenderCacheFence: return Kind::Fence;
    case Op::ScratchRead: case Op::ScratchWrite: return Kind::Scratch;
  }
  return Kind::Fence;
}

bool is_write(Op op) {
  return op == Op::UntypedWrite || op == Op::A64UntypedWrite || op == Op::TypedWrite || op == Op::ByteScatteredWrite ||
         op == Op::DwordScatteredWrite || op == Op::A64ScatteredWrite || op == Op::OwordBlockWrite || op == Op::A64OwordBlockWrite ||
         op == Op::ScratchWrite;
}
bool is_float_atomic(Op op) { return op == Op::UntypedFloatAtomic || op == Op::A64UntypedFloatAtomic; }
bool is_a64(Op op) {
  return op == Op::A64UntypedRead || op == Op::A64UntypedWrite || op == Op::A64UntypedAtomic || op == Op::A64UntypedFloatAtomic ||
         op == Op::A64ScatteredRead || op == Op::A64ScatteredWrite || op == Op::A64OwordBlockRead || op == Op::A64UnalignedOwordBlockRead ||
         op == Op::A64OwordBlockWrite;
}

struct Route {
  uint8_t sfid = 0, type = 0;
};

// The shared function and message type of `op` on `g` (Opcodes companion: Ivy Bridge data cache and render cache tables, Haswell data
// cache port 0 and 1 tables, the Gen9 table). Empty where the generation lacks the message.
Optional<Route> route(Generation g, const DataPortMessage& m) {
  if (g < Generation::Gen7 || g > Generation::Gen12) [[unlikely]]
    return {};
  const bool ivb = g == Generation::Gen7;
  const uint8_t dc = static_cast<uint8_t>(e::kGfx7SfidDataportDataCache), dc1 = static_cast<uint8_t>(e::kSfidHdc1);
  const uint8_t rc = static_cast<uint8_t>(e::kGfx6SfidDataportRenderCache), cc = static_cast<uint8_t>(e::kGfx6SfidDataportConstantCache);
  auto r = [](uint32_t sfid, uint32_t type) { return Optional<Route>(Route{static_cast<uint8_t>(sfid), static_cast<uint8_t>(type)}); };
  switch (m.op) {
    case Op::UntypedRead: return ivb ? r(dc, e::kGfx7DataportDcUntypedSurfaceRead) : r(dc1, e::kHswDataportDcPort1UntypedSurfaceRead);
    case Op::UntypedWrite: return ivb ? r(dc, e::kGfx7DataportDcUntypedSurfaceWrite) : r(dc1, e::kHswDataportDcPort1UntypedSurfaceWrite);
    case Op::UntypedAtomic: return ivb ? r(dc, e::kGfx7DataportDcUntypedAtomicOp) : r(dc1, e::kHswDataportDcPort1UntypedAtomicOp);
    case Op::UntypedFloatAtomic:
      if (g < Generation::Gen9) return {};
      return r(dc1, e::kDataportDcPort1UntypedAtomicFloatOp);
    case Op::A64UntypedRead:
      if (g < Generation::Gen8) return {};
      return r(dc1, e::kGfx8DataportDcPort1A64UntypedSurfaceRead);
    case Op::A64UntypedWrite:
      if (g < Generation::Gen8) return {};
      return r(dc1, e::kGfx8DataportDcPort1A64UntypedSurfaceWrite);
    case Op::A64UntypedAtomic:
      if (g < Generation::Gen8 || (m.element_bytes == 2 && g < Generation::Gen12)) return {};
      return m.element_bytes == 2 ? r(dc1, e::kGfx12DataportDcPort1A64UntypedAtomicHalfIntOp) : r(dc1, e::kGfx8DataportDcPort1A64UntypedAtomicOp);
    case Op::A64UntypedFloatAtomic:
      if (g < Generation::Gen9 || (m.element_bytes == 2 && g < Generation::Gen12)) return {};
      return m.element_bytes == 2 ? r(dc1, e::kGfx12DataportDcPort1A64UntypedAtomicHalfFloatOp) : r(dc1, e::kDataportDcPort1A64UntypedAtomicFloatOp);
    // Ivy Bridge has no data cache 1: its typed messages are render cache messages.
    case Op::TypedRead: return ivb ? r(rc, e::kGfx7DataportRcTypedSurfaceRead) : r(dc1, e::kHswDataportDcPort1TypedSurfaceRead);
    case Op::TypedWrite: return ivb ? r(rc, e::kGfx7DataportRcTypedSurfaceWrite) : r(dc1, e::kHswDataportDcPort1TypedSurfaceWrite);
    case Op::TypedAtomic: return ivb ? r(rc, e::kGfx7DataportRcTypedAtomicOp) : r(dc1, e::kHswDataportDcPort1TypedAtomicOp);
    case Op::ByteScatteredRead: return r(dc, e::kGfx7DataportDcByteScatteredRead);
    case Op::ByteScatteredWrite: return r(dc, e::kGfx7DataportDcByteScatteredWrite);
    case Op::DwordScatteredRead: return r(dc, e::kGfx7DataportDcDwordScatteredRead);
    case Op::DwordScatteredWrite: return r(dc, e::kGfx7DataportDcDwordScatteredWrite);
    case Op::A64ScatteredRead:
      if (g < Generation::Gen9) return {};
      return r(dc1, e::kGfx9DataportDcPort1A64ScatteredRead);
    case Op::A64ScatteredWrite:
      if (g < Generation::Gen8) return {};
      return r(dc1, e::kGfx8DataportDcPort1A64ScatteredWrite);
    case Op::OwordBlockRead: return r(dc, e::kGfx7DataportDcOwordBlockRead);
    case Op::UnalignedOwordBlockRead: return r(dc, e::kGfx7DataportDcUnalignedOwordBlockRead);
    case Op::OwordBlockWrite: return r(dc, e::kGfx7DataportDcOwordBlockWrite);
    case Op::A64OwordBlockRead: case Op::A64UnalignedOwordBlockRead:
      if (g < Generation::Gen8) return {};
      return r(dc1, e::kGfx8DataportDcPort1A64OwordBlockRead);
    case Op::A64OwordBlockWrite:
      if (g < Generation::Gen8) return {};
      return r(dc1, e::kGfx8DataportDcPort1A64OwordBlockWrite);
    // The constant cache takes the data cache's read types (block, unaligned block, dword scattered).
    case Op::ConstantOwordBlockRead: return r(cc, e::kGfx7DataportDcOwordBlockRead);
    case Op::ConstantUnalignedOwordBlockRead: return r(cc, e::kGfx7DataportDcUnalignedOwordBlockRead);
    case Op::ConstantDwordScatteredRead: return r(cc, e::kGfx7DataportDcDwordScatteredRead);
    case Op::MemoryFence: return r(dc, e::kGfx7DataportDcMemoryFence);
    case Op::RenderCacheFence: return r(rc, e::kGfx7DataportRcMemoryFence);
    case Op::ScratchRead: case Op::ScratchWrite:
      if (g > Generation::Gen8) return {};
      return r(dc, 0);
  }
  return {};
}

// The message with only the fields its operation has, the others at their defaults.
DataPortMessage canonical(const DataPortMessage& m) {
  DataPortMessage c;
  c.op = m.op;
  c.header = m.header;
  const Kind k = kind_of(m.op);
  if (k != Kind::Fence && k != Kind::Scratch) c.binding_table_index = m.binding_table_index;
  switch (k) {
    case Kind::Untyped: case Kind::A64Untyped:
      c.channels = m.channels;
      c.components = m.components;
      break;
    case Kind::UntypedAtomic:
      c.channels = m.channels;
      c.atomic_op = m.atomic_op;
      c.return_data = m.return_data;
      break;
    case Kind::A64Atomic:
      c.channels = m.channels;
      c.atomic_op = m.atomic_op;
      c.return_data = m.return_data;
      c.element_bytes = m.element_bytes;
      break;
    case Kind::Typed:
      c.components = m.components;
      c.coordinates = m.coordinates;
      c.high_slot_group = m.high_slot_group;
      break;
    case Kind::TypedAtomic:
      c.coordinates = m.coordinates;
      c.high_slot_group = m.high_slot_group;
      c.atomic_op = m.atomic_op;
      c.return_data = m.return_data;
      break;
    case Kind::Scattered:
      c.channels = m.channels;
      if (m.op == Op::ByteScatteredRead || m.op == Op::ByteScatteredWrite || m.op == Op::A64ScatteredRead || m.op == Op::A64ScatteredWrite)
        c.element_bytes = m.element_bytes;
      break;
    case Kind::Block:
      c.owords = m.owords;
      c.high_oword = m.high_oword;
      break;
    case Kind::Fence:
      c.commit = m.commit;
      break;
    case Kind::Scratch:
      c.scratch_offset = m.scratch_offset;
      c.scratch_registers = m.scratch_registers;
      c.scratch_dwords = m.scratch_dwords;
      if (m.op == Op::ScratchRead) c.invalidate_after_read = m.invalidate_after_read;
      break;
  }
  return c;
}

// Header rules of 11.11.6: required, forbidden, or the caller's choice.
enum class HeaderRule : uint8_t { Required, Forbidden, Optional };
HeaderRule header_rule(Generation g, Op op) {
  switch (kind_of(op)) {
    case Kind::Untyped: case Kind::UntypedAtomic:
      return g == Generation::Gen7 ? HeaderRule::Required : HeaderRule::Optional;
    case Kind::A64Untyped: case Kind::A64Atomic:
      return HeaderRule::Forbidden;
    case Kind::Typed: case Kind::TypedAtomic:
      return g < Generation::Gen11 ? HeaderRule::Required : HeaderRule::Optional;
    case Kind::Scattered:
      return is_a64(op) ? HeaderRule::Forbidden : HeaderRule::Optional;
    case Kind::Block: case Kind::Fence: case Kind::Scratch:
      return HeaderRule::Required;
  }
  return HeaderRule::Required;
}

bool vector_channels_ok(uint8_t channels) { return channels == 8 || channels == 16; }

Optional<uint8_t> block_size_code(Generation g, const DataPortMessage& m) {
  if (m.high_oword && m.owords != 1) [[unlikely]]
    return {};
  switch (m.owords) {
    case 1: return static_cast<uint8_t>(m.high_oword ? e::kDataportOwordBlock1Owordhigh : e::kDataportOwordBlock1Owordlow);
    case 2: return static_cast<uint8_t>(e::kDataportOwordBlock2Owords);
    case 4: return static_cast<uint8_t>(e::kDataportOwordBlock4Owords);
    case 8: return static_cast<uint8_t>(e::kDataportOwordBlock8Owords);
    case 16:
      if (g != Generation::Gen12 || is_a64(m.op)) [[unlikely]]
        return {};
      return static_cast<uint8_t>(e::kGfx12DataportOwordBlock16Owords);
    default: return {};
  }
}

// Scratch block size code (bits 13:12): 1, 2, 4 registers, and 8 from Haswell.
Optional<uint8_t> scratch_size_code(Generation g, uint8_t registers) {
  switch (registers) {
    case 1: return uint8_t(0);
    case 2: return uint8_t(1);
    case 4: return uint8_t(2);
    case 8:
      if (g < Generation::Gen7_5) [[unlikely]]
        return {};
      return uint8_t(3);
    default: return {};
  }
}

uint8_t log2_small(uint8_t bytes) { return bytes == 1 ? 0 : (bytes == 2 ? 1 : (bytes == 4 ? 2 : 3)); }

struct Encoded {
  DataPortLayout layout;
  uint32_t control = 0;   // bits 13:8 as a 6-bit value; scratch: the whole function control
};

Optional<Encoded> encode(Generation g, const DataPortMessage& m) {
  if (static_cast<uint8_t>(m.op) >= kDataPortOpCount || !(canonical(m) == m)) [[unlikely]]
    return {};
  const Optional<Route> rt = route(g, m);
  if (!rt.has_value()) [[unlikely]]
    return {};
  const HeaderRule rule = header_rule(g, m.op);
  if ((rule == HeaderRule::Required && !m.header) || (rule == HeaderRule::Forbidden && m.header)) [[unlikely]]
    return {};
  if (is_a64(m.op) && m.binding_table_index != e::kBtiStatelessIaCoherent && m.binding_table_index != e::kBtiStatelessNonCoherent) [[unlikely]]
    return {};
  Encoded out;
  DataPortLayout& l = out.layout;
  l.sfid = rt.value().sfid;
  l.message_type = rt.value().type;
  l.header = m.header ? 1 : 0;
  const uint8_t rpv = static_cast<uint8_t>(m.channels / 8);   // registers per vector of dwords (32-byte registers on Gen7 to Gen12)
  const bool write = is_write(m.op);
  switch (kind_of(m.op)) {
    case Kind::Untyped: case Kind::A64Untyped: {
      const Optional<uint8_t> mask = data_port_channel_mask(m.components);
      if (!vector_channels_ok(m.channels) || !mask.has_value()) [[unlikely]]
        return {};
      const uint32_t simd = m.channels == 16 ? e::kHdc1SurfaceSimdModeSimd16 : e::kHdc1SurfaceSimdModeSimd8;
      out.control = mask.value() | (simd << 4);
      l.address_registers = static_cast<uint8_t>(m.op == Op::A64UntypedRead || m.op == Op::A64UntypedWrite ? 2 * rpv : rpv);
      (write ? l.data_registers : l.response) = static_cast<uint8_t>(m.components * rpv);
      break;
    }
    case Kind::UntypedAtomic: {
      const bool fl = is_float_atomic(m.op);
      const Optional<uint8_t> operands = data_port_atomic_operands(m.atomic_op, fl);
      if (!vector_channels_ok(m.channels) || !operands.has_value()) [[unlikely]]
        return {};
      out.control = m.atomic_op | (m.channels == 8 ? 1u << 4 : 0u) | (m.return_data ? 1u << 5 : 0u);
      l.address_registers = rpv;
      l.data_registers = static_cast<uint8_t>(operands.value() * rpv);
      l.response = m.return_data ? rpv : 0;
      break;
    }
    case Kind::A64Atomic: {
      // Bit 4 says 64-bit data here, so the message has no SIMD16 form. The 16-bit forms keep one element per doubleword lane.
      const bool fl = is_float_atomic(m.op);
      const Optional<uint8_t> operands = data_port_atomic_operands(m.atomic_op, fl);
      if (m.channels != 8 || !operands.has_value() || (m.element_bytes != 2 && m.element_bytes != 4 && m.element_bytes != 8)) [[unlikely]]
        return {};
      const uint8_t per = m.element_bytes == 8 ? 2 : 1;
      out.control = m.atomic_op | (m.element_bytes == 8 ? 1u << 4 : 0u) | (m.return_data ? 1u << 5 : 0u);
      l.address_registers = 2;
      l.data_registers = static_cast<uint8_t>(operands.value() * per);
      l.response = m.return_data ? per : 0;
      break;
    }
    case Kind::Typed: {
      const Optional<uint8_t> mask = data_port_channel_mask(m.components);
      if (!mask.has_value() || m.coordinates == 0 || m.coordinates > 4) [[unlikely]]
        return {};
      out.control = mask.value() | ((m.high_slot_group ? 2u : 1u) << 4);
      l.address_registers = m.coordinates;
      (write ? l.data_registers : l.response) = m.components;
      break;
    }
    case Kind::TypedAtomic: {
      const Optional<uint8_t> operands = data_port_atomic_operands(m.atomic_op, false);
      if (!operands.has_value() || m.coordinates == 0 || m.coordinates > 4) [[unlikely]]
        return {};
      out.control = m.atomic_op | (m.high_slot_group ? 1u << 4 : 0u) | (m.return_data ? 1u << 5 : 0u);
      l.address_registers = m.coordinates;
      l.data_registers = operands.value();
      l.response = m.return_data ? 1 : 0;
      break;
    }
    case Kind::Scattered: {
      if (!vector_channels_ok(m.channels)) [[unlikely]]
        return {};
      const uint32_t simd16 = m.channels == 16 ? 1u : 0u;
      if (m.op == Op::ByteScatteredRead || m.op == Op::ByteScatteredWrite || m.op == Op::A64ScatteredRead || m.op == Op::A64ScatteredWrite) {
        if (m.element_bytes != 1 && m.element_bytes != 2 && m.element_bytes != 4) [[unlikely]]
          return {};
      }
      if (m.op == Op::ByteScatteredRead || m.op == Op::ByteScatteredWrite) {
        out.control = simd16 | (uint32_t(log2_small(m.element_bytes)) << 2);
      } else if (m.op == Op::A64ScatteredRead || m.op == Op::A64ScatteredWrite) {
        // Subtype 0 (byte) in bits 1:0: the only subtype 11.11.6 gives a payload for.
        out.control = (uint32_t(log2_small(m.element_bytes)) << 2) | (simd16 << 4) | e::kGfx8A64ScatteredSubtypeByte;
      } else {
        out.control = simd16 | 2u;   // dword scattered: bit 1 always set (8 or 16 dwords)
      }
      l.address_registers = static_cast<uint8_t>(is_a64(m.op) ? 2 * rpv : rpv);
      (write ? l.data_registers : l.response) = rpv;
      break;
    }
    case Kind::Block: {
      const Optional<uint8_t> code = block_size_code(g, m);
      if (!code.has_value()) [[unlikely]]
        return {};
      out.control = code.value();
      if (m.op == Op::A64UnalignedOwordBlockRead) out.control |= 1u << 3;
      const uint8_t regs = static_cast<uint8_t>(m.owords <= 2 ? 1 : m.owords / 2);
      (write ? l.data_registers : l.response) = regs;
      break;
    }
    case Kind::Fence:
      out.control = m.commit ? 1u << 5 : 0u;
      l.response = m.commit ? 1 : 0;
      break;
    case Kind::Scratch: {
      const Optional<uint8_t> code = scratch_size_code(g, m.scratch_registers);
      if (!code.has_value() || m.scratch_offset > kScratchOffsetLimit) [[unlikely]]
        return {};
      out.control = kScratchCategory | (write ? kScratchWrite : 0u) | (m.scratch_dwords ? kScratchDword : 0u) |
                    (m.invalidate_after_read ? kScratchInvalidate : 0u) | (uint32_t(code.value()) << 12) | m.scratch_offset;
      (write ? l.data_registers : l.response) = m.scratch_registers;
      break;
    }
  }
  if (uint32_t(l.header) + l.address_registers + l.data_registers > kMaxMessageLength || l.response > kMaxResponseLength ||
      uint32_t(l.header) + l.address_registers == 0) [[unlikely]]
    return {};
  return out;
}

uint32_t function_control(const Encoded& enc, const DataPortMessage& m) {
  if (kind_of(m.op) == Kind::Scratch) return enc.control;
  return uint32_t(m.binding_table_index) | (enc.control << 8) | (uint32_t(enc.layout.message_type) << 14);
}

}  // namespace

Optional<uint8_t> data_port_channel_mask(uint32_t components) {
  if (components == 0 || components > 4) [[unlikely]]
    return {};
  return static_cast<uint8_t>(0xFu & (0xFu << components));
}

Optional<uint8_t> data_port_atomic_operands(uint8_t atomic_op, bool float_op) {
  if (float_op) {
    if (atomic_op < e::kAopFmax || atomic_op > e::kAopFcmpwr) [[unlikely]]
      return {};
    return static_cast<uint8_t>(atomic_op == e::kAopFcmpwr ? 2 : 1);
  }
  if (atomic_op < e::kAopAnd || atomic_op > e::kAopPredec) [[unlikely]]
    return {};
  if (atomic_op == e::kAopInc || atomic_op == e::kAopDec || atomic_op == e::kAopPredec) return uint8_t(0);
  return static_cast<uint8_t>(atomic_op == e::kAopCmpwr ? 2 : 1);
}

Optional<DataPortLayout> data_port_layout(Generation g, const DataPortMessage& m) {
  const Optional<Encoded> enc = encode(g, m);
  if (!enc.has_value()) [[unlikely]]
    return {};
  return enc.value().layout;
}

Optional<uint32_t> data_port_message_control(Generation g, const DataPortMessage& m) {
  const Optional<Encoded> enc = encode(g, m);
  if (!enc.has_value()) [[unlikely]]
    return {};
  return enc.value().control;
}

Optional<Descriptor> data_port_descriptor(Generation g, const DataPortMessage& m, bool split) {
  const Optional<Encoded> enc = encode(g, m);
  if (!enc.has_value()) [[unlikely]]
    return {};
  const DataPortLayout& l = enc.value().layout;
  if (split && (g < Generation::Gen9 || l.data_registers == 0 || l.data_registers > max_extended_length(g))) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = static_cast<uint8_t>(l.header + l.address_registers + (split ? 0 : l.data_registers));
  d.rlen = l.response;
  d.header_present = m.header;
  d.function_control = function_control(enc.value(), m);
  if (!make_descriptor(g, d).has_value()) [[unlikely]]
    return {};
  return d;
}

Optional<uint32_t> data_port_ex_mlen(Generation g, const DataPortMessage& m) {
  const Optional<Encoded> enc = encode(g, m);
  if (!enc.has_value()) [[unlikely]]
    return {};
  return enc.value().layout.data_registers;
}

Optional<DataPortMessage> parse_data_port_descriptor(Generation g, uint8_t sfid, uint32_t desc) {
  if (g < Generation::Gen7 || g > Generation::Gen12) [[unlikely]]
    return {};
  const Descriptor d = parse_descriptor(g, desc);
  const uint32_t fc = d.function_control;
  DataPortMessage m;
  m.header = d.header_present;
  // Scratch: data cache, category bit 18, Gen7 to Gen8.
  if (sfid == e::kGfx7SfidDataportDataCache && g <= Generation::Gen8 && (fc & kScratchCategory) != 0) {
    m.op = (fc & kScratchWrite) ? Op::ScratchWrite : Op::ScratchRead;
    m.scratch_dwords = (fc & kScratchDword) != 0;
    m.invalidate_after_read = (fc & kScratchInvalidate) != 0;
    m.scratch_registers = static_cast<uint8_t>(1u << ((fc >> 12) & 3u));
    m.scratch_offset = static_cast<uint16_t>(fc & kScratchOffsetLimit);
    if ((fc & (1u << 14)) != 0) [[unlikely]]   // reserved between the block size and the invalidate bit
      return {};
    if (!encode(g, m).has_value()) [[unlikely]]
      return {};
    return m;
  }
  // Gen7 and Gen7.5: bit 18 is the category, only 0 (scratch aside) is a surface message.
  if (g <= Generation::Gen7_5 && (fc & kScratchCategory) != 0) [[unlikely]]
    return {};
  const uint8_t type = static_cast<uint8_t>((fc >> 14) & (g <= Generation::Gen7_5 ? 0xFu : 0x1Fu));
  const uint32_t control = (fc >> 8) & 0x3Fu;
  const uint8_t bti = static_cast<uint8_t>(fc & 0xFFu);
  // Find the operation whose route on this generation is (sfid, type). The A64 atomics have a second type for their 16-bit forms; the A64
  // block read has an unaligned form in bits 4:3.
  for (uint32_t i = 0; i < kDataPortOpCount; ++i) {
    DataPortMessage probe;
    probe.op = static_cast<Op>(i);
    if (kind_of(probe.op) == Kind::Scratch) continue;
    static constexpr uint8_t kElementProbes[2] = {4, 2};
    for (uint8_t elem : kElementProbes) {
      probe.element_bytes = elem;
      const Optional<Route> rt = route(g, probe);
      if (!rt.has_value() || rt.value().sfid != sfid || rt.value().type != type) continue;
      if (probe.op == Op::A64OwordBlockRead || probe.op == Op::A64UnalignedOwordBlockRead) {
        const uint32_t align = (control >> 3) & 3u;
        if ((align == 1) != (probe.op == Op::A64UnalignedOwordBlockRead) || align > 1) continue;
      }
      DataPortMessage out;
      out.op = probe.op;
      out.header = m.header;
      if (kind_of(out.op) != Kind::Fence) out.binding_table_index = bti;
      switch (kind_of(out.op)) {
        case Kind::Untyped: case Kind::A64Untyped: {
          const uint32_t simd = (control >> 4) & 3u;
          if (simd != e::kHdc1SurfaceSimdModeSimd8 && simd != e::kHdc1SurfaceSimdModeSimd16) [[unlikely]]
            return {};
          out.channels = simd == e::kHdc1SurfaceSimdModeSimd16 ? 16 : 8;
          out.components = static_cast<uint8_t>(4u - static_cast<uint32_t>(__builtin_popcount(control & 0xFu)));
          break;
        }
        case Kind::UntypedAtomic:
          out.atomic_op = static_cast<uint8_t>(control & (is_float_atomic(out.op) ? 0x3u : 0xFu));
          if (is_float_atomic(out.op) && (control & 0xCu) != 0) [[unlikely]]
            return {};
          out.channels = (control & (1u << 4)) ? 8 : 16;
          out.return_data = (control & (1u << 5)) != 0;
          break;
        case Kind::A64Atomic:
          out.atomic_op = static_cast<uint8_t>(control & (is_float_atomic(out.op) ? 0x3u : 0xFu));
          if (is_float_atomic(out.op) && (control & 0xCu) != 0) [[unlikely]]
            return {};
          out.element_bytes = elem == 2 ? 2 : ((control & (1u << 4)) ? 8 : 4);
          out.return_data = (control & (1u << 5)) != 0;
          break;
        case Kind::Typed: {
          const uint32_t slot = (control >> 4) & 3u;
          if (slot != 1 && slot != 2) [[unlikely]]
            return {};
          out.high_slot_group = slot == 2;
          out.components = static_cast<uint8_t>(4u - static_cast<uint32_t>(__builtin_popcount(control & 0xFu)));
          const uint32_t data = is_write(out.op) ? out.components : 0u;
          const uint32_t fixed = (m.header ? 1u : 0u) + data;
          if (d.mlen <= fixed) [[unlikely]]
            return {};
          out.coordinates = static_cast<uint8_t>(d.mlen - fixed);
          break;
        }
        case Kind::TypedAtomic: {
          out.atomic_op = static_cast<uint8_t>(control & 0xFu);
          out.high_slot_group = (control & (1u << 4)) != 0;
          out.return_data = (control & (1u << 5)) != 0;
          const Optional<uint8_t> operands = data_port_atomic_operands(out.atomic_op, false);
          if (!operands.has_value()) [[unlikely]]
            return {};
          const uint32_t fixed = (m.header ? 1u : 0u) + operands.value();
          if (d.mlen <= fixed) [[unlikely]]
            return {};
          out.coordinates = static_cast<uint8_t>(d.mlen - fixed);
          break;
        }
        case Kind::Scattered:
          out.channels = (control & 1u) ? 16 : 8;
          if (out.op == Op::ByteScatteredRead || out.op == Op::ByteScatteredWrite) {
            if ((control & 0x32u) != 0) [[unlikely]]
              return {};
            out.element_bytes = static_cast<uint8_t>(1u << ((control >> 2) & 3u));
          } else if (out.op == Op::A64ScatteredRead || out.op == Op::A64ScatteredWrite) {
            if ((control & 0x23u) != e::kGfx8A64ScatteredSubtypeByte) [[unlikely]]
              return {};
            out.channels = (control & (1u << 4)) ? 16 : 8;
            out.element_bytes = static_cast<uint8_t>(1u << ((control >> 2) & 3u));
          } else if ((control & 0x3Eu) != 2u) [[unlikely]] {
            return {};
          }
          break;
        case Kind::Block: {
          const uint32_t code = control & 7u;
          if ((control & 0x30u) != 0 || (!is_a64(out.op) && (control & 0x8u) != 0)) [[unlikely]]
            return {};
          static constexpr uint8_t kOwords[8] = {1, 1, 2, 4, 8, 16, 0, 0};
          out.owords = kOwords[code];
          out.high_oword = code == e::kDataportOwordBlock1Owordhigh;
          break;
        }
        case Kind::Fence:
          if (bti != 0 || (control & 0x1Fu) != 0) [[unlikely]]
            return {};
          out.commit = (control & (1u << 5)) != 0;
          break;
        case Kind::Scratch:
          break;
      }
      // What the hardware reads must also be a message this unit builds: same control bits back.
      const Optional<Encoded> enc = encode(g, out);
      if (!enc.has_value() || enc.value().control != control) [[unlikely]]
        return {};
      return out;
    }
  }
  return {};
}

// --- Header code -----------------------------------------------------------------------------------------------------------------------

Optional<InstructionSequence> data_port_block_header_code(const DeviceTraits& device, const Operand& header, const Operand& offset) {
  const Generation g = device.generation;
  if (g < Generation::Gen7 || g > Generation::Gen12 || header.file != RegFile::Grf) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(copy_r0_header(device, header)) || !s.push(set_header_dword_from(device, header, 2, offset))) [[unlikely]]
    return {};
  return s;
}

Optional<InstructionSequence> data_port_a64_block_header_code(const DeviceTraits& device, const Operand& header, const Operand& address_low,
                                                              const Operand& address_high) {
  const Generation g = device.generation;
  if (g < Generation::Gen8 || g > Generation::Gen12 || header.file != RegFile::Grf) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(copy_r0_header(device, header)) || !s.push(set_header_dword_from(device, header, 0, address_low)) ||
      !s.push(set_header_dword_from(device, header, 1, address_high))) [[unlikely]]
    return {};
  return s;
}

Optional<InstructionSequence> data_port_typed_header_code(const DeviceTraits& device, const Operand& header, const Operand& mask) {
  const Generation g = device.generation;
  if (g < Generation::Gen7 || g > Generation::Gen12 || header.file != RegFile::Grf) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(zero_register(device, header)) || !s.push(set_header_dword_from(device, header, 7, mask))) [[unlikely]]
    return {};
  return s;
}

Optional<InstructionSequence> data_port_r0_header_code(const DeviceTraits& device, const Operand& header) {
  const Generation g = device.generation;
  if (g < Generation::Gen7 || g > Generation::Gen12 || header.file != RegFile::Grf) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(copy_r0_header(device, header))) [[unlikely]]
    return {};
  return s;
}

// --- SEND --------------------------------------------------------------------------------------------------------------------------------

Optional<Instruction> build_data_port_send(const DeviceTraits& device, const DataPortSend& send) {
  const Generation g = device.generation;
  const DataPortMessage& m = send.message;
  const bool split = !(send.payload.src1.file == RegFile::Arf && send.payload.src1.nr == arf::kNull);
  const Optional<Encoded> enc = encode(g, m);
  const Optional<Descriptor> desc = data_port_descriptor(g, m, split);
  if (!enc.has_value() || !desc.has_value()) [[unlikely]]
    return {};
  const bool has_response = !(send.response.file == RegFile::Arf && send.response.nr == arf::kNull);
  if (has_response != (enc.value().layout.response != 0)) [[unlikely]]
    return {};
  const Kind k = kind_of(m.op);
  const bool vector = k == Kind::Untyped || k == Kind::UntypedAtomic || k == Kind::A64Untyped || k == Kind::A64Atomic ||
                      k == Kind::Typed || k == Kind::TypedAtomic || k == Kind::Scattered;
  const uint8_t channels = (k == Kind::Typed || k == Kind::TypedAtomic) ? 8 : m.channels;
  if (vector && send.exec_size != channels) [[unlikely]]
    return {};
  SendRequest req;
  req.sfid = enc.value().layout.sfid;
  req.desc = desc.value();
  req.payload = send.payload;
  req.payload.ex_mlen = split ? enc.value().layout.data_registers : 0;
  req.response = send.response;
  req.exec_size = send.exec_size;
  req.no_mask = send.no_mask;
  return build_send(device, req);
}

}  // namespace hardware::intel_eu
