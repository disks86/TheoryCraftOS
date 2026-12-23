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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Pcode.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

const char* pcode_status_name(PcodeStatus status) {
  switch (status) {
    case PcodeStatus::Ok: return "ok";
    case PcodeStatus::Busy: return "mailbox busy";
    case PcodeStatus::Timeout: return "timed out";
    case PcodeStatus::Dead: return "mailbox reads all-ones";
    case PcodeStatus::IllegalCommand: return "illegal command";
    case PcodeStatus::PcodeTimedOut: return "pcode timed out";
    case PcodeStatus::IllegalData: return "illegal data";
    case PcodeStatus::IllegalSubcommand: return "illegal sub-command";
    case PcodeStatus::Locked: return "locked";
    case PcodeStatus::FrequencyOutOfRange: return "GT frequency ratio out of range";
    case PcodeStatus::Rejected: return "rejected";
    case PcodeStatus::UnknownError: return "unknown pcode error";
  }
  return "?";
}

PcodeStatus pcode_error(uint32_t code) {
  switch (code & reg::kPcodeErrorMask) {
    case reg::kPcodeSuccess: return PcodeStatus::Ok;
    case reg::kPcodeIllegalCmd: return PcodeStatus::IllegalCommand;
    case reg::kPcodeTimeout: return PcodeStatus::PcodeTimedOut;
    case reg::kPcodeIllegalData: return PcodeStatus::IllegalData;
    case reg::kPcodeIllegalSubcommand: return PcodeStatus::IllegalSubcommand;
    case reg::kPcodeLocked: return PcodeStatus::Locked;
    case reg::kPcodeGtRatioOutOfRange: return PcodeStatus::FrequencyOutOfRange;
    case reg::kPcodeRejected: return PcodeStatus::Rejected;
    default: return PcodeStatus::UnknownError;
  }
}

PcodeStatus IntelXe2Pcode::run(const PcodeCommand& command, PcodeReply* reply, uint64_t timeout_us) {
  kernel::ScopedMutex lock(mutex_);
  return run_locked(command, reply, timeout_us);
}

PcodeStatus IntelXe2Pcode::run_locked(const PcodeCommand& command, PcodeReply* reply, uint64_t timeout_us) {
  const uint32_t idle = mmio_.read32(reg::kPcodeMailbox);
  if (idle == 0xFFFFFFFFu) [[unlikely]] return PcodeStatus::Dead;
  if ((idle & reg::kPcodeReady) != 0) [[unlikely]] return PcodeStatus::Busy;
  mmio_.write32(reg::kPcodeData0, command.data0);
  mmio_.write32(reg::kPcodeData1, command.data1);
  mmio_.write32(reg::kPcodeMailbox, reg::kPcodeReady | reg::kPcodeMbParam2.place(command.param2) |
                                        reg::kPcodeMbParam1.place(command.param1) | reg::kPcodeMbCommand.place(command.command));
  __atomic_add_fetch(&commands_sent_, 1u, __ATOMIC_RELAXED);
  uint32_t done = 0;
  if (!mmio_.wait_for(reg::kPcodeMailbox, reg::kPcodeReady, 0, time_, timeout_us, &done)) [[unlikely]] {
    return done == 0xFFFFFFFFu ? PcodeStatus::Dead : PcodeStatus::Timeout;
  }
  if (reply != nullptr) {
    reply->data0 = mmio_.read32(reg::kPcodeData0);
    reply->data1 = mmio_.read32(reg::kPcodeData1);
  }
  return pcode_error(done);
}

PcodeStatus IntelXe2Pcode::loop_locked(const PcodeCommand& command, uint32_t mask, uint32_t expected, uint64_t budget_us,
                                       bool doubling, PcodeReply* reply) {
  const uint64_t start = time_.now_us();
  uint64_t pause = doubling ? kFirstPauseUs : kBusyWaitStepUs;
  for (;;) {
    PcodeReply r;
    const PcodeStatus status = run_locked(command, &r, kTryTimeoutUs);
    if (status == PcodeStatus::Dead) [[unlikely]] return status;
    if (status == PcodeStatus::Ok && (r.data0 & mask) == expected) {
      if (reply != nullptr) *reply = r;
      return PcodeStatus::Ok;
    }
    if (reply != nullptr) *reply = r;
    const uint64_t elapsed = time_.now_us() - start;
    if (elapsed >= budget_us) return PcodeStatus::Timeout;
    const uint64_t left = budget_us - elapsed;
    time_.delay_us(pause < left ? pause : left);
    if (doubling) pause = pause < kMaxPauseUs / 2 ? pause * 2 : kMaxPauseUs;
  }
}

