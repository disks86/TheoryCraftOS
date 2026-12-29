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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"

namespace hardware::intel_xehpg {

using intel_mem::EngineClass;
using intel_mem::I915EngineClass;
using intel_mem::XeEngineClass;

namespace {

// The order both interfaces list engine classes in (render, copy, video, video enhancement, compute).
constexpr EngineClass kClassOrder[] = {EngineClass::Render, EngineClass::Copy, EngineClass::Video, EngineClass::VideoEnhance,
                                       EngineClass::Compute};

constexpr uint32_t kMaxSubslicesI915 = 32;   // one 32-bit DSS fuse register (7.5)
constexpr uint32_t kMaxEusI915 = 16;         // eight EU-pair fuse bits

// The shared checks of both builders.
XeHpgStatus check_inputs(const XeHpgIdentity& identity, const XeHpgUapiInputs& in) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  const XeHpgFacts& f = facts(identity.family());
  if (!in.primary.topology || !in.primary.engines) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool media = in.media.topology != nullptr || in.media.engines != nullptr;
  if (media != f.media_gt) [[unlikely]] return XeHpgStatus::BadArgument;
  if (media && (!in.media.topology || !in.media.engines)) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((in.local != nullptr) != f.local_memory) [[unlikely]] return XeHpgStatus::BadArgument;
  if (in.primary.clock.timestamp_hz == 0 || (media && in.media.clock.timestamp_hz == 0)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (in.primary.topology->gt != GtKind::Primary || (media && in.media.topology->gt != GtKind::Media)) [[unlikely]] {
    return XeHpgStatus::BadArgument;
  }
  return XeHpgStatus::Ok;
}

void put_le(uint8_t* bytes, uint64_t value, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
}

void add_mask(intel_mem::XeGtFacts* gt, uint16_t type, uint64_t value, uint32_t bytes) {
  intel_mem::XeTopologyMask& m = gt->masks[gt->mask_count++];
  m = intel_mem::XeTopologyMask{};
  m.type = type;
  m.num_bytes = static_cast<uint16_t>(bytes);
  put_le(m.bytes, value, bytes);
}

}  // namespace

bool xe_engine_class(EngineClass engine_class, XeEngineClass* out) {
  switch (engine_class) {
    case EngineClass::Render: *out = XeEngineClass::Render; return true;
    case EngineClass::Copy: *out = XeEngineClass::Copy; return true;
    case EngineClass::Video: *out = XeEngineClass::VideoDecode; return true;
    case EngineClass::VideoEnhance: *out = XeEngineClass::VideoEnhance; return true;
    case EngineClass::Compute: *out = XeEngineClass::Compute; return true;
    case EngineClass::Other: return false;
  }
  return false;
}

bool i915_engine_class(EngineClass engine_class, I915EngineClass* out) {
  switch (engine_class) {
    case EngineClass::Render: *out = I915EngineClass::Render; return true;
    case EngineClass::Copy: *out = I915EngineClass::Copy; return true;
    case EngineClass::Video: *out = I915EngineClass::Video; return true;
    case EngineClass::VideoEnhance: *out = I915EngineClass::VideoEnhance; return true;
    case EngineClass::Compute: *out = I915EngineClass::Compute; return true;
    case EngineClass::Other: return false;
  }
  return false;
}

uint64_t i915_engine_capabilities(const XeHpgEngine& engine) {
  namespace u = intel_mem::uapi_i915;
  if (engine.engine_class == EngineClass::Video) {
    uint64_t caps = u::kI915VideoClassCapabilityHevc;
    if ((engine.instance & 1u) == 0) caps |= u::kI915VideoAndEnhanceClassCapabilitySfc;
    return caps;
  }
  if (engine.engine_class == EngineClass::VideoEnhance) return u::kI915VideoAndEnhanceClassCapabilitySfc;
  return 0;
}

uint32_t oa_timestamp_hz(const XeHpgIdentity& identity, const ReferenceClock& clock) {
  (void)identity;   // every version of the family (12.55 to 12.74) has one of the two workarounds
  if (clock.shift > 3) [[unlikely]] return 0;
  return clock.timestamp_hz << (3u - clock.shift);
}

void xe_topology_masks(const XeHpgTopology& topology, intel_mem::XeGtFacts* gt) {
  namespace u = intel_mem::uapi_xe;
  gt->mask_count = 0;
  if (topology.dss_mask() == 0) return;
  add_mask(gt, u::kDrmXeTopoDssGeometry, topology.geometry_dss, 4);
  add_mask(gt, u::kDrmXeTopoDssCompute, topology.compute_dss, 4);
  add_mask(gt, u::kDrmXeTopoL3Bank, topology.l3_bank_mask, 8);
  add_mask(gt, u::kDrmXeTopoEuPerDss, topology.eu_mask, 4);
}

XeHpgStatus make_xe_facts(const XeHpgIdentity& identity, const XeHpgUapiInputs& in, intel_mem::XeDeviceFacts* out) {
  namespace u = intel_mem::uapi_xe;
  *out = intel_mem::XeDeviceFacts{};
  const XeHpgStatus st = check_inputs(identity, in);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const XeHpgFacts& f = facts(identity.family());

  intel_mem::XeDeviceFacts& x = *out;   // built in place: the facts are a few KiB
  x.device = identity.mem();
  x.pci_device_id = in.pci_device_id;
  x.pci_revision = identity.revision;
  x.discrete = f.local_memory;
  x.needs_64k_vram_pages = f.local_memory_page == 65536;
  x.va_bits = 48;
  x.guc_submission = false;   // the engines run on the execlist port until item G4
  x.huc_running = false;
  x.pxp_status = -intel_mem::err::kNoDev;   // item K2
  x.hwconfig = in.hwconfig;
  x.eu_stall.supported = false;             // no EU stall sampling on this family (status file)

  // Regions: system memory is instance 0; the tile's local memory instance 1 (IoctlSemantics 2.3).
  intel_mem::XeRegionFacts system;
  system.mem_class = u::kDrmXeMemRegionClassSysmem;
  system.instance = 0;
  system.min_page_size = 4096;
  system.total_size = in.system_memory_bytes;
  bool ok = x.add_region(system);
  if (in.local) {
    intel_mem::XeRegionFacts vram;
    vram.mem_class = u::kDrmXeMemRegionClassVram;
    vram.instance = 1;
    vram.min_page_size = f.local_memory_page;
    vram.total_size = in.local->usable_bytes;
    vram.cpu_visible_size = in.local->cpu_visible_bytes;
    vram.tile_id = 0;
    ok &= x.add_region(vram);
  }

  // GTs and their engines: the primary GT is GT 0, the media GT GT 1 (both on tile 0).
  const XeHpgUapiGt* gts[2] = {&in.primary, &in.media};
  for (uint16_t id = 0; id < 2; ++id) {
    const XeHpgUapiGt& g = *gts[id];
    if (!g.topology) continue;
    intel_mem::XeGtFacts gt;
    gt.type = id == 0 ? u::kDrmXeQueryGtTypeMain : u::kDrmXeQueryGtTypeMedia;
    gt.tile_id = 0;
    gt.gt_id = id;
    gt.reference_clock = g.clock.timestamp_hz;
    if (identity.mtl_class()) {   // GMD_ID (7.1 step 2); DG2 / ATS-M have no GMD_ID and report 0
      const uint16_t version = id == 0 ? identity.graphics_version : identity.media_version;
      gt.ip_ver_major = static_cast<uint16_t>(version / 100u);
      gt.ip_ver_minor = static_cast<uint16_t>(version % 100u);
      gt.ip_ver_rev = id == 0 ? identity.graphics_stepping.code : identity.media_stepping.code;
    }
    xe_topology_masks(*g.topology, &gt);
    ok &= x.add_gt(gt);

    for (const EngineClass c : kClassOrder) {
      XeEngineClass xc = XeEngineClass::Render;
      if (!xe_engine_class(c, &xc)) [[unlikely]] {
        *out = intel_mem::XeDeviceFacts{};
        return XeHpgStatus::Invalid;
      }
      uint16_t logical = 0;
      for (const XeHpgEngine& e : g.engines->view()) {
        if (e.engine_class != c) continue;
        intel_mem::XeEngineFacts ef;
        ef.engine_class = xc;
        ef.instance = logical;
        ef.logical_instance = logical;
        ef.gt_id = id;
        ef.mmio_base = e.base;
        ok &= x.add_engine(ef);
        ++logical;
      }
    }
  }
  if (!ok) [[unlikely]] {
    *out = intel_mem::XeDeviceFacts{};
    return XeHpgStatus::NoSpace;
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus make_i915_facts(const XeHpgIdentity& identity, const XeHpgUapiInputs& in, intel_mem::I915DeviceFacts* out) {
  *out = intel_mem::I915DeviceFacts{};
  const XeHpgStatus st = check_inputs(identity, in);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  intel_mem::I915DeviceFacts& d = *out;   // built in place
  d = intel_mem::make_i915_facts(identity.mem(), in.pci_device_id);
  d.pci_revision = identity.revision;
  d.guc_submission = false;
  d.cs_timestamp_hz = in.primary.clock.timestamp_hz;
  d.oa_timestamp_hz = oa_timestamp_hz(identity, in.primary.clock);
  d.huc_status = -intel_mem::err::kNoDev;   // item G4
  d.pxp_status = -intel_mem::err::kNoDev;   // item K2
  d.hwconfig = in.hwconfig;

  // Topology of the primary GT: one slice, the DSS as subslices, the geometry ones marked.
  const XeHpgTopology& t = *in.primary.topology;
  d.topology.max_slices = 1;
  d.topology.max_subslices = kMaxSubslicesI915;
  d.topology.max_eus_per_subslice = kMaxEusI915;
  bool ok = true;
  for (uint32_t dss = 0; dss < kMaxSubslicesI915; ++dss) {
    if ((t.dss_mask() >> dss & 1u) == 0) continue;
    ok &= d.topology.set_subslice(0, dss, t.eu_mask, (t.geometry_dss >> dss & 1u) != 0);
  }
  if (!ok) [[unlikely]] {
    *out = intel_mem::I915DeviceFacts{};
    return XeHpgStatus::Invalid;
  }

  // Engines: class by class over both GTs, the primary GT's first; the uabi instance counts per class.
  const XeHpgUapiGt* gts[2] = {&in.primary, &in.media};
  for (const EngineClass c : kClassOrder) {
    I915EngineClass ic = I915EngineClass::Render;
    if (!i915_engine_class(c, &ic)) [[unlikely]] {
      *out = intel_mem::I915DeviceFacts{};
      return XeHpgStatus::Invalid;
    }
    uint16_t logical = 0;
    for (const XeHpgUapiGt* g : gts) {
      if (!g->engines) continue;
      for (const XeHpgEngine& e : g->engines->view()) {
        if (e.engine_class != c) continue;
        ok &= d.add_engine(ic, i915_engine_capabilities(e), in.default_context_recorded, logical);
        ++logical;
      }
    }
  }

  // Regions: system memory (class 0) and the local memory below the flat-CCS store (class 1), with its CPU-visible part.
  intel_mem::I915RegionFacts system;
  system.memory_class = 0;
  system.memory_instance = 0;
  system.probed_size = in.system_memory_bytes;
  system.probed_cpu_visible_size = in.system_memory_bytes;
  system.unallocated_size = in.system_free_bytes;
  system.unallocated_cpu_visible_size = in.system_free_bytes;
  ok &= d.add_region(system);
  if (in.local) {
    intel_mem::I915RegionFacts local;
    local.memory_class = 1;
    local.memory_instance = 0;
    local.probed_size = in.local->usable_bytes;
    local.probed_cpu_visible_size = in.local->cpu_visible_bytes;
    local.unallocated_size = in.local_free_bytes;
    local.unallocated_cpu_visible_size = in.local_free_visible_bytes;
    ok &= d.add_region(local);
  }
  if (!ok) [[unlikely]] {
    *out = intel_mem::I915DeviceFacts{};
    return XeHpgStatus::NoSpace;
  }
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
