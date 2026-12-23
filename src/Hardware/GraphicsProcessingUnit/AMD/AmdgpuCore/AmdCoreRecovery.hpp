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

// Recovery from a hang (docs/Hardware/AMD/AmdgpuCore.md 15.2 and 15.4): the ladder a job time-out walks (soft recovery of the guilty VMID's
// waves, per-queue reset, IP soft reset, full adapter reset) and the full reset's sequence: stop the schedulers and mark the guilty job, dump
// and suspend, reset with the method of 15.3, POST, resume phase 1, the VRAM-lost check against the reset magic, firmware and the remaining
// blocks, a new magic after lost VRAM, late init, user queues and RAS, IB tests, and the schedulers restarted with the innocent jobs
// resubmitted. Other triggers (a fatal RAS error, a user request, a hung user queue) go straight to the full reset.
//
// The engine-specific steps (the SQ_CMD kill of GC 9 inside RLC safe mode, a queue reset through the MES or the KIQ, the GRBM/SRBM soft-reset
// bits) belong to the per-generation units and come in through IRecoveryPlatform; the blocks' suspend and resume go through AmdCoreBringUp.
// On an XGMI hive the platform's reset() resets every device of the domain together.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"

namespace hardware::amd_core {

enum class RecoveryTrigger : uint8_t { kJobTimeout, kRasFatal, kUserRequest, kUserQueueHang };
enum class RecoveryLevel : uint8_t { kNone, kSoftRecovery, kQueueReset, kIpSoftReset, kFullReset };
enum class RecoveryStep : uint8_t {
  kNone,
  kReset,         // the reset itself failed
  kPost,
  kResumePhase1,
  kResumeRest,
  kResetMagic,
  kLateInit,
  kIbTests,
};

class IRecoveryPlatform {
 public:
  // --- the ladder (15.2 levels 1 to 3), for the hung job's ring.
  // Soft recovery is possible on this ring (GFX/compute, not on a VF).
  virtual bool soft_recovery_possible() = 0;
  virtual void kill_guilty_waves() = 0;            // GC 9: SQ_CMD CMD 3, MODE 1, CHECK_VMID 1, VM_ID inside RLC safe mode
  virtual bool guilty_fence_signaled() = 0;
  // Per-queue reset: stop the queue's scheduler, reset the hardware queue (MES RESET or KIQ UNMAP_QUEUES with action reset), re-initialise
  // it, run its ring test, set an error on the guilty context's fences and re-emit the others. False when unsupported or failed.
  [[nodiscard]] virtual bool reset_queue() = 0;
  // IP soft reset of the hung block (GRBM/SRBM bits of the per-generation documents). False when unsupported or failed.
  [[nodiscard]] virtual bool soft_reset_ip() = 0;

  // --- the full reset (15.4).
  virtual void stop_schedulers() = 0;              // every ring of every device of the reset domain
  virtual void mark_guilty_job() = 0;
  virtual bool skip_coredump() = 0;
  virtual void dump_ip_state() = 0;
  [[nodiscard]] virtual bool reset(ResetMethod method) = 0;
  [[nodiscard]] virtual bool post() = 0;           // the ATOM asic_init of 7.5
  // The first bytes of the GART table as the CPU maps it, for the VRAM-lost check and a new magic.
  virtual ConstByteView gart_table() = 0;
  virtual void vram_lost() = 0;                    // the VRAM-lost counter reported to user mode is incremented
  virtual void restore_user_queues() = 0;
  virtual void resume_ras() = 0;
  [[nodiscard]] virtual bool run_ib_tests() = 0;   // 10.10 on every ring
  virtual void restart_schedulers(bool resubmit_innocent) = 0;

 protected:
  constexpr IRecoveryPlatform() = default;
  ~IRecoveryPlatform() = default;
};

struct RecoveryResult {
  bool recovered = false;
  RecoveryLevel level = RecoveryLevel::kNone;   // the level that recovered, or the last one tried
  RecoveryStep failed_step = RecoveryStep::kNone;
  bool vram_lost = false;
};

class AmdCoreRecovery {
 public:
  static constexpr uint64_t kSoftRecoveryUs = 10'000;   // 15.2 level 1: the fence must signal within 10 ms
  static constexpr uint64_t kSoftRecoveryPollUs = 100;

  AmdCoreRecovery(IRecoveryPlatform& platform, AmdCoreBringUp& blocks, ResetMagic& magic, driver::ITimeSource& time)
      : platform_(platform), blocks_(blocks), magic_(magic), time_(time) {}

  // Walks the ladder for a job time-out; any other trigger goes to the full reset with `method`.
  [[nodiscard]] RecoveryResult recover(RecoveryTrigger trigger, ResetMethod method);
  // Level 1 alone: true when the guilty fence signalled within 10 ms of repeated kills.
  [[nodiscard]] bool soft_recovery();
  // Level 4 alone: 15.4 steps 1 to 9.
  [[nodiscard]] RecoveryResult full_reset(ResetMethod method);

 private:
  IRecoveryPlatform& platform_;
  AmdCoreBringUp& blocks_;
  ResetMagic& magic_;
  driver::ITimeSource& time_;
};

// 10.6: the time-out handler of a ring's scheduler, walking the ladder of 15.2 through AmdCoreRecovery. Before the ladder starts, the
// timed-out job is given ENODATA (what it finishes with when soft recovery stops its waves). The platform carries the rest out on the
// schedulers: its reset_queue() sets ETIME on the guilty job (AmdCoreScheduler::set_guilty_error) and restarts the queue's scheduler
// with restart(true); the full reset's stop_schedulers() stops every scheduler of the reset domain, mark_guilty_job() clears the
// guilty error (set_guilty_error(0)) and calls mark_guilty() on the hung ring's scheduler, and restart_schedulers() calls restart().
// When the recovery fails, the scheduler is killed (ENODEV) and kDeviceLost is returned.
class AmdCoreJobTimeout final : public ISchedulerTimeout {
 public:
  AmdCoreJobTimeout(AmdCoreRecovery& recovery, ResetMethod method) : recovery_(recovery), method_(method) {}
  [[nodiscard]] TimeoutOutcome timed_out(AmdCoreScheduler& scheduler, uint64_t job, const SchedContext* context) override;
  // The method the full reset uses (15.3 decides it per device).
  void set_method(ResetMethod method) { method_ = method; }
  const RecoveryResult& last_result() const { return last_; }
  uint64_t last_job() const { return last_job_; }

 private:
  AmdCoreRecovery& recovery_;
  ResetMethod method_;
  RecoveryResult last_;
  uint64_t last_job_ = 0;
};

}  // namespace hardware::amd_core
