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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

using namespace reg;

// A profile selector of one domain field.
constexpr PerfSignal profile(const char* name, uint32_t config, driver::RegisterField field, uint32_t selector, uint32_t read, bool per_pipe = false) {
  return PerfSignal{name, PerfRead::Profile, per_pipe, config, field, selector, read};
}
constexpr PerfSignal direct(const char* name, uint32_t read, bool per_pipe) {
  return PerfSignal{name, PerfRead::Direct, per_pipe, 0, {}, 0, read};
}
constexpr PerfSignal cycles(const char* name, PerfRead read) { return PerfSignal{name, read, false, 0, {}, 0, 0}; }

// The selector values come from the generated register header (GCSeries.Registers.md); the lists, their order and which signals are per
// pipe from the table of section 15.
constexpr PerfSignal kHi[] = {
    direct("TOTAL_READ_BYTES8", kHiProfileReadBytes8, true),
    direct("TOTAL_WRITE_BYTES8", kHiProfileWriteBytes8, true),
    cycles("TOTAL_CYCLES", PerfRead::TotalCycles),
    cycles("IDLE_CYCLES", PerfRead::IdleCycles),
    profile("AXI_CYCLES_READ_REQUEST_STALLED", kMcProfileConfig2, kMcProfileConfig2_Hi, kMcProfileConfig2_Hi_AxiCyclesReadRequestStalled, kMcProfileHiRead),
    profile("AXI_CYCLES_WRITE_REQUEST_STALLED", kMcProfileConfig2, kMcProfileConfig2_Hi, kMcProfileConfig2_Hi_AxiCyclesWriteRequestStalled, kMcProfileHiRead),
    profile("AXI_CYCLES_WRITE_DATA_STALLED", kMcProfileConfig2, kMcProfileConfig2_Hi, kMcProfileConfig2_Hi_AxiCyclesWriteDataStalled, kMcProfileHiRead),
};
constexpr PerfSignal kPe[] = {
    profile("PIXEL_COUNT_KILLED_BY_COLOR_PIPE", kMcProfileConfig0, kMcProfileConfig0_Pe, kMcProfileConfig0_Pe_PixelCountKilledByColorPipe, kMcProfilePeRead, true),
    profile("PIXEL_COUNT_KILLED_BY_DEPTH_PIPE", kMcProfileConfig0, kMcProfileConfig0_Pe, kMcProfileConfig0_Pe_PixelCountKilledByDepthPipe, kMcProfilePeRead, true),
    profile("PIXEL_COUNT_DRAWN_BY_COLOR_PIPE", kMcProfileConfig0, kMcProfileConfig0_Pe, kMcProfileConfig0_Pe_PixelCountDrawnByColorPipe, kMcProfilePeRead, true),
    profile("PIXEL_COUNT_DRAWN_BY_DEPTH_PIPE", kMcProfileConfig0, kMcProfileConfig0_Pe, kMcProfileConfig0_Pe_PixelCountDrawnByDepthPipe, kMcProfilePeRead, true),
};
// "VTX/PXL_BRANCH_INST_COUNTER, VTX/PXL_TEXLD_INST_COUNTER (the last six per pipe)": expanded in selector order (status file, Open gaps).
constexpr PerfSignal kSh[] = {
    profile("SHADER_CYCLES", kMcProfileConfig0, kMcProfileConfig0_Sh, kMcProfileConfig0_Sh_ShaderCycles, kMcProfileShRead),
    profile("PS_INST_COUNTER", kMcProfileConfig0, kMcProfileConfig0_Sh, kMcProfileConfig0_Sh_PsInstCounter, kMcProfileShRead),
    profile("RENDERED_PIXEL_COUNTER", kMcProfileConfig0, kMcProfileConfig0_Sh, kMcProfileConfig0_Sh_RenderedPixelCounter, kMcProfileShRead),
    profile("VS_INST_COUNTER", kMcProfileConfig0, kMcProfileConfig0_Sh, kMcProfileConfig0_Sh_VsInstCounter, kMcProfileShRead, true),
    profile("RENDERED_VERTICE_COUNTER", kMcProfileConfig0, kMcProfileConfig0_Sh, kMcProfileConfig0_Sh_RenderedVerticeCounter, kMcProfileShRead, true),
    profile("VTX_BRANCH_INST_COUNTER", kMcProfileConfig0, kMcProfileConfig0_Sh, kMcProfileConfig0_Sh_VtxBranchInstCounter, kMcProfileShRead, true),
    profile("VTX_TEXLD_INST_COUNTER", kMcProfileConfig0, kMcProfileConfig0_Sh, kMcProfileConfig0_Sh_VtxTexldInstCounter, kMcProfileShRead, true),
    profile("PXL_BRANCH_INST_COUNTER", kMcProfileConfig0, kMcProfileConfig0_Sh, kMcProfileConfig0_Sh_PxlBranchInstCounter, kMcProfileShRead, true),
    profile("PXL_TEXLD_INST_COUNTER", kMcProfileConfig0, kMcProfileConfig0_Sh, kMcProfileConfig0_Sh_PxlTexldInstCounter, kMcProfileShRead, true),
};
constexpr PerfSignal kPa[] = {
    profile("INPUT_VTX_COUNTER", kMcProfileConfig1, kMcProfileConfig1_Pa, kMcProfileConfig1_Pa_InputVtxCounter, kMcProfilePaRead),
    profile("INPUT_PRIM_COUNTER", kMcProfileConfig1, kMcProfileConfig1_Pa, kMcProfileConfig1_Pa_InputPrimCounter, kMcProfilePaRead),
    profile("OUTPUT_PRIM_COUNTER", kMcProfileConfig1, kMcProfileConfig1_Pa, kMcProfileConfig1_Pa_OutputPrimCounter, kMcProfilePaRead),
    profile("DEPTH_CLIPPED_COUNTER", kMcProfileConfig1, kMcProfileConfig1_Pa, kMcProfileConfig1_Pa_DepthClippedCounter, kMcProfilePaRead, true),
    profile("TRIVIAL_REJECTED_COUNTER", kMcProfileConfig1, kMcProfileConfig1_Pa, kMcProfileConfig1_Pa_TrivialRejectedCounter, kMcProfilePaRead, true),
    profile("CULLED_COUNTER", kMcProfileConfig1, kMcProfileConfig1_Pa, kMcProfileConfig1_Pa_CulledCounter, kMcProfilePaRead, true),
};
constexpr PerfSignal kSe[] = {
    profile("CULLED_TRIANGLE_COUNT", kMcProfileConfig1, kMcProfileConfig1_Se, kMcProfileConfig1_Se_CulledTriangleCount, kMcProfileSeRead),
    profile("CULLED_LINES_COUNT", kMcProfileConfig1, kMcProfileConfig1_Se, kMcProfileConfig1_Se_CulledLinesCount, kMcProfileSeRead),
};
constexpr PerfSignal kRa[] = {
    profile("VALID_PIXEL_COUNT", kMcProfileConfig1, kMcProfileConfig1_Ra, kMcProfileConfig1_Ra_ValidPixelCount, kMcProfileRaRead),
    profile("TOTAL_QUAD_COUNT", kMcProfileConfig1, kMcProfileConfig1_Ra, kMcProfileConfig1_Ra_TotalQuadCount, kMcProfileRaRead),
    profile("VALID_QUAD_COUNT_AFTER_EARLY_Z", kMcProfileConfig1, kMcProfileConfig1_Ra, kMcProfileConfig1_Ra_ValidQuadCountAfterEarlyZ, kMcProfileRaRead),
    profile("TOTAL_PRIMITIVE_COUNT", kMcProfileConfig1, kMcProfileConfig1_Ra, kMcProfileConfig1_Ra_TotalPrimitiveCount, kMcProfileRaRead),
    profile("PIPE_CACHE_MISS_COUNTER", kMcProfileConfig1, kMcProfileConfig1_Ra, kMcProfileConfig1_Ra_PipeCacheMissCounter, kMcProfileRaRead),
    profile("PREFETCH_CACHE_MISS_COUNTER", kMcProfileConfig1, kMcProfileConfig1_Ra, kMcProfileConfig1_Ra_PrefetchCacheMissCounter, kMcProfileRaRead),
    profile("CULLED_QUAD_COUNT", kMcProfileConfig1, kMcProfileConfig1_Ra, kMcProfileConfig1_Ra_CulledQuadCount, kMcProfileRaRead),
};
constexpr PerfSignal kTx[] = {
    profile("TOTAL_BILINEAR_REQUESTS", kMcProfileConfig1, kMcProfileConfig1_Tx, kMcProfileConfig1_Tx_TotalBilinearRequests, kMcProfileTxRead),
    profile("TOTAL_TRILINEAR_REQUESTS", kMcProfileConfig1, kMcProfileConfig1_Tx, kMcProfileConfig1_Tx_TotalTrilinearRequests, kMcProfileTxRead),
    profile("TOTAL_DISCARDED_TEXTURE_REQUESTS", kMcProfileConfig1, kMcProfileConfig1_Tx, kMcProfileConfig1_Tx_TotalDiscardedTextureRequests, kMcProfileTxRead),
    profile("TOTAL_TEXTURE_REQUESTS", kMcProfileConfig1, kMcProfileConfig1_Tx, kMcProfileConfig1_Tx_TotalTextureRequests, kMcProfileTxRead),
    profile("MEM_READ_COUNT", kMcProfileConfig1, kMcProfileConfig1_Tx, kMcProfileConfig1_Tx_MemReadCount, kMcProfileTxRead),
    profile("MEM_READ_IN_8B_COUNT", kMcProfileConfig1, kMcProfileConfig1_Tx, kMcProfileConfig1_Tx_MemReadIn8bCount, kMcProfileTxRead),
    profile("CACHE_MISS_COUNT", kMcProfileConfig1, kMcProfileConfig1_Tx, kMcProfileConfig1_Tx_CacheMissCount, kMcProfileTxRead),
    profile("CACHE_HIT_TEXEL_COUNT", kMcProfileConfig1, kMcProfileConfig1_Tx, kMcProfileConfig1_Tx_CacheHitTexelCount, kMcProfileTxRead),
    profile("CACHE_MISS_TEXEL_COUNT", kMcProfileConfig1, kMcProfileConfig1_Tx, kMcProfileConfig1_Tx_CacheMissTexelCount, kMcProfileTxRead),
};
constexpr PerfSignal kMc[] = {
    profile("TOTAL_READ_REQ_8B_FROM_PIPELINE", kMcProfileConfig2, kMcProfileConfig2_Mc, kMcProfileConfig2_Mc_TotalReadReq8bFromPipeline, kMcProfileMcRead),
    profile("TOTAL_READ_REQ_8B_FROM_IP", kMcProfileConfig2, kMcProfileConfig2_Mc, kMcProfileConfig2_Mc_TotalReadReq8bFromIp, kMcProfileMcRead),
    profile("TOTAL_WRITE_REQ_8B_FROM_PIPELINE", kMcProfileConfig2, kMcProfileConfig2_Mc, kMcProfileConfig2_Mc_TotalWriteReq8bFromPipeline, kMcProfileMcRead),
};
constexpr PerfSignal kPe2d[] = {
    profile("PIXELS_RENDERED_2D", kMcProfileConfig0, kMcProfileConfig0_Pe, kMcProfileConfig0_Pe_PixelsRendered2d, kMcProfilePeRead, true),
};

