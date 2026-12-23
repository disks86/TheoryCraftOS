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

// Host test of the A5xx software hang check and the recovery register steps (docs/Hardware/Qualcomm/AdrenoA5xx.md 15 "Hang detection and
// recovery"): the 500 ms period, the fence against the last submitted seqno, each progress register giving one more period and at most 3 in a row,
// a ring switch, an idle GPU, the scratch registers and the exact RBBM_SW_RESET_CMD sequence.
#include <stdio.h>
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxHang.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000;
constexpr uint64_t P = kHangCheckPeriodUs;

void test_period_and_idle() {
  RegisterModel gpu("gpu", kSpace);
  AdrenoA5xxHangCheck check;
  check.restart(1000, 0, 5);
  CHECK(check.check(gpu, 1000 + P - 1, 0, 5, 5) == HangVerdict::NotDue);
  CHECK(check.check(gpu, 1000 + P, 0, 5, 5) == HangVerdict::Idle);         // nothing outstanding
  CHECK(check.check(gpu, 1000 + 2 * P, 0, 5, 5) == HangVerdict::Idle);
  CHECK(check.check(gpu, 500, 0, 5, 5) == HangVerdict::NotDue);            // time going backwards
}

void test_fence_progress_then_hang() {
  RegisterModel gpu("gpu", kSpace);
  AdrenoA5xxHangCheck check;
  check.restart(0, 0, 1);
  // The fence moves: progress.
  CHECK(check.check(gpu, P, 0, 2, 4) == HangVerdict::Progress);
  // It stands still and the registers too (all zero, as the empty snapshot): hung.
  CHECK(check.check(gpu, 2 * P, 0, 2, 4) == HangVerdict::Hung);
  // Wrap-safe: seqnos across 2^32.
  check.restart(0, 0, 0xFFFFFFFE);
  CHECK(check.check(gpu, P, 0, 0xFFFFFFFF, 1) == HangVerdict::Progress);
  CHECK(check.check(gpu, 2 * P, 0, 1, 1) == HangVerdict::Idle);       // moved and caught up
  CHECK(check.check(gpu, 3 * P, 0, 1, 1) == HangVerdict::Idle);
}

void test_each_register_extends() {
  const uint32_t registers[] = {reg::kCpIb1Base, reg::kCpIb1BaseHi, reg::kCpIb1Bufsz, reg::kCpIb2Base, reg::kCpIb2BaseHi, reg::kCpIb2Bufsz,
                                reg::kRbbmPerfctrSp0Lo, reg::kRbbmPerfctrSp0Hi};
  for (uint32_t r : registers) {
    RegisterModel gpu("gpu", kSpace);
    AdrenoA5xxHangCheck check;
    check.restart(0, 0, 3);
    uint64_t now = 0;
    for (uint32_t i = 1; i <= kHangProgressPeriods; ++i) {
      gpu.poke(reg::byte(r), i);   // the register moved since the last check
      now += P;
      CHECK(check.check(gpu, now, 0, 3, 7) == HangVerdict::Working);
      CHECK(check.extra_periods() == i);
    }
    gpu.poke(reg::byte(r), 100);   // still moving, but 3 extra periods are the limit
    now += P;
    CHECK(check.check(gpu, now, 0, 3, 7) == HangVerdict::Hung);
  }
  // Moving and then stopping: hung at the first period without a change.
  RegisterModel gpu("gpu", kSpace);
  AdrenoA5xxHangCheck check;
  check.restart(0, 0, 3);
  gpu.poke(reg::byte(reg::kCpIb1Bufsz), 40);
  CHECK(check.check(gpu, P, 0, 3, 7) == HangVerdict::Working);
  CHECK(check.check(gpu, 2 * P, 0, 3, 7) == HangVerdict::Hung);
  // The fence moving again resets the extra periods.
  check.restart(0, 0, 3);
  gpu.poke(reg::byte(reg::kCpIb1Bufsz), 41);
  CHECK(check.check(gpu, P, 0, 3, 7) == HangVerdict::Working);
  CHECK(check.check(gpu, 2 * P, 0, 4, 7) == HangVerdict::Progress);
  CHECK(check.extra_periods() == 0);
  // A different current ring counts as progress.
  CHECK(check.check(gpu, 3 * P, 1, 4, 7) == HangVerdict::Progress);
}

void test_scratch_and_soft_reset() {
  RegisterModel gpu("gpu", kSpace);
  for (uint32_t i = 0; i < kScratchRegisters; ++i) gpu.poke(reg::byte(reg::kCpScratchReg + i), 0x100 + i);
  uint32_t scratch[kScratchRegisters] = {};
  read_scratch(gpu, scratch);
  for (uint32_t i = 0; i < kScratchRegisters; ++i) CHECK(scratch[i] == 0x100 + i);
  soft_reset(gpu);
  CHECK(gpu.wrote_exactly({{reg::byte(reg::kRbbmSwResetCmd), 1}, {reg::byte(reg::kRbbmSwResetCmd), 0}}));
  CHECK(gpu.read_count(reg::byte(reg::kRbbmSwResetCmd)) == 1);
  CHECK(reg::kRbbmSwResetCmd == 0x0043);
}

}  // namespace

int main() {
  test_period_and_idle();
  test_fence_progress_then_hang();
  test_each_register_extends();
  test_scratch_and_soft_reset();
  if (g_failed) {
    printf("AdrenoA5xxHangTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxHangTest: all passed\n");
  return 0;
}
