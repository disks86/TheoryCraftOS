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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGt.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

const char* xelp_gt_step_name(XeLpGtStep step) {
  switch (step) {
    case XeLpGtStep::None: return "none";
    case XeLpGtStep::Pcode: return "pcode";
    case XeLpGtStep::LocalMemory: return "local memory";
    case XeLpGtStep::Forcewake: return "forcewake";
    case XeLpGtStep::Fuses: return "fuses";
    case XeLpGtStep::Reset: return "reset";
    case XeLpGtStep::InterruptsOff: return "interrupts off";
    case XeLpGtStep::Ggtt: return "ggtt";
    case XeLpGtStep::Pat: return "pat";
    case XeLpGtStep::GtWorkarounds: return "gt workarounds";
    case XeLpGtStep::Mocs: return "mocs";
    case XeLpGtStep::AddressSpaces: return "address spaces";
    case XeLpGtStep::Firmware: return "firmware";
    case XeLpGtStep::Engines: return "engines";
    case XeLpGtStep::InterruptsOn: return "interrupts on";
    case XeLpGtStep::DefaultContexts: return "default contexts";
    case XeLpGtStep::Rc6: return "rc6";
    case XeLpGtStep::Rps: return "rps";
    case XeLpGtStep::Idle: return "idle";
    case XeLpGtStep::SaveLocalMemory: return "save local memory";
    case XeLpGtStep::FirmwareSuspend: return "firmware suspend";
    case XeLpGtStep::Running: return "running";
  }
  return "?";
}

MemStatus IntelXeLpGt::fail(XeLpGtStep step, MemStatus status) {
  failed_step_ = step;
  failed_status_ = status;
  undo();
  state_ = State::Stopped;
  return status;
}

MemStatus IntelXeLpGt::run(XeLpGtStep step, MemStatus status) {
  if (status != MemStatus::Ok) [[unlikely]] return fail(step, status);
  return MemStatus::Ok;
}

void IntelXeLpGt::undo() {
  // Reverse order of the bring-up; best effort: the device may be the reason for the failure.
  if (enabled_.rps) {
    (void)steps_.disable_rps();
    enabled_.rps = false;
  }
  if (enabled_.rc6) {
    (void)steps_.disable_rc6();
    enabled_.rc6 = false;
  }
  if (enabled_.interrupts) {
    (void)steps_.disable_interrupts();
    enabled_.interrupts = false;
  }
  if (enabled_.engines) {
    steps_.stop_engines();
    enabled_.engines = false;
  }
  if (enabled_.firmware) {
    steps_.unload_firmware();
    enabled_.firmware = false;
  }
  if (enabled_.wells) {
    steps_.forcewake_release();
    enabled_.wells = false;
  }
}

MemStatus IntelXeLpGt::hold() {
  const MemStatus st = steps_.forcewake_hold();
  // A partial hold is released too.
  enabled_.wells = true;
  return st;
}

// Steps 8 to 13, the part of 7.1 that is repeated after a reset, a resume or RC6 context loss.
MemStatus IntelXeLpGt::reinit_locked() {
  MemStatus st = run(XeLpGtStep::Pat, steps_.program_pat());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = run(XeLpGtStep::GtWorkarounds, steps_.apply_gt_workarounds());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = run(XeLpGtStep::Mocs, steps_.program_mocs());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  enabled_.firmware = true;   // a partial load is undone too
  st = run(XeLpGtStep::Firmware, steps_.load_firmware(true));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  enabled_.engines = true;
  st = run(XeLpGtStep::Engines, steps_.start_engines());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  enabled_.interrupts = true;
  return run(XeLpGtStep::InterruptsOn, steps_.enable_interrupts());
}

