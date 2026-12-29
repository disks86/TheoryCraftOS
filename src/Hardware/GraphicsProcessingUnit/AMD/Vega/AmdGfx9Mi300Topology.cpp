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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Topology.hpp"

namespace hardware::amd_gfx9 {

namespace {

constexpr uint32_t kComputeModeCount = 5;
constexpr uint32_t kSdmaDoorbellRangeDwords = 20;
constexpr uint32_t kIhDoorbellRangeSize = 8;

// Per physical engine slot on its AID (d mod 4), Vega.Mi300.md 7.2.
struct SdmaRouteSlot {
  uint8_t doorbell0_entry;
  uint8_t s2a_entry;
  uint8_t awid;
  uint8_t s2a_range_offset;
  uint8_t awaddr_31_28;
};
constexpr SdmaRouteSlot kSdmaRouteSlots[kMi300SdmaPerAid] = {
    {1, 1, 0xE, 0xE, 0x1},
    {2, 2, 0x8, 0x8, 0x2},
    {3, 5, 0x9, 0x9, 0x8},
    {4, 6, 0xA, 0xA, 0x9},
};

bool mask_fits(uint32_t mask, uint32_t bits) { return (mask >> bits) == 0; }

uint32_t low_bits(uint32_t count) { return count >= 32 ? ~0u : (1u << count) - 1u; }

uint32_t div_round_up(uint32_t value, uint32_t divisor) { return (value + divisor - 1) / divisor; }

}  // namespace

// ---- Identification ----

Optional<Mi300Gc> mi300_gc_from_version(uint8_t major, uint8_t minor, uint8_t revision) {
  if (major != 9) return {};
  if (minor == 4 && revision == 3) return Mi300Gc::k943;
  if (minor == 4 && revision == 4) return Mi300Gc::k944;
  if (minor == 5 && revision == 0) return Mi300Gc::k950;
  return {};
}

uint32_t mi300_external_revision(Mi300Gc gc, uint8_t pci_revision) {
  const uint32_t offset = gc == Mi300Gc::k950 ? 0x50u : 0x46u;
  return pci_revision + offset;
}

const char* mi300_sdma_firmware(Mi300Gc gc) {
  switch (gc) {
    case Mi300Gc::k943: return "amdgpu/sdma_4_4_2.bin";
    case Mi300Gc::k944: return "amdgpu/sdma_4_4_4.bin";
    case Mi300Gc::k950: return "amdgpu/sdma_4_4_5.bin";
  }
  return "amdgpu/sdma_4_4_2.bin";
}

// ---- Instances ----

Optional<uint8_t> mi300_physical_instance(uint32_t mask, uint32_t logical) {
  if (logical >= static_cast<uint32_t>(__builtin_popcount(mask))) [[unlikely]] {
    return {};
  }
  uint32_t remaining = mask;
  for (uint32_t i = 0; i < logical; ++i) remaining &= remaining - 1;  // drop the lowest set bit
  return static_cast<uint8_t>(__builtin_ctz(remaining));
}

Optional<Mi300Topology> Mi300Topology::create(uint32_t xcc_mask, uint32_t sdma_mask, uint32_t vcn_mask) {
  if (xcc_mask == 0 || !mask_fits(xcc_mask, kMi300MaxXcc)) [[unlikely]] {
    return {};
  }
  if (!mask_fits(sdma_mask, kMi300MaxSdma) || !mask_fits(vcn_mask, kMi300MaxAid)) [[unlikely]] {
    return {};
  }
  Mi300Topology topology;
  topology.xcc_mask_ = xcc_mask;
  topology.sdma_mask_ = sdma_mask;
  topology.vcn_mask_ = vcn_mask;
  uint32_t aids = 1;  // AID 0 is always present
  for (uint32_t aid = 1; aid < kMi300MaxAid; ++aid) {
    const uint32_t group = (sdma_mask >> (aid * kMi300SdmaPerAid)) & 0xFu;
    const bool present = (group == 0xFu) | (group == 0x3u) | (group == 0xCu);
    aids |= uint32_t(present) << aid;
  }
  topology.aid_mask_ = aids;
  return topology;
}

Optional<uint8_t> Mi300Topology::sdma_aid(uint32_t logical) const {
  const Optional<uint8_t> physical = physical_sdma(logical);
  if (!physical.has_value()) [[unlikely]] {
    return {};
  }
  return static_cast<uint8_t>(*physical / kMi300SdmaPerAid);
}

Optional<uint8_t> Mi300Topology::xcc_vm_hub(uint32_t logical) const {
  if (logical >= xcc_count()) [[unlikely]] {
    return {};
  }
  return static_cast<uint8_t>(kMi300GfxHubBase + logical);
}

Optional<uint8_t> Mi300Topology::sdma_vm_hub(uint32_t logical) const {
  const Optional<uint8_t> aid = sdma_aid(logical);
  if (!aid.has_value()) [[unlikely]] {
    return {};
  }
  return static_cast<uint8_t>(kMi300MmHubBase + *aid);
}

Optional<uint8_t> Mi300Topology::ih_node_to_xcc(uint32_t node_id) const {
  const uint32_t last_physical = node_id / 2;
  if (last_physical >= kMi300MaxXcc) [[unlikely]] {
    return {};
  }
  const uint32_t present = static_cast<uint32_t>(__builtin_popcount(xcc_mask_ & low_bits(last_physical + 1)));
  if (present == 0) [[unlikely]] {
    return {};
  }
  return static_cast<uint8_t>(present - 1);
}

Optional<uint64_t> mi300_smn_address(uint32_t register_byte_offset, uint32_t aid) {
  if (aid == 0 || aid >= kMi300MaxAid) [[unlikely]] {
    return {};
  }
  return uint64_t(register_byte_offset) + (uint64_t(aid & 3u) << 32) + (uint64_t(1) << 34);
}

// ---- Partitions ----

Optional<Mi300ComputeMode> mi300_decode_compute_status(uint32_t value) {
  const uint32_t mode = (value >> 4) & 0xFu;
  if (mode >= kComputeModeCount) [[unlikely]] {
    return {};
  }
  return static_cast<Mi300ComputeMode>(mode);
}

Optional<Mi300ComputeMode> mi300_decode_xcp_ctl(uint32_t value, uint32_t xcc_count) {
  const uint32_t per = (value >> 3) & 0xFu;
  if (per == 0 || xcc_count == 0 || xcc_count > kMi300MaxXcc || xcc_count % per != 0) [[unlikely]] {
    return {};
  }
  if (per == xcc_count) return Mi300ComputeMode::kSpx;
  if (per == 1) return Mi300ComputeMode::kCpx;
  switch (xcc_count / per) {
    case 2: return Mi300ComputeMode::kDpx;
    case 3: return Mi300ComputeMode::kTpx;
    case 4: return Mi300ComputeMode::kQpx;
    default: return {};
  }
}

bool Mi300ComputeCaps::supports(Mi300ComputeMode mode) const {
  switch (mode) {
    case Mi300ComputeMode::kSpx: return spx;
    case Mi300ComputeMode::kDpx: return dpx;
    case Mi300ComputeMode::kTpx: return tpx;
    case Mi300ComputeMode::kQpx: return qpx;
    case Mi300ComputeMode::kCpx: return cpx;
  }
  return false;
}

Mi300ComputeCaps mi300_decode_compute_caps(uint32_t value) {
  Mi300ComputeCaps caps;
  caps.spx = (value & 1u) != 0;
  caps.dpx = (value & 2u) != 0;
  caps.tpx = (value & 4u) != 0;
  caps.qpx = (value & 8u) != 0;
  caps.cpx = (value & 0x10u) != 0;
  caps.cpx_availability = static_cast<uint8_t>((value >> 10) & 0xFFu);
  return caps;
}

Optional<Mi300MemoryStatus> mi300_decode_memory_status(uint32_t value) {
  const uint32_t field = (value >> 4) & 0xFFu;
  if (field == 0) [[unlikely]] {
    return {};
  }
  const uint32_t mode = static_cast<uint32_t>(__builtin_ctz(field)) + 1;
  if (mode == 5 || mode == 7) [[unlikely]] {
    return {};
  }
  Mi300MemoryStatus status{static_cast<Mi300MemoryMode>(mode), (value & 0xFu) == 0x8u};
  return status;
}

bool mi300_memory_mode_supported(uint32_t cap_value, Mi300MemoryMode mode) {
  const uint32_t bit = static_cast<uint32_t>(mode) - 1;
  return ((cap_value >> bit) & 1u) != 0;
}

Optional<uint32_t> mi300_partition_count(Mi300ComputeMode mode, uint32_t xcc_count) {
  if (xcc_count == 0 || xcc_count > kMi300MaxXcc) [[unlikely]] {
    return {};
  }
  uint32_t partitions = 0;
  switch (mode) {
    case Mi300ComputeMode::kSpx: partitions = 1; break;
    case Mi300ComputeMode::kDpx: partitions = 2; break;
    case Mi300ComputeMode::kTpx: partitions = 3; break;
    case Mi300ComputeMode::kQpx: partitions = 4; break;
    case Mi300ComputeMode::kCpx: partitions = xcc_count; break;
  }
  if (partitions == 0 || xcc_count % partitions != 0) [[unlikely]] {
    return {};
  }
  return partitions;
}

Optional<uint32_t> mi300_xccs_per_partition(Mi300ComputeMode mode, uint32_t xcc_count) {
  const Optional<uint32_t> partitions = mi300_partition_count(mode, xcc_count);
  if (!partitions.has_value()) [[unlikely]] {
    return {};
  }
  return xcc_count / *partitions;
}

bool mi300_modes_compatible(Mi300Gc gc, Mi300ComputeMode compute, Mi300MemoryMode memory) {
  const bool nps1 = memory == Mi300MemoryMode::kNps1;
  const bool nps2 = memory == Mi300MemoryMode::kNps2;
  const bool nps4 = memory == Mi300MemoryMode::kNps4;
  switch (compute) {
    case Mi300ComputeMode::kSpx: return nps1;
    case Mi300ComputeMode::kDpx: return nps1 | nps2;
    case Mi300ComputeMode::kTpx: return nps1 | nps4;
    case Mi300ComputeMode::kQpx:
    case Mi300ComputeMode::kCpx: return nps1 | nps4 | (nps2 & (gc == Mi300Gc::k950));
  }
  return false;
}

bool mi300_compute_mode_valid(Mi300Gc gc, Mi300ComputeMode compute, Mi300MemoryMode memory, uint32_t xcc_count) {
  if (!mi300_modes_compatible(gc, compute, memory)) return false;
  if (!mi300_partition_count(compute, xcc_count).has_value()) return false;
  switch (compute) {
    case Mi300ComputeMode::kSpx: return true;
    case Mi300ComputeMode::kDpx: return xcc_count % 4 == 0;
    case Mi300ComputeMode::kTpx: return xcc_count % 3 == 0;
    case Mi300ComputeMode::kQpx: return xcc_count / 4 >= 2;
    case Mi300ComputeMode::kCpx: return xcc_count > 1;
  }
  return false;
}

Optional<Mi300ComputeMode> mi300_auto_compute_mode(Mi300Gc gc, Mi300MemoryMode memory, uint32_t xcc_count, bool apu) {
  const uint32_t memory_partitions = static_cast<uint32_t>(memory);
  Optional<Mi300ComputeMode> chosen;
  if (memory_partitions == 1) {
    chosen = Mi300ComputeMode::kSpx;
  } else if (memory_partitions == xcc_count) {
    chosen = Mi300ComputeMode::kCpx;
  } else if (memory_partitions == xcc_count / 2) {
    chosen = apu ? Mi300ComputeMode::kTpx : Mi300ComputeMode::kCpx;
  } else if (memory_partitions == 2 && !apu) {
    chosen = Mi300ComputeMode::kDpx;
  }
  if (!chosen.has_value() || !mi300_compute_mode_valid(gc, *chosen, memory, xcc_count)) [[unlikely]] {
    return {};
  }
  return chosen;
}

Optional<uint32_t> mi300_xcp_ctl_value(Mi300ComputeMode mode, uint32_t xcc_count, uint32_t logical_xcc) {
  const Optional<uint32_t> per = mi300_xccs_per_partition(mode, xcc_count);
  if (!per.has_value() || logical_xcc >= xcc_count) [[unlikely]] {
    return {};
  }
  return (*per << 3) | (logical_xcc % *per);
}

Optional<Mi300SpatialPartitionCommand> mi300_spatial_partition_command(Mi300ComputeMode mode, uint32_t xcc_count) {
  const Optional<uint32_t> partitions = mi300_partition_count(mode, xcc_count);
  if (!partitions.has_value()) [[unlikely]] {
    return {};
  }
  Mi300SpatialPartitionCommand command;
  command.body[0] = *partitions;
  return command;
}

Optional<Mi300PartitionInstances> mi300_partition_instances(const Mi300Topology& topology, Mi300ComputeMode mode,
                                                            uint32_t partition) {
  const Optional<uint32_t> partitions = mi300_partition_count(mode, topology.xcc_count());
  if (!partitions.has_value() || partition >= *partitions) [[unlikely]] {
    return {};
  }
  const uint32_t count = *partitions;
  const uint32_t x = topology.xcc_count() / count;
  Mi300PartitionInstances out;
  out.xcc_mask = low_bits(x) << (partition * x);
  const uint32_t sdma = topology.sdma_count();
  if (sdma != 0) {
    const uint32_t s = div_round_up(sdma, count);
    out.sdma_mask = (low_bits(s) << (partition * s)) & low_bits(sdma);
  }
  const uint32_t vcn = topology.vcn_count();
  if (vcn != 0) {
    const uint32_t v = div_round_up(vcn, count);
    const uint32_t q = count > vcn ? partition / (count / vcn) : partition;
    out.vcn_mask = (low_bits(v) << (q * v)) & low_bits(vcn);
  }
  return out;
}

Optional<uint32_t> mi300_partition_memory_range(Mi300ComputeMode mode, Mi300MemoryMode memory, uint32_t xcc_count,
                                                uint32_t partition) {
  const Optional<uint32_t> partitions = mi300_partition_count(mode, xcc_count);
  const uint32_t memory_partitions = static_cast<uint32_t>(memory);
  if (!partitions.has_value() || partition >= *partitions) [[unlikely]] {
    return {};
  }
  if (memory_partitions > *partitions || *partitions % memory_partitions != 0) [[unlikely]] {
    return {};
  }
  const uint32_t per = xcc_count / *partitions;
  const uint32_t first_xcc = partition * per;
  return (first_xcc / per) / (*partitions / memory_partitions);
}

// ---- Doorbells ----

namespace {

Optional<uint32_t> xcc_slot(uint32_t logical_xcc, uint32_t local) {
  if (logical_xcc >= kMi300MaxXcc) [[unlikely]] {
    return {};
  }
  return logical_xcc * kMi300DoorbellXccStride + local;
}

}  // namespace

Optional<uint32_t> mi300_doorbell_kiq(uint32_t logical_xcc) { return xcc_slot(logical_xcc, 0); }
Optional<uint32_t> mi300_doorbell_hiq(uint32_t logical_xcc) { return xcc_slot(logical_xcc, kMi300DoorbellHiq); }
Optional<uint32_t> mi300_doorbell_diq(uint32_t logical_xcc) { return xcc_slot(logical_xcc, kMi300DoorbellDiq); }

Optional<uint32_t> mi300_doorbell_kernel_compute_ring(uint32_t logical_xcc, uint32_t ring) {
  if (ring >= kMi300DoorbellMecRings) [[unlikely]] {
    return {};
  }
  return xcc_slot(logical_xcc, kMi300DoorbellMecRingFirst + ring);
}

Optional<uint32_t> mi300_doorbell_user_queue_first(uint32_t logical_xcc) {
  return xcc_slot(logical_xcc, kMi300DoorbellUserQueueFirst);
}

Optional<uint32_t> mi300_doorbell_user_queue_last(uint32_t logical_xcc) {
  return xcc_slot(logical_xcc, kMi300DoorbellUserQueueLast);
}

Optional<uint32_t> mi300_doorbell_sdma(uint32_t logical_engine) {
  if (logical_engine >= kMi300MaxSdma) [[unlikely]] {
    return {};
  }
  return kMi300DoorbellSdmaFirst + kMi300DoorbellSdmaStride * logical_engine;
}

// ---- NBIO 7.9 routing ----

uint32_t mi300_s2a_value(const Mi300S2aEntry& entry) {
  return uint32_t(entry.enable) | (uint32_t(entry.awid & 0x1Fu) << 1) | (uint32_t(entry.fence_enable) << 6) |
         (uint32_t(entry.range_offset & 0x3FFu) << 7) | (uint32_t(entry.range_size) << 17) |
         (uint32_t(entry.awaddr_31_28 & 0xFu) << 28);
}

Optional<uint32_t> mi300_doorbell0_value(uint32_t range_offset_dwords, uint32_t range_size, uint32_t fence_enable) {
  if (range_offset_dwords > 0x3FFu || range_size > 0x1Fu || fence_enable > 0x1Fu) [[unlikely]] {
    return {};
  }
  return range_offset_dwords | (range_size << 10) | (fence_enable << 16);
}

Optional<Mi300DoorbellRoute> mi300_sdma_doorbell_route(const Mi300Topology& topology, uint32_t logical_engine) {
  const Optional<uint8_t> physical = topology.physical_sdma(logical_engine);
  const Optional<uint32_t> slot = mi300_doorbell_sdma(logical_engine);
  if (!physical.has_value() || !slot.has_value()) [[unlikely]] {
    return {};
  }
  const uint32_t aid = *physical / kMi300SdmaPerAid;
  const SdmaRouteSlot& route = kSdmaRouteSlots[*physical % kMi300SdmaPerAid];
  const Optional<uint32_t> doorbell0 = mi300_doorbell0_value(mi300_doorbell_dword(*slot), kSdmaDoorbellRangeDwords, 0);
  if (!doorbell0.has_value()) [[unlikely]] {
    return {};
  }
  Mi300S2aEntry s2a;
  s2a.enable = true;
  s2a.awid = route.awid;
  s2a.range_offset = route.s2a_range_offset;
  s2a.range_size = kSdmaDoorbellRangeDwords;
  s2a.awaddr_31_28 = route.awaddr_31_28;
  Mi300DoorbellRoute out;
  out.doorbell0_register = kMi300RegDoorbell0CtrlEntry0 + route.doorbell0_entry + 4 * aid;
  out.doorbell0_value = *doorbell0;
  out.s2a_aid = static_cast<uint8_t>(aid);
  out.s2a_register = kMi300RegS2aDoorbellEntryCtrl0 + route.s2a_entry;
  out.s2a_value = mi300_s2a_value(s2a);
  return out;
}

Mi300DoorbellRoute mi300_ih_doorbell_route(bool use_doorbell) {
  const uint32_t size = use_doorbell ? kIhDoorbellRangeSize : 0;
  Mi300S2aEntry s2a;
  s2a.enable = true;
  s2a.range_size = static_cast<uint8_t>(size);
  Mi300DoorbellRoute out;
  out.doorbell0_register = kMi300RegDoorbell0CtrlEntry0;
  out.doorbell0_value = mi300_doorbell_dword(kMi300DoorbellIhRing0) | (size << 10);
  out.s2a_aid = 0;
  out.s2a_register = kMi300RegS2aDoorbellEntryCtrl0 + 3;
  out.s2a_value = mi300_s2a_value(s2a);
  return out;
}

Optional<Mi300DoorbellRoute> mi300_vcn_doorbell_route(Mi300Gc gc, uint32_t aid, uint32_t vcn_doorbell_dword) {
  if (aid >= kMi300MaxAid) [[unlikely]] {
    return {};
  }
  const uint32_t size = gc == Mi300Gc::k950 ? 0xBu : 0x9u;
  const Optional<uint32_t> doorbell0 = mi300_doorbell0_value(vcn_doorbell_dword, size, aid > 0 ? 0x4u : 0u);
  if (!doorbell0.has_value()) [[unlikely]] {
    return {};
  }
  Mi300S2aEntry s2a;
  s2a.enable = true;
  s2a.awid = 4;
  s2a.range_offset = 4;
  s2a.range_size = static_cast<uint8_t>(size);
  s2a.awaddr_31_28 = 4;
  Mi300DoorbellRoute out;
  out.doorbell0_register = kMi300RegDoorbell0CtrlEntry0 + 17 + aid;
  out.doorbell0_value = *doorbell0;
  out.s2a_aid = static_cast<uint8_t>(aid);
  out.s2a_register = kMi300RegS2aDoorbellEntryCtrl0 + 4;
  out.s2a_value = mi300_s2a_value(s2a);
  return out;
}

}  // namespace hardware::amd_gfx9
