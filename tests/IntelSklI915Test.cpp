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

// The i915 answers of a Gen9 device (docs/Hardware/Intel/Gen9Skylake.md 17): the GETPARAM values of the table in section 17 through
// the memory-and-submission unit's i915_getparam_value, for a big-core GT2, a GT3 with VCS1, a GT3 whose media fuse removes VCS1, and
// the two LP parts; the engine capabilities of the Media companion; the refusals.
#include <stdio.h>
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklI915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::I915DeviceFacts;
using hardware::intel_mem::IntelMemCaller;
using hardware::intel_mem::MemStatus;
using drivertest::skl_identity;
namespace u = hardware::intel_mem::uapi_i915;

namespace {

int32_t param(const I915DeviceFacts& f, uint32_t number, int32_t* status = nullptr) {
  IntelMemCaller caller;
  int32_t value = -12345;
  const int32_t st = hardware::intel_mem::i915_getparam_value(f, caller, static_cast<int32_t>(number), &value);
  if (status) *status = st;
  return st == 0 ? value : st;
}

constexpr uint32_t slices(uint32_t mask) { return mask << 25; }
constexpr uint32_t disabled_subslices(uint32_t mask) { return mask << 20; }
constexpr uint32_t media(uint32_t value) { return value << 18; }

IntelSklI915Inputs inputs_for(EngineMask engines, uint64_t hz) {
  IntelSklI915Inputs in;
  in.engines = engines;
  in.timestamp_hz = hz;
  in.system_memory_bytes = 8ull << 30;
  in.system_memory_free = 6ull << 30;
  in.stolen_bytes = 64ull << 20;
  return in;
}

// Values every Gen9 device gives (section 17).
void check_common(const I915DeviceFacts& f) {
  CHECK(param(f, u::kI915ParamHasAliasingPpgtt) == 2);
  CHECK(param(f, u::kI915ParamHasExecSoftpin) == 1 && param(f, u::kI915ParamHasExecNoReloc) == 1);
  CHECK(param(f, u::kI915ParamHasExecHandleLut) == 1 && param(f, u::kI915ParamHasExecBatchFirst) == 1);
  CHECK(param(f, u::kI915ParamHasExecAsync) == 1 && param(f, u::kI915ParamHasExecFence) == 1);
  CHECK(param(f, u::kI915ParamHasExecFenceArray) == 1 && param(f, u::kI915ParamHasExecCapture) == 1);
  CHECK(param(f, u::kI915ParamHasScheduler) != 0);                  // priorities and preemption with execlists
  CHECK(param(f, u::kI915ParamHucStatus) == -hardware::intel_mem::err::kOpNotSupp);   // 15.9: the HuC is not wanted by default
  CHECK(param(f, u::kI915ParamMmapGttVersion) > 0);
  CHECK(param(f, u::kI915ParamCmdParserVersion) >= 0);
}

void test_big_core_gt2() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x7);   // SKL GT2: 1 x 3 x 8, one EU off in subslice 1
  const uint32_t eu[3] = {0x0400u, 0, 0};                    // subslice 1, EU 2 fused off
  IntelSklTopology t;
  CHECK(decode_topology(id, slices(1) | disabled_subslices(0x8), eu, &t) == MemStatus::Ok);
  CHECK(t.eu_mask[0][0] == 0xFF && t.eu_mask[0][1] == 0xFB && t.eu_mask[0][3] == 0);
  I915DeviceFacts f;
  CHECK(make_skl_i915_facts(id, t, inputs_for(t.engines, 12'000'000), &f) == MemStatus::Ok);
  check_common(f);
  CHECK(param(f, u::kI915ParamChipsetId) == 0x1912 && param(f, u::kI915ParamRevision) == 0x7);
  CHECK(param(f, u::kI915ParamHasLlc) == 1 && param(f, u::kI915ParamMmapGttCoherent) == 1);
  CHECK(param(f, u::kI915ParamHasBsd) == 1 && param(f, u::kI915ParamHasBsd2) == 0);
  CHECK(param(f, u::kI915ParamHasBlt) == 1 && param(f, u::kI915ParamHasVebox) == 1);
  CHECK(param(f, u::kI915ParamSubsliceTotal) == 3 && param(f, u::kI915ParamEuTotal) == 23);
  CHECK(param(f, u::kI915ParamSliceMask) == 1 && param(f, u::kI915ParamSubsliceMask) == 0x7);
  CHECK(param(f, u::kI915ParamHasPooledEu) == 0 && param(f, u::kI915ParamMinEuInPool) == 0);
  CHECK(param(f, u::kI915ParamCsTimestampFrequency) == 12'000'000);
  // 8: with the GuC wanted, HUC_STATUS is the GuC unit's value (1: authenticated; -ENOPKG: the file is missing).
  {
    IntelSklI915Inputs in = inputs_for(t.engines, 12'000'000);
    in.huc_status = 1;
    I915DeviceFacts g;
    CHECK(make_skl_i915_facts(id, t, in, &g) == MemStatus::Ok && param(g, u::kI915ParamHucStatus) == 1);
    in.huc_status = -65;
    CHECK(make_skl_i915_facts(id, t, in, &g) == MemStatus::Ok && param(g, u::kI915ParamHucStatus) == -65);
  }
  // Render, copy, video, video enhancement: every engine isolates contexts.
  CHECK(param(f, u::kI915ParamHasContextIsolation) == 0xF);
  CHECK(f.engine_count == 4);
  const auto* vcs0 = f.find_engine(2, 0);
  const auto* vecs = f.find_engine(3, 0);
  const auto* rcs = f.find_engine(0, 0);
  CHECK(vcs0 && vcs0->capabilities == (u::kI915VideoClassCapabilityHevc | u::kI915VideoAndEnhanceClassCapabilitySfc));
  CHECK(vecs && vecs->capabilities == u::kI915VideoAndEnhanceClassCapabilitySfc);
  CHECK(rcs && rcs->capabilities == 0 && rcs->has_context_image);
  CHECK(f.topology.max_slices == 3 && f.topology.max_subslices == 4 && f.topology.max_eus_per_subslice == 8);
  CHECK(f.topology.eu_mask[0 * 64 + 1] == 0xFB);
  // The system region is reported; stolen memory is kernel-private.
  CHECK(f.region_count == 2 && f.regions[0].probed_size == (8ull << 30) && !f.regions[0].kernel_private);
  CHECK(f.regions[1].kernel_private && f.regions[1].probed_size == (64ull << 20));
}

