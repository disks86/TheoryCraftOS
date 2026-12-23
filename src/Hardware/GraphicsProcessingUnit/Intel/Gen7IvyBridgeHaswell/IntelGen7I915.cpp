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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7I915.hpp"

namespace hardware::intel_gen7 {

using intel_mem::I915DeviceFacts;
using intel_mem::I915EngineClass;

bool gen7_i915_facts(const Gen7Variant& variant, const Gen7I915Options& options, I915DeviceFacts* out) {
  I915DeviceFacts f = intel_mem::make_i915_facts(mem_device(variant), variant.device_id);
  f.pci_revision = variant.revision;
  f.cs_timestamp_hz = kGen7TimestampHz;
  f.oa_timestamp_hz = variant.hsw() ? kGen7TimestampHz : 0;   // the OA unit samples the same 12.5 MHz clock (section 15)
  f.has_overlay = false;                                      // no legacy overlay plane on these chips (sprite planes instead)

  // Topology (section 3): every subslice of every slice, with the chip's EUs spread evenly.
  const doc::Resources& r = resources(variant);
  const uint32_t subslices = uint32_t{r.slices} * r.subslices;
  if (subslices == 0 || r.eus % subslices != 0) [[unlikely]] return false;
  const uint32_t eus = r.eus / subslices;
  if (eus == 0 || eus > intel_mem::I915Topology::kMaxEus || r.slices > intel_mem::I915Topology::kMaxSlices) [[unlikely]] return false;
  f.topology.max_slices = r.slices;
  f.topology.max_subslices = r.subslices;
  f.topology.max_eus_per_subslice = static_cast<uint8_t>(eus);
  const uint16_t eu_mask = static_cast<uint16_t>((1u << eus) - 1u);
  for (uint32_t slice = 0; slice < r.slices; ++slice) {
    for (uint32_t subslice = 0; subslice < r.subslices; ++subslice) {
      if (!f.topology.set_subslice(slice, subslice, eu_mask)) [[unlikely]] return false;
    }
  }

  // Engines, in bring-up order (section 7 step 9).
  const bool image = options.render_context_image;
  if (!f.add_engine(I915EngineClass::Render, 0, image, 0) || !f.add_engine(I915EngineClass::Video, 0, false, 0) ||
      !f.add_engine(I915EngineClass::Copy, 0, false, 0)) [[unlikely]] {
    return false;
  }
  if (variant.hsw() && !f.add_engine(I915EngineClass::VideoEnhance, 0, false, 0)) [[unlikely]] return false;

  // Memory regions: system memory; stolen memory is the kernel's own.
  if (options.system_memory_bytes != 0) {
    intel_mem::I915RegionFacts system;
    system.memory_class = 0;
    system.probed_size = system.probed_cpu_visible_size = options.system_memory_bytes;
    system.unallocated_size = system.unallocated_cpu_visible_size = options.system_memory_free;
    if (!f.add_region(system)) [[unlikely]] return false;
  }
  if (options.stolen_bytes != 0) {
    intel_mem::I915RegionFacts stolen;
    stolen.memory_class = 0;
    stolen.memory_instance = 1;
    stolen.probed_size = stolen.probed_cpu_visible_size = options.stolen_bytes;
    stolen.kernel_private = true;
    if (!f.add_region(stolen)) [[unlikely]] return false;
  }
  *out = f;
  return true;
}

Gen7FrequencyFacts gen7_frequency_facts(const IntelGen7Rps& rps) {
  const Gen7RpsLimits l = rps.limits();
  Gen7FrequencyFacts out;
  out.rp0_mhz = rps.to_mhz(l.rp0);
  out.rp1_mhz = rps.to_mhz(l.rp1);
  out.rpn_mhz = rps.to_mhz(l.rpn);
  out.rpe_mhz = rps.to_mhz(l.rpe);
  out.overclock_max_mhz = rps.to_mhz(l.max);
  out.min_mhz = rps.to_mhz(rps.min_limit());
  out.max_mhz = rps.to_mhz(rps.max_limit());
  out.requested_mhz = rps.to_mhz(rps.current());
  return out;
}

}  // namespace hardware::intel_gen7
