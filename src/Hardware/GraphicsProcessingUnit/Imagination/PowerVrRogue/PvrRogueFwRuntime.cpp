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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"

namespace hardware::pvr_rogue {

using namespace fwif;

namespace {
inline void full_barrier() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
inline void write_barrier() { __atomic_thread_fence(__ATOMIC_RELEASE); }
}  // namespace

const char* fw_status_name(FwStatus status) {
  switch (status) {
    case FwStatus::Ok: return "ok";
    case FwStatus::NotRunning: return "firmware not running";
    case FwStatus::Busy: return "kernel CCB full";
    case FwStatus::TimedOut: return "firmware did not answer";
    case FwStatus::BadSlot: return "bad kernel CCB slot";
    case FwStatus::NotCreated: return "firmware objects missing";
  }
  return "unknown";
}

FwStatus PvrRogueFwRuntime::wait_for_boot() {
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  const uint64_t start = time_.now_us();
  for (;;) {
    poll_();
    if (objects_.sysinit().read(RogueFwifSysinit::firmware_started) != 0) {
      __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
      return FwStatus::Ok;
    }
    if (time_.now_us() - start >= kFirmwareBootTimeoutUs) [[unlikely]] break;
    time_.delay_us(kBootPollUs);
  }
  // One last look after the timeout (as every poll of section 6).
  if (objects_.sysinit().read(RogueFwifSysinit::firmware_started) != 0) {
    __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
    return FwStatus::Ok;
  }
  return FwStatus::TimedOut;
}

bool PvrRogueFwRuntime::reserve_slot(uint32_t* write_offset) {
  const PvrRogueFwObject& ctl = objects_.kccb_ctl();
  const uint32_t mask = kccb::kSlots - 1;
  const uint64_t start = time_.now_us();
  for (uint32_t tries = 1;; ++tries) {
    const uint32_t write = ctl.read32(RogueFwifCcbCtl::write_offset.offset) & mask;
    const uint32_t read = ctl.read32(RogueFwifCcbCtl::read_offset.offset) & mask;
    if (((write + 1) & mask) != read) {
      *write_offset = write;
      return true;
    }
    if (tries >= kKccbBusyMinTries && time_.now_us() - start >= kKccbBusyTimeoutUs) [[unlikely]] return false;
    poll_();
    time_.delay_us(kKccbBusyRetryUs);
  }
}

FwStatus PvrRogueFwRuntime::send(const FwCommand& command, uint32_t* slot) {
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  if (!running()) [[unlikely]] return FwStatus::NotRunning;
  kernel::ScopedMutex guard(kccb_mutex_);
  uint32_t write = 0;
  if (!reserve_slot(&write)) [[unlikely]] return FwStatus::Busy;
  if (!objects_.kccb().copy_in(uint64_t{write} * RogueFwifKccbCmd::kSize, command.bytes())) [[unlikely]] return FwStatus::BadSlot;
  objects_.kccb_rtn().write32(write * 4, 0);
  full_barrier();
  objects_.kccb_ctl().write32(RogueFwifCcbCtl::write_offset.offset, (write + 1) & (kccb::kSlots - 1));
  write_barrier();
  registers_.write32(reg::kMtsSchedule, 0);
  full_barrier();
  if (slot) *slot = write;
  return FwStatus::Ok;
}

FwStatus PvrRogueFwRuntime::wait(uint32_t slot, uint64_t timeout_us, uint32_t* word) {
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  if (slot >= kccb::kSlots) [[unlikely]] return FwStatus::BadSlot;
  const uint64_t start = time_.now_us();
  for (;;) {
    poll_();
    const uint32_t value = objects_.kccb_rtn().read32(slot * 4);
    if (value & kccb::kRtnExecuted) {
      if (word) *word = value;
      return FwStatus::Ok;
    }
    if (time_.now_us() - start >= timeout_us) [[unlikely]] break;
    time_.delay_us(kCommandPollUs);
  }
  const uint32_t value = objects_.kccb_rtn().read32(slot * 4);
  if (word) *word = value;
  return (value & kccb::kRtnExecuted) ? FwStatus::Ok : FwStatus::TimedOut;
}

FwStatus PvrRogueFwRuntime::send_and_wait(const FwCommand& command, uint64_t timeout_us, uint32_t* word) {
  uint32_t slot = 0;
  const FwStatus status = send(command, &slot);
  if (status != FwStatus::Ok) [[unlikely]] return status;
  return wait(slot, timeout_us, word);
}

FwStatus PvrRogueFwRuntime::flush_mmu(uint32_t flags) {
  if (flags == 0 || !running()) return FwStatus::Ok;   // nothing changed, or no firmware whose MMU caches could hold an old entry
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  objects_.mmu_sync().write32(0, 0);
  return send_and_wait(make_mmu_cache_command(flags, objects_.mmu_sync().fw_address(), 0), kCommandTimeoutUs);
}

bool PvrRogueFwRuntime::kccb_empty() const {
  if (!objects_.created()) return true;
  const PvrRogueFwObject& ctl = objects_.kccb_ctl();
  return ctl.read32(RogueFwifCcbCtl::write_offset.offset) == ctl.read32(RogueFwifCcbCtl::read_offset.offset);
}

uint32_t PvrRogueFwRuntime::kccb_commands_executed() const {
  return objects_.created() ? static_cast<uint32_t>(objects_.osdata().read(RogueFwifOsdata::kccb_cmds_executed)) : 0;
}

PowState PvrRogueFwRuntime::pow_state() const {
  return objects_.created() ? static_cast<PowState>(objects_.sysdata().read(RogueFwifSysdata::pow_state)) : PowState::Off;
}

bool PvrRogueFwRuntime::on_interrupt() {
  bool mine = false;
  // Section 14: loop while the firmware interrupt is pending, acknowledging it each time (bounded: a firmware that keeps raising it is served by the
  // thread half, which the next pass of the line reaches again).
  for (uint32_t round = 0; round < 8 && firmware_irq_pending(registers_, processor_); ++round) {
    firmware_irq_clear(registers_, processor_);
    __atomic_add_fetch(&firmware_irqs_, 1u, __ATOMIC_ACQ_REL);
    mine = true;
  }
  if (safety_events_ && safety_irq_pending(registers_)) {
    const SafetyEvents events = handle_safety_events(registers_);
    __atomic_or_fetch(&safety_seen_, events.events, __ATOMIC_RELAXED);
    __atomic_or_fetch(&fault_fw_seen_, events.fault_fw_status, __ATOMIC_RELAXED);
    mine = true;
  }
  return mine;
}

void PvrRogueFwRuntime::clear_pending_interrupts() {
  firmware_irq_clear(registers_, processor_);
  if (safety_events_) {
    const SafetyEvents events = handle_safety_events(registers_);
    __atomic_or_fetch(&safety_seen_, events.events, __ATOMIC_RELAXED);
    __atomic_or_fetch(&fault_fw_seen_, events.fault_fw_status, __ATOMIC_RELAXED);
  }
}

uint32_t PvrRogueFwRuntime::drain_fwccb(IFwccbHandler& handler) {
  if (!objects_.created()) [[unlikely]] return 0;
  uint32_t handled = 0;
  kernel::ScopedMutex guard(fwccb_mutex_);
  const PvrRogueFwObject& ctl = objects_.fwccb_ctl();
  const uint32_t mask = fwccb::kSlots - 1;
  // At most one ring's worth per call: a firmware that writes faster than the host reads is served on the next interrupt.
  for (uint32_t i = 0; i < fwccb::kSlots; ++i) {
    const uint32_t read = ctl.read32(RogueFwifCcbCtl::read_offset.offset) & mask;
    const uint32_t write = ctl.read32(RogueFwifCcbCtl::write_offset.offset) & mask;
    if (read == write) break;
    FwCommand command;
    if (!objects_.fwccb().copy_out(uint64_t{read} * RogueFwifFwccbCmd::kSize, command.bytes())) [[unlikely]] break;
    full_barrier();
    ctl.write32(RogueFwifCcbCtl::read_offset.offset, (read + 1) & mask);
    if (!has_cmd_magic(command.type())) [[unlikely]] {
      __atomic_add_fetch(&dropped_, 1u, __ATOMIC_RELAXED);
      continue;
    }
    handler.on_fwccb(command);
    ++handled;
  }
  return handled;
}

}  // namespace hardware::pvr_rogue
