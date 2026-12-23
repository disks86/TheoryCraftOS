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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXeQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRegisters.hpp"

namespace hardware::intel_mem {

namespace u = uapi_xe;

bool XeDeviceFacts::add_engine(const XeEngineFacts& engine) {
  if (engine_count >= kMaxEngines || static_cast<uint32_t>(engine.engine_class) >= kXeEngineClassCount) [[unlikely]] return false;
  engines[engine_count++] = engine;
  return true;
}

bool XeDeviceFacts::add_region(const XeRegionFacts& region) {
  if (region_count >= kMaxRegions || region.instance >= 32) [[unlikely]] return false;
  regions[region_count++] = region;
  return true;
}

bool XeDeviceFacts::add_gt(const XeGtFacts& gt) {
  if (gt_count >= kMaxGts || gt.mask_count > XeGtFacts::kMaxMasks) [[unlikely]] return false;
  gts[gt_count++] = gt;
  return true;
}

const XeEngineFacts* XeDeviceFacts::find_engine(uint16_t engine_class, uint16_t instance, uint16_t gt_id) const {
  for (uint32_t i = 0; i < engine_count; ++i) {
    const XeEngineFacts& e = engines[i];
    if (static_cast<uint16_t>(e.engine_class) == engine_class && e.instance == instance && e.gt_id == gt_id) return &e;
  }
  return nullptr;
}

const XeGtFacts* XeDeviceFacts::find_gt(uint16_t gt_id) const {
  for (uint32_t i = 0; i < gt_count; ++i) {
    if (gts[i].gt_id == gt_id) return &gts[i];
  }
  return nullptr;
}

uint64_t XeDeviceFacts::region_mask() const {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < region_count; ++i) mask |= uint64_t{1} << regions[i].instance;
  return mask;
}

uint64_t XeDeviceFacts::near_regions(const XeGtFacts& gt) const {
  // IoctlSemantics 2.3: 0x1 on integrated parts, 1 << (VRAM id + 1) on discrete ones (VRAM of tile t is region instance t + 1).
  return discrete ? uint64_t{1} << ((gt.tile_id + 1u) & 63u) : uint64_t{1};
}

uint32_t XeDeviceFacts::class_instances(uint16_t engine_class, uint16_t gt_id) const {
  uint32_t n = 0;
  for (uint32_t i = 0; i < engine_count; ++i) {
    n += static_cast<uint16_t>(engines[i].engine_class) == engine_class && engines[i].gt_id == gt_id;
  }
  return n;
}