PcodeStatus IntelXe2Pcode::request_and_wait(const PcodeCommand& command, uint32_t mask, uint32_t expected, uint64_t base_us,
                                            PcodeReply* reply) {
  kernel::ScopedMutex lock(mutex_);
  const PcodeStatus first = loop_locked(command, mask, expected, base_us, true, reply);
  if (first != PcodeStatus::Timeout) return first;
  // 6.5: pcode may answer only after a queued request, so one more loop, polling every 10 us.
  return loop_locked(command, mask, expected, kRequestBusyWaitUs, false, reply);
}

PcodeStatus IntelXe2Pcode::wait_discrete_ready(uint64_t timeout_us, bool* link_downgrade) {
  PcodeCommand command;
  command.command = pcode::kDiscreteStatus;
  command.param1 = pcode::kDiscreteGetInitStatus;
  PcodeReply reply;
  kernel::ScopedMutex lock(mutex_);
  const PcodeStatus status =
      loop_locked(command, pcode::kDiscreteInitComplete, pcode::kDiscreteInitComplete, timeout_us, true, &reply);
  if (link_downgrade != nullptr) *link_downgrade = (reply.data0 & pcode::kDiscreteLinkDowngrade) != 0;
  return status;
}

PcodeScratch decode_scratch(uint32_t word0) {
  PcodeScratch s;
  s.words[0] = word0;
  s.boot_code = static_cast<uint8_t>(reg::kBootStatus.take(word0));
  s.boot = s.boot_code == reg::kCriticalFailure      ? BootStatus::CriticalFailure
           : s.boot_code == reg::kNonCriticalFailure ? BootStatus::NonCriticalFailure
                                                     : BootStatus::NoFailure;
  s.breadcrumb_version = static_cast<uint8_t>(reg::kBreadcrumbVersion.take(word0));
  s.fdo_mode = (word0 & reg::kFdoMode) != 0;
  s.history = (word0 & reg::kHistoryTracking) != 0;
  s.overflow = (word0 & reg::kOverflowSupport) != 0;
  s.auxinfo = (word0 & reg::kAuxinfoSupport) != 0;
  return s;
}

PcodeScratch read_scratch(IntelXe2Mmio& mmio) {
  PcodeScratch s = decode_scratch(mmio.read32(reg::kPcodeScratch));
  if (s.history) s.words[1] = mmio.read32(reg::kPcodeScratch + 1 * reg::kPcodeScratchStride);
  if (s.overflow) s.words[2] = mmio.read32(reg::kPcodeScratch + 2 * reg::kPcodeScratchStride);
  if (s.auxinfo) {
    for (uint32_t n = 3; n < 8; ++n) s.words[n] = mmio.read32(reg::kPcodeScratch + n * reg::kPcodeScratchStride);
  }
  return s;
}

SurvivabilityDecision decide_survivability(bool pcode_ready, const PcodeScratch& scratch, bool forced, bool virtual_function) {
  if (virtual_function) return pcode_ready ? SurvivabilityDecision::Normal : SurvivabilityDecision::FailProbe;
  const bool failure = scratch.boot != BootStatus::NoFailure;
  if (failure) {
    // Breadcrumb version below 2: a critical failure cannot be recovered by the driver.
    if (scratch.boot == BootStatus::CriticalFailure && scratch.breadcrumb_version < 2) return SurvivabilityDecision::FailProbe;
    return SurvivabilityDecision::Enter;
  }
  if (forced) return SurvivabilityDecision::Enter;
  return pcode_ready ? SurvivabilityDecision::Normal : SurvivabilityDecision::FailProbe;
}

bool pcie_link_downgrade_capable(IntelXe2Mmio& mmio) {
  return reg::kLinkDowngrade.take(mmio.read32(reg::kBmgPcieCap)) == reg::kDowngradeCapable;
}

}  // namespace hardware::intel_xe2
