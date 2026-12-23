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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpI915.hpp"

namespace hardware::intel_xelp {

using intel_mem::I915DeviceFacts;
using intel_mem::I915EngineClass;
using intel_mem::MemStatus;
namespace u = intel_mem::uapi_i915;

namespace {

constexpr uint32_t kMaxDss = 6;
constexpr uint32_t kMaxEusPerDss = 16;

// The kStarted* bits of the engines the fuses leave.
uint32_t present_mask(const XeLpTopology& t) {
  uint32_t m = kStartedRcs0 | kStartedBcs0;
  if (t.video & 1u) m |= kStartedVcs0;
  if (t.video & 4u) m |= kStartedVcs2;
  if (t.video_enhance & 1u) m |= kStartedVecs0;
  return m;
}

}  // namespace

MemStatus make_xelp_i915_facts(const XeLpIdentity& identity, const XeLpTopology& t, const XeLpI915Inputs& in, I915DeviceFacts* out) {
  if (out == nullptr || !identity.valid()) [[unlikely]] return MemStatus::BadArgument;
  const XeLpFeatures features = features_of(identity);
  if ((in.engines_started & ~present_mask(t)) != 0 || in.cs_timestamp_hz == 0 || in.system_memory_bytes == 0 ||
      in.system_memory_free > in.system_memory_bytes) [[unlikely]]
    return MemStatus::BadArgument;
  if (features.local_memory != (in.local_memory_bytes != 0)) [[unlikely]] return MemStatus::BadArgument;
  if (in.local_memory_visible > in.local_memory_bytes || in.local_memory_free > in.local_memory_bytes) [[unlikely]]
    return MemStatus::BadArgument;
  if (t.dss_mask == 0 || (t.dss_mask >> features.max_dss) != 0 || t.eu_mask == 0) [[unlikely]] return MemStatus::BadArgument;

  I915DeviceFacts f = intel_mem::make_i915_facts(mem_device(identity), identity.device_id);
  f.pci_revision = identity.revision;
  f.cs_timestamp_hz = in.cs_timestamp_hz;
  f.oa_timestamp_hz = intel_mem::oa_timestamp_frequency(f.device, in.cs_timestamp_hz, in.rpm_config0);
  f.guc_submission = in.guc_submission;
  f.huc_status = in.huc_status;
  f.pxp_status = in.pxp_status;

  // 17: one slice, the DSS as subslices, the EUs of the fuses in every present DSS.
  f.topology.max_slices = 1;
  f.topology.max_subslices = features.max_dss;
  f.topology.max_eus_per_subslice = static_cast<uint8_t>(kMaxEusPerDss);
  for (uint32_t dss = 0; dss < kMaxDss; ++dss) {
    if ((t.dss_mask & (1u << dss)) == 0) continue;
    if (!f.topology.set_subslice(0, dss, t.eu_mask)) [[unlikely]] return MemStatus::BadArgument;
  }

  // Engines in the uabi order. Video boxes by physical index: their uabi and logical instances count the present ones.
  const uint32_t s = in.engines_started;
  bool ok = true;
  if (s & kStartedRcs0) ok &= f.add_engine(I915EngineClass::Render, 0, true, 0);
  if (s & kStartedBcs0) ok &= f.add_engine(I915EngineClass::Copy, 0, true, 0);
  uint16_t logical = 0;
  struct Box {
    uint32_t bit, index;
  };
  constexpr Box kVideo[2] = {{kStartedVcs0, 0}, {kStartedVcs2, 2}};
  for (const Box& box : kVideo) {
    if ((s & box.bit) == 0) continue;
    uint64_t caps = u::kI915VideoClassCapabilityHevc;
    if (t.video_sfc & (1u << box.index)) caps |= u::kI915VideoAndEnhanceClassCapabilitySfc;
    ok &= f.add_engine(I915EngineClass::Video, caps, true, logical++);
  }
  if (s & kStartedVecs0) {
    const uint64_t caps = (t.video_enhance_sfc & 1u) ? u::kI915VideoAndEnhanceClassCapabilitySfc : 0u;
    ok &= f.add_engine(I915EngineClass::VideoEnhance, caps, true, 0);
  }

  // Regions: system memory, DG1's local memory, stolen memory (kernel only).
  intel_mem::I915RegionFacts sys;
  sys.memory_class = 0;
  sys.probed_size = in.system_memory_bytes;
  sys.probed_cpu_visible_size = in.system_memory_bytes;
  sys.unallocated_size = in.system_memory_free;
  sys.unallocated_cpu_visible_size = in.system_memory_free;
  ok &= f.add_region(sys);
  if (in.local_memory_bytes != 0) {
    intel_mem::I915RegionFacts local;
    local.memory_class = 1;
    local.probed_size = in.local_memory_bytes;
    local.probed_cpu_visible_size = in.local_memory_visible;
    local.unallocated_size = in.local_memory_free;
    local.unallocated_cpu_visible_size = in.local_memory_free < in.local_memory_visible ? in.local_memory_free : in.local_memory_visible;
    ok &= f.add_region(local);
  }
  if (in.stolen_bytes != 0) {
    intel_mem::I915RegionFacts stolen;
    stolen.memory_class = 1;
    stolen.memory_instance = in.local_memory_bytes != 0 ? 1 : 0;
    stolen.probed_size = in.stolen_bytes;
    stolen.kernel_private = true;
    ok &= f.add_region(stolen);
  }
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  *out = f;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_xelp