constexpr PerfDomain k3dDomains[] = {
    {"HI", ArrayView<const PerfSignal>(kHi)}, {"PE", ArrayView<const PerfSignal>(kPe)}, {"SH", ArrayView<const PerfSignal>(kSh)},
    {"PA", ArrayView<const PerfSignal>(kPa)}, {"SE", ArrayView<const PerfSignal>(kSe)}, {"RA", ArrayView<const PerfSignal>(kRa)},
    {"TX", ArrayView<const PerfSignal>(kTx)}, {"MC", ArrayView<const PerfSignal>(kMc)},
};
constexpr PerfDomain k2dDomains[] = {
    {"PE", ArrayView<const PerfSignal>(kPe2d)},
};

constexpr uint32_t k3dCount = sizeof(k3dDomains) / sizeof(k3dDomains[0]);
constexpr uint32_t k2dCount = sizeof(k2dDomains) / sizeof(k2dDomains[0]);

// GC880, GC2000 and GC2100 keep their cycle counts elsewhere (section 15).
bool old_cycle_counters(const VivGcIdentity& identity) {
  return identity.model == kModelGc880 || identity.model == kModelGc2000 || identity.model == kModelGc2100;
}

uint32_t read_once(VivGcHardware& hardware, const PerfSignal& signal) {
  const bool old = old_cycle_counters(hardware.identity());
  switch (signal.read) {
    case PerfRead::Profile:
      hardware.write(signal.config, signal.field.place(signal.selector));
      return hardware.read(signal.reg);
    case PerfRead::Direct: return hardware.read(signal.reg);
    case PerfRead::TotalCycles: return hardware.read(old ? kMcProfileCycleCounter : kHiProfileTotalCycles);
    case PerfRead::IdleCycles: return hardware.read(old ? kHiProfileTotalCycles : kHiProfileIdleCycles);
  }
  return 0;
}

