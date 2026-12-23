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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSuspend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"

namespace hardware::intel_display_skl {

const char* suspend_status_name(SuspendStatus status) {
  switch (status) {
    case SuspendStatus::Ok: return "ok";
    case SuspendStatus::WrongState: return "wrong state";
    case SuspendStatus::Core: return "core";
    case SuspendStatus::Dc9: return "DC9";
    case SuspendStatus::PowerWells: return "power wells";
    case SuspendStatus::Outputs: return "outputs";
    case SuspendStatus::C10Pll: return "C10 PLL";
    case SuspendStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

bool IntelDisplaySklSuspend::dc9_supported() const {
  const bool platform = info_.version >= 11 || info_.platform == Platform::Broxton || info_.platform == Platform::GeminiLake;
  return platform && dc_caps(info_).dc9;
}

bool IntelDisplaySklSuspend::refclk_workaround() const { return workaround_applies(info_, pch_, Workaround::Wa14010685332); }

SuspendStatus IntelDisplaySklSuspend::enter_dc9() {
  if (refclk_workaround()) r_.set_bits32(reg::kSouthChicken1, reg::kSbclkRunRefclkDis.mask());
  const DcStatus status = p_.dc.enable_dc9();
  if (status != DcStatus::Ok) [[unlikely]] {
    if (refclk_workaround()) r_.clear_bits32(reg::kSouthChicken1, reg::kSbclkRunRefclkDis.mask());
    return status == DcStatus::DeviceNotAnswering ? SuspendStatus::DeviceNotAnswering : SuspendStatus::Dc9;
  }
  in_dc9_ = true;
  return SuspendStatus::Ok;
}

SuspendStatus IntelDisplaySklSuspend::leave_dc9() {
  if (refclk_workaround()) r_.clear_bits32(reg::kSouthChicken1, reg::kSbclkRunRefclkDis.mask());
  if (!dc9_supported()) return SuspendStatus::Ok;
  // Also when this driver did not enter it: the firmware may have left DC9 requested (a resume from S4 or a warm boot).
  const DcStatus status = p_.dc.disable_dc9();
  if (status != DcStatus::Ok) [[unlikely]] return status == DcStatus::DeviceNotAnswering ? SuspendStatus::DeviceNotAnswering : SuspendStatus::Dc9;
  in_dc9_ = false;
  return SuspendStatus::Ok;
}

SuspendStatus IntelDisplaySklSuspend::uninit_core() {
  const CoreStatus status = p_.core.uninit();
  // Power well 1 went down (or tried to): the DMC program memory is lost either way.
  p_.dc.set_dmc_loaded(false);
  if (status != CoreStatus::Ok) [[unlikely]] return status == CoreStatus::DeviceNotAnswering ? SuspendStatus::DeviceNotAnswering : SuspendStatus::Core;
  return SuspendStatus::Ok;
}

SuspendStatus IntelDisplaySklSuspend::init_core(const CoreInitOptions& init, CoreStatus* core_status) {
  CoreInitOptions options = init;
  options.resume = true;   // the DMC program is reloaded (8.4): it was lost with power well 1 or in DC9
  CoreInitResult result;
  const CoreStatus status = p_.core.init(options, &result);
  if (core_status) *core_status = status;
  if (status != CoreStatus::Ok) [[unlikely]] return status == CoreStatus::DeviceNotAnswering ? SuspendStatus::DeviceNotAnswering : SuspendStatus::Core;
  return SuspendStatus::Ok;
}

SuspendStatus IntelDisplaySklSuspend::suspend(const SuspendOptions& options) {
  if (state_ != State::Running) [[unlikely]] return SuspendStatus::WrongState;
  // 1.
  hooks_.disable_outputs();
  hooks_.flush_work();
  hooks_.interrupts_off();
  hooks_.type_c_early_disconnect();
  // 2. S0ix without DC9 and with the DMC: the DMC keeps the core in DC6.
  if (options.s0ix && !options.dc9_allowed && p_.dc.dmc_loaded()) {
    core_kept_ = true;
    state_ = State::Suspended;
    return SuspendStatus::Ok;
  }
  core_kept_ = false;
  const SuspendStatus uninit = uninit_core();
  state_ = State::Suspended;   // the outputs are off and the core is down whatever follows: resume() must run
  if (uninit != SuspendStatus::Ok) [[unlikely]] return uninit;
  // 3. Late: DC9.
  if (options.dc9_allowed && dc9_supported()) return enter_dc9();
  return SuspendStatus::Ok;
}

SuspendStatus IntelDisplaySklSuspend::resume(const CoreInitOptions& init, CoreStatus* core_status) {
  if (core_status) *core_status = CoreStatus::Ok;
  if (state_ != State::Suspended) [[unlikely]] return SuspendStatus::WrongState;
  if (!core_kept_) {
    // 1. Early.
    if (const SuspendStatus s = leave_dc9(); s != SuspendStatus::Ok) [[unlikely]] return s;
    if (p_.wells.sanitize() != PowerWellStatus::Ok) [[unlikely]] return SuspendStatus::PowerWells;
    if (const SuspendStatus s = init_core(init, core_status); s != SuspendStatus::Ok) [[unlikely]] return s;
  }
  core_kept_ = false;
  state_ = State::Running;
  // 2. DC states come back with the core's release of the DC-off domain.
  hooks_.interrupts_on();
  if (!hooks_.restore_outputs()) [[unlikely]] return SuspendStatus::Outputs;
  return SuspendStatus::Ok;
}

SuspendStatus IntelDisplaySklSuspend::runtime_suspend(bool pme_wakes) {
  if (state_ != State::Running) [[unlikely]] return SuspendStatus::WrongState;
  hooks_.type_c_early_disconnect();
  polling_ = !pme_wakes;
  if (polling_) hooks_.hotplug_polling(true);
  hooks_.opregion_adapter_state(true);
  const SuspendStatus uninit = uninit_core();
  state_ = State::RuntimeSuspended;
  if (uninit != SuspendStatus::Ok) [[unlikely]] return uninit;
  if (dc9_supported()) return enter_dc9();
  return SuspendStatus::Ok;
}

SuspendStatus IntelDisplaySklSuspend::runtime_resume(const CoreInitOptions& init, CoreStatus* core_status) {
  if (core_status) *core_status = CoreStatus::Ok;
  if (state_ != State::RuntimeSuspended) [[unlikely]] return SuspendStatus::WrongState;
  if (const SuspendStatus s = leave_dc9(); s != SuspendStatus::Ok) [[unlikely]] return s;
  if (const SuspendStatus s = init_core(init, core_status); s != SuspendStatus::Ok) [[unlikely]] return s;
  state_ = State::Running;
  // DC6 (or DC5 where the part has no DC6) again, when the DMC is back.
  if (p_.dc.dmc_loaded()) {
    p_.dc.set_target(dc_caps(info_).dc6 ? DcTarget::Dc6 : DcTarget::Dc5);
    const DcStatus allowed = p_.dc.allow_target();
    if (allowed == DcStatus::DeviceNotAnswering) [[unlikely]] return SuspendStatus::DeviceNotAnswering;
    // Another refusal (a power gate still on, the utility pin) leaves the DC states off, which is safe: the next release retries.
  }
  hooks_.opregion_adapter_state(false);
  if (polling_) hooks_.hotplug_polling(false);
  polling_ = false;
  // After D3 hot-plug interrupts may have been missed: the live-state check is part of interrupts_on().
  hooks_.interrupts_on();
  return SuspendStatus::Ok;
}

SuspendStatus IntelDisplaySklSuspend::display_reset(const CoreInitOptions& init, CoreStatus* core_status) {
  if (core_status) *core_status = CoreStatus::Ok;
  if (state_ != State::Running) [[unlikely]] return SuspendStatus::WrongState;
  hooks_.disable_outputs();
  hooks_.interrupts_off();
  if (p_.core.initialised()) {
    if (const SuspendStatus s = uninit_core(); s != SuspendStatus::Ok) [[unlikely]] return s;
  }
  if (const SuspendStatus s = init_core(init, core_status); s != SuspendStatus::Ok) [[unlikely]] return s;
  p_.gating.init();
  hooks_.interrupts_on();
  if (workaround_applies(info_, pch_, Workaround::Wa14022081154) && !hooks_.c10_pll_sanitize()) [[unlikely]] return SuspendStatus::C10Pll;
  if (!hooks_.restore_outputs()) [[unlikely]] return SuspendStatus::Outputs;
  return SuspendStatus::Ok;
}

void IntelDisplaySklSuspend::fifo_underrun(uint8_t pipe, IntelDisplaySklFbc* fbc) {
  if (pipe >= 4) [[unlikely]] return;
  __atomic_fetch_add(&underruns_[pipe], 1u, __ATOMIC_RELAXED);
  if (fbc) fbc->underrun();
}

}  // namespace hardware::intel_display_skl
