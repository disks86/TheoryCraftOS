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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8I915.hpp"

namespace hardware::intel_gen8 {

using intel_mem::I915DeviceFacts;
using intel_mem::I915EngineClass;

MemStatus make_gen8_i915_facts(const Gen8DeviceInfo& device, const Gen8Topology& t, const Gen8I915Inputs& in, I915DeviceFacts* out) {
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if ((in.engines_started & ~gen8_engines(device)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (in.system_memory_bytes == 0 || in.system_memory_free > in.system_memory_bytes) [[unlikely]] return MemStatus::BadArgument;
  if (t.slice_mask == 0 || t.eus == 0) [[unlikely]] return MemStatus::BadArgument;
  // The masks span the fuse registers of 5.9, not the GT level's largest configuration: GEN8_FUSE2 has three slice and three
  // subslice bits and EU_DISABLE eight bits per subslice on Broadwell; CHV_FUSE_GT has one slice of two subslices of two rows of four.
  const bool cherryview = device.platform == Gen8Platform::Cherryview;
  const uint8_t max_slices = cherryview ? 1 : kMaxSlices;
  const uint8_t max_subslices = cherryview ? 2 : kMaxSubslicesPerSlice;
  const uint8_t max_eus = kMaxEusPerSubslice;
  if ((t.slice_mask >> max_slices) != 0) [[unlikely]] return MemStatus::BadArgument;

  const Gen8Features features = gen8_features(device);
  I915DeviceFacts f = intel_mem::make_i915_facts(gen8_mem_device(device, in.revision, t.has_edram), device.device_id);
  f.pci_revision = in.revision;
  // 17: "has LLC" true on Broadwell, false on Cherryview. The platform answer of make_i915_facts must agree; the document decides.
  f.has_llc = features.has_llc;
  f.has_wt = t.has_edram && device.platform == Gen8Platform::Broadwell;
  f.has_pooled_eu = false;   // pooled EUs are Broxton's (gen 9)
  f.cs_timestamp_hz = features.timestamp_hz;
  // Before gen 12.70 OA counts at the command-streamer clock (RPM_CONFIG0's shift does not apply).
  f.oa_timestamp_hz = intel_mem::oa_timestamp_frequency(f.device, features.timestamp_hz, 0);

  // Topology (5.9).
  f.topology.max_slices = max_slices;
  f.topology.max_subslices = max_subslices;
  f.topology.max_eus_per_subslice = max_eus;
  for (uint32_t s = 0; s < kMaxSlices; ++s) {
    if ((t.slice_mask & (1u << s)) == 0) continue;
    const uint32_t subslices = t.subslice_mask[s];
    if ((subslices >> max_subslices) != 0) [[unlikely]] return MemStatus::BadArgument;
    for (uint32_t ss = 0; ss < kMaxSubslicesPerSlice; ++ss) {
      if ((subslices & (1u << ss)) == 0) continue;
      const uint16_t eus = t.eu_mask[s][ss];
      if (eus == 0 || (eus >> max_eus) != 0) [[unlikely]] return MemStatus::BadArgument;
      if (!f.topology.set_subslice(s, ss, eus)) [[unlikely]] return MemStatus::BadArgument;
    }
  }
  if (f.topology.eu_total() != t.eus) [[unlikely]] return MemStatus::BadArgument;   // masks and counts of the decode disagree

  // Engines in the uabi order. The video engines' logical instances count the present ones (VCS1 only on GT3, 5.1).
  const Gen8EngineMask s = in.engines_started;
  bool ok = true;
  if (s & engine_bit(Gen8Engine::Rcs)) ok &= f.add_engine(I915EngineClass::Render, 0, true, 0);
  if (s & engine_bit(Gen8Engine::Bcs)) ok &= f.add_engine(I915EngineClass::Copy, 0, true, 0);
  uint16_t logical = 0;
  constexpr Gen8Engine kVideo[2] = {Gen8Engine::Vcs0, Gen8Engine::Vcs1};
  for (const Gen8Engine video : kVideo) {
    if ((s & engine_bit(video)) == 0) continue;
    ok &= f.add_engine(I915EngineClass::Video, 0, true, logical++);
  }
  if (s & engine_bit(Gen8Engine::Vecs)) ok &= f.add_engine(I915EngineClass::VideoEnhance, 0, true, 0);

  intel_mem::I915RegionFacts system;
  system.memory_class = 0;
  system.probed_size = in.system_memory_bytes;
  system.probed_cpu_visible_size = in.system_memory_bytes;
  system.unallocated_size = in.system_memory_free;
  system.unallocated_cpu_visible_size = in.system_memory_free;
  ok &= f.add_region(system);
  if (in.stolen_bytes != 0) {
    intel_mem::I915RegionFacts stolen;
    stolen.memory_class = 1;
    stolen.probed_size = in.stolen_bytes;
    stolen.kernel_private = true;
    ok &= f.add_region(stolen);
  }
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  *out = f;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen8
