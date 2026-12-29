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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklI915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"

namespace hardware::intel_skl {

using intel_mem::I915EngineClass;
using intel_mem::MemStatus;

namespace {

// The order the engines are brought up in (and numbered in, per class): render, blitter, video 0, video 1, video enhancement.
constexpr Engine kOrder[] = {Engine::Rcs0, Engine::Bcs0, Engine::Vcs0, Engine::Vcs1, Engine::Vecs0};

}  // namespace

I915EngineClass i915_engine_class(Engine engine) {
  switch (engine) {
    case Engine::Rcs0: return I915EngineClass::Render;
    case Engine::Bcs0: return I915EngineClass::Copy;
    case Engine::Vcs0:
    case Engine::Vcs1: return I915EngineClass::Video;
    case Engine::Vecs0: return I915EngineClass::VideoEnhance;
  }
  return I915EngineClass::Render;
}

uint64_t engine_capabilities(Engine engine) {
  namespace u = intel_mem::uapi_i915;
  // Media companion 1: HCP exists only in VDBox 0 (and the second VDBox has no SFC); 7: the one SFC is fed by VDBox 0 and VEBox 0.
  if (engine == Engine::Vcs0) return u::kI915VideoClassCapabilityHevc | u::kI915VideoAndEnhanceClassCapabilitySfc;
  if (engine == Engine::Vecs0) return u::kI915VideoAndEnhanceClassCapabilitySfc;
  return 0;
}

MemStatus make_skl_i915_facts(const IntelSklIdentity& identity, const IntelSklTopology& topology, const IntelSklI915Inputs& inputs,
                              intel_mem::I915DeviceFacts* out) {
  if (!out) [[unlikely]] return MemStatus::BadArgument;
  if ((inputs.engines & engine_bit(Engine::Rcs0)) == 0) [[unlikely]] return MemStatus::BadArgument;
  if (inputs.timestamp_hz == 0 || inputs.timestamp_hz > 0x7FFFFFFFu) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::I915DeviceFacts f = intel_mem::make_i915_facts(identity.mem_device(), identity.device_id);
  f.pci_revision = identity.revision;
  const IntelSklFeatures features = features_of(identity);
  f.has_llc = features.has_llc;
  f.has_coherent_ggtt = features.coherent_ggtt;
  f.has_pooled_eu = topology.pooled_eu;
  f.cs_timestamp_hz = static_cast<uint32_t>(inputs.timestamp_hz);
  // OA timestamps count the same clock on Gen9 (no CTC shift before DG2).
  f.oa_timestamp_hz = intel_mem::oa_timestamp_frequency(f.device, f.cs_timestamp_hz, 0);
  // 15.9: the HuC exists on every Gen9 part; it is loaded only when the GuC is wanted (8), and its state is then the GuC unit's.
  f.huc_status = inputs.huc_status;

  // 3.2: the fused topology, in the maxima of the family (3 slices of 4 subslices on big core, 1 slice of 3 subslices on LP, 8 EUs).
  intel_mem::I915Topology& t = f.topology;
  t.max_slices = static_cast<uint8_t>(identity.lp() ? 1 : kMaxSlices);
  t.max_subslices = static_cast<uint8_t>(identity.lp() ? 3 : kMaxSubslices);
  t.max_eus_per_subslice = static_cast<uint8_t>(kEusPerSubslice);
  t.slice_mask = topology.slice_mask;
  t.min_eu_in_pool = static_cast<uint8_t>(topology.min_eu_in_pool);
  for (uint32_t s = 0; s < t.max_slices; ++s) {
    if ((topology.slice_mask & (1u << s)) == 0) continue;
    for (uint32_t n = 0; n < t.max_subslices; ++n) {
      if ((topology.subslice_mask & (1u << n)) == 0) continue;
      if (!t.set_subslice(s, n, topology.eu_mask[s][n])) [[unlikely]] return MemStatus::BadArgument;
    }
  }
  if ((topology.slice_mask >> t.max_slices) != 0 || (topology.subslice_mask >> t.max_subslices) != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }

  // Every engine keeps its state in its context image (7.3), so each one isolates contexts.
  for (Engine engine : kOrder) {
    if ((inputs.engines & engine_bit(engine)) == 0) continue;
    const I915EngineClass engine_class = i915_engine_class(engine);
    uint16_t logical = 0;
    for (uint32_t i = 0; i < f.engine_count; ++i) logical = static_cast<uint16_t>(logical + (f.engines[i].engine_class == engine_class));
    if (!f.add_engine(engine_class, engine_capabilities(engine), true, logical)) [[unlikely]] return MemStatus::BadArgument;
  }

  if (inputs.system_memory_bytes != 0) {
    intel_mem::I915RegionFacts system;
    system.memory_class = 0;
    system.probed_size = inputs.system_memory_bytes;
    system.probed_cpu_visible_size = inputs.system_memory_bytes;
    system.unallocated_size = inputs.system_memory_free;
    system.unallocated_cpu_visible_size = inputs.system_memory_free;
    if (!f.add_region(system)) [[unlikely]] return MemStatus::BadArgument;
  }
  if (inputs.stolen_bytes != 0) {
    intel_mem::I915RegionFacts stolen;
    stolen.memory_class = 0;
    stolen.memory_instance = 1;
    stolen.probed_size = inputs.stolen_bytes;
    stolen.kernel_private = true;
    if (!f.add_region(stolen)) [[unlikely]] return MemStatus::BadArgument;
  }
  *out = f;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