namespace {

constexpr uint32_t kConfigParams = u::kDrmXeQueryConfigMaxExecQueuePriority + 1;
constexpr uint64_t kPriorityNormal = 1, kPriorityHigh = 2;

uint64_t topology_bytes(const XeDeviceFacts& f) {
  uint64_t n = 0;
  for (uint32_t g = 0; g < f.gt_count; ++g) {
    for (uint32_t m = 0; m < f.gts[g].mask_count; ++m) {
      const XeTopologyMask& mask = f.gts[g].masks[m];
      if (mask.num_bytes == 0) continue;
      n += sizeof(u::XeQueryTopologyMask) + mask.num_bytes;
    }
  }
  return n;
}

uint64_t oa_bytes(const XeDeviceFacts& f) {
  uint64_t n = sizeof(u::XeQueryOaUnits);
  for (uint32_t i = 0; i < f.oa_unit_count; ++i) n += sizeof(u::XeOaUnit) + uint64_t{f.oa_units[i].engine_count} * sizeof(u::XeEngineClassInstance);
  return n;
}

uint64_t query_size64(const XeDeviceFacts& f, uint32_t query) {
  switch (query) {
    case u::kDrmXeDeviceQueryEngines: return sizeof(u::XeQueryEngines) + uint64_t{f.engine_count} * sizeof(u::XeEngine);
    case u::kDrmXeDeviceQueryMemRegions: return sizeof(u::XeQueryMemRegions) + uint64_t{f.region_count} * sizeof(u::XeMemRegion);
    case u::kDrmXeDeviceQueryConfig: return sizeof(u::XeQueryConfig) + uint64_t{kConfigParams} * sizeof(uint64_t);
    case u::kDrmXeDeviceQueryGtList: return sizeof(u::XeQueryGtList) + uint64_t{f.gt_count} * sizeof(u::XeGt);
    case u::kDrmXeDeviceQueryHwconfig: return f.hwconfig.size();
    case u::kDrmXeDeviceQueryGtTopology: return topology_bytes(f);
    case u::kDrmXeDeviceQueryEngineCycles: return sizeof(u::XeQueryEngineCycles);
    case u::kDrmXeDeviceQueryUcFwVersion: return sizeof(u::XeQueryUcFwVersion);
    case u::kDrmXeDeviceQueryOaUnits: return oa_bytes(f);
    case u::kDrmXeDeviceQueryPxpStatus: return sizeof(u::XeQueryPxpStatus);
    case u::kDrmXeDeviceQueryEuStall: return sizeof(u::XeQueryEuStall) + uint64_t{f.eu_stall.rate_count} * sizeof(uint64_t);
    default: return 0;
  }
}

// Writes `value` at `*at` and moves past it; false when the copy fails.
template <class T>
bool put(IIntelMemUserMemory& user, uint64_t* at, const T& value) {
  if (!user_write(user, *at, value)) [[unlikely]] return false;
  *at += sizeof(T);
  return true;
}

int32_t query_engines(const XeDeviceFacts& f, uint64_t at, IIntelMemUserMemory& user) {
  u::XeQueryEngines head{};
  head.num_engines = f.engine_count;
  if (!put(user, &at, head)) [[unlikely]] return -err::kFault;
  for (uint32_t i = 0; i < f.engine_count; ++i) {
    u::XeEngine e{};
    e.instance.engine_class = static_cast<uint16_t>(f.engines[i].engine_class);
    e.instance.engine_instance = f.engines[i].instance;
    e.instance.gt_id = f.engines[i].gt_id;
    if (!put(user, &at, e)) [[unlikely]] return -err::kFault;
  }
  return 0;
}

int32_t query_regions(const XeDeviceFacts& f, const XeQueryRuntime& rt, const IntelMemCaller& caller, uint64_t at,
                      IIntelMemUserMemory& user) {
  u::XeQueryMemRegions head{};
  head.num_mem_regions = f.region_count;
  // The reference reports a failed copy of this query as ENOSPC (IoctlSemantics 2.3).
  if (!put(user, &at, head)) [[unlikely]] return -err::kNoSpc;
  for (uint32_t i = 0; i < f.region_count; ++i) {
    const XeRegionFacts& r = f.regions[i];
    u::XeMemRegion m{};
    m.mem_class = r.mem_class;
    m.instance = r.instance;
    m.min_page_size = r.min_page_size;
    m.total_size = r.total_size;
    m.cpu_visible_size = r.cpu_visible_size;
    // Usage is shown only to callers that may see performance data; the others read zeros.
    m.used = caller.perfmon ? rt.region_used[i] : 0;
    m.cpu_visible_used = caller.perfmon ? rt.region_cpu_visible_used[i] : 0;
    if (!put(user, &at, m)) [[unlikely]] return -err::kNoSpc;
  }
  return 0;
}

int32_t query_config(const XeDeviceFacts& f, const IntelMemCaller& caller, uint64_t at, IIntelMemUserMemory& user) {
  u::XeQueryConfig head{};
  head.num_params = kConfigParams;
  if (!put(user, &at, head)) [[unlikely]] return -err::kFault;
  uint64_t info[kConfigParams] = {};
  info[u::kDrmXeQueryConfigRevAndDeviceId] = f.pci_device_id | (uint64_t{f.pci_revision} << 16);
  info[u::kDrmXeQueryConfigFlags] = (f.discrete ? u::kDrmXeQueryConfigFlagHasVram : 0u) |
                                    (f.low_latency_hint ? u::kDrmXeQueryConfigFlagHasLowLatency : 0u) |
                                    (f.cpu_addr_mirror ? u::kDrmXeQueryConfigFlagHasCpuAddrMirror : 0u) |
                                    (f.no_compression_hint ? u::kDrmXeQueryConfigFlagHasNoCompressionHint : 0u) |
                                    (f.disable_state_cache_fix ? u::kDrmXeQueryConfigFlagHasDisableStateCachePerfFix : 0u) |
                                    (f.purging ? u::kDrmXeQueryConfigFlagHasPurgingSupport : 0u);
  info[u::kDrmXeQueryConfigMinAlignment] = f.min_alignment();
  info[u::kDrmXeQueryConfigVaBits] = f.va_bits;
  // The highest priority this caller may give a queue (2.4: above NORMAL needs CAP_SYS_NICE).
  info[u::kDrmXeQueryConfigMaxExecQueuePriority] = caller.sys_nice ? kPriorityHigh : kPriorityNormal;
  for (uint64_t v : info) {
    if (!put(user, &at, v)) [[unlikely]] return -err::kFault;
  }
  return 0;
}

int32_t query_gt_list(const XeDeviceFacts& f, uint64_t at, IIntelMemUserMemory& user) {
  u::XeQueryGtList head{};
  head.num_gt = f.gt_count;
  if (!put(user, &at, head)) [[unlikely]] return -err::kFault;
  const uint64_t all = f.region_mask();
  for (uint32_t i = 0; i < f.gt_count; ++i) {
    const XeGtFacts& g = f.gts[i];
    u::XeGt out{};
    out.type = g.type;
    out.tile_id = g.tile_id;
    out.gt_id = g.gt_id;
    out.reference_clock = g.reference_clock;
    out.near_mem_regions = f.near_regions(g);
    out.far_mem_regions = all & ~out.near_mem_regions;
    out.ip_ver_major = g.ip_ver_major;
    out.ip_ver_minor = g.ip_ver_minor;
    out.ip_ver_rev = g.ip_ver_rev;
    if (!put(user, &at, out)) [[unlikely]] return -err::kFault;
  }
  return 0;
}

int32_t query_topology(const XeDeviceFacts& f, uint64_t at, IIntelMemUserMemory& user) {
  for (uint32_t g = 0; g < f.gt_count; ++g) {
    for (uint32_t m = 0; m < f.gts[g].mask_count; ++m) {
      const XeTopologyMask& mask = f.gts[g].masks[m];
      if (mask.num_bytes == 0) continue;
      u::XeQueryTopologyMask head{};
      head.gt_id = f.gts[g].gt_id;
      head.type = mask.type;
      head.num_bytes = mask.num_bytes;
      if (!put(user, &at, head)) [[unlikely]] return -err::kFault;
      const uint32_t n = mask.num_bytes <= XeTopologyMask::kMaxBytes ? mask.num_bytes : XeTopologyMask::kMaxBytes;
      if (!user.write(at, ConstByteView(mask.bytes, n))) [[unlikely]] return -err::kFault;
      at += n;
    }
  }
  return 0;
}

bool clock_accepted(int32_t id) {
  return id == xe_clock::kMonotonic || id == xe_clock::kMonotonicRaw || id == xe_clock::kRealtime || id == xe_clock::kBoottime ||
         id == xe_clock::kTai;
}

int32_t query_engine_cycles(const XeDeviceFacts& f, XeQueryRuntime& rt, uint64_t at, IIntelMemUserMemory& user) {
  if (f.sriov_vf) [[unlikely]] return -err::kOpNotSupp;
  u::XeQueryEngineCycles q{};
  if (!user_read(user, at, &q)) [[unlikely]] return -err::kFault;
  if (!clock_accepted(q.clockid)) [[unlikely]] return -err::kInval;
  if (f.find_gt(q.eci.gt_id) == nullptr || q.eci.gt_id >= XeDeviceFacts::kMaxGts) [[unlikely]] return -err::kInval;
  const XeEngineFacts* engine = f.find_engine(q.eci.engine_class, q.eci.engine_instance, q.eci.gt_id);
  if (engine == nullptr) [[unlikely]] return -err::kInval;
  IntelMemUncore* uncore = rt.uncore[q.eci.gt_id];
  if (uncore == nullptr || rt.clock == nullptr) [[unlikely]] return -err::kIo;
  const int32_t r = xe_engine_cycles(f, *uncore, *rt.clock, *engine, q.clockid, &q);
  if (r != 0) [[unlikely]] return r;
  if (!user_write(user, at, q)) [[unlikely]] return -err::kFault;
  return 0;
}

int32_t query_uc(const XeDeviceFacts& f, uint64_t at, IIntelMemUserMemory& user) {
  u::XeQueryUcFwVersion q{};
  if (!user_read(user, at, &q)) [[unlikely]] return -err::kFault;
  if ((q.pad | q.pad2 | q.reserved) != 0) [[unlikely]] return -err::kInval;
  if (q.uc_type == u::kXeQueryUcTypeGucSubmission) {
    if (!f.guc_submission) [[unlikely]] return -err::kNoDev;
    q.branch_ver = f.guc_branch;
    q.major_ver = f.guc_major;
    q.minor_ver = f.guc_minor;
    q.patch_ver = f.guc_patch;
  } else if (q.uc_type == u::kXeQueryUcTypeHuc) {
    if (!f.huc_running) [[unlikely]] return -err::kNoDev;
    q.branch_ver = f.huc_branch;
    q.major_ver = f.huc_major;
    q.minor_ver = f.huc_minor;
    q.patch_ver = f.huc_patch;
  } else [[unlikely]] {
    return -err::kInval;
  }
  if (!user_write(user, at, q)) [[unlikely]] return -err::kFault;
  return 0;
}

int32_t query_oa_units(const XeDeviceFacts& f, uint64_t at, IIntelMemUserMemory& user) {
  u::XeQueryOaUnits head{};
  head.num_oa_units = f.oa_unit_count;
  if (!put(user, &at, head)) [[unlikely]] return -err::kFault;
  for (uint32_t i = 0; i < f.oa_unit_count; ++i) {
    const XeOaUnitFacts& o = f.oa_units[i];
    u::XeOaUnit unit{};
    unit.oa_unit_id = o.oa_unit_id;
    unit.oa_unit_type = o.oa_unit_type;
    unit.capabilities = o.capabilities;
    unit.oa_timestamp_freq = o.oa_timestamp_freq;
    unit.gt_id = o.gt_id;
    const uint32_t n = o.engine_count <= XeOaUnitFacts::kMaxEngines ? o.engine_count : XeOaUnitFacts::kMaxEngines;
    unit.num_engines = n;
    if (!put(user, &at, unit)) [[unlikely]] return -err::kFault;
    for (uint32_t e = 0; e < n; ++e) {
      if (!put(user, &at, o.engines[e])) [[unlikely]] return -err::kFault;
    }
  }
  return 0;
}

int32_t query_pxp(const XeDeviceFacts& f, uint64_t at, IIntelMemUserMemory& user) {
  if (f.pxp_status < 0) [[unlikely]] return f.pxp_status;
  u::XeQueryPxpStatus q{};
  q.status = static_cast<uint32_t>(f.pxp_status);
  q.supported_session_types = 1u << u::kDrmXePxpTypeHwdrm;
  if (!user_write(user, at, q)) [[unlikely]] return -err::kFault;
  return 0;
}

int32_t query_eu_stall(const XeDeviceFacts& f, uint64_t at, IIntelMemUserMemory& user) {
  u::XeQueryEuStall q{};
  q.capabilities = u::kDrmXeEuStallCapsBase;
  q.record_size = f.eu_stall.record_size;
  q.per_xecore_buf_size = f.eu_stall.per_xecore_buf_size;
  const uint32_t n = f.eu_stall.rate_count <= XeEuStallFacts::kMaxRates ? f.eu_stall.rate_count : XeEuStallFacts::kMaxRates;
  q.num_sampling_rates = n;
  if (!put(user, &at, q)) [[unlikely]] return -err::kFault;
  for (uint32_t i = 0; i < n; ++i) {
    if (!put(user, &at, f.eu_stall.sampling_rates[i])) [[unlikely]] return -err::kFault;
  }
  return 0;
}

}  // namespace

