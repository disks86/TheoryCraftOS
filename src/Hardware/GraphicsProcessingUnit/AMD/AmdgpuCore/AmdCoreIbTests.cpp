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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIbTests.hpp"

namespace hardware::amd_core {

namespace {
constexpr uint32_t kMinIbWords = 16;
constexpr uint8_t state_of(IbTestsState s) { return static_cast<uint8_t>(s); }
}  // namespace

AmdCoreIbTests::AmdCoreIbTests(ArrayView<const IbTestRing> rings, ArrayView<uint32_t> ib, uint64_t ib_address,
                               const IbTestContext& context, driver::ITimeSource& time)
    : rings_(rings), ib_(ib), ib_address_(ib_address), context_(context), time_(time) {
  bool ok = rings.size() <= kMaxRings && ib.size() >= kMinIbWords && (ib_address & 31) == 0;
  for (const IbTestRing& r : rings) {
    if (!r.ring) [[unlikely]] {
      ok = false;
      continue;
    }
    const RingType type = r.ring->type();
    const bool no_test = type == RingType::kKiq || type == RingType::kMes;
    const bool kind_ok = r.kind == IbTestRing::Kind::kEngine ? r.engine != nullptr : r.fences != nullptr;
    const bool matches = r.kind == IbTestRing::Kind::kPm4    ? (type == RingType::kGfx || type == RingType::kCompute)
                         : r.kind == IbTestRing::Kind::kSdma ? (type == RingType::kSdma || type == RingType::kSdmaPage)
                                                             : (type == RingType::kVideo || type == RingType::kJpeg);
    ok = ok && !no_test && kind_ok && matches;
  }
  valid_ = ok;
  count_ = ok ? static_cast<uint32_t>(rings.size()) : 0;
  for (RingTestResult& r : results_) r = RingTestResult::kPassed;
}

bool AmdCoreIbTests::claim(uint8_t from) {
  uint8_t expected = from;
  return __atomic_compare_exchange_n(&state_, &expected, state_of(IbTestsState::kRunning), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

void AmdCoreIbTests::arm() {
  if (!valid_) [[unlikely]] return;
  __atomic_store_n(&due_us_, time_.now_us() + kDelayUs, __ATOMIC_RELEASE);
  uint8_t s = __atomic_load_n(&state_, __ATOMIC_ACQUIRE);
  // A run in progress keeps its state; it is not re-armed under it.
  while (s != state_of(IbTestsState::kRunning) &&
         !__atomic_compare_exchange_n(&state_, &s, state_of(IbTestsState::kArmed), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
  }
}

void AmdCoreIbTests::cancel() {
  uint8_t expected = state_of(IbTestsState::kArmed);
  (void)__atomic_compare_exchange_n(&state_, &expected, state_of(IbTestsState::kIdle), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

uint64_t AmdCoreIbTests::due_in_us() const {
  if (state() != IbTestsState::kArmed) return 0;
  const uint64_t due = __atomic_load_n(&due_us_, __ATOMIC_ACQUIRE);
  const uint64_t now = time_.now_us();
  return now >= due ? 0 : due - now;
}

bool AmdCoreIbTests::poll() {
  if (state() != IbTestsState::kArmed || time_.now_us() < __atomic_load_n(&due_us_, __ATOMIC_ACQUIRE)) return false;
  if (!claim(state_of(IbTestsState::kArmed))) return false;
  run();
  return true;
}

bool AmdCoreIbTests::run_now() {
  if (!valid_) [[unlikely]] return false;
  for (;;) {
    const uint8_t s = __atomic_load_n(&state_, __ATOMIC_ACQUIRE);
    if (s == state_of(IbTestsState::kRunning)) return false;
    if (claim(s)) break;
  }
  run();
  return true;
}

void AmdCoreIbTests::run() {
  uint32_t failures = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    const IbTestRing& r = rings_[i];
    AmdCoreRing& ring = *r.ring;
    RingTestResult result = RingTestResult::kPassed;
    if (!ring.ready()) {
      result = RingTestResult::kNotReady;   // a ring that already failed its ring test is not tested again
    } else {
      const uint32_t timeout = ib_test_timeout_ms(ring.type(), context_.xgmi_hive, context_.sriov_runtime, context_.virtual_function);
      switch (r.kind) {
        case IbTestRing::Kind::kPm4: result = ib_test_pm4(ring, *r.fences, r.cp, ib_, ib_address_, timeout); break;
        case IbTestRing::Kind::kSdma: result = ib_test_sdma(ring, *r.fences, r.sdma, ib_, ib_address_, timeout); break;
        case IbTestRing::Kind::kEngine: result = r.engine->ib_test(timeout); break;
      }
    }
    results_[i] = result;
    if (result != RingTestResult::kPassed) [[unlikely]] {
      ring.set_ready(false);   // 10.10: a failing ring is marked not ready, whatever the cause
      ++failures;
    }
  }
  __atomic_store_n(&failures_, failures, __ATOMIC_RELEASE);
  __atomic_store_n(&state_, state_of(IbTestsState::kDone), __ATOMIC_RELEASE);
}

}  // namespace hardware::amd_core