const PerfSignal* request_signal(const VivGcPerfRequest& request, Pipe exec_state) {
  const ArrayView<const PerfDomain> domains = perf_domains(exec_state);
  if (request.domain >= domains.size()) [[unlikely]] return nullptr;
  const ArrayView<const PerfSignal> signals = domains[request.domain].signals;
  if (request.signal >= signals.size()) [[unlikely]] return nullptr;
  return &signals[request.signal];
}

bool sample_requests(VivGcHardware& hardware, ArrayView<const VivGcPerfRequest> requests, Pipe exec_state, uint32_t flags) {
  bool ok = true;
  for (const VivGcPerfRequest& request : requests) {
    if (request.flags != flags) continue;
    const PerfSignal* signal = request_signal(request, exec_state);
    if (!signal || request.read_offset == 0 || request.read_offset >= request.buffer.size()) [[unlikely]] {
      ok = false;
      continue;
    }
    __atomic_store_n(&request.buffer[request.read_offset], perf_sample(hardware, *signal), __ATOMIC_RELAXED);
  }
  return ok;
}

}  // namespace

ArrayView<const PerfDomain> perf_domains(Pipe exec_state) {
  if (exec_state == Pipe::ThreeD) return ArrayView<const PerfDomain>(k3dDomains);
  if (exec_state == Pipe::TwoD) return ArrayView<const PerfDomain>(k2dDomains);
  return ArrayView<const PerfDomain>();
}

