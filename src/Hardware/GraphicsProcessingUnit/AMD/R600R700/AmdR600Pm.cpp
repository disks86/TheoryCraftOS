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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {

namespace {

// Dpm 4: CURRENT_PROFILE_INDEX (bits 3:2 of TARGET_AND_CURRENT_PROFILE_INDEX) is the level the RV6xx sequencer runs.
constexpr uint32_t kRv6xxCurrentShift = 2;

// The RS780 display argument from the active CRTCs (Dpm 6.2 step 1: the first enabled CRTC and its rate, CRTC 0 and 60 Hz by default).
AmdR600Rs780Display rs780_display(uint32_t active_crtcs, uint32_t refresh_hz) {
  AmdR600Rs780Display display;
  display.crtc = (active_crtcs & 1) != 0 ? 0 : (active_crtcs & 2) != 0 ? 1 : 0;
  display.refresh_hz = active_crtcs != 0 && refresh_hz != 0 ? refresh_hz : 60;
  return display;
}

}  // namespace

const char* pm_state_name(AmdR600PmState state) {
  switch (state) {
    case AmdR600PmState::NotPrepared: return "not prepared";
    case AmdR600PmState::Off: return "off (dpm option)";
    case AmdR600PmState::NoEngine: return "no DPM engine";
    case AmdR600PmState::NoTable: return "no power table";
    case AmdR600PmState::NoBios: return "no ATOM DPM queries";
    case AmdR600PmState::NoRlc: return "no RLC microcode";
    case AmdR600PmState::NoSmc: return "no SMC microcode";
    case AmdR600PmState::InitFailed: return "set-up failed";
    case AmdR600PmState::Ready: return "ready";
    case AmdR600PmState::Running: return "running";
    case AmdR600PmState::EnableFailed: return "enable failed";
  }
  return "unknown";
}

AmdR600PowerManager::~AmdR600PowerManager() { release(); }

bool AmdR600PowerManager::enabled_by_option() const {
  switch (config_.dpm) {
    case AmdR600DpmOption::On: return true;
    case AmdR600DpmOption::Off: return false;
    case AmdR600DpmOption::Auto: break;
  }
  // 15.7: by default only on RV730, RV710 and RV740.
  const AmdR600Chip& chip = mmio_.chip();
  return chip.is(Family::RV730) || chip.is(Family::RV710) || chip.is(Family::RV740);
}

bool AmdR600PowerManager::running_locked() const {
  switch (engine_) {
    case AmdR600DpmEngine::Rv6xx: return rv6xx_.has_value() && rv6xx_->running();
    case AmdR600DpmEngine::Rs780: return rs780_.has_value() && rs780_->running();
    case AmdR600DpmEngine::Rv770: return rv770_.has_value() && rv770_->running();
    case AmdR600DpmEngine::None: break;
  }
  return false;
}

void AmdR600PowerManager::prepare(const AmdR600Microcode& microcode) {
  kernel::ScopedMutex guard(lock_);
  stop_locked();
  rv6xx_.reset();
  rs780_.reset();
  rv770_.reset();
  smc_image_ = ConstByteView();
  dpm_status_ = AmdR600DpmStatus::NotInitialised;
  current_index_ = 0;
  const AmdR600DpmEngine engine = dpm_engine(mmio_.chip());
  engine_ = AmdR600DpmEngine::None;
  if (engine == AmdR600DpmEngine::None) {
    state_ = AmdR600PmState::NoEngine;
    return;
  }
  if (!enabled_by_option()) {
    state_ = AmdR600PmState::Off;
    return;
  }
  if (config_.table == nullptr || config_.table->count() == 0 || config_.table->engine() != engine) [[unlikely]] {
    state_ = AmdR600PmState::NoTable;
    return;
  }
  if (config_.bios == nullptr) [[unlikely]] {
    state_ = AmdR600PmState::NoBios;
    return;
  }
  if (!microcode.has_rlc()) [[unlikely]] {
    state_ = AmdR600PmState::NoRlc;
    return;
  }
  if (engine == AmdR600DpmEngine::Rv770 && !microcode.has_smc()) [[unlikely]] {
    state_ = AmdR600PmState::NoSmc;
    return;
  }
  engine_ = engine;
  const AmdR600PowerTable& table = *config_.table;
  IAmdR600DpmHost& host = *this;
  switch (engine) {
    case AmdR600DpmEngine::Rv6xx: dpm_status_ = rv6xx_.emplace(mmio_, *config_.bios, host, table, config_.rv6xx).init(); break;
    case AmdR600DpmEngine::Rs780:
      dpm_status_ = rs780_.emplace(mmio_, *config_.bios, host, table, config_.rs780_info, config_.rs780).init();
      break;
    case AmdR600DpmEngine::Rv770:
      smc_image_ = microcode.smc();
      dpm_status_ = rv770_.emplace(mmio_, smc_, *config_.bios, host, table, config_.rv770).init();
      break;
    case AmdR600DpmEngine::None: break;
  }
  current_index_ = table.boot_index();
  state_ = dpm_status_ == AmdR600DpmStatus::Ok ? AmdR600PmState::Ready : AmdR600PmState::InitFailed;
}

void AmdR600PowerManager::start() {
  kernel::ScopedMutex guard(lock_);
  if (state_ != AmdR600PmState::Ready && state_ != AmdR600PmState::EnableFailed) return;
  switch (engine_) {
    case AmdR600DpmEngine::Rv6xx:
      rv6xx_->setup_asic();
      dpm_status_ = rv6xx_->enable();
      if (dpm_status_ == AmdR600DpmStatus::Ok && active_crtcs_ != 0) rv6xx_->display_configuration(active_crtcs_);
      break;
    case AmdR600DpmEngine::Rs780: dpm_status_ = rs780_->enable(rs780_display(active_crtcs_, refresh_hz_)); break;
    case AmdR600DpmEngine::Rv770:
      rv770_->setup_asic();
      dpm_status_ = rv770_->enable(smc_image_);
      if (dpm_status_ == AmdR600DpmStatus::Ok && active_crtcs_ != 0) rv770_->display_configuration(active_crtcs_);
      break;
    case AmdR600DpmEngine::None: return;
  }
  if (dpm_status_ != AmdR600DpmStatus::Ok) [[unlikely]] {
    const AmdR600DpmStatus failure = dpm_status_;
    stop_locked();   // an enable that got part of the way is undone (the engine's disable returns at once when it never started)
    dpm_status_ = failure;
    state_ = AmdR600PmState::EnableFailed;
    return;
  }
  current_index_ = config_.table->boot_index();   // enable runs the boot state
  state_ = AmdR600PmState::Running;
}

void AmdR600PowerManager::late_start(amd_radeon::AmdRadeonIrq& irq) {
  kernel::ScopedMutex guard(lock_);
  if (state_ != AmdR600PmState::Running || !running_locked() || late_started_) return;
  irq_ = &irq;
  late_started_ = true;
  switch (engine_) {
    case AmdR600DpmEngine::Rv6xx: rv6xx_->enable_thermal_interrupt(); break;
    case AmdR600DpmEngine::Rs780: rs780_->enable_thermal_interrupt(); break;
    case AmdR600DpmEngine::Rv770: {
      // 7.9: the SMC refusing EnableThermalInterrupt leaves DPM running without the interrupt (the range is programmed).
      const AmdR600DpmStatus status = rv770_->enable_thermal_interrupt();
      if (status != AmdR600DpmStatus::Ok) [[unlikely]] dpm_status_ = status;
      break;
    }
    case AmdR600DpmEngine::None: break;
  }
}

void AmdR600PowerManager::stop_locked() {
  if (running_locked()) {
    AmdR600DpmStatus status = AmdR600DpmStatus::Ok;
    switch (engine_) {
      case AmdR600DpmEngine::Rv6xx: status = rv6xx_->disable(); break;
      case AmdR600DpmEngine::Rs780: status = rs780_->disable(); break;
      case AmdR600DpmEngine::Rv770: status = rv770_->disable(); break;
      case AmdR600DpmEngine::None: break;
    }
    dpm_status_ = status;
  }
  release_thermal_locked();
  late_started_ = false;
  if (state_ == AmdR600PmState::Running) state_ = AmdR600PmState::Ready;
}

void AmdR600PowerManager::stop() {
  kernel::ScopedMutex guard(lock_);
  stop_locked();
}

void AmdR600PowerManager::release() {
  kernel::ScopedMutex guard(lock_);
  stop_locked();
  rv6xx_.reset();
  rs780_.reset();
  rv770_.reset();
  smc_image_ = ConstByteView();
  engine_ = AmdR600DpmEngine::None;
  state_ = AmdR600PmState::NotPrepared;
  dpm_status_ = AmdR600DpmStatus::NotInitialised;
  irq_ = nullptr;
}

AmdR600DpmStatus AmdR600PowerManager::set_state(uint32_t index) {
  kernel::ScopedMutex guard(lock_);
  if (state_ != AmdR600PmState::Running || !running_locked()) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  if (index >= config_.table->count()) [[unlikely]] return AmdR600DpmStatus::BadState;
  const AmdR600PowerState& next = config_.table->state(index);
  AmdR600DpmStatus status = AmdR600DpmStatus::Ok;
  switch (engine_) {
    case AmdR600DpmEngine::Rv6xx: status = rv6xx_->set_state(next); break;
    case AmdR600DpmEngine::Rs780: status = rs780_->set_state(next, rs780_display(active_crtcs_, refresh_hz_)); break;
    case AmdR600DpmEngine::Rv770: status = rv770_->set_state(next); break;
    case AmdR600DpmEngine::None: return AmdR600DpmStatus::NotRunning;
  }
  if (status == AmdR600DpmStatus::Ok) current_index_ = index;
  return status;
}

AmdR600DpmStatus AmdR600PowerManager::force_level(AmdR600ForcedLevel level) {
  kernel::ScopedMutex guard(lock_);
  if (state_ != AmdR600PmState::Running || !running_locked()) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  switch (engine_) {
    case AmdR600DpmEngine::Rv6xx: return rv6xx_->force_level(level);
    case AmdR600DpmEngine::Rv770: return rv770_->force_level(level);
    case AmdR600DpmEngine::Rs780: return AmdR600DpmStatus::WrongEngine;   // 6.3 has no forced levels
    case AmdR600DpmEngine::None: break;
  }
  return AmdR600DpmStatus::NotRunning;
}

void AmdR600PowerManager::display_configuration(uint32_t active_crtcs, uint32_t refresh_hz) {
  kernel::ScopedMutex guard(lock_);
  active_crtcs_ = active_crtcs & 3;
  refresh_hz_ = refresh_hz;
  if (state_ != AmdR600PmState::Running || !running_locked()) return;   // remembered for the next start()
  switch (engine_) {
    case AmdR600DpmEngine::Rv6xx: rv6xx_->display_configuration(active_crtcs_); break;
    case AmdR600DpmEngine::Rs780: rs780_->display_configuration(rs780_display(active_crtcs_, refresh_hz_)); break;
    case AmdR600DpmEngine::Rv770: rv770_->display_configuration(active_crtcs_); break;
    case AmdR600DpmEngine::None: break;
  }
}

bool AmdR600PowerManager::current_clocks(uint32_t* sclk, uint32_t* mclk) {
  kernel::ScopedMutex guard(lock_);
  if (state_ != AmdR600PmState::Running || !running_locked()) return false;
  switch (engine_) {
    case AmdR600DpmEngine::Rv770: return rv770_->current_clocks(sclk, mclk);
    case AmdR600DpmEngine::Rs780: {
      const uint32_t engine_clock = rs780_->current_engine_clock();
      if (engine_clock == 0) [[unlikely]] return false;
      *sclk = engine_clock;
      *mclk = 0;
      return true;
    }
    case AmdR600DpmEngine::Rv6xx: {
      const uint32_t level = (mmio_.read(r6::kTargetAndCurrentProfileIndex) >> kRv6xxCurrentShift) & 3;
      if (level >= kDpmLevels) [[unlikely]] return false;   // the context-switch slot: no level of the state
      const AmdR600PowerLevel& l = rv6xx_->current().levels[level];
      *sclk = l.sclk;
      *mclk = l.mclk;
      return true;
    }
    case AmdR600DpmEngine::None: break;
  }
  return false;
}

AmdR600PmState AmdR600PowerManager::state() const {
  kernel::ScopedMutex guard(lock_);
  return state_;
}

AmdR600DpmStatus AmdR600PowerManager::dpm_status() const {
  kernel::ScopedMutex guard(lock_);
  return dpm_status_;
}

uint32_t AmdR600PowerManager::current_index() const {
  kernel::ScopedMutex guard(lock_);
  return current_index_;
}

bool AmdR600PowerManager::thermal_interrupt_on() const {
  kernel::ScopedMutex guard(lock_);
  return thermal_;
}

// IAmdR600DpmHost: called by the engines while lock_ is held.
bool AmdR600PowerManager::set_uvd_clocks(uint32_t vclk_10khz, uint32_t dclk_10khz) {
  return config_.uvd_clocks != nullptr && config_.uvd_clocks->set_uvd_clocks(vclk_10khz, dclk_10khz);
}

// One reference on the thermal source at most: the engines turn it off in their disable whether or not it was turned on.
void AmdR600PowerManager::thermal_interrupt(bool on) {
  if (on) {
    if (thermal_ || irq_ == nullptr) return;
    irq_->get(amd_radeon::IrqSource::Thermal);
    thermal_ = true;
    return;
  }
  release_thermal_locked();
}

void AmdR600PowerManager::release_thermal_locked() {
  if (!thermal_) return;
  irq_->put(amd_radeon::IrqSource::Thermal);
  thermal_ = false;
}

}  // namespace hardware::amd_r600
