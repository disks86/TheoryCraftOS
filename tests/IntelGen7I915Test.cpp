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

// Section 17 of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md: the parameters user space reads, answered by the wave 1 GETPARAM code from
// the facts this unit fills, for every chip of section 1; the resource streamer refused; the frequency figures in MHz.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "FakeIntelGen7Sideband.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7I915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Execbuffer.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_i915;
using im::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

int32_t param(const im::I915DeviceFacts& f, uint32_t p, bool admin = false) {
  im::IntelMemCaller caller;
  caller.sys_admin = admin;
  int32_t v = -12345;
  const int32_t r = im::i915_getparam_value(f, caller, static_cast<int32_t>(p), &v);
  return r != 0 ? r : v;
}

struct Expect {
  uint16_t device;
  int32_t llc, fences, subslices, eus, vebox, slice_mask, subslice_mask;
};

void test_chips() {
  // Ivy Bridge GT1 / GT2, Bay Trail, Haswell GT1 / GT2 / GT3 (section 3's resources).
  const Expect cases[] = {
      {0x0156, 1, 32, 1, 6, 0, 0x1, 0x1},  {0x0166, 1, 32, 1, 12, 0, 0x1, 0x1}, {0x0f31, 0, 16, 1, 4, 0, 0x1, 0x1},
      {0x0402, 1, 32, 1, 10, 1, 0x1, 0x1}, {0x0416, 1, 32, 2, 20, 1, 0x1, 0x3}, {0x0d26, 1, 32, 4, 40, 1, 0x3, 0x3},
  };
  for (const Expect& e : cases) {
    Gen7Variant v = variant(e.device);
    v.revision = 9;
    Gen7I915Options options;
    options.system_memory_bytes = 8ull << 30;
    options.system_memory_free = 6ull << 30;
    options.stolen_bytes = 64ull << 20;
    im::I915DeviceFacts f;
    CHECK(gen7_i915_facts(v, options, &f));
    CHECK(param(f, u::kI915ParamChipsetId) == e.device && param(f, u::kI915ParamRevision) == 9);
    CHECK(param(f, u::kI915ParamHasLlc) == e.llc);
    CHECK(param(f, u::kI915ParamNumFencesAvail) == e.fences);
    CHECK(param(f, u::kI915ParamHasAliasingPpgtt) == 1);
    CHECK(param(f, u::kI915ParamSubsliceTotal) == e.subslices && param(f, u::kI915ParamEuTotal) == e.eus);
    CHECK(param(f, u::kI915ParamSliceMask) == e.slice_mask && param(f, u::kI915ParamSubsliceMask) == e.subslice_mask);
    CHECK(param(f, u::kI915ParamHasBsd) == 1 && param(f, u::kI915ParamHasBlt) == 1 && param(f, u::kI915ParamHasVebox) == e.vebox &&
          param(f, u::kI915ParamHasBsd2) == 0);
    CHECK(param(f, u::kI915ParamCsTimestampFrequency) == 12500000);
    CHECK(param(f, u::kI915ParamOaTimestampFrequency) == (v.hsw() ? 12500000 : 0));
    CHECK(param(f, u::kI915ParamHasResourceStreamer) == 0);
    CHECK(param(f, u::kI915ParamHasGen7SolReset) == 1);
    // Mesa's Vulkan driver needs the parser version: 4 for the Haswell L3 registers, 5 for indirect compute dispatch.
    CHECK(param(f, u::kI915ParamCmdParserVersion) >= 5);
    CHECK(param(f, u::kI915ParamHasSecureBatches, true) == 0);   // the I915_EXEC_SECURE parameter is for gen 2 to 5
    CHECK(param(f, u::kI915ParamHasOverlay) == 0);
    CHECK(param(f, u::kI915ParamHasContextIsolation) == 0);     // no default context yet
    CHECK(param(f, u::kI915ParamHasGpuReset) == 1);             // full reset only (per-engine reset is not offered)
    CHECK(f.region_count == 2 && f.regions[0].probed_size == (8ull << 30) && f.regions[0].unallocated_size == (6ull << 30) &&
          f.regions[1].kernel_private);
    CHECK(f.has_coherent_ggtt == !v.byt());
    // With the default context: render isolates contexts.
    options.render_context_image = true;
    CHECK(gen7_i915_facts(v, options, &f) && param(f, u::kI915ParamHasContextIsolation) == 1);
  }
  // Without regions.
  im::I915DeviceFacts f;
  CHECK(gen7_i915_facts(variant(0x0162), {}, &f) && f.region_count == 0);
  // The resource streamer flag is refused by the execbuffer (an illegal flag).
  CHECK((im::kI915ExecIllegalFlags & u::kI915ExecResourceStreamer) != 0);
  CHECK((im::kI915ExecIllegalFlags & u::kI915ExecGen7SolReset) == 0);
}

void test_frequencies() {
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  gt.plain(0x145998, 22u | (12u << 8) | (6u << 16));
  IntelGen7RawMmio mmio(gt.regs);
  IntelGen7Rps rps(mmio, time, variant(0x0162), nullptr, nullptr);
  Gen7FrequencyFacts before = gen7_frequency_facts(rps);
  CHECK(before.rp0_mhz == 0 && before.max_mhz == 0);
  CHECK(rps.read_limits() == MemStatus::Ok && rps.enable() == MemStatus::Ok && rps.set_limits(8, 20) == MemStatus::Ok);
  const Gen7FrequencyFacts f = gen7_frequency_facts(rps);
  CHECK(f.rp0_mhz == 1100 && f.rp1_mhz == 600 && f.rpn_mhz == 300 && f.rpe_mhz == 600 && f.overclock_max_mhz == 1100);
  CHECK(f.min_mhz == 400 && f.max_mhz == 1000 && f.requested_mhz == 600);
  // Bay Trail: the Punit codes through the GPLL reference.
  drivertest::FakeIntelGen7Sideband sb;
  using Unit = im::IIntelMemSideband::Unit;
  sb.poke(Unit::Nc, 0x1c, (0xe0u << 3) | (0xd8u << 11));
  sb.poke(Unit::Punit, 0xd3, 0xc8u);
  IntelGen7Rps byt(mmio, time, variant(0x0f31), nullptr, &sb);
  BytClocks clocks{1600000, 200000, 100000};
  CHECK(byt.read_limits(&clocks) == MemStatus::Ok);
  const Gen7FrequencyFacts b = gen7_frequency_facts(byt);
  CHECK(b.rp0_mhz == 100000u * (0xe0 - 0xb7) / 1000 && b.rpn_mhz == 100000u * (0xc8 - 0xb7) / 1000);
}

}  // namespace

int main() {
  test_chips();
  test_frequencies();
  if (g_failed) {
    printf("IntelGen7I915Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7I915Test: all passed\n");
  return 0;
}
