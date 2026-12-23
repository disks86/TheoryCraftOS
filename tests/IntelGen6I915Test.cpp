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

// The GETPARAM answers of Gen6SandyBridge.md section 17 for a Sandy Bridge GT: every row of the table through IntelMem's GETPARAM, the
// option-dependent HAS_ALIASING_PPGTT, the pre-production blitter, pinned fences, the regions, and the refused inputs.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6I915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
namespace u = hardware::intel_mem::uapi_i915;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

int32_t param(const I915DeviceFacts& f, uint32_t p, bool ppgtt = true, int32_t* result = nullptr) {
  int32_t v = -12345;
  const int32_t r = i915_getparam_value(f, ppgtt, IntelMemCaller{}, static_cast<int32_t>(p), &v);
  if (result) *result = r;
  return r == 0 ? v : -100000 + r;
}

void test_table() {
  const Identity id = identify(0x8086, 0x0126, 0x03, 0x00, 9).value();
  I915Inputs in;
  in.engine_mask = 7;
  in.default_context = true;
  in.fences_pinned = 2;
  in.system_memory_bytes = 8ull << 30;
  in.system_memory_free = 6ull << 30;
  in.stolen_bytes = 32ull << 20;
  I915DeviceFacts f;
  CHECK(i915_facts(id, in, &f) == MemStatus::Ok);
  CHECK(param(f, u::kI915ParamChipsetId) == 0x0126 && param(f, u::kI915ParamRevision) == 9);
  CHECK(param(f, u::kI915ParamNumFencesAvail) == 14);
  CHECK(param(f, u::kI915ParamHasBsd) == 1 && param(f, u::kI915ParamHasBlt) == 1);
  CHECK(param(f, u::kI915ParamHasVebox) == 0 && param(f, u::kI915ParamHasBsd2) == 0);
  CHECK(param(f, u::kI915ParamHasLlc) == 1);
  CHECK(param(f, u::kI915ParamHasAliasingPpgtt) == 1 && param(f, u::kI915ParamHasAliasingPpgtt, false) == 0);
  CHECK(param(f, u::kI915ParamHasSemaphores) == 0);
  CHECK(param(f, u::kI915ParamCmdParserVersion) == 0);
  CHECK(param(f, u::kI915ParamHasGpuReset) >= 1);
  CHECK(param(f, u::kI915ParamCsTimestampFrequency) == 12500000);
  for (uint32_t p : {u::kI915ParamHasExecbuf2, u::kI915ParamHasExecNoReloc, u::kI915ParamHasExecHandleLut, u::kI915ParamHasExecBatchFirst,
                     u::kI915ParamHasExecFenceArray, u::kI915ParamHasExecSoftpin, u::kI915ParamHasWaitTimeout, u::kI915ParamHasCoherentRings,
                     u::kI915ParamHasRelaxedFencing})
    CHECK(param(f, p) == 1);
  int32_t r = 0;
  CHECK(param(f, u::kI915ParamSubsliceTotal, true, &r) < 0 && r == -err::kNoDev);
  CHECK(param(f, u::kI915ParamEuTotal, true, &r) < 0 && r == -err::kNoDev);
  CHECK(param(f, u::kI915ParamSliceMask, true, &r) < 0 && r == -err::kNoDev);
  CHECK(param(f, u::kI915ParamHasOverlay) == 0);
  CHECK(param(f, 0x7FFF, true, &r) < 0 && r == -err::kInval);
  // The engines and regions.
  CHECK(f.engine_count == 3 && f.find_engine(0, 0) && f.find_engine(0, 0)->has_context_image && f.find_engine(1, 0) && f.find_engine(2, 0));
  CHECK(f.region_count == 2 && f.regions[0].probed_size == (8ull << 30) && f.regions[0].unallocated_size == (6ull << 30));
  CHECK(f.regions[1].kernel_private && f.regions[1].probed_size == (32ull << 20));
}

void test_inputs() {
  // A pre-production revision brings no blitter up (section 16): HAS_BLT reads 0.
  const Identity early = identify(0x8086, 0x0102, 0x03, 0x00, 7).value();
  I915Inputs in;
  in.engine_mask = 3;
  I915DeviceFacts f;
  CHECK(i915_facts(early, in, &f) == MemStatus::Ok);
  CHECK(param(f, u::kI915ParamHasBlt) == 0 && param(f, u::kI915ParamHasBsd) == 1 && param(f, u::kI915ParamNumFencesAvail) == 16);
  CHECK(f.region_count == 0);
  // Refused: more fences pinned than exist, an engine that does not exist, more free memory than installed.
  I915Inputs bad = in;
  bad.fences_pinned = 17;
  CHECK(i915_facts(early, bad, &f) == MemStatus::BadArgument);
  bad = in;
  bad.engine_mask = 8;
  CHECK(i915_facts(early, bad, &f) == MemStatus::BadArgument);
  bad = in;
  bad.system_memory_bytes = 1;
  bad.system_memory_free = 2;
  CHECK(i915_facts(early, bad, &f) == MemStatus::BadArgument);
}

}  // namespace

int main() {
  test_table();
  test_inputs();
  if (g_failed) {
    printf("IntelGen6I915Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6I915Test: all passed\n");
  return 0;
}
