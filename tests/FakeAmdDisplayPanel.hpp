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

// Host tests only: the backlight PWM group 1 of one power sequencer (docs/Hardware/AMD/DisplayCore.md 12.10.2) on a RegisterModel, from
// the document alone. A write of BL_ACTIVE_INT_FRAC_CNT while BL_PWM_GRP1_REG_LOCK is clear is counted in `unlocked_duty_writes` (the
// double-buffered value would take effect half-programmed); dropping the lock after such a change raises
// BL_PWM_GRP1_REG_UPDATE_PENDING, which clears `update_delay_us` later (never, with `stuck`). `duty_applied` is the duty the PWM uses.
#pragma once
#include <stdint.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdDisplayPanel {
 public:
  FakeAmdDisplayPanel(RegisterModel& mmio, hardware::amd_display::AmdDisplayRegisterMap& map, FakeDriverTime& time, uint32_t pwrseq)
      : mmio_(mmio), map_(map), time_(time), pwrseq_(pwrseq) {
    using R = hardware::amd_display::AmdDisplayReg;
    using Fd = hardware::amd_display::AmdDisplayField;
    const hardware::driver::RegisterField duty = map_.field(Fd::BlPwmCntl_BlActiveIntFracCnt);
    const hardware::driver::RegisterField lock = map_.field(Fd::BlPwmGrp1RegLock_BlPwmGrp1RegLock);
    const hardware::driver::RegisterField pending = map_.field(Fd::BlPwmGrp1RegLock_BlPwmGrp1RegUpdatePending);
    mmio_.define(at(R::BlPwmCntl)).on_write([this, duty, lock](uint64_t v) {
      const uint32_t value = duty.take(uint32_t(v));
      if (value != last_duty_) {
        if (lock.take(reg(R::BlPwmGrp1RegLock)) == 0) {
          ++unlocked_duty_writes;
          duty_applied = value;
        } else {
          changed_ = true;
        }
      }
      last_duty_ = value;
    });
    mmio_.define(at(R::BlPwmGrp1RegLock)).read_only(pending.mask()).on_write([this, lock, pending](uint64_t v) {
      if (lock.take(uint32_t(v)) != 0 || !changed_) return;
      changed_ = false;
      const uint64_t offset = at(R::BlPwmGrp1RegLock);
      mmio_.poke_bits(offset, pending.mask());
      if (stuck) return;
      const uint32_t value = last_duty_;
      time_.at(update_delay_us, [this, offset, pending, value] {
        mmio_.poke_bits(offset, 0, pending.mask());
        duty_applied = value;
      });
    });
  }

  uint32_t unlocked_duty_writes = 0;
  uint32_t duty_applied = 0;
  uint64_t update_delay_us = 40;
  bool stuck = false;

  uint64_t at(hardware::amd_display::AmdDisplayReg reg) const {
    uint64_t offset = 0;
    return map_.offset(reg, pwrseq_, &offset) ? offset : ~uint64_t{0};
  }

 private:
  uint32_t reg(hardware::amd_display::AmdDisplayReg r) const { return uint32_t(mmio_.peek(at(r))); }

  RegisterModel& mmio_;
  hardware::amd_display::AmdDisplayRegisterMap& map_;
  FakeDriverTime& time_;
  uint32_t pwrseq_;
  uint32_t last_duty_ = 0;
  bool changed_ = false;
};

}  // namespace drivertest
