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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCommandCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {

namespace {

namespace r = reg::gfx6;

constexpr uint64_t kContextFirst = 0x28000;
constexpr uint64_t kShFirst = 0xB000, kShEnd = 0xC000;
constexpr uint64_t kConfigFirst = 0x8000, kConfigEnd = 0xB000;

// 10.10: the configuration registers a user IB may write, in ascending order.
constexpr uint32_t kConfigAllowed[] = {
    r::kGrbmGfxIndex,         r::kCpStrmoutCntl,        r::kVgtVtxVectEjectReg,     r::kVgtCacheInvalidation, r::kVgtEsgsRingSize,
    r::kVgtGsvsRingSize,      r::kVgtGsVertexReuse,     r::kVgtPrimitiveType,       r::kVgtIndexType,         r::kVgtNumIndices,
    r::kVgtNumInstances,      r::kVgtTfRingSize,        r::kVgtHsOffchipParam,      r::kVgtTfMemoryBase,      r::kPaClEnhance,
    r::kPaSuLineStippleValue, r::kPaScLineStippleState, r::kPaScEnhance,            r::kSqcCaches,            r::kSpiStaticThreadMgmt1,
    r::kSpiStaticThreadMgmt2, r::kSpiStaticThreadMgmt3, r::kSpiPsMaxWaveId,         r::kSpiConfigCntl,        r::kSpiConfigCntl1,
    r::kTaCntlAux,            r::kTaCsBcBaseAddr,
};
constexpr bool ascending() {
  for (uint32_t i = 1; i < sizeof(kConfigAllowed) / sizeof(kConfigAllowed[0]); ++i) {
    if (kConfigAllowed[i - 1] >= kConfigAllowed[i]) return false;
  }
  return true;
}
static_assert(ascending(), "the binary search needs the list in order");

bool config_allowed(uint64_t offset) {
  uint32_t low = 0, high = sizeof(kConfigAllowed) / sizeof(kConfigAllowed[0]);
  while (low < high) {
    const uint32_t mid = (low + high) / 2;
    const uint64_t value = kConfigAllowed[mid];
    if (value == offset) return true;
    low = value < offset ? mid + 1 : low;
    high = value < offset ? high : mid;
  }
  return false;
}

// The opcode lists (one bit per opcode) of the three kinds of IB.
struct OpcodeSet {
  uint64_t bits[4] = {};
  constexpr void add(uint32_t opcode) { bits[opcode >> 6] |= uint64_t{1} << (opcode & 63); }
  constexpr bool has(uint32_t opcode) const { return (bits[(opcode >> 6) & 3] >> (opcode & 63)) & 1; }
};

// Shared by the graphics and compute rings.
constexpr uint8_t kCommonOpcodes[] = {
    r::kPacket3Nop,          r::kPacket3SetBase,          r::kPacket3ClearState,         r::kPacket3DispatchDirect,
    r::kPacket3DispatchIndirect, r::kPacket3AllocGds,     r::kPacket3WriteGdsRam,        r::kPacket3AtomicGds,
    r::kPacket3Atomic,       r::kPacket3OcclusionQuery,   r::kPacket3SetPredication,     r::kPacket3CondExec,
    r::kPacket3PredExec,     r::kPacket3ContextControl,   r::kPacket3StrmoutBufferUpdate, r::kPacket3WaitRegMem,
    r::kPacket3MemWrite,     r::kPacket3PfpSyncMe,        r::kPacket3SurfaceSync,        r::kPacket3EventWrite,
    r::kPacket3EventWriteEop, r::kPacket3EventWriteEos,   r::kPacket3SetContextReg,      r::kPacket3SetContextRegIndirect,
    r::kPacket3SetShReg,     r::kPacket3SetShRegOffset,   r::kPacket3IncrementDeCounter, r::kPacket3WaitOnCeCounter,
    r::kPacket3WaitOnAvailBuffer, r::kPacket3MeWrite,
    // Checked packets (their register destinations).
    r::kPacket3CopyData,     r::kPacket3WriteData,        r::kPacket3CondWrite,          r::kPacket3CopyDw,
    r::kPacket3CpDma,
};
// The graphics ring adds the draw packets and SET_CONFIG_REG (checked).
constexpr uint8_t kGraphicsOpcodes[] = {
    r::kPacket3IndexBufferSize,  r::kPacket3DrawIndirect,      r::kPacket3DrawIndexIndirect,    r::kPacket3IndexBase,
    r::kPacket3DrawIndex2,       r::kPacket3IndexType,         r::kPacket3DrawIndirectMulti,    r::kPacket3DrawIndexAuto,
    r::kPacket3DrawIndexImmd,    r::kPacket3NumInstances,      r::kPacket3DrawIndexMultiAuto,   r::kPacket3DrawIndexOffset2,
    r::kPacket3DrawIndexMultiElement, r::kPacket3DrawIndexIndirectMulti, r::kPacket3MpegIndex,   r::kPacket3SetConfigReg,
};
constexpr uint8_t kConstantOpcodes[] = {
    r::kPacket3Nop,            r::kPacket3SetBase,            r::kPacket3SetCeDeCounters,   r::kPacket3LoadConstRam,
    r::kPacket3WriteConstRam,  r::kPacket3WriteConstRamOffset, r::kPacket3DumpConstRam,     r::kPacket3IncrementCeCounter,
    r::kPacket3WaitOnDeCounter, r::kPacket3CeWrite,
};

constexpr OpcodeSet make_set(Gfx6IbKind kind) {
  OpcodeSet set;
  if (kind == Gfx6IbKind::Constant) {
    for (const uint8_t op : kConstantOpcodes) set.add(op);
    return set;
  }
  for (const uint8_t op : kCommonOpcodes) set.add(op);
  if (kind == Gfx6IbKind::Graphics) {
    for (const uint8_t op : kGraphicsOpcodes) set.add(op);
  }
  return set;
}
constexpr OpcodeSet kSets[3] = {make_set(Gfx6IbKind::Constant), make_set(Gfx6IbKind::Graphics), make_set(Gfx6IbKind::Compute)};

// Minimum body words of the packets whose bodies are read here.
constexpr uint32_t kWriteDataMin = 3;    // control, address low, address high, data...
constexpr uint32_t kCopyDataBody = 5;    // control, source low, source high, destination low, destination high
constexpr uint32_t kCondWriteBody = 8;   // control, poll low, poll high, reference, mask, write low, write high, data
constexpr uint32_t kCopyDwBody = 5;      // control, source low, source high, destination low, destination high
constexpr uint32_t kCpDmaBody = 5;       // 10.7

// Field positions (10.4 WRITE_DATA; COPY_DATA, COND_WRITE, COPY_DW resolved from the radeon driver, see the header).
constexpr uint32_t kWriteDataDstSelShift = 8;        // bits 11:8, 0 = register
constexpr uint32_t kWriteDataOneAddress = 1u << 16;  // address increment disable
constexpr uint32_t kCopyDataDstSelShift = 8;         // bits 11:8, 0 = register
constexpr uint32_t kCondWriteMemory = 1u << 8;       // write space: memory (clear: register)
constexpr uint32_t kCopyDwDstMemory = 1u << 1;       // destination: memory (clear: register)
// 10.7 CP_DMA word 2 selects and command flags.
constexpr uint32_t kCpDmaSrcSelShift = 29;   // bits 30:29, 0 = address
constexpr uint32_t kCpDmaDstSelShift = 20;   // bits 21:20, 0 = address
constexpr uint32_t kCpDmaByteCount = 0x1FFFFF;
constexpr uint32_t kCpDmaSas = 1u << 26, kCpDmaDas = 1u << 27, kCpDmaSaic = 1u << 28, kCpDmaDaic = 1u << 29;

CommandCheckResult refuse(CommandCheck status, uint32_t word, uint8_t opcode, uint64_t offset = 0) {
  CommandCheckResult result;
  result.status = status;
  result.word = word;
  result.opcode = opcode;
  result.register_offset = offset;
  return result;
}

// A CP DMA register operand (10.7 says only that the address "is a register"; whether as a byte offset or a dword index is not given, so
// both readings must be allowed: status file).
bool cp_dma_registers_allowed(uint32_t address, uint32_t bytes, bool no_increment, uint64_t* refused) {
  const uint64_t count = no_increment ? 1 : bytes;   // as many registers as bytes covers both readings
  if (!gfx6_user_registers_allowed(uint64_t{address} << 2, count, refused)) [[unlikely]] return false;
  return gfx6_user_registers_allowed(uint64_t{address} & ~uint64_t{3}, count, refused);
}

// The register checks of one type-3 packet. `body` holds exactly the packet's body words.
CommandCheckResult check_body(uint8_t opcode, ArrayView<const uint32_t> body, uint32_t word) {
  const uint32_t n = static_cast<uint32_t>(body.size());
  uint64_t refused = 0;
  switch (opcode) {
    case r::kPacket3WriteData: {
      if (n < kWriteDataMin) [[unlikely]] return refuse(CommandCheck::BadLength, word, opcode);
      if (((body[0] >> kWriteDataDstSelShift) & 0xF) != 0) return {};
      const uint64_t count = (body[0] & kWriteDataOneAddress) != 0 ? 1 : n - kWriteDataMin;
      if (!gfx6_user_registers_allowed(uint64_t{body[1]} << 2, count, &refused)) [[unlikely]] {
        return refuse(CommandCheck::RegisterRefused, word, opcode, refused);
      }
      return {};
    }
    case r::kPacket3CopyData:
      if (n < kCopyDataBody) [[unlikely]] return refuse(CommandCheck::BadLength, word, opcode);
      if (((body[0] >> kCopyDataDstSelShift) & 0xF) == 0 && !gfx6_user_registers_allowed(uint64_t{body[3]} << 2, 1, &refused))
          [[unlikely]] {
        return refuse(CommandCheck::RegisterRefused, word, opcode, refused);
      }
      return {};
    case r::kPacket3CondWrite:
      if (n < kCondWriteBody) [[unlikely]] return refuse(CommandCheck::BadLength, word, opcode);
      if ((body[0] & kCondWriteMemory) == 0 && !gfx6_user_registers_allowed(uint64_t{body[5]} << 2, 1, &refused)) [[unlikely]] {
        return refuse(CommandCheck::RegisterRefused, word, opcode, refused);
      }
      return {};
    case r::kPacket3CopyDw:
      if (n < kCopyDwBody) [[unlikely]] return refuse(CommandCheck::BadLength, word, opcode);
      if ((body[0] & kCopyDwDstMemory) == 0 && !gfx6_user_registers_allowed(uint64_t{body[3]} << 2, 1, &refused)) [[unlikely]] {
        return refuse(CommandCheck::RegisterRefused, word, opcode, refused);
      }
      return {};
    case r::kPacket3CpDma: {
      if (n < kCpDmaBody) [[unlikely]] return refuse(CommandCheck::BadLength, word, opcode);
      const uint32_t command = body[4];
      const uint32_t bytes = command & kCpDmaByteCount;
      const bool source_register = (command & kCpDmaSas) != 0 && ((body[1] >> kCpDmaSrcSelShift) & 3) == 0;
      const bool destination_register = (command & kCpDmaDas) != 0 && ((body[1] >> kCpDmaDstSelShift) & 3) == 0;
      if (source_register && !cp_dma_registers_allowed(body[0], bytes, (command & kCpDmaSaic) != 0, &refused)) [[unlikely]] {
        return refuse(CommandCheck::RegisterRefused, word, opcode, refused);
      }
      if (destination_register && !cp_dma_registers_allowed(body[2], bytes, (command & kCpDmaDaic) != 0, &refused)) [[unlikely]] {
        return refuse(CommandCheck::RegisterRefused, word, opcode, refused);
      }
      return {};
    }
    case r::kPacket3SetConfigReg: {
      if (n < 1) [[unlikely]] return refuse(CommandCheck::BadLength, word, opcode);
      const uint64_t first = kConfigFirst + (uint64_t{body[0]} << 2);
      const uint64_t count = n - 1;
      if (first >= kConfigEnd || count > (kConfigEnd - first) / 4) [[unlikely]] {
        return refuse(CommandCheck::RangeRefused, word, opcode, first);
      }
      if (!gfx6_user_registers_allowed(first, count, &refused)) [[unlikely]] {
        return refuse(CommandCheck::RegisterRefused, word, opcode, refused);
      }
      return {};
    }
    case r::kPacket3SetShReg: {
      if (n < 1) [[unlikely]] return refuse(CommandCheck::BadLength, word, opcode);
      const uint64_t first = kShFirst + (uint64_t{body[0]} << 2);
      if (first >= kShEnd || n - 1 > (kShEnd - first) / 4) [[unlikely]] {
        return refuse(CommandCheck::RangeRefused, word, opcode, first);
      }
      return {};
    }
    case r::kPacket3SetContextReg:
    case r::kPacket3SetShRegOffset:
      // SET_CONTEXT_REG starts at 0x28000 whatever its index: every register it reaches is allowed. Both take the index first.
      if (n < 1) [[unlikely]] return refuse(CommandCheck::BadLength, word, opcode);
      if (opcode == r::kPacket3SetShRegOffset && kShFirst + (uint64_t{body[0]} << 2) >= kShEnd) [[unlikely]] {
        return refuse(CommandCheck::RangeRefused, word, opcode, kShFirst + (uint64_t{body[0]} << 2));
      }
      return {};
    default:
      return {};
  }
}

}  // namespace

const char* command_check_name(CommandCheck check) {
  switch (check) {
    case CommandCheck::Ok: return "ok";
    case CommandCheck::Empty: return "empty";
    case CommandCheck::Type0: return "type-0 packet";
    case CommandCheck::Type1: return "type-1 packet";
    case CommandCheck::Truncated: return "truncated packet";
    case CommandCheck::BadLength: return "packet too short";
    case CommandCheck::OpcodeRefused: return "packet not allowed";
    case CommandCheck::RegisterRefused: return "register not allowed";
    case CommandCheck::RangeRefused: return "register outside the packet's range";
  }
  return "?";
}

bool gfx6_user_register_allowed(uint64_t offset) {
  if ((offset & 3) != 0) [[unlikely]] return false;
  return offset >= kContextFirst || (offset >= kShFirst && offset < kShEnd) || config_allowed(offset);
}

bool gfx6_user_registers_allowed(uint64_t first, uint64_t count, uint64_t* refused) {
  if ((first & 3) != 0) [[unlikely]] {
    *refused = first;
    return false;
  }
  // Every register from `first` up: those at and above the context range are all allowed, the shader range is skipped whole, the rest
  // must each be listed. The walk is bounded by the length of the list, not by `count`. (first < 2^35 and count < 2^32: no wrap.)
  const uint64_t end = first + 4 * count;
  uint64_t offset = first;
  while (offset < end) {
    if (offset >= kContextFirst) return true;
    if (offset >= kShFirst && offset < kShEnd) {
      offset = kShEnd;
      continue;
    }
    if (!config_allowed(offset)) [[unlikely]] {
      *refused = offset;
      return false;
    }
    offset += 4;
  }
  return true;
}

bool gfx6_user_opcode_allowed(Gfx6IbKind kind, uint8_t opcode) { return kSets[static_cast<uint32_t>(kind) % 3].has(opcode); }

CommandCheckResult check_gfx6_user_commands(Gfx6IbKind kind, ArrayView<const uint32_t> words) {
  const uint64_t size = words.size();
  if (size == 0) [[unlikely]] return refuse(CommandCheck::Empty, 0, 0);
  const OpcodeSet& set = kSets[static_cast<uint32_t>(kind) % 3];
  uint64_t at = 0;
  while (at < size) {
    const uint32_t header = words[at];
    const uint32_t index = static_cast<uint32_t>(at);
    switch (header >> 30) {
      case 0: return refuse(CommandCheck::Type0, index, 0);
      case 1: return refuse(CommandCheck::Type1, index, 0);
      case 2:
        ++at;
        continue;
      default: break;
    }
    const uint8_t opcode = static_cast<uint8_t>(header >> 8);
    const uint64_t body = ((header >> 16) & 0x3FFF) + 1;
    if (!set.has(opcode)) [[unlikely]] return refuse(CommandCheck::OpcodeRefused, index, opcode);
    if (body > size - at - 1) [[unlikely]] return refuse(CommandCheck::Truncated, index, opcode);
    const CommandCheckResult result = check_body(opcode, words.subview(at + 1, body), index);
    if (!result.ok()) [[unlikely]] return result;
    at += 1 + body;
  }
  return {};
}

}  // namespace hardware::amd_si