void test_gt3_second_vdbox() {
  const IntelSklIdentity id = skl_identity(0x1926, 0);   // SKL GT3: 2 x 3 x 8, VCS1
  const uint32_t eu[3] = {0, 0, 0};
  IntelSklTopology t;
  CHECK(decode_topology(id, slices(3) | disabled_subslices(0x8), eu, &t) == MemStatus::Ok);
  I915DeviceFacts f;
  CHECK(make_skl_i915_facts(id, t, inputs_for(t.engines, 12'000'000), &f) == MemStatus::Ok);
  CHECK(param(f, u::kI915ParamHasBsd2) == 1 && f.engine_count == 5);
  const auto* vcs1 = f.find_engine(2, 1);
  CHECK(vcs1 && vcs1->capabilities == 0 && vcs1->logical_instance == 1);   // no HCP, no SFC in the second VDBox
  CHECK(param(f, u::kI915ParamSliceMask) == 3 && param(f, u::kI915ParamEuTotal) == 48);
  // FUSE2 says only the first pair is on: no VCS1.
  CHECK(decode_topology(id, slices(3) | disabled_subslices(0x8) | media(2), eu, &t) == MemStatus::Ok);
  CHECK(make_skl_i915_facts(id, t, inputs_for(t.engines, 12'000'000), &f) == MemStatus::Ok);
  CHECK(param(f, u::kI915ParamHasBsd2) == 0 && param(f, u::kI915ParamHasBsd) == 1);
}