MemStatus IntelXeLpGt::bring_up() {
  failed_step_ = XeLpGtStep::None;
  failed_status_ = MemStatus::Ok;
  enabled_ = Enabled{};
  wedged_ = false;
  reset_at_start_ = false;
  MemStatus st;
  // 2. DG1: PCODE, then local memory.
  if (steps_.dg1()) {
    st = run(XeLpGtStep::Pcode, steps_.wait_pcode());
    if (st != MemStatus::Ok) [[unlikely]] return st;
    st = run(XeLpGtStep::LocalMemory, steps_.probe_local_memory());
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  // 3. Forcewake reset, every well held from here to the end.
  st = run(XeLpGtStep::Forcewake, hold());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 4. Fuses.
  st = run(XeLpGtStep::Fuses, steps_.read_fuses());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 5. A GT the previous owner left running is reset once, after RC6 and interrupts are off.
  if (steps_.engines_running()) {
    st = run(XeLpGtStep::Rc6, steps_.disable_rc6());
    if (st != MemStatus::Ok) [[unlikely]] return st;
    st = run(XeLpGtStep::InterruptsOff, steps_.disable_interrupts());
    if (st != MemStatus::Ok) [[unlikely]] return st;
    st = run(XeLpGtStep::Reset, steps_.full_reset(false));
    if (st != MemStatus::Ok) [[unlikely]] return st;
    reset_at_start_ = true;
  }
  // 6. Interrupts masked and disabled.
  st = run(XeLpGtStep::InterruptsOff, steps_.disable_interrupts());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 7. GGTT.
  st = run(XeLpGtStep::Ggtt, steps_.setup_ggtt(false));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 8 to 10.
  st = run(XeLpGtStep::Pat, steps_.program_pat());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = run(XeLpGtStep::GtWorkarounds, steps_.apply_gt_workarounds());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = run(XeLpGtStep::Mocs, steps_.program_mocs());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 11. Firmware.
  enabled_.firmware = true;
  st = run(XeLpGtStep::Firmware, steps_.load_firmware(false));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 12. Engines.
  enabled_.engines = true;
  st = run(XeLpGtStep::Engines, steps_.start_engines());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 13. Interrupts on.
  enabled_.interrupts = true;
  st = run(XeLpGtStep::InterruptsOn, steps_.enable_interrupts());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 14. Default context images.
  st = run(XeLpGtStep::DefaultContexts, steps_.record_default_contexts());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 15. RC6, then RPS.
  enabled_.rc6 = true;
  st = run(XeLpGtStep::Rc6, steps_.enable_rc6());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  enabled_.rps = true;
  st = run(XeLpGtStep::Rps, steps_.enable_rps());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // The hold ends: RC6 may enter from now on.
  steps_.forcewake_release();
  enabled_.wells = false;
  state_ = State::Running;
  return MemStatus::Ok;
}

MemStatus IntelXeLpGt::initialize() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Stopped) [[unlikely]] return MemStatus::Busy;
  return bring_up();
}

MemStatus IntelXeLpGt::reinit_running_locked() {
  failed_step_ = XeLpGtStep::None;
  failed_status_ = MemStatus::Ok;
  // The parts of a running GT stay enabled while 8 to 13 run again; a failure takes everything down.
  enabled_.rc6 = enabled_.rps = true;
  enabled_.firmware = enabled_.engines = enabled_.interrupts = true;
  MemStatus st = run(XeLpGtStep::Forcewake, hold());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = reinit_locked();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  steps_.forcewake_release();
  enabled_.wells = false;
  return MemStatus::Ok;
}

MemStatus IntelXeLpGt::reinitialize() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  return reinit_running_locked();
}

MemStatus IntelXeLpGt::recover(bool after_hang) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  failed_step_ = XeLpGtStep::None;
  failed_status_ = MemStatus::Ok;
  enabled_.rc6 = enabled_.rps = true;
  enabled_.firmware = enabled_.engines = enabled_.interrupts = true;
  MemStatus st = run(XeLpGtStep::Forcewake, hold());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = run(XeLpGtStep::Reset, steps_.full_reset(after_hang));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  steps_.forcewake_release();
  enabled_.wells = false;
  // 15.4 step 5: section 7 from PAT onward.
  return reinit_running_locked();
}

MemStatus IntelXeLpGt::suspend(bool to_idle) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  failed_step_ = XeLpGtStep::None;
  failed_status_ = MemStatus::Ok;
  enabled_.rc6 = enabled_.rps = true;
  enabled_.firmware = enabled_.engines = enabled_.interrupts = true;
  MemStatus st = hold();
  if (st != MemStatus::Ok) [[unlikely]] {
    // Without the wells nothing can be quiesced: the GT is taken down as far as it goes and the suspend goes on (the device loses power).
    (void)fail(XeLpGtStep::Forcewake, st);
    state_ = State::Suspended;
    suspended_to_idle_ = false;
    return MemStatus::Ok;
  }
  // 1. Idle within 0.5 s, else wedged.
  if (!steps_.wait_idle(kSuspendIdleUs)) {
    steps_.wedge();
    wedged_ = true;
  }
  // DG1: local memory does not survive S3; it is saved while the engines still run. A failure fails the suspend with the GT running.
  if (!to_idle && steps_.dg1()) {
    st = steps_.save_local_memory();
    if (st != MemStatus::Ok) [[unlikely]] {
      failed_step_ = XeLpGtStep::SaveLocalMemory;
      failed_status_ = st;
      steps_.forcewake_release();
      enabled_.wells = false;
      return st;
    }
  }
  // 2. The GuC suspended (its failure is recorded; the suspend goes on: the reset below takes it down in any case).
  if (steps_.firmware_in_use()) {
    st = steps_.suspend_firmware();
    if (st != MemStatus::Ok) [[unlikely]] {
      failed_step_ = XeLpGtStep::FirmwareSuspend;
      failed_status_ = st;
    }
  }
  suspended_to_idle_ = to_idle;
  if (!to_idle) {
    // 3. RPS, then RC6 (the reverse of 15).
    (void)steps_.disable_rps();
    enabled_.rps = false;
    (void)steps_.disable_rc6();
    enabled_.rc6 = false;
    // 4. Sanitise.
    st = steps_.sanitize();
    if (st != MemStatus::Ok) [[unlikely]] {
      failed_step_ = XeLpGtStep::Reset;
      failed_status_ = st;
    }
    (void)steps_.disable_interrupts();
    enabled_.interrupts = false;
    steps_.stop_engines();
    enabled_.engines = false;
    steps_.unload_firmware();
    enabled_.firmware = false;
  }
  steps_.forcewake_release();
  enabled_.wells = false;
  state_ = State::Suspended;
  return MemStatus::Ok;
}

