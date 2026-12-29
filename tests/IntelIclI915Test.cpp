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

// The Gen11 i915 facts (docs/Hardware/Intel/Gen11IceLake.md section 17) answered through intel_mem's GETPARAM: the parameters the
// document lists for a Gen11 user-space driver, the topology of full and cut-down parts, the engine list with its capabilities and
// instances, the regions, the refusals; and the SSEU parameter as R_PWR_CLK_STATE values, with the OA configuration.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclI915.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::I915DeviceFacts;
using intel_mem::MemStatus;
namespace u = intel_mem::uapi_i915;

static IclTopology topology(IclPlatform platform, uint32_t vv, uint32_t ss_disable, uint32_t eu_disable) {
  IclFuses f;
  f.vebox_vdbox_disable = vv;
  f.subslice_disable = ss_disable;
  f.eu_disable = eu_disable;
  IclTopology t;
  if (decode_topology(platform, f, &t) != MemStatus::Ok) printf("topology refused\n");
  return t;
}

static int32_t param(const I915DeviceFacts& f, uint32_t p) {
  int32_t v = -12345;
  const int32_t r = intel_mem::i915_getparam_value(f, intel_mem::IntelMemCaller{}, static_cast<int32_t>(p), &v);
  return r == 0 ? v : r;
}

static void test_icl_full() {
  IclDevice d;
  CHECK(identify(0x8086, 0x8A52, 7, &d) == IdentifyResult::Ok);
  const IclTopology t = topology(IclPlatform::IceLake, 0, 0, 0);
  IclI915Inputs in;
  in.engines_started = t.engines;
  in.cs_timestamp_hz = 12000000;
  in.system_memory_bytes = 16ull << 30;
  in.system_memory_free = 8ull << 30;
  in.stolen_bytes = 64ull << 20;
  I915DeviceFacts f;
  CHECK(make_icl_i915_facts(d, t, in, &f) == MemStatus::Ok);
  // The GETPARAMs of section 17.
  CHECK(param(f, u::kI915ParamChipsetId) == 0x8A52);
  CHECK(param(f, u::kI915ParamRevision) == 7);
  CHECK(param(f, u::kI915ParamHasLlc) == 1);
  CHECK(param(f, u::kI915ParamHasAliasingPpgtt) >= 2);   // full per-context PPGTT
  CHECK(param(f, u::kI915ParamHasExecSoftpin) == 1);
  CHECK(param(f, u::kI915ParamHasScheduler) != 0);
  CHECK(param(f, u::kI915ParamCsTimestampFrequency) == 12000000);
  CHECK(param(f, u::kI915ParamSubsliceTotal) == 8 && param(f, u::kI915ParamEuTotal) == 64);
  CHECK(param(f, u::kI915ParamSliceMask) == 1 && param(f, u::kI915ParamSubsliceMask) == 0xFF);
  CHECK(param(f, u::kI915ParamHasBsd) == 1 && param(f, u::kI915ParamHasBsd2) == 1 && param(f, u::kI915ParamHasVebox) == 1 &&
        param(f, u::kI915ParamHasBlt) == 1);
  CHECK(f.oa_timestamp_hz == 12000000);
  // HUC_STATUS: the HuC is supported but not loaded by default (-EOPNOTSUPP, the getparam's own return); the GuC/HuC unit's value
  // when the GuC was wanted.
  CHECK(param(f, u::kI915ParamHucStatus) == -95);
  in.huc_status = 1;
  I915DeviceFacts loaded;
  CHECK(make_icl_i915_facts(d, t, in, &loaded) == MemStatus::Ok && param(loaded, u::kI915ParamHucStatus) == 1);
  in.huc_status = -95;
  // Engines: render, copy, vcs0 (instance 0, HEVC + SFC), vcs2 (instance 1, HEVC only), vecs0 (SFC).
  CHECK(f.engine_count == 5);
  const intel_mem::I915EngineFacts* v0 = f.find_engine(2, 0);
  const intel_mem::I915EngineFacts* v1 = f.find_engine(2, 1);
  const intel_mem::I915EngineFacts* ve = f.find_engine(3, 0);
  CHECK(v0 && v0->capabilities == (u::kI915VideoClassCapabilityHevc | u::kI915VideoAndEnhanceClassCapabilitySfc) && v0->logical_instance == 0);
  CHECK(v1 && v1->capabilities == u::kI915VideoClassCapabilityHevc && v1->logical_instance == 1);
  CHECK(ve && ve->capabilities == u::kI915VideoAndEnhanceClassCapabilitySfc);
  CHECK(f.find_engine(0, 0) && f.find_engine(0, 0)->has_context_image);
  // Regions: system memory, stolen memory kernel-private.
  CHECK(f.region_count == 2 && f.regions[0].probed_size == (16ull << 30) && f.regions[0].unallocated_size == (8ull << 30));
  CHECK(f.regions[1].kernel_private);
  // The topology query: 8 subslices of 8 EUs.
  CHECK(f.topology.subslice_total() == 8 && f.topology.eu_total() == 64 && f.topology.max_subslices == 8);
}

