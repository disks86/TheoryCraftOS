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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclI915.hpp"

namespace hardware::intel_icl {

using intel_mem::I915DeviceFacts;
using intel_mem::I915EngineClass;
using intel_mem::I915Sseu;
using intel_mem::MemStatus;
namespace u = intel_mem::uapi_i915;

namespace {

// The physical VDBOX index of a video engine (VCS0 = 0, VCS2 = 2).
uint32_t vdbox_index(IclEngine e) { return e == IclEngine::Vcs2 ? 2u : 0u; }

}  // namespace

MemStatus make_icl_i915_facts(const IclDevice& device, const IclTopology& t, const IclI915Inputs& in, I915DeviceFacts* out) {
  if (!device.valid()) [[unlikely]] return MemStatus::BadArgument;
  if ((in.engines_started & ~t.engines) != 0 || in.cs_timestamp_hz == 0 || in.system_memory_bytes == 0 ||
      in.system_memory_free > in.system_memory_bytes) [[unlikely]]
    return MemStatus::BadArgument;
  I915DeviceFacts f = intel_mem::make_i915_facts(device.mem, device.id->device_id);
  f.pci_revision = device.revision;
  f.cs_timestamp_hz = in.cs_timestamp_hz;
  f.huc_status = in.huc_status;
  f.oa_timestamp_hz = intel_mem::oa_timestamp_frequency(device.mem, in.cs_timestamp_hz, in.rpm_config0);

  // Topology: one slice; each enabled subslice with the EUs enabled in every subslice (7.3).
  f.topology.max_slices = 1;
  f.topology.max_subslices = static_cast<uint8_t>(device.facts().max_subslices);
  f.topology.max_eus_per_subslice = 8;
  for (uint32_t ss = 0; ss < 8; ++ss) {
    if ((t.subslice_mask & (1u << ss)) == 0) continue;
    if (!f.topology.set_subslice(0, ss, t.eu_mask)) [[unlikely]] return MemStatus::BadArgument;
  }

  // Engines in the uabi order; instances count per class, video by physical instance (VCS0 before VCS2).
  const uint32_t started = in.engines_started;
  bool ok = true;
  if (started & engine_bit(IclEngine::Rcs0)) ok &= f.add_engine(I915EngineClass::Render, 0, true, 0);
  if (started & engine_bit(IclEngine::Bcs0)) ok &= f.add_engine(I915EngineClass::Copy, 0, true, 0);
  uint16_t logical = 0;
  constexpr IclEngine kVideo[2] = {IclEngine::Vcs0, IclEngine::Vcs2};
  for (IclEngine e : kVideo) {
    if ((started & engine_bit(e)) == 0) continue;
    // 13: every VDBOX runs the HCP (HEVC/VP9) pipeline; the scaler only from a VDBOX with SFC access.
    uint64_t caps = u::kI915VideoClassCapabilityHevc;
    if (t.vdbox_sfc_mask & (1u << vdbox_index(e))) caps |= u::kI915VideoAndEnhanceClassCapabilitySfc;
    ok &= f.add_engine(I915EngineClass::Video, caps, true, logical++);
  }
  // 13: the SFC is shared between VDBOX and VEBOX.
  if (started & engine_bit(IclEngine::Vecs0))
    ok &= f.add_engine(I915EngineClass::VideoEnhance, u::kI915VideoAndEnhanceClassCapabilitySfc, true, 0);

  intel_mem::I915RegionFacts sys;
  sys.memory_class = 0;
  sys.probed_size = in.system_memory_bytes;
  sys.probed_cpu_visible_size = in.system_memory_bytes;
  sys.unallocated_size = in.system_memory_free;
  sys.unallocated_cpu_visible_size = in.system_memory_free;
  ok &= f.add_region(sys);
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

I915Sseu default_sseu(const IclTopology& t) {
  I915Sseu s;
  s.slice_mask = t.slice_mask;
  s.subslice_mask = t.subslice_mask;
  s.min_eus_per_subslice = t.eus_per_subslice;
  s.max_eus_per_subslice = t.eus_per_subslice;
  return s;
}

I915Sseu oa_sseu(const IclTopology& t) {
  I915Sseu s = default_sseu(t);
  s.slice_mask = static_cast<uint8_t>(t.slice_mask & (0u - t.slice_mask));   // one slice: the lowest
  // Half of the subslices: the lowest enabled ones.
  const uint32_t want = t.subslices / 2u;
  uint8_t mask = 0;
  uint32_t taken = 0;
  for (uint32_t ss = 0; ss < 8 && taken < want; ++ss) {
    if ((t.subslice_mask & (1u << ss)) == 0) continue;
    mask = static_cast<uint8_t>(mask | (1u << ss));
    ++taken;
  }
  s.subslice_mask = mask;
  return s;
}

MemStatus rpcs_for_sseu(const IclTopology& t, const I915Sseu& s, uint32_t* value) {
  if (s.slice_mask == 0 || (s.slice_mask & ~t.slice_mask) != 0 || s.subslice_mask == 0 || (s.subslice_mask & ~t.subslice_mask) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (s.min_eus_per_subslice == 0 || s.max_eus_per_subslice < s.min_eus_per_subslice || s.max_eus_per_subslice > t.eus_per_subslice) [[unlikely]]
    return MemStatus::BadArgument;
  RpcsRequest r;
  r.subslices = static_cast<uint32_t>(__builtin_popcount(s.subslice_mask));
  // EU gating only when asked for fewer than all EUs with min = max (the R_PWR_CLK_STATE EU fields hold one count each way).
  if (s.min_eus_per_subslice != s.max_eus_per_subslice) [[unlikely]] return MemStatus::BadArgument;
  r.eus = s.max_eus_per_subslice == t.eus_per_subslice ? 0u : s.max_eus_per_subslice;
  return rpcs_value(t, r, value);
}

}  // namespace hardware::intel_icl