void test_lp() {
  {
    const IntelSklIdentity id = skl_identity(0x5A84, 0xA);   // Broxton 3 x 6: pooled EUs
    const uint32_t eu[3] = {0x00C0C0C0u, 0, 0};              // EUs 6 and 7 of each subslice off: 6 EUs
    IntelSklTopology t;
    CHECK(decode_topology(id, slices(1), eu, &t) == MemStatus::Ok);
    I915DeviceFacts f;
    CHECK(make_skl_i915_facts(id, t, inputs_for(t.engines, 19'200'000), &f) == MemStatus::Ok);
    check_common(f);
    CHECK(param(f, u::kI915ParamHasLlc) == 0 && param(f, u::kI915ParamMmapGttCoherent) == 0);
    CHECK(param(f, u::kI915ParamHasPooledEu) == 1 && param(f, u::kI915ParamMinEuInPool) == 9);
    CHECK(param(f, u::kI915ParamEuTotal) == 18 && param(f, u::kI915ParamSubsliceMask) == 0x7);
    CHECK(param(f, u::kI915ParamCsTimestampFrequency) == 19'200'000);
    CHECK(f.topology.max_slices == 1 && f.topology.max_subslices == 3);
  }
  {
    const IntelSklIdentity id = skl_identity(0x3185, 0x3);   // Gemini Lake 2 x 6: no pool
    const uint32_t eu[3] = {0x0000C0C0u, 0, 0};
    IntelSklTopology t;
    CHECK(decode_topology(id, slices(1) | disabled_subslices(0x4), eu, &t) == MemStatus::Ok);
    I915DeviceFacts f;
    CHECK(make_skl_i915_facts(id, t, inputs_for(t.engines, 19'200'000), &f) == MemStatus::Ok);
    CHECK(param(f, u::kI915ParamHasPooledEu) == 0 && param(f, u::kI915ParamSubsliceTotal) == 2);
  }
}

void test_refusals() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x7);
  const uint32_t eu[3] = {0, 0, 0};
  IntelSklTopology t;
  CHECK(decode_topology(id, slices(1) | disabled_subslices(0x8), eu, &t) == MemStatus::Ok);
  I915DeviceFacts f;
  f.pci_device_id = 0x7777;
  CHECK(make_skl_i915_facts(id, t, inputs_for(engine_bit(Engine::Bcs0), 12'000'000), &f) == MemStatus::BadArgument);
  CHECK(make_skl_i915_facts(id, t, inputs_for(t.engines, 0), &f) == MemStatus::BadArgument);
  CHECK(make_skl_i915_facts(id, t, inputs_for(t.engines, 0x80000000ull), &f) == MemStatus::BadArgument);
  CHECK(f.pci_device_id == 0x7777);   // untouched on failure
  CHECK(make_skl_i915_facts(id, t, inputs_for(t.engines, 12'000'000), nullptr) == MemStatus::BadArgument);
  // No memory figures: no region.
  IntelSklI915Inputs none = inputs_for(t.engines, 12'000'000);
  none.system_memory_bytes = 0;
  none.stolen_bytes = 0;
  CHECK(make_skl_i915_facts(id, t, none, &f) == MemStatus::Ok && f.region_count == 0);
  CHECK(engine_capabilities(Engine::Rcs0) == 0 && engine_capabilities(Engine::Bcs0) == 0);
  CHECK(i915_engine_class(Engine::Vecs0) == hardware::intel_mem::I915EngineClass::VideoEnhance);
}

}  // namespace

int main() {
  test_big_core_gt2();
  test_gt3_second_vdbox();
  test_lp();
  test_refusals();
  if (g_failed != 0) {
    printf("IntelSklI915Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklI915Test: all passed\n");
  return 0;
}