uint32_t xe_query_size(const XeDeviceFacts& facts, uint32_t query) {
  const uint64_t n = query_size64(facts, query);
  return n <= 0xffffffffu ? static_cast<uint32_t>(n) : 0xffffffffu;
}

int32_t xe_engine_cycles(const XeDeviceFacts& facts, IntelMemUncore& uncore, IIntelMemXeClock& clock, const XeEngineFacts& engine,
                         int32_t clockid, uapi_xe::XeQueryEngineCycles* out) {
  const uint32_t low = engine.mmio_base + reg::kRingTimestampEngine;
  const uint32_t high = low + 4;
  const DomainMask domains = uncore.read_domains(low) | uncore.read_domains(high);
  if (domains != 0 && uncore.forcewake().get(domains) != ForcewakeStatus::Ok) [[unlikely]] return -err::kIo;
  // The high half, then (at most three passes, while the high half moved): the CPU clock, the low half timed on the local clock, the
  // high half again. The CPU sample and the delta are those of the last pass.
  uint32_t upper = uncore.raw_read32(high);
  uint32_t lower = 0;
  uint64_t cpu = 0, delta = 0;
  for (uint32_t pass = 0; pass < 3; ++pass) {
    cpu = clock.clock_ns(clockid);
    const uint64_t t0 = clock.local_ns();
    lower = uncore.raw_read32(low);
    delta = clock.local_ns() - t0;
    const uint32_t previous = upper;
    upper = uncore.raw_read32(high);
    if (upper == previous) break;
  }
  if (domains != 0) uncore.forcewake().put(domains);
  out->engine_cycles = (uint64_t{upper} << 32) | lower;
  out->cpu_timestamp = cpu;
  out->cpu_delta = delta;
  // The engine timestamp is 64 bits wide from graphics 20, 36 before.
  out->width = facts.device.graphics_version >= 2000 ? 64u : 36u;
  return 0;
}

