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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4I915.hpp"

namespace hardware::intel_gen4 {

using intel_mem::I915DeviceFacts;
using intel_mem::I915EngineClass;

uint32_t gen4_cs_timestamp_hz(Group group, uint64_t fsb_hz) {
  if (is_gen4(group)) {
    const uint64_t hz = fsb_hz / 4;   // 17: mainline's FSB / 4 (11.16: the PRM's 16 hclk is not what the hardware does)
    return hz > UINT32_MAX ? 0u : static_cast<uint32_t>(hz);
  }
  if (group == Group::Ironlake) return 1'000'000;   // one tick per microsecond
  return 1'000'000'000u / 1024u;                    // G4X: one tick per 1024 ns (976.5625 kHz, the integer part in Hz)
}

MemStatus make_gen4_i915_facts(const DeviceRow& row, uint8_t revision, const Gen4I915Inputs& in, I915DeviceFacts* out) {
  const Features f = features(row.group, row.mobile);
  if ((in.video_started && !f.video_ring) || in.system_memory_bytes == 0 || in.system_memory_free > in.system_memory_bytes) [[unlikely]]
    return MemStatus::BadArgument;
  I915DeviceFacts facts = intel_mem::make_i915_facts(mem_device(row, revision, in.vtd_active), row.device);
  facts.pci_revision = revision;
  facts.cs_timestamp_hz = gen4_cs_timestamp_hz(row.group, in.fsb_hz);
  facts.oa_timestamp_hz = facts.cs_timestamp_hz;
  // The legacy overlay is the display side's (H1), which this unit does not offer: its ioctls do not exist, so it is not reported.
  facts.has_overlay = false;
  bool ok = facts.add_engine(I915EngineClass::Render, 0, false, 0);
  if (in.video_started) ok &= facts.add_engine(I915EngineClass::Video, 0, false, 0);
  intel_mem::I915RegionFacts sys;
  sys.memory_class = 0;
  sys.probed_size = in.system_memory_bytes;
  sys.probed_cpu_visible_size = in.system_memory_bytes;
  sys.unallocated_size = in.system_memory_free;
  sys.unallocated_cpu_visible_size = in.system_memory_free;
  ok &= facts.add_region(sys);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  *out = facts;
  return MemStatus::Ok;
}

intel_mem::I915GemConfig gen4_gem_config(Group group, const SwizzleModes& swizzle) {
  intel_mem::I915GemConfig c;
  c.has_snoop = supports_snooped_gtt(group);   // 9.1: G4X and Ironlake only
  c.cpu_pat = true;             // every x86-64 CPU has PAT
  c.has_aperture = false;       // R6: BAR 2 cannot be mapped write-combining, so there are no GTT mappings
  c.pxp_available = false;      // no protected content on these chips
  c.swizzle = swizzle;
  c.lmem_min_page = 4096;
  return c;
}

}  // namespace hardware::intel_gen4
