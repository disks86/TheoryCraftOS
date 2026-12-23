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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklDiagnostics.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

struct SteeredRange {
  uint32_t first, last;
};
// Section 6.3.
constexpr SteeredRange kSteeredRanges[] = {
    {0x5500, 0x55FF}, {0x7000, 0x7FFF}, {0x9400, 0x97FF}, {0xB000, 0xB3FF}, {0xE000, 0xE7FF},
};

intel_mem::SteerTopology steer_topology(const IntelSklTopology& topology) {
  intel_mem::SteerTopology t;
  t.dss_mask = IntelSklSteering::dss_mask(topology);
  return t;
}

}  // namespace

const char* fault_type_name(FaultType type) {
  switch (type) {
    case FaultType::InvalidPte: return "invalid PTE";
    case FaultType::InvalidPde: return "invalid PDE";
    case FaultType::InvalidPdpe: return "invalid PDPE";
    case FaultType::InvalidPml4e: return "invalid PML4E";
  }
  return "?";
}

IntelSklFault decode_fault(uint32_t ring_fault, uint32_t tlb_data0, uint32_t tlb_data1) {
  IntelSklFault f;
  f.valid = (ring_fault & kRingFaultValid) != 0;
  f.type = static_cast<FaultType>((ring_fault >> 1) & 3u);
  f.source = (ring_fault >> 3) & 0xFFu;
  f.engine_id = (ring_fault >> 12) & 0x1Fu;
  f.address = (uint64_t{tlb_data0} << 12) | (uint64_t{tlb_data1 & 0xFu} << 44);
  f.ggtt = (tlb_data1 & (1u << 4)) != 0;
  return f;
}

MemStatus read_fault(intel_mem::IntelMemUncore& uncore, IntelSklFault* out) {
  *out = IntelSklFault{};
  uint32_t fault = 0, data0 = 0, data1 = 0;
  if (!uncore.read32(kRingFault, &fault)) [[unlikely]] return MemStatus::NoWake;
  if (fault == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  if (!uncore.read32(kFaultTlbData0, &data0) || !uncore.read32(kFaultTlbData1, &data1)) [[unlikely]] return MemStatus::NoWake;
  *out = decode_fault(fault, data0, data1);
  return MemStatus::Ok;
}

MemStatus clear_fault(intel_mem::IntelMemUncore& uncore) {
  uint32_t fault = 0;
  if (!uncore.read32(kRingFault, &fault)) [[unlikely]] return MemStatus::NoWake;
  if (fault == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  if ((fault & kRingFaultValid) == 0) return MemStatus::Ok;
  if (!uncore.write32(kRingFault, fault & ~kRingFaultValid)) [[unlikely]] return MemStatus::NoWake;
  uint32_t posting = 0;
  if (!uncore.read32(kRingFault, &posting)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

bool steered_register(uint32_t offset) {
  bool hit = false;
  for (const SteeredRange& r : kSteeredRanges) hit |= offset >= r.first && offset <= r.last;
  return hit;
}

IntelSklSteering::IntelSklSteering(intel_mem::IntelMemUncore& uncore, const IntelSklTopology& topology)
    : topology_(topology), mcr_(uncore, steer_topology(topology)) {}

uint64_t IntelSklSteering::dss_mask(const IntelSklTopology& topology) {
  uint64_t mask = 0;
  for (uint32_t s = 0; s < kMaxSlices; ++s)
    if (topology.slice_mask & (1u << s)) mask |= uint64_t{topology.subslice_mask & 0xFu} << (s * kMaxSubslices);
  return mask;
}

bool IntelSklSteering::present(uint32_t slice, uint32_t subslice) const {
  if (slice >= kMaxSlices || subslice >= kMaxSubslices) return false;
  return (topology_.slice_mask & (1u << slice)) != 0 && (topology_.subslice_mask & (1u << subslice)) != 0;
}

MemStatus IntelSklSteering::read_instance(uint32_t offset, uint32_t slice, uint32_t subslice, uint32_t* value) {
  *value = 0;
  if (!steered_register(offset)) [[unlikely]] return MemStatus::BadArgument;
  if (!present(slice, subslice)) [[unlikely]] return MemStatus::Invalid;
  return mcr_.read_steered(offset, slice, subslice, value);
}

MemStatus IntelSklSteering::read_all(uint32_t offset, uint32_t (&values)[kMaxSlices][kMaxSubslices]) {
  for (auto& row : values)
    for (uint32_t& v : row) v = 0;
  if (!steered_register(offset)) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t s = 0; s < kMaxSlices; ++s) {
    for (uint32_t ss = 0; ss < kMaxSubslices; ++ss) {
      if (!present(s, ss)) continue;
      const MemStatus st = mcr_.read_steered(offset, s, ss, &values[s][ss]);
      if (st != MemStatus::Ok) [[unlikely]] return st;
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelSklSteering::write_all(uint32_t offset, uint32_t value) {
  if (!steered_register(offset)) [[unlikely]] return MemStatus::BadArgument;
  return mcr_.write_multicast(offset, value);
}

}  // namespace hardware::intel_skl