MemStatus IntelXeLpGt::resume_locked() {
  MemStatus st = run(XeLpGtStep::Forcewake, hold());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (suspended_to_idle_) {
    // The GT kept its state; the GuC is resumed.
    if (steps_.firmware_in_use()) {
      st = run(XeLpGtStep::FirmwareSuspend, steps_.resume_firmware());
      if (st != MemStatus::Ok) [[unlikely]] return st;
    }
    steps_.forcewake_release();
    enabled_.wells = false;
    return MemStatus::Ok;
  }
  // 1. Sanitise, always resetting the engines.
  st = run(XeLpGtStep::Reset, steps_.sanitize());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 2. RC6 off before anything else.
  st = run(XeLpGtStep::Rc6, steps_.disable_rc6());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // The interrupts as 7.1 step 6 leaves them, until step 13.
  st = run(XeLpGtStep::InterruptsOff, steps_.disable_interrupts());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 3. GGTT from the record, then section 7 from step 8: PAT, workarounds, PPGTT, GuC/HuC, MOCS.
  st = run(XeLpGtStep::Ggtt, steps_.setup_ggtt(true));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = run(XeLpGtStep::Pat, steps_.program_pat());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = run(XeLpGtStep::GtWorkarounds, steps_.apply_gt_workarounds());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = run(XeLpGtStep::AddressSpaces, steps_.restore_address_spaces());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  enabled_.firmware = true;
  st = run(XeLpGtStep::Firmware, steps_.load_firmware(true));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = run(XeLpGtStep::Mocs, steps_.program_mocs());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 4. RPS, the engines (7.3), the interrupts (7.1 step 13), RC6, the GuC resumed.
  enabled_.rps = true;
  st = run(XeLpGtStep::Rps, steps_.enable_rps());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  enabled_.engines = true;
  st = run(XeLpGtStep::Engines, steps_.start_engines());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  enabled_.interrupts = true;
  st = run(XeLpGtStep::InterruptsOn, steps_.enable_interrupts());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  enabled_.rc6 = true;
  st = run(XeLpGtStep::Rc6, steps_.enable_rc6());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (steps_.firmware_in_use()) {
    st = run(XeLpGtStep::FirmwareSuspend, steps_.resume_firmware());
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  steps_.forcewake_release();
  enabled_.wells = false;
  return MemStatus::Ok;
}

MemStatus IntelXeLpGt::resume() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Suspended) [[unlikely]] return MemStatus::NotReady;
  failed_step_ = XeLpGtStep::None;
  failed_status_ = MemStatus::Ok;
  if (suspended_to_idle_) {
    enabled_.rc6 = enabled_.rps = true;
    enabled_.firmware = enabled_.engines = enabled_.interrupts = true;
  } else {
    enabled_ = Enabled{};
  }
  wedged_ = false;
  const MemStatus st = resume_locked();
  if (st != MemStatus::Ok) [[unlikely]] return st;   // fail() has stopped the GT
  state_ = State::Running;
  return MemStatus::Ok;
}

MemStatus IntelXeLpGt::run_kernel_batch(intel_mem::EngineClass engine_class, ArrayView<const uint32_t> batch, uint64_t timeout_us) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running || wedged_) [[unlikely]] return MemStatus::NotReady;
  // The engine's registers (the execlist port, its CSB pointers) need the wells while the batch is submitted and waited for; RC6 may
  // enter again afterwards.
  const MemStatus held = steps_.forcewake_hold();
  if (held != MemStatus::Ok) [[unlikely]] {
    steps_.forcewake_release();
    return held;
  }
  const MemStatus st = steps_.run_kernel_batch(engine_class, batch, timeout_us);
  steps_.forcewake_release();
  return st;
}

MemStatus IntelXeLpGt::stop() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ == State::Stopped) [[unlikely]] return MemStatus::NotReady;
  if (state_ == State::Running || suspended_to_idle_) {
    enabled_.rc6 = enabled_.rps = true;
    enabled_.firmware = enabled_.engines = enabled_.interrupts = true;
  } else {
    enabled_ = Enabled{};
  }
  const MemStatus st = hold();
  undo();   // releases the hold as well
  state_ = State::Stopped;
  return st;
}

}  // namespace hardware::intel_xelp