int32_t xe_device_query(const XeDeviceFacts& facts, XeQueryRuntime& runtime, const IntelMemCaller& caller, uapi_xe::XeDeviceQuery* arg,
                        IIntelMemUserMemory& user) {
  if ((arg->extensions | arg->reserved[0] | arg->reserved[1]) != 0) [[unlikely]] return -err::kInval;
  if (arg->query > u::kDrmXeDeviceQueryEuStall) [[unlikely]] return -err::kInval;
  // EU stall on a part without it, and PXP without PXP, fail before the size is looked at.
  if (arg->query == u::kDrmXeDeviceQueryEuStall && !facts.eu_stall.supported) [[unlikely]] return -err::kNoDev;
  const uint64_t size = query_size64(facts, arg->query);
  if (size > 0xffffffffu) [[unlikely]] return -err::kInval;
  if (arg->size == 0) {
    arg->size = static_cast<uint32_t>(size);
    return 0;
  }
  if (arg->size != size) [[unlikely]] return -err::kInval;
  const uint64_t at = arg->data;
  switch (arg->query) {
    case u::kDrmXeDeviceQueryEngines: return query_engines(facts, at, user);
    case u::kDrmXeDeviceQueryMemRegions: return query_regions(facts, runtime, caller, at, user);
    case u::kDrmXeDeviceQueryConfig: return query_config(facts, caller, at, user);
    case u::kDrmXeDeviceQueryGtList: return query_gt_list(facts, at, user);
    case u::kDrmXeDeviceQueryHwconfig:
      if (!user.write(at, facts.hwconfig)) [[unlikely]] return -err::kFault;
      return 0;
    case u::kDrmXeDeviceQueryGtTopology: return query_topology(facts, at, user);
    case u::kDrmXeDeviceQueryEngineCycles: return query_engine_cycles(facts, runtime, at, user);
    case u::kDrmXeDeviceQueryUcFwVersion: return query_uc(facts, at, user);
    case u::kDrmXeDeviceQueryOaUnits: return query_oa_units(facts, at, user);
    case u::kDrmXeDeviceQueryPxpStatus: return query_pxp(facts, at, user);
    default: return query_eu_stall(facts, at, user);
  }
}

}  // namespace hardware::intel_mem
