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

// The job time-out handler of the Navi 4x command-submission schedulers (docs/Hardware/AMD/Navi4x.md 15.4, 10.1; AmdgpuCore.md 10.6,
// 15.2): what happens when a job on a kernel graphics or compute ring runs past its time-out.
//
//   1. The hung ring's scheduler stops emitting and its oldest job in flight (the one that timed out) is given ETIME.
//   2. Queue level: the ring alone is reset (the MES RESET message when the firmware passes the 8.1 gate, else the register form of
//      15.4), its descriptor restored from the saved copy with the ring cleared, mapped again and ring-tested (AmdNavi4xReset).
//   3. Pipe level, when the queue reset failed: every scheduler of the other kernel rings of the same pipe stops too, the pipe is
//      reset by registers (15.4 graphics or compute pipe; only with the 8.1 register-reset gate), and every ring of the pipe restored and
//      mapped again.
//   4. On success the ring fences are completed, the jobs that were in flight behind the hung one are emitted again in order (the hung
//      one finishes with ETIME, it is never run again), every stopped scheduler resumes, and the GPU reset counter of section 17 moves
//      (as amdgpu counts a successful ring reset).
//   5. When neither level recovers the ring, the hung job's context is blamed (its karma, so the context reports a guilty reset), the
//      scheduler is killed (ENODEV for what it holds) along with the schedulers of the pipe already stopped, and the full reset of 15.4
//      (mode 1, every block initialised again from 7.2) is requested from the host. The full reset itself tears the engines down, so it
//      cannot run inside the scheduler's own time-out call: the device's owner performs it (AmdNavi4xDevice::reset_gpu()).
//
// The handler is called by AmdCoreScheduler::check_timeout() without the scheduler's lock, from whichever thread runs the schedulers;
// one recovery runs at a time (two rings timing out together are recovered one after the other).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xResetStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSubmit.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi4x {

// The most kernel rings one pipe carries (the graphics pipe has one; a compute pipe ceil(4 / 2)).
inline constexpr uint32_t kMaxRingsPerPipe = 1 + kMaxCsComputeRings;

// What the recovery asks of the engines (AmdNavi4xEngines).
class IAmdNavi4xRingRecoveryHost {
 public:
  // 15.4 queue level for the kernel ring `ring`: reset, restore, map, ring test (recover_kernel_ring).
  [[nodiscard]] virtual QueueResetStatus recovery_reset_queue(AmdNavi4xCpRing& ring) = 0;
  // The kernel rings sharing `ring`'s pipe, `ring` itself included; the count written to `out` (0: not a kernel ring of the engines).
  virtual uint32_t recovery_pipe_rings(const AmdNavi4xCpRing& ring, ArrayView<AmdNavi4xCpRing*> out) = 0;
  // 15.4 pipe level for the pipe of `ring` (recover_gfx_pipe / recover_compute_pipe): kUnsupported without the register-reset gate.
  [[nodiscard]] virtual QueueResetStatus recovery_reset_pipe(AmdNavi4xCpRing& ring) = 0;
  // A ring was recovered (section 17 GPU_RESET_COUNTER).
  virtual void recovery_succeeded() = 0;
  // Neither level recovered it: the full reset of 15.4 is needed.
  virtual void recovery_failed() = 0;

 protected:
  constexpr IAmdNavi4xRingRecoveryHost() = default;
  ~IAmdNavi4xRingRecoveryHost() = default;
};

enum class RingRecoveryLevel : uint8_t { kNone, kQueue, kPipe, kFailed };

constexpr const char* ring_recovery_level_name(RingRecoveryLevel level) {
  switch (level) {
    case RingRecoveryLevel::kNone: return "none";
    case RingRecoveryLevel::kQueue: return "queue reset";
    case RingRecoveryLevel::kPipe: return "pipe reset";
    case RingRecoveryLevel::kFailed: return "full reset needed";
  }
  return "unknown";
}

// The last recovery, for diagnostics and the tests.
struct RingRecoveryResult {
  RingRecoveryLevel level = RingRecoveryLevel::kNone;
  QueueResetStatus queue = QueueResetStatus::kOk;   // the queue-level outcome
  QueueResetStatus pipe = QueueResetStatus::kOk;    // the pipe-level outcome (kOk when not tried)
  uint32_t ring_id = 0;                             // the CS ring id (0 graphics, 1 + n compute ring n)
  uint64_t job = 0;                                 // the job that timed out
};

class AmdNavi4xRingRecovery final : public amd_core::ISchedulerTimeout {
 public:
  AmdNavi4xRingRecovery(AmdNavi4xCsDevice& cs, IAmdNavi4xRingRecoveryHost& host) : cs_(cs), host_(host) {}
  AmdNavi4xRingRecovery(const AmdNavi4xRingRecovery&) = delete;
  AmdNavi4xRingRecovery& operator=(const AmdNavi4xRingRecovery&) = delete;

  [[nodiscard]] amd_core::TimeoutOutcome timed_out(amd_core::AmdCoreScheduler& scheduler, uint64_t job,
                                                   const amd_core::SchedContext* context) override;

  RingRecoveryResult last() const;
  uint32_t queue_recoveries() const { return __atomic_load_n(&queue_recoveries_, __ATOMIC_RELAXED); }
  uint32_t pipe_recoveries() const { return __atomic_load_n(&pipe_recoveries_, __ATOMIC_RELAXED); }
  uint32_t failures() const { return __atomic_load_n(&failures_, __ATOMIC_RELAXED); }

 private:
  // The CS index of the scheduler driving `ring` (absent: none).
  [[nodiscard]] Optional<uint32_t> index_of_ring(const AmdNavi4xCpRing* ring) const;
  [[nodiscard]] Optional<uint32_t> index_of_scheduler(const amd_core::AmdCoreScheduler& scheduler) const;
  [[nodiscard]] amd_core::TimeoutOutcome fail(amd_core::AmdCoreScheduler& scheduler, ArrayView<amd_core::AmdCoreScheduler* const> stopped,
                                              RingRecoveryResult& result);

  AmdNavi4xCsDevice& cs_;
  IAmdNavi4xRingRecoveryHost& host_;
  mutable kernel::Mutex lock_;   // one recovery at a time; guards last_
  RingRecoveryResult last_;
  uint32_t queue_recoveries_ = 0, pipe_recoveries_ = 0, failures_ = 0;
};

}  // namespace hardware::amd_navi4x
