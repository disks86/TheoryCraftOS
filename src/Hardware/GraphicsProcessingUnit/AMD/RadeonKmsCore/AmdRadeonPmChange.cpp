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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPmChange.hpp"

namespace hardware::amd_radeon {

const char* pm_change_status_name(PmChangeStatus status) {
  switch (status) {
    case PmChangeStatus::Ok: return "ok";
    case PmChangeStatus::Unchanged: return "unchanged";
    case PmChangeStatus::RingsBusy: return "rings not idle";
    case PmChangeStatus::NotInVblank: return "not in vertical blank";
    case PmChangeStatus::EngineFailed: return "engine clock failed";
    case PmChangeStatus::MemoryFailed: return "memory clock failed";
  }
  return "?";
}

PmClockState pm_clamp_target(const AmdRadeonChip& chip, const PmChangeRequest& request, const PmChangeLimits& limits) {
  PmClockState out = request.target;
  // Step 4: from Barts to Cayman one state serves single and multi head; with MC firmware the low and mid multi-head profiles take the
  // high profile's memory clock.
  const bool btc = chip.at_least(Family::Barts) && chip.before(Family::Aruba);   // Barts, Turks, Caicos, Cayman
  const bool multi_head_low = request.profile == PmProfileIndex::LowMh || request.profile == PmProfileIndex::MidMh;
  if (request.method == PmMethod::Profile && btc && limits.mc_firmware && multi_head_low) out.memory = request.high_mh_memory;
  // Step 3: never above the BIOS defaults (a default of 0 means the BIOS gave none).
  out.engine = limits.default_engine != 0 && out.engine > limits.default_engine ? limits.default_engine : out.engine;
  out.memory = limits.default_memory != 0 && out.memory > limits.default_memory ? limits.default_memory : out.memory;
  return out;
}

bool pm_restore_btc_defaults(const AmdRadeonChip& chip, bool mc_firmware) {
  return mc_firmware && chip.at_least(Family::Barts) && chip.before(Family::Aruba);
}

PmChangeStatus pm_change_clocks(const AmdRadeonChip& chip, IAmdRadeonPmHooks& hooks, const PmChangeRequest& request,
                                const PmChangeLimits& limits, PmClockState* current) {
  const PmClockState target = pm_clamp_target(chip, request, limits);
  const bool memory_changes = limits.memory_clock_changeable && target.memory != current->memory;
  if (target.engine == current->engine && !memory_changes && target.state == current->state && target.mode == current->mode) {
    return PmChangeStatus::Unchanged;
  }
  // Step 1.
  if (!hooks.wait_rings_idle()) [[unlikely]] return PmChangeStatus::RingsBusy;
  hooks.unmap_vram();
  // Step 2.
  const uint32_t crtcs = request.crtc_mask;
  if (crtcs != 0) {
    hooks.vblank_hold(crtcs, true);
    (void)hooks.wait_vblank(crtcs, pm_change::kVblankWaitUs);   // the profile method goes on after the 200 ms
    if (request.method == PmMethod::Dynpm && !hooks.in_vblank(crtcs)) {
      hooks.vblank_hold(crtcs, false);
      return PmChangeStatus::NotInVblank;
    }
  }
  // Step 3: voltage and the rest before raising the engine clock, after lowering it.
  PmChangeStatus status = PmChangeStatus::Ok;
  const bool misc_after = target.engine < current->engine;
  if (!misc_after) hooks.set_voltage_misc(target.state, target.mode);
  if (target.engine != current->engine) {
    if (hooks.set_engine_clock(target.engine)) {
      current->engine = target.engine;
    } else [[unlikely]] {
      status = PmChangeStatus::EngineFailed;
    }
  }
  if (status == PmChangeStatus::Ok && memory_changes) {
    if (hooks.set_memory_clock(target.memory)) {
      current->memory = target.memory;
    } else [[unlikely]] {
      status = PmChangeStatus::MemoryFailed;
    }
  }
  if (misc_after) hooks.set_voltage_misc(target.state, target.mode);
  current->state = target.state;
  current->mode = target.mode;
  // Step 5.
  hooks.bandwidth_update();
  if (crtcs != 0) hooks.vblank_hold(crtcs, false);
  return status;
}

// --- dynpm.

DynpmAction AmdRadeonDynpm::set_active_crtcs(uint32_t active, uint64_t now_us) {
  kernel::ScopedMutex guard(lock_);
  if (active > 1) {
    state_ = DynpmState::Paused;
    planned_ = DynpmAction::None;
    return DynpmAction::Default;
  }
  if (active == 0) {
    state_ = DynpmState::Minimum;
    planned_ = DynpmAction::None;
    return DynpmAction::Minimum;
  }
  const bool starting = state_ != DynpmState::Active;
  state_ = DynpmState::Active;
  if (!starting) return DynpmAction::None;
  planned_ = DynpmAction::None;
  deadline_us_ = now_us;
  return DynpmAction::Upclock;
}

DynpmAction AmdRadeonDynpm::tick(uint64_t now_us, uint32_t pending_fences, bool can_upclock, bool can_downclock) {
  kernel::ScopedMutex guard(lock_);
  if (state_ != DynpmState::Active) return DynpmAction::None;
  if (pending_fences >= pm_change::kUpclockFences) {
    if (planned_ == DynpmAction::Downclock) {
      planned_ = DynpmAction::None;   // busy again: the downclock is cancelled
    } else if (planned_ == DynpmAction::None && can_upclock) {
      planned_ = DynpmAction::Upclock;
      deadline_us_ = now_us + pm_change::kReclockDelayUs;
    }
  } else if (pending_fences == 0) {
    if (planned_ == DynpmAction::Upclock) {
      planned_ = DynpmAction::None;   // idle again: the upclock is cancelled
    } else if (planned_ == DynpmAction::None && can_downclock) {
      planned_ = DynpmAction::Downclock;
      deadline_us_ = now_us + pm_change::kReclockDelayUs;
    }
  }
  if (planned_ == DynpmAction::None || now_us < deadline_us_) return DynpmAction::None;
  const DynpmAction action = planned_;
  planned_ = DynpmAction::None;
  return action;
}

void AmdRadeonDynpm::disable() {
  kernel::ScopedMutex guard(lock_);
  state_ = DynpmState::Disabled;
  planned_ = DynpmAction::None;
}

DynpmState AmdRadeonDynpm::state() const {
  kernel::ScopedMutex guard(lock_);
  return state_;
}

DynpmAction AmdRadeonDynpm::planned() const {
  kernel::ScopedMutex guard(lock_);
  return planned_;
}

}  // namespace hardware::amd_radeon
