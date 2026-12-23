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

// The IB tests of every ring (docs/Hardware/AMD/AmdgpuCore.md 10.10) as the bring-up and the recovery run them: 7.1 step 13 runs them
// from a delayed work item 2000 ms after late init; 15.4 step 9 runs them at once after a full reset. GFX and compute rings take the PM4
// test, SDMA rings the SDMA test, video and JPEG rings the test of their engine's document (through IRingIbTest); the KIQ and the MES
// rings have no IB test. A ring whose test does not pass is marked not ready.
//
// The tests share one IB buffer and run one after another. Concurrency: arm(), cancel() and poll() may be called from any thread; one
// caller at a time runs the tests (an atomic claim), the others return at once.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_core {

// The IB test of an engine whose packets are not the core's (UVD, VCE, VCN, JPEG: their own documents).
class IRingIbTest {
 public:
  [[nodiscard]] virtual RingTestResult ib_test(uint32_t timeout_ms) = 0;

 protected:
  constexpr IRingIbTest() = default;
  ~IRingIbTest() = default;
};

struct IbTestRing {
  enum class Kind : uint8_t { kPm4, kSdma, kEngine };
  AmdCoreRing* ring = nullptr;
  AmdCoreFences* fences = nullptr;   // PM4 and SDMA
  Kind kind = Kind::kPm4;
  CpGeneration cp = CpGeneration::kGfx11;
  SdmaVersion sdma = SdmaVersion::k6;
  IRingIbTest* engine = nullptr;     // kEngine
};

struct IbTestContext {
  bool xgmi_hive = false;
  bool sriov_runtime = false;
  bool virtual_function = false;
};

enum class IbTestsState : uint8_t { kIdle, kArmed, kRunning, kDone };

class AmdCoreIbTests {
 public:
  static constexpr uint64_t kDelayUs = 2'000'000;   // 7.1 step 13
  static constexpr uint32_t kMaxRings = 64;

  // `ib` is the CPU view of a GART buffer of at least 16 words at `ib_address` (32-byte aligned, for SDMA).
  AmdCoreIbTests(ArrayView<const IbTestRing> rings, ArrayView<uint32_t> ib, uint64_t ib_address, const IbTestContext& context,
                 driver::ITimeSource& time);
  AmdCoreIbTests(const AmdCoreIbTests&) = delete;
  AmdCoreIbTests& operator=(const AmdCoreIbTests&) = delete;

  // False when a ring entry is unusable (null ring, missing fences or engine, a KIQ or MES ring, too many rings, a short IB buffer).
  bool valid() const { return valid_; }

  // 7.1 step 13: the tests become due 2000 ms from now.
  void arm();
  // Drops an armed run (suspend or teardown before it ran). A run in progress finishes.
  void cancel();
  // The delayed work item: runs the tests once they are due. Returns true when it ran them in this call.
  bool poll();
  // 15.4 step 9: runs the tests now. False when another caller is running them.
  bool run_now();

  IbTestsState state() const { return static_cast<IbTestsState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  uint32_t failures() const { return __atomic_load_n(&failures_, __ATOMIC_ACQUIRE); }
  // The result of ring `index` in the last run (kPassed before any run).
  RingTestResult result(uint32_t index) const { return index < count_ ? results_[index] : RingTestResult::kBadPacket; }
  // Microseconds until the armed run is due (0 when due or not armed): the delayed work item's sleep.
  uint64_t due_in_us() const;

 private:
  bool claim(uint8_t from);
  void run();

  ArrayView<const IbTestRing> rings_;
  ArrayView<uint32_t> ib_;
  uint64_t ib_address_;
  IbTestContext context_;
  driver::ITimeSource& time_;
  uint32_t count_ = 0;
  bool valid_ = false;
  uint8_t state_ = static_cast<uint8_t>(IbTestsState::kIdle);
  uint64_t due_us_ = 0;
  uint32_t failures_ = 0;
  RingTestResult results_[kMaxRings] = {};
};

}  // namespace hardware::amd_core