uint32_t perf_query_domain_count(const VivGcIdentity& identity) {
  return (identity.pipe_3d() ? k3dCount : 0u) + (identity.pipe_2d() ? k2dCount : 0u);
}

const PerfDomain* perf_query_domain(const VivGcIdentity& identity, uint32_t index) {
  if (identity.pipe_3d()) {
    if (index < k3dCount) return &k3dDomains[index];
    index -= k3dCount;
  }
  if (identity.pipe_2d() && index < k2dCount) return &k2dDomains[index];
  return nullptr;
}

bool perf_query_domain_info(const VivGcIdentity& identity, uint32_t iter, PerfDomainInfo* out) {
  const PerfDomain* domain = perf_query_domain(identity, iter);
  if (!domain || !out) [[unlikely]] return false;
  out->id = iter;
  out->name = domain->name;
  out->signal_count = static_cast<uint32_t>(domain->signals.size());
  out->next = iter + 1 == perf_query_domain_count(identity) ? kPerfQueryDomainEnd : iter + 1;
  return true;
}

bool perf_query_signal_info(const VivGcIdentity& identity, uint32_t domain_index, uint32_t iter, PerfSignalInfo* out) {
  const PerfDomain* domain = perf_query_domain(identity, domain_index);
  if (!domain || !out || iter >= domain->signals.size()) [[unlikely]] return false;
  out->id = iter;
  out->name = domain->signals[iter].name;
  out->next = iter + 1 == domain->signals.size() ? kPerfQuerySignalEnd : iter + 1;
  return true;
}

