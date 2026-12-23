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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUapi.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_radeon {

const char* cs_error_name(CsError error) {
  switch (error) {
    case CsError::Ok: return "ok";
    case CsError::Fault: return "fault";
    case CsError::NoMemory: return "out of memory";
    case CsError::Invalid: return "invalid";
    case CsError::NotFound: return "no such buffer";
  }
  return "?";
}

int32_t cs_errno(CsError error) {
  switch (error) {
    case CsError::Ok: return 0;
    case CsError::Fault: return -14;      // EFAULT
    case CsError::NoMemory: return -12;   // ENOMEM
    case CsError::Invalid: return -22;    // EINVAL
    case CsError::NotFound: return -2;    // ENOENT
  }
  return -22;
}

bool cs_select_ring(const AmdRadeonChip& chip, uint32_t ring_value, int32_t priority, RingIndex* ring) {
  switch (ring_value) {
    case cs::kRingGfx: *ring = RingIndex::Gfx; return true;
    case cs::kRingCompute:
      if (chip.at_least(Family::Tahiti)) *ring = priority > 0 ? RingIndex::Cp1 : RingIndex::Cp2;
      else *ring = RingIndex::Gfx;
      return true;
    case cs::kRingDma:
      if (chip.at_least(Family::Cayman)) *ring = priority > 0 ? RingIndex::Dma0 : RingIndex::Dma1;
      else if (chip.at_least(Family::RV770)) *ring = RingIndex::Dma0;
      else return false;
      return true;
    case cs::kRingUvd: *ring = RingIndex::Uvd; return true;
    case cs::kRingVce: *ring = RingIndex::Vce1; return true;
    default: return false;
  }
}

CsError AmdRadeonCsRequest::copy_chunk(IAmdRadeonUserMemory& memory, uint64_t address, uint32_t words, List<uint32_t>& out) {
  out.clear();
  if (!out.resize(words)) [[unlikely]] return CsError::NoMemory;
  if (!memory.copy_from_user(address, words_as_writable_bytes(out.view()))) [[unlikely]] return CsError::Fault;
  return CsError::Ok;
}

CsError AmdRadeonCsRequest::parse(const AmdRadeonChip& chip, const CsRingSupport& support, ConstByteView cs, IAmdRadeonUserMemory& memory) {
  using Layout = uapi::CsLayout;
  ib_.clear();
  const_ib_.clear();
  relocs_.clear();
  has_ib_ = has_relocs_ = has_const_ib_ = false;
  flags_ = 0;
  ring_value_ = cs::kRingGfx;
  priority_ = 0;
  ring_ = RingIndex::Gfx;

  ByteReader header(cs);
  const uint32_t chunk_count = header.le32();
  cs_id_ = header.le32();
  const uint64_t chunk_array = header.le64();
  if (!header.ok() || cs.size() < Layout::kStructBytes) [[unlikely]] return CsError::Invalid;
  if (chunk_count == 0) return CsError::Ok;   // nothing to do: the reference answers success
  if (chunk_count > cs::kMaxChunks) [[unlikely]] return CsError::Invalid;

  uint8_t pointer_bytes[cs::kMaxChunks * 8] = {};
  const ByteView pointer_view = ByteView(pointer_bytes, sizeof(pointer_bytes)).first(uint64_t{chunk_count} * 8);
  if (!memory.copy_from_user(chunk_array, pointer_view)) [[unlikely]] return CsError::Fault;
  ByteReader pointers(pointer_view);
  for (uint32_t i = 0; i < chunk_count; ++i) {
    const uint64_t chunk_address = pointers.le64();
    uint8_t raw[uapi::CsChunkLayout::kStructBytes] = {};
    if (!memory.copy_from_user(chunk_address, ByteView(raw, sizeof(raw)))) [[unlikely]] return CsError::Fault;
    ByteReader chunk(ConstByteView(raw, sizeof(raw)));
    const uint32_t id = chunk.le32();
    const uint32_t words = chunk.le32();
    const uint64_t data = chunk.le64();
    // A zero-length IB, constant IB or FLAGS chunk is not useful (rejected); a zero-length RELOCS chunk is an empty list.
    const bool needs_payload = id == cs::kChunkIb || id == cs::kChunkConstIb || id == cs::kChunkFlags;
    if (needs_payload && words == 0) [[unlikely]] return CsError::Invalid;
    if (words > cs::kMaxChunkWords) [[unlikely]] return CsError::Invalid;
    CsError error = CsError::Ok;
    switch (id) {
      case cs::kChunkRelocs:
        error = copy_chunk(memory, data, words, relocs_);
        has_relocs_ = true;
        break;
      case cs::kChunkIb:
        error = copy_chunk(memory, data, words, ib_);
        has_ib_ = true;
        break;
      case cs::kChunkConstIb:
        error = copy_chunk(memory, data, words, const_ib_);
        has_const_ib_ = true;
        break;
      case cs::kChunkFlags: {
        uint32_t values[3] = {};
        const uint32_t take = words < 3 ? words : 3;   // words past the third are not read
        if (!memory.copy_from_user(data, words_as_writable_bytes(ArrayView<uint32_t>(values, take)))) [[unlikely]] return CsError::Fault;
        flags_ = values[0];
        if (take > 1) ring_value_ = values[1];
        if (take > 2) priority_ = static_cast<int32_t>(values[2]);
        break;
      }
      default: break;   // an unknown chunk is carried but not read, as the reference does
    }
    if (error != CsError::Ok) [[unlikely]] return error;
  }

  if (use_vm() && !support.vm_enabled) [[unlikely]] return CsError::Invalid;
  if (!cs_select_ring(chip, ring_value_, priority_, &ring_)) [[unlikely]] return CsError::Invalid;
  if (!ring_present(chip, ring_)) [[unlikely]] return CsError::Invalid;
  const uint32_t ring_slot = static_cast<uint32_t>(ring_);
  if (!(use_vm() ? support.vm_checker[ring_slot] : support.checker[ring_slot])) [[unlikely]] return CsError::Invalid;
  if (use_vm()) {
    if (has_ib_ && ib_.count() > cs::kIbVmMaxWords) [[unlikely]] return CsError::Invalid;
    if (has_const_ib_ && chip.at_least(Family::Tahiti) && const_ib_.count() > cs::kIbVmMaxWords) [[unlikely]] return CsError::Invalid;
  }
  if (!(use_vm() && chip.at_least(Family::Tahiti))) {
    has_const_ib_ = false;   // only Tahiti and later VM submissions run a constant IB
    const_ib_.clear();
  }
  return CsError::Ok;
}

bool cs_reloc_at(ArrayView<const uint32_t> relocs, uint32_t index, CsReloc* out) {
  const uint64_t first = uint64_t{index} * cs::kRelocWords;
  ArrayView<const uint32_t> entry;
  if (!relocs.try_subview(first, cs::kRelocWords, &entry)) [[unlikely]] return false;
  out->handle = entry[0];
  out->read_domains = entry[1];
  out->write_domain = entry[2];
  out->flags = entry[3];
  return true;
}

CsError cs_place_relocation(const AmdRadeonChip& chip, RingIndex ring, bool agp_board, uint32_t index, const CsReloc& reloc,
                            const CsBufferFacts& buffer, CsPlacement* out) {
  constexpr uint32_t kCpu = static_cast<uint32_t>(uapi::kRadeonGemDomainCpu);
  constexpr uint32_t kGtt = static_cast<uint32_t>(uapi::kRadeonGemDomainGtt);
  constexpr uint32_t kVram = static_cast<uint32_t>(uapi::kRadeonGemDomainVram);
  CsPlacement placement;
  placement.priority = (reloc.flags & cs::kRelocPriorityMask) * 2 + (reloc.write_domain != 0 ? 1u : 0u);
  const bool uvd_forced = ring == RingIndex::Uvd && (index == 0 || agp_board || chip.is(Family::RS780) || chip.is(Family::RS880));
  if (uvd_forced) {
    // The message buffer (and on these boards every buffer) of a UVD stream lies in VRAM.
    placement.preferred = placement.allowed = kVram;
    placement.priority = cs::kForcedPriority;
  } else {
    const uint32_t domain = reloc.write_domain != 0 ? reloc.write_domain : reloc.read_domains;
    if ((domain & kCpu) != 0) [[unlikely]] return CsError::Invalid;
    placement.preferred = domain;
    placement.allowed = domain == kVram ? (kVram | kGtt) : domain;
  }
  if (buffer.user_pointer) {
    if ((placement.preferred & kGtt) == 0) [[unlikely]] return CsError::Invalid;
    placement.preferred = placement.allowed = kGtt;
  }
  if (buffer.dma_buf_shared) {
    placement.allowed &= ~kVram;
    if (placement.allowed == 0) [[unlikely]] return CsError::Invalid;
  }
  placement.shared = reloc.write_domain == 0;
  *out = placement;
  return CsError::Ok;
}

bool cs_validation_order(ArrayView<const CsPlacement> placements, List<uint32_t>& order) {
  order.clear();
  if (!order.reserve(placements.size())) [[unlikely]] return false;
  // A counting sort over the 33 priority levels: stable, and linear in the number of relocations.
  uint32_t counts[cs::kPriorityLevels] = {};
  for (const CsPlacement& placement : placements) {
    const uint32_t level = placement.priority < cs::kPriorityLevels ? placement.priority : cs::kForcedPriority;
    ++counts[level];
  }
  uint32_t start[cs::kPriorityLevels] = {};
  uint32_t next = 0;
  for (uint32_t level = cs::kPriorityLevels; level-- > 0;) {
    start[level] = next;
    next += counts[level];
  }
  if (!order.resize(placements.size())) [[unlikely]] return false;
  for (uint64_t i = 0; i < placements.size(); ++i) {
    const uint32_t priority = placements[i].priority;
    const uint32_t level = priority < cs::kPriorityLevels ? priority : cs::kForcedPriority;
    order[start[level]++] = static_cast<uint32_t>(i);
  }
  return true;
}

CsError cs_parse_packet(ArrayView<const uint32_t> ib, uint32_t index, bool r600_layout, CsPacket* out) {
  uint32_t header = 0;
  if (!ib.try_get(index, &header)) [[unlikely]] return CsError::Invalid;
  CsPacket packet;
  packet.index = index;
  const uint32_t type = header >> 30;
  switch (type) {
    case 0:
      packet.type = CsPacketType::Register;
      packet.count = (header >> 16) & 0x3fff;
      if (r600_layout) {
        packet.reg = (header & 0xffff) << 2;
      } else {
        packet.reg = (header & 0x1fff) << 2;
        packet.one_register = (header & (1u << 15)) != 0;
      }
      packet.words = packet.count + 2;
      break;
    case 2:
      packet.type = CsPacketType::Filler;
      packet.words = 1;
      break;
    case 3:
      packet.type = CsPacketType::Command;
      packet.count = (header >> 16) & 0x3fff;
      packet.opcode = (header >> 8) & 0xff;
      packet.words = packet.count + 2;
      break;
    default: return CsError::Invalid;   // type 1 packets are not accepted
  }
  // The last word of the packet must lie inside the IB.
  if (packet.words > ib.size() - index) [[unlikely]] return CsError::Invalid;
  *out = packet;
  return CsError::Ok;
}

bool cs_next_is_nop(ArrayView<const uint32_t> ib, uint32_t index, bool r600_layout) {
  CsPacket packet;
  if (cs_parse_packet(ib, index, r600_layout, &packet) != CsError::Ok) return false;
  return packet.type == CsPacketType::Command && packet.opcode == cs::kPacket3Nop;
}

CsError cs_next_relocation(ArrayView<const uint32_t> ib, uint32_t* index, bool r600_layout, ArrayView<const uint32_t> relocs, bool legacy,
                           CsRelocRef* out) {
  if (relocs.empty()) [[unlikely]] return CsError::Invalid;
  CsPacket nop;
  const CsError error = cs_parse_packet(ib, *index, r600_layout, &nop);
  if (error != CsError::Ok) [[unlikely]] return error;
  *index += nop.words;
  if (nop.type != CsPacketType::Command || nop.opcode != cs::kPacket3Nop) [[unlikely]] return CsError::Invalid;
  const uint32_t offset = ib[nop.index + 1];   // inside the packet: a type-3 packet has at least one payload word
  const uint32_t entry = offset / cs::kRelocWords;
  // The offset must name an entry that lies wholly inside the chunk (the legacy form reads its words 0 and 3).
  const uint64_t whole_entries = relocs.size() / cs::kRelocWords;
  if (offset >= relocs.size() || entry >= whole_entries) [[unlikely]] return CsError::Invalid;
  CsRelocRef reference;
  reference.entry = entry;
  if (legacy) {
    if (uint64_t{offset} + 3 >= relocs.size()) [[unlikely]] return CsError::Invalid;
    reference.legacy_offset = (uint64_t{relocs[offset + 3]} << 32) | relocs[offset];
  }
  *out = reference;
  return CsError::Ok;
}

CsError AmdRadeonCsCursor::next(CsPacket* packet) {
  const CsError error = cs_parse_packet(ib_, index_, r600_, packet);
  if (error != CsError::Ok) [[unlikely]] return error;
  index_ += packet->words;
  return CsError::Ok;
}

bool AmdRadeonCsCursor::payload(const CsPacket& packet, uint32_t word, uint32_t* value) const {
  if (packet.words < 2 || word >= packet.words - 1) [[unlikely]] return false;
  return ib_.try_get(uint64_t{packet.index} + 1 + word, value);
}

}  // namespace hardware::amd_radeon
