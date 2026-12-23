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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"

namespace hardware::intel_mem {

namespace u = uapi_i915;

// ---------------------------------------------------------------- facts

bool I915Topology::set_subslice(uint32_t slice, uint32_t subslice, uint16_t eus, bool geometry) {
  if (slice >= kMaxSlices || subslice >= kMaxSubslices) [[unlikely]] return false;
  slice_mask = static_cast<uint8_t>(slice_mask | (1u << slice));
  subslice_mask[slice] |= uint64_t{1} << subslice;
  if (geometry) geometry_subslice_mask[slice] |= uint64_t{1} << subslice;
  eu_mask[slice * kMaxSubslices + subslice] = eus;
  return true;
}

uint32_t I915Topology::subslice_total() const {
  uint32_t total = 0;
  for (const uint64_t mask : subslice_mask) total += static_cast<uint32_t>(__builtin_popcountll(mask));
  return total;
}

uint32_t I915Topology::eu_total() const {
  uint32_t total = 0;
  for (uint32_t s = 0; s < kMaxSlices; ++s) {
    for (uint32_t ss = 0; ss < kMaxSubslices; ++ss) {
      // EUs of a subslice that is fused off do not count, whatever its EU mask says.
      if ((subslice_mask[s] >> ss) & 1u) total += static_cast<uint32_t>(__builtin_popcount(eu_mask[s * kMaxSubslices + ss]));
    }
  }
  return total;
}

bool I915DeviceFacts::add_engine(I915EngineClass engine_class, uint64_t capabilities, bool has_context_image, uint16_t logical_instance) {
  if (engine_count >= kMaxEngines) [[unlikely]] return false;
  uint16_t instance = 0;
  for (uint32_t i = 0; i < engine_count; ++i) instance = static_cast<uint16_t>(instance + (engines[i].engine_class == engine_class));
  I915EngineFacts& e = engines[engine_count++];
  e.engine_class = engine_class;
  e.instance = instance;
  e.logical_instance = logical_instance;
  e.capabilities = capabilities;
  e.has_context_image = has_context_image;
  return true;
}

bool I915DeviceFacts::add_region(const I915RegionFacts& region) {
  if (region_count >= kMaxRegions) [[unlikely]] return false;
  regions[region_count++] = region;
  return true;
}

const I915EngineFacts* I915DeviceFacts::find_engine(uint16_t engine_class, uint16_t instance) const {
  for (uint32_t i = 0; i < engine_count; ++i) {
    const I915EngineFacts& e = engines[i];
    if (static_cast<uint16_t>(e.engine_class) == engine_class && e.instance == instance) return &e;
  }
  return nullptr;
}

uint32_t scheduler_caps_execlists(const IntelMemDevice& device) {
  if (submission_mode(device) == Submission::RingBuffer) return 0;   // the legacy ring has no scheduler
  uint32_t caps = u::kI915SchedulerCapEnabled | u::kI915SchedulerCapPriority | u::kI915SchedulerCapSemaphores |
                  u::kI915SchedulerCapEngineBusyStats;
  if (device.gen() > 8) caps |= u::kI915SchedulerCapPreemption;   // 10.5: preemption from gen 9
  return caps;
}

uint32_t oa_timestamp_frequency(const IntelMemDevice& device, uint32_t cs_timestamp_hz, uint32_t rpm_config0) {
  // Wa_18013179988: DG2 and 12.70 to 12.74 count the OA timestamp at the crystal rate before the CTC shift.
  const bool shifted = device.platform == Platform::Dg2 || device.platform == Platform::AtsM ||
                       (device.graphics_version >= 1270 && device.graphics_version <= 1274);
  if (!shifted) return cs_timestamp_hz;
  const uint32_t shift = (rpm_config0 >> 1) & 3u;
  return cs_timestamp_hz << (3u - shift);
}

int32_t i915_ppgtt_level(const IntelMemDevice& device) {
  switch (ppgtt_kind(device)) {
    case PpgttKind::None: return 0;
    case PpgttKind::Aliasing: return 1;
    default: return 2;
  }
}

namespace {

// MMAP_GTT_COHERENT: whether a GGTT mapping is coherent with the CPU without a flush (i915's per-platform has_coherent_ggtt).
bool coherent_ggtt(const IntelMemDevice& d) {
  switch (d.platform) {
    case Platform::I830: case Platform::I845G: case Platform::I85x: case Platform::I865G: case Platform::I915G:
    case Platform::Valleyview: case Platform::Cherryview: case Platform::Broxton: case Platform::Geminilake:
      return false;
    default:
      return d.graphics_version >= 300 && d.graphics_version < 1100;
  }
}

}  // namespace

I915DeviceFacts make_i915_facts(const IntelMemDevice& device, uint16_t pci_device_id) {
  I915DeviceFacts f;
  f.device = device;
  f.pci_device_id = pci_device_id;
  f.pci_revision = device.revision;
  f.fence_count = fence_count(device);
  f.has_llc = IntelMemRps::has_shared_llc(device);
  f.has_wt = device.has_edram;
  f.has_coherent_ggtt = coherent_ggtt(device);
  f.has_secure_batches = device.graphics_version < 600;
  // 15.3: gen 2 has no documented reset; every later generation resets the whole GPU, and from gen 8 single engines as well.
  f.has_gpu_reset = device.graphics_version >= 300;
  f.has_engine_reset = device.graphics_version >= 800;
  f.scheduler_caps = scheduler_caps_execlists(device);
  f.cmd_parser_version = command_parser_version(device);
  return f;
}

// ---------------------------------------------------------------- GETPARAM

int32_t i915_getparam_value(const I915DeviceFacts& f, const IntelMemCaller& caller, int32_t param, int32_t* value) {
  const IntelMemDevice& d = f.device;
  int32_t v = 0;
  switch (param) {
    case static_cast<int32_t>(u::kI915ParamIrqActive):
    case static_cast<int32_t>(u::kI915ParamAllowBatchbuffer):
    case static_cast<int32_t>(u::kI915ParamLastDispatch):
    case static_cast<int32_t>(u::kI915ParamHasExecConstants):
      return -err::kNoDev;   // retired with the old user-mode-setting interface
    case static_cast<int32_t>(u::kI915ParamChipsetId): v = f.pci_device_id; break;
    case static_cast<int32_t>(u::kI915ParamRevision): v = f.pci_revision; break;
    case static_cast<int32_t>(u::kI915ParamNumFencesAvail): v = static_cast<int32_t>(f.fence_count); break;
    case static_cast<int32_t>(u::kI915ParamHasOverlay): v = f.has_overlay; break;
    case static_cast<int32_t>(u::kI915ParamHasBsd): v = f.find_engine(2, 0) != nullptr; break;
    case static_cast<int32_t>(u::kI915ParamHasBlt): v = f.find_engine(1, 0) != nullptr; break;
    case static_cast<int32_t>(u::kI915ParamHasVebox): v = f.find_engine(3, 0) != nullptr; break;
    case static_cast<int32_t>(u::kI915ParamHasBsd2): v = f.find_engine(2, 1) != nullptr; break;
    case static_cast<int32_t>(u::kI915ParamHasLlc): v = f.has_llc; break;
    case static_cast<int32_t>(u::kI915ParamHasWt): v = f.has_wt; break;
    case static_cast<int32_t>(u::kI915ParamHasAliasingPpgtt): v = i915_ppgtt_level(d); break;
    case static_cast<int32_t>(u::kI915ParamHasSemaphores): v = (f.scheduler_caps & u::kI915SchedulerCapSemaphores) != 0; break;
    case static_cast<int32_t>(u::kI915ParamHasSecureBatches): v = f.has_secure_batches && caller.sys_admin; break;
    case static_cast<int32_t>(u::kI915ParamCmdParserVersion): v = f.cmd_parser_version; break;
    case static_cast<int32_t>(u::kI915ParamSubsliceTotal):
      v = static_cast<int32_t>(f.topology.subslice_total());
      if (v == 0) [[unlikely]] return -err::kNoDev;
      break;
    case static_cast<int32_t>(u::kI915ParamEuTotal):
      v = static_cast<int32_t>(f.topology.eu_total());
      if (v == 0) [[unlikely]] return -err::kNoDev;
      break;
    case static_cast<int32_t>(u::kI915ParamHasGpuReset):
      v = f.hangcheck && f.has_gpu_reset ? (f.has_engine_reset ? 2 : 1) : 0;
      break;
    case static_cast<int32_t>(u::kI915ParamHasResourceStreamer): v = 0; break;
    case static_cast<int32_t>(u::kI915ParamHasPooledEu): v = f.has_pooled_eu; break;
    case static_cast<int32_t>(u::kI915ParamMinEuInPool): v = f.topology.min_eu_in_pool; break;
    case static_cast<int32_t>(u::kI915ParamHucStatus):
      if (f.huc_status < 0) [[unlikely]] return f.huc_status;
      v = f.huc_status;
      break;
    case static_cast<int32_t>(u::kI915ParamPxpStatus):
      if (f.pxp_status < 0) [[unlikely]] return f.pxp_status;
      v = f.pxp_status;
      break;
    case static_cast<int32_t>(u::kI915ParamMmapGttVersion): v = 5; break;   // 4: GEM_MMAP_OFFSET, 5: partial maps
    case static_cast<int32_t>(u::kI915ParamHasScheduler): v = static_cast<int32_t>(f.scheduler_caps); break;
    case static_cast<int32_t>(u::kI915ParamMmapVersion):
    case static_cast<int32_t>(u::kI915ParamHasGem):
    case static_cast<int32_t>(u::kI915ParamHasPageflipping):
    case static_cast<int32_t>(u::kI915ParamHasExecbuf2):
    case static_cast<int32_t>(u::kI915ParamHasRelaxedFencing):
    case static_cast<int32_t>(u::kI915ParamHasCoherentRings):
    case static_cast<int32_t>(u::kI915ParamHasRelaxedDelta):
    case static_cast<int32_t>(u::kI915ParamHasGen7SolReset):
    case static_cast<int32_t>(u::kI915ParamHasWaitTimeout):
    case static_cast<int32_t>(u::kI915ParamHasPrimeVmapFlush):
    case static_cast<int32_t>(u::kI915ParamHasPinnedBatches):
    case static_cast<int32_t>(u::kI915ParamHasExecNoReloc):
    case static_cast<int32_t>(u::kI915ParamHasExecHandleLut):
    case static_cast<int32_t>(u::kI915ParamHasCoherentPhysGtt):
    case static_cast<int32_t>(u::kI915ParamHasExecSoftpin):
    case static_cast<int32_t>(u::kI915ParamHasExecAsync):
    case static_cast<int32_t>(u::kI915ParamHasExecFence):
    case static_cast<int32_t>(u::kI915ParamHasExecCapture):
    case static_cast<int32_t>(u::kI915ParamHasExecBatchFirst):
    case static_cast<int32_t>(u::kI915ParamHasExecFenceArray):
    case static_cast<int32_t>(u::kI915ParamHasExecSubmitFence):
    case static_cast<int32_t>(u::kI915ParamHasExecTimelineFences):
    case static_cast<int32_t>(u::kI915ParamHasUserptrProbe):
      v = 1;
      break;
    case static_cast<int32_t>(u::kI915ParamHasContextFreqHint): v = f.guc_submission ? 1 : -err::kInval; break;
    case static_cast<int32_t>(u::kI915ParamHasContextIsolation): {
      uint32_t classes = 0;
      for (uint32_t i = 0; i < f.engine_count; ++i) {
        if (f.engines[i].has_context_image) classes |= 1u << static_cast<uint32_t>(f.engines[i].engine_class);
      }
      v = static_cast<int32_t>(classes);
      break;
    }
    case static_cast<int32_t>(u::kI915ParamSliceMask):
      if (d.graphics_version >= 1255) [[unlikely]] return -err::kInval;   // the topology query replaces it
      v = f.topology.slice_mask;
      if (v == 0) [[unlikely]] return -err::kNoDev;
      break;
    case static_cast<int32_t>(u::kI915ParamSubsliceMask):
      if (d.graphics_version >= 1255) [[unlikely]] return -err::kInval;
      v = static_cast<int32_t>(f.topology.subslice_mask[0] & 0xffu);   // the first slice's subslices only
      if (v == 0) [[unlikely]] return -err::kNoDev;
      break;
    case static_cast<int32_t>(u::kI915ParamCsTimestampFrequency): v = static_cast<int32_t>(f.cs_timestamp_hz); break;
    case static_cast<int32_t>(u::kI915ParamMmapGttCoherent): v = f.has_coherent_ggtt; break;
    case static_cast<int32_t>(u::kI915ParamPerfRevision): v = f.media_c6_before_c0 ? 6 : 7; break;
    case static_cast<int32_t>(u::kI915ParamOaTimestampFrequency): v = static_cast<int32_t>(f.oa_timestamp_hz); break;
    default:
      return -err::kInval;
  }
  *value = v;
  return 0;
}

int32_t i915_getparam(const I915DeviceFacts& facts, const IntelMemCaller& caller, const u::I915Getparam& arg, IIntelMemUserMemory& user) {
  int32_t value = 0;
  const int32_t result = i915_getparam_value(facts, caller, arg.param, &value);
  if (result != 0) [[unlikely]] return result;
  if (!user_write(user, arg.value, value)) [[unlikely]] return -err::kFault;
  return 0;
}

// ---------------------------------------------------------------- QUERY

namespace {

constexpr uint32_t stride_of(uint32_t entries) { return (entries + 7u) / 8u; }

// The common opening of a query item: length 0 asks for the size; a shorter length than needed is EINVAL; otherwise the input header
// (`header`, the first bytes of the item's data) is read from user memory for the caller's checks. 0 to go on, else the item's result.
template <class Header>
int32_t open_item(const u::I915QueryItem& item, uint32_t total, IIntelMemUserMemory& user, Header* header, bool* done) {
  *done = true;
  if (item.length == 0) return static_cast<int32_t>(total);
  // The reference compares the signed length with the unsigned size: a negative length counts as a very large buffer.
  if (static_cast<uint32_t>(item.length) < total) [[unlikely]] return -err::kInval;
  if (!user_read(user, item.data_ptr, header)) [[unlikely]] return -err::kFault;
  *done = false;
  return 0;
}

int32_t fill_topology(const I915Topology& t, const uint64_t* subslices, const u::I915QueryItem& item, IIntelMemUserMemory& user) {
  if (t.max_slices == 0) [[unlikely]] return -err::kNoDev;
  const uint32_t total = i915_topology_length(t);
  u::I915QueryTopologyInfo topo{};
  bool done = false;
  const int32_t opened = open_item(item, total, user, &topo, &done);
  if (done) return opened;

  const uint32_t slice_length = 1;   // one byte of slice mask
  const uint32_t ss_stride = stride_of(t.max_subslices);
  const uint32_t eu_stride = stride_of(t.max_eus_per_subslice);
  const uint32_t subslice_length = t.max_slices * ss_stride;
  topo = {};
  topo.max_slices = t.max_slices;
  topo.max_subslices = t.max_subslices;
  topo.max_eus_per_subslice = t.max_eus_per_subslice;
  topo.subslice_offset = static_cast<uint16_t>(slice_length);
  topo.subslice_stride = static_cast<uint16_t>(ss_stride);
  topo.eu_offset = static_cast<uint16_t>(slice_length + subslice_length);
  topo.eu_stride = static_cast<uint16_t>(eu_stride);

  // The masks after the header: slice byte, then max_slices x ss_stride subslice bytes (bit ss of slice s at bit s * ss_stride * 8 +
  // ss), then max_slices x max_subslices x eu_stride EU bytes (little-endian per subslice). At most 1 + 8 x 8 + 8 x 64 x 2 bytes.
  uint8_t data[1 + I915Topology::kMaxSlices * 8 + I915Topology::kMaxSlices * I915Topology::kMaxSubslices * 2] = {};
  const ByteView out(data, sizeof(data));
  out[0] = t.slice_mask;
  for (uint32_t s = 0; s < t.max_slices; ++s) {
    for (uint32_t ss = 0; ss < t.max_subslices; ++ss) {
      if (!((subslices[s] >> ss) & 1u)) continue;
      const uint32_t bit = s * ss_stride * 8 + ss;
      out[slice_length + bit / 8] = static_cast<uint8_t>(out[slice_length + bit / 8] | (1u << (bit % 8)));
    }
  }
  const uint32_t eu_base = slice_length + subslice_length;
  for (uint32_t s = 0; s < t.max_slices; ++s) {
    for (uint32_t ss = 0; ss < t.max_subslices; ++ss) {
      const uint16_t mask = t.eu_mask[s * I915Topology::kMaxSubslices + ss];
      const uint32_t at = eu_base + (s * t.max_subslices + ss) * eu_stride;
      for (uint32_t i = 0; i < eu_stride; ++i) out[at + i] = static_cast<uint8_t>(mask >> (8 * i));
    }
  }
  if (!user_write(user, item.data_ptr, topo)) [[unlikely]] return -err::kFault;
  if (!user.write(item.data_ptr + sizeof(topo), ConstByteView(out.first(total - sizeof(topo))))) [[unlikely]] return -err::kFault;
  return static_cast<int32_t>(total);
}

int32_t query_topology(const I915DeviceFacts& f, const u::I915QueryItem& item, IIntelMemUserMemory& user) {
  if (item.flags != 0) [[unlikely]] return -err::kInval;
  return fill_topology(f.topology, f.topology.subslice_mask, item, user);
}

int32_t query_geometry_subslices(const I915DeviceFacts& f, const u::I915QueryItem& item, IIntelMemUserMemory& user) {
  if (f.device.graphics_version < 1255) [[unlikely]] return -err::kNoDev;
  // The item's flags hold an i915_engine_class_instance; the lookup takes the low byte of each half, as the reference does.
  const uint16_t engine_class = static_cast<uint8_t>(item.flags & 0xffffu);
  const uint16_t instance = static_cast<uint8_t>(item.flags >> 16);
  const I915EngineFacts* engine = f.find_engine(engine_class, instance);
  if (engine == nullptr || engine->engine_class != I915EngineClass::Render) [[unlikely]] return -err::kInval;
  return fill_topology(f.topology, f.topology.geometry_subslice_mask, item, user);
}

int32_t query_engine_info(const I915DeviceFacts& f, const u::I915QueryItem& item, IIntelMemUserMemory& user) {
  if (item.flags != 0) [[unlikely]] return -err::kInval;
  const uint32_t total = static_cast<uint32_t>(sizeof(u::I915QueryEngineInfo) + f.engine_count * sizeof(u::I915EngineInfo));
  u::I915QueryEngineInfo header{};
  bool done = false;
  const int32_t opened = open_item(item, total, user, &header, &done);
  if (done) return opened;
  if ((header.num_engines | header.rsvd[0] | header.rsvd[1] | header.rsvd[2]) != 0) [[unlikely]] return -err::kInval;
  uint64_t at = item.data_ptr + u::kI915QueryEngineInfoEnginesOffset;
  for (uint32_t i = 0; i < f.engine_count; ++i) {
    const I915EngineFacts& e = f.engines[i];
    u::I915EngineInfo info{};
    info.engine.engine_class = static_cast<uint16_t>(e.engine_class);
    info.engine.engine_instance = e.instance;
    info.flags = u::kI915EngineInfoHasLogicalInstance;
    info.capabilities = e.capabilities;
    info.logical_instance = e.logical_instance;
    if (!user_write(user, at, info)) [[unlikely]] return -err::kFault;
    ++header.num_engines;
    at += sizeof(info);
  }
  if (!user_write(user, item.data_ptr, header)) [[unlikely]] return -err::kFault;
  return static_cast<int32_t>(total);
}

int32_t query_memory_regions(const I915DeviceFacts& f, const IntelMemCaller& caller, const u::I915QueryItem& item,
                             IIntelMemUserMemory& user) {
  if (item.flags != 0) [[unlikely]] return -err::kInval;
  uint32_t total = sizeof(u::I915QueryMemoryRegions);
  for (uint32_t i = 0; i < f.region_count; ++i) total += f.regions[i].kernel_private ? 0u : uint32_t{sizeof(u::I915MemoryRegionInfo)};
  u::I915QueryMemoryRegions header{};
  bool done = false;
  const int32_t opened = open_item(item, total, user, &header, &done);
  if (done) return opened;
  if ((header.num_regions | header.rsvd[0] | header.rsvd[1] | header.rsvd[2]) != 0) [[unlikely]] return -err::kInval;
  uint64_t at = item.data_ptr + u::kI915QueryMemoryRegionsRegionsOffset;
  for (uint32_t i = 0; i < f.region_count; ++i) {
    const I915RegionFacts& r = f.regions[i];
    if (r.kernel_private) continue;
    u::I915MemoryRegionInfo info{};
    info.region.memory_class = r.memory_class;
    info.region.memory_instance = r.memory_instance;
    info.probed_size = r.probed_size;
    info.probed_cpu_visible_size = r.memory_class == 1 ? r.probed_cpu_visible_size : r.probed_size;
    // Free space is told only to callers allowed to watch performance; others see the probed sizes.
    info.unallocated_size = caller.perfmon ? r.unallocated_size : info.probed_size;
    info.unallocated_cpu_visible_size = caller.perfmon ? r.unallocated_cpu_visible_size : info.probed_cpu_visible_size;
    if (!user_write(user, at, info)) [[unlikely]] return -err::kFault;
    ++header.num_regions;
    at += sizeof(info);
  }
  if (!user_write(user, item.data_ptr, header)) [[unlikely]] return -err::kFault;
  return static_cast<int32_t>(total);
}

int32_t query_hwconfig(const I915DeviceFacts& f, const u::I915QueryItem& item, IIntelMemUserMemory& user) {
  if (f.hwconfig.size() == 0) [[unlikely]] return -err::kNoDev;
  const uint32_t size = static_cast<uint32_t>(f.hwconfig.size());
  if (item.length == 0) return static_cast<int32_t>(size);
  if (static_cast<uint32_t>(item.length) < size) [[unlikely]] return -err::kInval;   // (unsigned, as in open_item)
  if (!user.write(item.data_ptr, f.hwconfig)) [[unlikely]] return -err::kFault;
  return static_cast<int32_t>(size);
}

int32_t query_guc_version(const I915DeviceFacts& f, const u::I915QueryItem& item, IIntelMemUserMemory& user) {
  if (!f.guc_submission || !f.has_guc_version) [[unlikely]] return -err::kNoDev;
  u::I915QueryGucSubmissionVersion version{};
  bool done = false;
  const int32_t opened = open_item(item, sizeof(version), user, &version, &done);
  if (done) return opened;
  if ((version.branch | version.major | version.minor | version.patch) != 0) [[unlikely]] return -err::kInval;
  version.branch = 0;
  version.major = f.guc_major;
  version.minor = f.guc_minor;
  version.patch = f.guc_patch;
  if (!user_write(user, item.data_ptr, version)) [[unlikely]] return -err::kFault;
  return 0;   // the reference answers 0 here, not the size: the item's length is set to 0
}

int32_t query_perf_config(const u::I915QueryItem& item) {
  switch (item.flags) {
    case u::kDrmI915QueryPerfConfigList:
    case u::kDrmI915QueryPerfConfigDataForUuid:
    case u::kDrmI915QueryPerfConfigDataForId:
      // The observation architecture is not part of the document (17.1: "not covered here"): there are no metric sets, which the
      // reference reports as ENODEV.
      return -err::kNoDev;
    default:
      return -err::kInval;
  }
}

}  // namespace

uint32_t i915_topology_length(const I915Topology& t) {
  if (t.max_slices == 0) return 0;
  return static_cast<uint32_t>(sizeof(u::I915QueryTopologyInfo)) + 1u + t.max_slices * stride_of(t.max_subslices) +
         t.max_slices * t.max_subslices * stride_of(t.max_eus_per_subslice);
}

int32_t i915_query_item(const I915DeviceFacts& f, const IntelMemCaller& caller, const u::I915QueryItem& item, IIntelMemUserMemory& user) {
  if (f.topology.max_slices > I915Topology::kMaxSlices || f.topology.max_subslices > I915Topology::kMaxSubslices ||
      f.topology.max_eus_per_subslice > I915Topology::kMaxEus) [[unlikely]] {
    return -err::kNoDev;   // facts the masks cannot hold: never filled that way by make_i915_facts or set_subslice
  }
  switch (item.query_id) {
    case u::kDrmI915QueryTopologyInfo: return query_topology(f, item, user);
    case u::kDrmI915QueryEngineInfo: return query_engine_info(f, item, user);
    case u::kDrmI915QueryPerfConfig: return query_perf_config(item);
    case u::kDrmI915QueryMemoryRegions: return query_memory_regions(f, caller, item, user);
    case u::kDrmI915QueryHwconfigBlob: return query_hwconfig(f, item, user);
    case u::kDrmI915QueryGeometrySubslices: return query_geometry_subslices(f, item, user);
    case u::kDrmI915QueryGucSubmissionVersion: return query_guc_version(f, item, user);
    default: return -err::kInval;
  }
}

int32_t i915_query(const I915DeviceFacts& f, const IntelMemCaller& caller, const u::I915Query& arg, IIntelMemUserMemory& user) {
  if (arg.flags != 0) [[unlikely]] return -err::kInval;
  for (uint32_t i = 0; i < arg.num_items; ++i) {
    // The item array is walked in user memory; an address that wraps cannot be read.
    if (arg.items_ptr > ~uint64_t{0} - uint64_t{i + 1u} * sizeof(u::I915QueryItem)) [[unlikely]] return -err::kFault;
    const uint64_t at = arg.items_ptr + uint64_t{i} * sizeof(u::I915QueryItem);
    u::I915QueryItem item{};
    if (!user_read(user, at, &item)) [[unlikely]] return -err::kFault;
    if (item.query_id == 0) [[unlikely]] return -err::kInval;
    const int32_t result = i915_query_item(f, caller, item, user);
    // Only a length that changed is written back (the reference's rule: an unwritable item array is noticed only then).
    if (result != item.length) {
      if (!user_write(user, at + offsetof(u::I915QueryItem, length), result)) [[unlikely]] return -err::kFault;
    }
  }
  return 0;
}

// ---------------------------------------------------------------- REG_READ

int32_t i915_reg_read(const I915DeviceFacts& f, IntelMemUncore& uncore, u::I915RegRead* arg) {
  const uint32_t gen = f.device.gen();
  // The whitelist: one 8-byte register, gen 4 to 12. The offset's low three bits are flags; only bit 0 (I915_REG_READ_8B_WA) exists.
  const uint64_t base = arg->offset & ~uint64_t{7};
  const uint64_t flags = arg->offset & 7u;
  if (base != kI915RegReadTimestamp || gen < 4 || gen > 12 || (flags & ~u::kI915RegRead8bWa) != 0) [[unlikely]] return -err::kInval;
  uint64_t value = 0;
  if (flags & u::kI915RegRead8bWa) {
    if (!uncore.read64_2x32(kI915RegReadTimestamp, &value)) [[unlikely]] return -err::kIo;
  } else {
    // One 64-bit read with the register's wells held (and Ironlake's dummy write first, 6.3).
    const DomainMask domains = uncore.read_domains(kI915RegReadTimestamp) | uncore.read_domains(kI915RegReadTimestamp + 4);
    if (domains != 0 && uncore.forcewake().get(domains) != ForcewakeStatus::Ok) [[unlikely]] return -err::kIo;
    if (forcewake_scheme(f.device) == ForcewakeScheme::IronlakeDummy) uncore.bar0().write32(IntelMemUncore::kIronlakeWake, 0);
    value = uncore.bar0().read64(uncore.bar_offset(kI915RegReadTimestamp));
    if (domains != 0) uncore.forcewake().put(domains);
  }
  arg->val = value;
  return 0;
}

}  // namespace hardware::intel_mem
