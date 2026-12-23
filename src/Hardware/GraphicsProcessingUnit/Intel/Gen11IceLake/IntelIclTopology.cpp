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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_icl {
namespace {

using intel_mem::EngineClass;
using intel_mem::MemStatus;

constexpr IclEngineInfo kEngines[kIclEngineCount] = {
    {IclEngine::Rcs0, EngineClass::Render, 0, 0x2000, "rcs0"},
    {IclEngine::Bcs0, EngineClass::Copy, 0, 0x22000, "bcs0"},
    {IclEngine::Vcs0, EngineClass::Video, 0, 0x1C0000, "vcs0"},
    {IclEngine::Vcs2, EngineClass::Video, 2, 0x1D0000, "vcs2"},
    {IclEngine::Vecs0, EngineClass::VideoEnhance, 0, 0x1C8000, "vecs0"},
};

uint32_t popcount8(uint32_t value) { return static_cast<uint32_t>(__builtin_popcount(value & 0xFFu)); }

}  // namespace

const IclEngineInfo& engine_info(IclEngine engine) { return kEngines[static_cast<uint32_t>(engine)]; }

MemStatus decode_topology(IclPlatform platform, const IclFuses& fuses, IclTopology* out) {
  const IclPlatformFacts& facts = platform_facts(platform);
  IclTopology t;
  // Step 1: the VDBOX and VEBOX candidates of the platform whose disable bit is clear.
  const uint32_t vdbox_present = ~fuses.vebox_vdbox_disable & 0xFFu;
  const uint32_t vebox_present = (~fuses.vebox_vdbox_disable >> 16) & 0xFu;
  t.engines = facts.engines & (engine_bit(IclEngine::Rcs0) | engine_bit(IclEngine::Bcs0));
  if ((facts.engines & engine_bit(IclEngine::Vcs0)) && (vdbox_present & 1u)) {
    t.engines |= engine_bit(IclEngine::Vcs0);
    t.vdbox_mask |= 1u;
  }
  if ((facts.engines & engine_bit(IclEngine::Vcs2)) && (vdbox_present & 4u)) {
    t.engines |= engine_bit(IclEngine::Vcs2);
    t.vdbox_mask |= 4u;
  }
  if ((facts.engines & engine_bit(IclEngine::Vecs0)) && (vebox_present & 1u)) {
    t.engines |= engine_bit(IclEngine::Vecs0);
    t.vebox_mask |= 1u;
  }
  // Step 2: SFC for the present VDBOXes at an even logical index.
  uint32_t logical = 0;
  for (uint32_t physical = 0; physical < 8; ++physical) {
    if ((t.vdbox_mask & (1u << physical)) == 0) continue;
    if ((logical & 1u) == 0) t.vdbox_sfc_mask = static_cast<uint8_t>(t.vdbox_sfc_mask | (1u << physical));
    ++logical;
  }
  // Steps 3 to 6.
  t.slice_mask = static_cast<uint8_t>(fuses.slice_enable & 0xFFu);
  const uint32_t subslice_bits = facts.max_subslices >= 8 ? 0xFFu : ((1u << facts.max_subslices) - 1u);
  t.subslice_mask = static_cast<uint8_t>(~fuses.subslice_disable & subslice_bits);
  t.eu_mask = static_cast<uint8_t>(~fuses.eu_disable & 0xFFu);
  t.l3_bank_pair_mask = static_cast<uint8_t>(~fuses.mirror_fuse3 & 0xFu);
  t.subslices = static_cast<uint8_t>(popcount8(t.subslice_mask));
  t.eus_per_subslice = static_cast<uint8_t>(popcount8(t.eu_mask));
  t.l3_banks = static_cast<uint8_t>(2u * popcount8(t.l3_bank_pair_mask));
  // Step 7.
  t.pixel_pipe0_subslices = static_cast<uint8_t>(popcount8(t.subslice_mask & 0x0Fu));
  t.pixel_pipe1_subslices = static_cast<uint8_t>(popcount8(t.subslice_mask & 0xF0u));
  if (t.slice_mask != 1u || t.subslices == 0 || t.eus_per_subslice == 0 || t.l3_banks == 0) [[unlikely]] return MemStatus::Invalid;
  *out = t;
  return MemStatus::Ok;
}

MemStatus read_fuses(intel_mem::IntelMemUncore& uncore, IclFuses* out) {
  struct Item {
    uint32_t offset;
    uint32_t IclFuses::*field;
  };
  static constexpr Item kItems[] = {
      {kGtVeboxVdboxDisable, &IclFuses::vebox_vdbox_disable}, {kGtSliceEnable, &IclFuses::slice_enable},
      {kGtSubsliceDisable, &IclFuses::subslice_disable},       {kEuDisable, &IclFuses::eu_disable},
      {kMirrorFuse3, &IclFuses::mirror_fuse3},
  };
  IclFuses fuses;
  for (const Item& item : kItems) {
    uint32_t value = 0;
    if (!uncore.read32(item.offset, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    fuses.*item.field = value;
  }
  *out = fuses;
  return MemStatus::Ok;
}

MemStatus read_topology(intel_mem::IntelMemUncore& uncore, IclPlatform platform, IclTopology* out) {
  IclFuses fuses;
  const MemStatus status = read_fuses(uncore, &fuses);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return decode_topology(platform, fuses, out);
}

intel_mem::MediaEngineMask media_engines(const IclTopology& topology) {
  return intel_mem::MediaEngineMask{topology.vdbox_mask, topology.vebox_mask};
}

intel_mem::SteerTopology steer_topology(const IclTopology& topology, const IclFuses& fuses) {
  intel_mem::SteerTopology steer;
  steer.dss_mask = topology.subslice_mask;
  steer.mirror_fuse3 = fuses.mirror_fuse3;
  steer.dss_per_group = 8;   // one slice of up to 8 subslices: the selector's subslice field (26:24) names all of them
  return steer;
}

uint32_t default_steering_subslice(const IclTopology& topology) {
  return topology.subslice_mask == 0 ? 0u : static_cast<uint32_t>(__builtin_ctz(topology.subslice_mask));
}

uint32_t default_steering_value(const IclTopology& topology, uint32_t current_selector) {
  return (current_selector & ~kMcrSliceSubsliceMask) | (default_steering_subslice(topology) << 24);
}

bool l3_bank_reads_need_steering(const IclTopology& topology) {
  return (topology.l3_bank_pair_mask & (1u << default_steering_subslice(topology))) == 0;
}

MemStatus rpcs_value(const IclTopology& topology, const RpcsRequest& request, uint32_t* value) {
  const uint32_t enabled = topology.subslices;
  const uint32_t n = request.subslices;
  if (n == 0 || n > enabled) [[unlikely]] return MemStatus::BadArgument;
  if (request.eus > topology.eus_per_subslice || request.eus > 15) [[unlikely]] return MemStatus::BadArgument;
  if (n == enabled && request.eus == 0) {
    *value = 0;   // no request: everything on
    return MemStatus::Ok;
  }
  const uint32_t half = enabled / 2;
  const uint32_t limit = half < 4 ? half : 4;
  uint32_t v = kRpcsEnable;
  if (n > limit) {
    // The hardware's view: 2 slices of 4 subslices; only whole (even) halves can be requested.
    if ((n & 1u) != 0) [[unlikely]] return MemStatus::BadArgument;
    v |= kRpcsSliceRequest | kRpcsSliceCount.place(2);
  } else {
    v |= kRpcsSliceRequest | kRpcsSliceCount.place(1) | kRpcsSubsliceRequest | kRpcsSubsliceCount.place(n);
  }
  if (request.eus != 0) v |= kRpcsEuMax.place(request.eus) | kRpcsEuMin.place(request.eus);
  *value = v;
  return MemStatus::Ok;
}

uint32_t l3_way_kib(const IclTopology& topology) { return 4u * topology.l3_banks; }

uint32_t urb_kib(const IclTopology& topology) { return kL3UrbWays * l3_way_kib(topology); }

bool needs_pixel_hash(const IclTopology& topology) { return topology.pixel_pipe0_subslices != topology.pixel_pipe1_subslices; }

void pixel_hash_table(const IclTopology& topology, uint8_t (&table)[256]) {
  const uint8_t flip = topology.pixel_pipe0_subslices < topology.pixel_pipe1_subslices ? 1u : 0u;
  for (uint32_t i = 0; i < 16; ++i) {
    for (uint32_t j = 0; j < 16; ++j) {
      const uint32_t k = (i + j) % 3u;
      table[j + 16 * i] = static_cast<uint8_t>((k & 1u) ^ flip);
    }
  }
}

void pack_slice_hash_table(const uint8_t (&table)[256], uint32_t (&dwords)[kSliceHashTableDwords]) {
  for (uint32_t& dword : dwords) dword = 0;
  for (uint32_t index = 0; index < 256; ++index) {
    const uint32_t bit = index * 4u;
    dwords[bit / 32u] |= (uint32_t{table[index]} & 0xFu) << (bit % 32u);
  }
}

bool emit_slice_table_pointers(uint32_t dynamic_state_offset, uint32_t (&dwords)[2]) {
  if ((dynamic_state_offset & (kSliceHashTableAlign - 1)) != 0) [[unlikely]] return false;
  dwords[0] = kSliceTableStatePointersHeader;   // DWord Length 0 (2 dwords, bias 2)
  dwords[1] = dynamic_state_offset | 1u;        // bits 31:6 pointer, bit 0 valid
  return true;
}

void emit_3d_mode_slice_hashing(uint32_t (&dwords)[2]) {
  dwords[0] = k3dModeHeader;
  dwords[1] = (k3dModeSliceHashingTableEnable << 16) | k3dModeSliceHashingTableEnable;
}

}  // namespace hardware::intel_icl