const char* perf_request_error_name(PerfRequestError error) {
  switch (error) {
    case PerfRequestError::None: return "none";
    case PerfRequestError::BadFlags: return "flags other than exactly PRE or POST";
    case PerfRequestError::BadDomain: return "no such domain for the exec state";
    case PerfRequestError::BadSignal: return "no such signal in the domain";
    case PerfRequestError::BadOffset: return "read offset 0 or outside the buffer";
    case PerfRequestError::TooMany: return "more than 128 requests";
  }
  return "unknown";
}

PerfRequestError check_perf_requests(ArrayView<const VivGcPerfRequest> requests, Pipe exec_state) {
  if (requests.size() > kMaxPerfRequests) [[unlikely]] return PerfRequestError::TooMany;
  const ArrayView<const PerfDomain> domains = perf_domains(exec_state);
  for (const VivGcPerfRequest& request : requests) {
    if (request.flags != kPerfPre && request.flags != kPerfPost) [[unlikely]] return PerfRequestError::BadFlags;
    if (request.domain >= domains.size()) [[unlikely]] return PerfRequestError::BadDomain;
    if (request.signal >= domains[request.domain].signals.size()) [[unlikely]] return PerfRequestError::BadSignal;
    if (request.read_offset == 0 || request.read_offset >= request.buffer.size()) [[unlikely]] return PerfRequestError::BadOffset;
  }
  return PerfRequestError::None;
}

uint32_t perf_sample(VivGcHardware& hardware, const PerfSignal& signal) {
  if (!signal.per_pipe) return read_once(hardware, signal);
  const uint32_t pipes_raw = hardware.identity().pixel_pipes;
  const uint32_t field_max = kHiClockControl_DebugPixelPipe.mask() >> kHiClockControl_DebugPixelPipe.shift;
  const uint32_t pipes = pipes_raw == 0 ? 1u : (pipes_raw > field_max + 1 ? field_max + 1 : pipes_raw);
  // HI_CLOCK_CONTROL as it is, without the pipe, the self-acting bits (reset, divider load) and the read-only idle bits.
  const uint32_t keep = ~(kHiClockControl_DebugPixelPipe.mask() | kHiClockControl_SoftReset.mask() | kHiClockControl_FscaleCmdLoad.mask() |
                          kHiClockControl_Idle3d.mask() | kHiClockControl_Idle2d.mask() | kHiClockControl_IdleVg.mask());
  const uint32_t clock = hardware.read(kHiClockControl) & keep;
  uint32_t sum = 0;
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    hardware.write(kHiClockControl, clock | kHiClockControl_DebugPixelPipe.place(pipe));
    sum += read_once(hardware, signal);
  }
  hardware.write(kHiClockControl, clock | kHiClockControl_DebugPixelPipe.place(0));
  return sum;
}

bool perf_sample_pre(VivGcHardware& hardware, ArrayView<const VivGcPerfRequest> requests, Pipe exec_state) {
  hardware.write_pm(kPmPowerControls, hardware.read_pm(kPmPowerControls) & ~kPmPowerControls_EnableModuleClockGating.mask());
  return sample_requests(hardware, requests, exec_state, kPerfPre);
}

bool perf_sample_post(VivGcHardware& hardware, ArrayView<const VivGcPerfRequest> requests, Pipe exec_state) {
  const bool ok = sample_requests(hardware, requests, exec_state, kPerfPost);
  // The initialisation (section 7, Linux) sets the gating on every core: this restores it.
  hardware.write_pm(kPmPowerControls, hardware.read_pm(kPmPowerControls) | kPmPowerControls_EnableModuleClockGating.mask());
  __atomic_thread_fence(__ATOMIC_RELEASE);
  for (const VivGcPerfRequest& request : requests) {
    if (request.buffer.empty()) [[unlikely]] {
      continue;
    }
    __atomic_store_n(&request.buffer[0], request.sequence, __ATOMIC_RELEASE);
  }
  return ok;
}

}  // namespace hardware::viv_gc
