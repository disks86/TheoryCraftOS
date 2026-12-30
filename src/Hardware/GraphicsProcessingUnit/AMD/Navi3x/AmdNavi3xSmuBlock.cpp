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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSmuBlock.hpp"

namespace hardware::amd_navi3x {

bool AmdNavi3xSmuBlock::sw_init() {
  report_ = SmuReport{};
  const SmuStep step = smu_.prepare(config_.mp1, config_.apu);
  if (step != SmuStep::kNone) [[unlikely]] {
    report_.step = step;
    return false;
  }
  return true;
}

bool AmdNavi3xSmuBlock::hw_init() {
  if (smu_.running()) return true;
  return smu_.start(config_.mp1, config_.thm, config_.apu, config_.smu, &report_) == SmuStep::kNone;
}

bool AmdNavi3xSmuBlock::suspend() {
  if (!smu_.running()) return true;   // nothing started (a bring-up that stopped before this block's hardware init)
  suspend_status_ = smu_.suspend();
  return suspend_status_ == amd_fw::SmuStatus::Ok;
}

bool AmdNavi3xSmuBlock::resume() {
  if (smu_.running()) return true;
  return smu_.resume(&report_) == SmuStep::kNone;
}

}  // namespace hardware::amd_navi3x