static void test_cut_down_and_refusals() {
  // VCS0 fused off: VCS2 becomes video instance 0 and has SFC access (even logical index), HAS_BSD2 0.
  IclDevice d;
  CHECK(identify(0x8086, 0x8A52, 7, &d) == IdentifyResult::Ok);
  const IclTopology t = topology(IclPlatform::IceLake, 0x1, 0x30, 0x80);
  IclI915Inputs in;
  in.engines_started = t.engines;
  in.cs_timestamp_hz = 19200000;
  in.system_memory_bytes = 1ull << 30;
  I915DeviceFacts f;
  CHECK(make_icl_i915_facts(d, t, in, &f) == MemStatus::Ok);
  CHECK(param(f, u::kI915ParamHasBsd) == 1 && param(f, u::kI915ParamHasBsd2) == 0);
  const intel_mem::I915EngineFacts* v0 = f.find_engine(2, 0);
  CHECK(v0 && (v0->capabilities & u::kI915VideoAndEnhanceClassCapabilitySfc) != 0);
  CHECK(param(f, u::kI915ParamSubsliceTotal) == 6 && param(f, u::kI915ParamEuTotal) == 42);
  CHECK(f.region_count == 1);
  // An engine that did not start is not reported.
  in.engines_started = t.engines & ~engine_bit(IclEngine::Vecs0);
  CHECK(make_icl_i915_facts(d, t, in, &f) == MemStatus::Ok && param(f, u::kI915ParamHasVebox) == 0);
  // Refusals.
  I915DeviceFacts g;
  IclI915Inputs bad = in;
  bad.engines_started = 0xFFFFFFFFu;
  CHECK(make_icl_i915_facts(d, t, bad, &g) == MemStatus::BadArgument);
  bad = in;
  bad.cs_timestamp_hz = 0;
  CHECK(make_icl_i915_facts(d, t, bad, &g) == MemStatus::BadArgument);
  bad = in;
  bad.system_memory_bytes = 0;
  CHECK(make_icl_i915_facts(d, t, bad, &g) == MemStatus::BadArgument);
  bad = in;
  bad.system_memory_free = 2ull << 30;
  CHECK(make_icl_i915_facts(d, t, bad, &g) == MemStatus::BadArgument);
  CHECK(make_icl_i915_facts(IclDevice{}, t, in, &g) == MemStatus::BadArgument);
  // Elkhart Lake: four engines, 36-bit PPGTT.
  IclDevice e;
  CHECK(identify(0x8086, 0x4571, 1, &e) == IdentifyResult::Ok);
  const IclTopology te = topology(IclPlatform::ElkhartLake, 0, 0, 0);
  in.engines_started = te.engines;
  CHECK(make_icl_i915_facts(e, te, in, &f) == MemStatus::Ok && f.engine_count == 4 && param(f, u::kI915ParamHasBsd2) == 0);
}

static void test_sseu() {
  const IclTopology t = topology(IclPlatform::IceLake, 0, 0, 0);
  uint32_t v = 1;
  CHECK(rpcs_for_sseu(t, default_sseu(t), &v) == MemStatus::Ok && v == 0);   // everything: no request
  intel_mem::I915Sseu half = default_sseu(t);
  half.subslice_mask = 0x0F;
  CHECK(rpcs_for_sseu(t, half, &v) == MemStatus::Ok);
  CHECK(v == (kRpcsEnable | kRpcsSliceRequest | kRpcsSliceCount.place(1) | kRpcsSubsliceRequest | kRpcsSubsliceCount.place(4)));
  // OA: one slice, half the subslices.
  const intel_mem::I915Sseu oa = oa_sseu(t);
  CHECK(oa.slice_mask == 1 && oa.subslice_mask == 0x0F && oa.min_eus_per_subslice == 8);
  // Cut-down part: OA takes the lowest enabled subslices.
  const IclTopology cut = topology(IclPlatform::IceLake, 0, 0x03, 0);
  CHECK(oa_sseu(cut).subslice_mask == 0x1C);
  // Refusals: a subslice the fuses lack, no subslice, uneven EU limits, more EUs than a subslice has.
  intel_mem::I915Sseu bad = default_sseu(cut);
  bad.subslice_mask = 0x01;
  CHECK(rpcs_for_sseu(cut, bad, &v) == MemStatus::BadArgument);
  bad = default_sseu(t);
  bad.subslice_mask = 0;
  CHECK(rpcs_for_sseu(t, bad, &v) == MemStatus::BadArgument);
  bad = default_sseu(t);
  bad.min_eus_per_subslice = 4;
  CHECK(rpcs_for_sseu(t, bad, &v) == MemStatus::BadArgument);
  bad = default_sseu(t);
  bad.max_eus_per_subslice = 9;
  CHECK(rpcs_for_sseu(t, bad, &v) == MemStatus::BadArgument);
  bad = default_sseu(t);
  bad.slice_mask = 2;
  CHECK(rpcs_for_sseu(t, bad, &v) == MemStatus::BadArgument);
  // An odd count above the half: R_PWR_CLK_STATE cannot hold it.
  bad = default_sseu(t);
  bad.subslice_mask = 0x1F;
  CHECK(rpcs_for_sseu(t, bad, &v) == MemStatus::BadArgument);
}

int main() {
  test_icl_full();
  test_cut_down_and_refusals();
  test_sseu();
  if (g_failed) {
    printf("IntelIclI915Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclI915Test: all passed\n");
  return 0;
}
