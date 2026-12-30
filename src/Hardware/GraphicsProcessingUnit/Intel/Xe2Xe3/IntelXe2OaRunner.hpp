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
// IntelXe2Oa's batches on the GPU (docs/Hardware/Intel/Xe2Xe3.md 13.2.3 step 7: "a kernel context of the unit's engine"), over the
// GuC submission backend: one kernel queue per engine, made at the first batch for that engine on exactly that engine (its logical
// instance among the fused engines of its class on its GT, as IntelXe2Submission numbers them), the batch copied into one GGTT block
// (grown in 4 KiB steps when a batch does not fit), submitted as a GGTT batch and waited for with the job time-out of 15.4. A queue
// that was banned or killed (a hang, a GT reset that lost it, the backend's teardown) is replaced at the next batch.
//
// Batches for a stream bound to a user exec queue (13.2.4, the per-context counters) must run on that user context, whose batches live
// in its own VM; this runner does not map them there and refuses such a batch (false: IntelXe2Oa answers BatchFailed). See the status
// file (M5).
//
// Threading: one batch at a time (a mutex held across the submission and the wait); not for interrupt context.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Oa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Submission.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_xe2 {

struct Xe2OaRunnerParts {
  IntelXe2Submission* submission = nullptr;
  intel_uc::IUcGgtt* ggtt = nullptr;          // the batch block (the device's GGTT memory)
  EngineMask engines = 0;                     // the fused engines of both GTs (7.4)
  uint64_t timeout_us = kXe2JobTimeoutUs;
};

struct Xe2OaRunnerCounters {
  uint64_t batches = 0, failures = 0, queues_made = 0, queues_replaced = 0, refused_user_queue = 0;
};

class IntelXe2OaRunner final : public IXe2OaBatchRunner {
 public:
  explicit IntelXe2OaRunner(const Xe2OaRunnerParts& parts) : parts_(parts) {}
  ~IntelXe2OaRunner() override;
  IntelXe2OaRunner(const IntelXe2OaRunner&) = delete;
  IntelXe2OaRunner& operator=(const IntelXe2OaRunner&) = delete;

  // IXe2OaBatchRunner. False: a user queue (see above), an engine that is not fused or has no kernel queue (gsccs0 takes no batches),
  // an empty batch, no GGTT memory, a refused submission, or a job that failed or did not end in the time-out (its queue is killed).
  [[nodiscard]] bool run_batch(EngineId engine, uint64_t queue, ArrayView<const uint32_t> batch) override;

  // The logical instance of `engine` among the fused engines of its class on its GT. False for an engine that is not fused.
  [[nodiscard]] bool logical_instance(EngineId engine, uint32_t* out) const;
  Xe2OaRunnerCounters counters();
  // Kills every kernel queue and gives the GGTT blocks back (also done by the destructor). Before the submission backend goes.
  void release();

 private:
  [[nodiscard]] bool queue_for_locked(EngineId engine, uint64_t* token);
  void retire_locked();
  void count(uint64_t Xe2OaRunnerCounters::*field) { __atomic_add_fetch(&(counters_.*field), 1, __ATOMIC_RELAXED); }

  Xe2OaRunnerParts parts_;
  kernel::Mutex mutex_;
  uint64_t queues_[kEngineCount] = {};
  intel_uc::UcGgttAllocation memory_;
  static constexpr uint32_t kRetiredBlocks = 4;
  intel_uc::UcGgttAllocation retired_[kRetiredBlocks];   // blocks of batches that failed (see run_batch)
  uint32_t retired_count_ = 0;
  bool poisoned_ = false;
  Xe2OaRunnerCounters counters_;
};

}  // namespace hardware::intel_xe2
