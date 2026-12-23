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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRecovery.hpp"

namespace hardware::amd_core {

bool AmdCoreRecovery::soft_recovery() {
  const uint64_t deadline = time_.now_us() + kSoftRecoveryUs;
  for (;;) {
    platform_.kill_guilty_waves();
    if (platform_.guilty_fence_signaled()) return true;
    if (time_.now_us() >= deadline) return false;
    time_.delay_us(kSoftRecoveryPollUs);
  }
}

RecoveryResult AmdCoreRecovery::recover(RecoveryTrigger trigger, ResetMethod method) {
  RecoveryResult result;
  if (trigger == RecoveryTrigger::kJobTimeout) {
    if (platform_.soft_recovery_possible()) {
      result.level = RecoveryLevel::kSoftRecovery;
      if (soft_recovery()) {
        result.recovered = true;
        return result;
      }
    }
    result.level = RecoveryLevel::kQueueReset;
    if (platform_.reset_queue()) {
      result.recovered = true;
      return result;
    }
    result.level = RecoveryLevel::kIpSoftReset;
    if (platform_.soft_reset_ip()) {
      result.recovered = true;
      return result;
    }
  }
  return full_reset(method);
}

RecoveryResult AmdCoreRecovery::full_reset(ResetMethod method) {
  RecoveryResult result;
  result.level = RecoveryLevel::kFullReset;
  auto failed = [&](RecoveryStep step) {
    result.failed_step = step;
    return result;
  };
  // Steps 1 and 2.
  platform_.stop_schedulers();
  platform_.mark_guilty_job();
  if (!platform_.skip_coredump()) platform_.dump_ip_state();
  // A hung block may fail to suspend; the reset that follows is what brings it back, so a failure here does not stop the recovery.
  (void)blocks_.suspend();
  // Steps 3 and 4.
  if (!platform_.reset(method)) [[unlikely]] return failed(RecoveryStep::kReset);
  if (!platform_.post()) [[unlikely]] return failed(RecoveryStep::kPost);
  // Step 5: phase 1, then the VRAM-lost check.
  if (!blocks_.resume_phase1().ok) [[unlikely]] return failed(RecoveryStep::kResumePhase1);
  result.vram_lost = vram_lost_after_reset(method, magic_, platform_.gart_table());
  if (result.vram_lost) platform_.vram_lost();
  // Step 6: firmware, partition mode, the other blocks.
  if (!blocks_.resume_rest(true).ok) [[unlikely]] return failed(RecoveryStep::kResumeRest);
  // Step 7.
  if (result.vram_lost && !magic_.record(platform_.gart_table())) [[unlikely]] return failed(RecoveryStep::kResetMagic);
  // Step 8.
  if (!blocks_.late_init(false).ok) [[unlikely]] return failed(RecoveryStep::kLateInit);
  platform_.restore_user_queues();
  platform_.resume_ras();
  // Step 9.
  if (!platform_.run_ib_tests()) [[unlikely]] return failed(RecoveryStep::kIbTests);
  platform_.restart_schedulers(true);
  result.recovered = true;
  return result;
}

TimeoutOutcome AmdCoreJobTimeout::timed_out(AmdCoreScheduler& scheduler, uint64_t job, const SchedContext* context) {
  (void)context;   // blame is the scheduler's (mark_guilty() from the platform's full reset)
  last_job_ = job;
  scheduler.set_guilty_error(sched_err::kEnodata);
  last_ = recovery_.recover(RecoveryTrigger::kJobTimeout, method_);
  if (!last_.recovered) [[unlikely]] {
    scheduler.kill(sched_err::kEnodev);
    return TimeoutOutcome::kDeviceLost;
  }
  return TimeoutOutcome::kRecovered;
}

}  // namespace hardware::amd_core

