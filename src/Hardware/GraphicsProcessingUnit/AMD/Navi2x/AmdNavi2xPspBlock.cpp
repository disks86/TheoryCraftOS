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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPspBlock.hpp"

namespace hardware::amd_navi2x {

bool AmdNavi2xPspBlock::sw_init() {
  report_ = amd_fw::PspLoadReport();
  status_ = psp_.init(chip_, request_);
  if (status_ != PspFwStatus::kOk) [[unlikely]] return false;
  return true;
}

bool AmdNavi2xPspBlock::load(bool resume) {
  report_ = amd_fw::PspLoadReport();
  status_ = psp_.load(false, resume, &report_);
  if (status_ != PspFwStatus::kOk) [[unlikely]] return false;
  loaded_ = true;
  return true;
}

bool AmdNavi2xPspBlock::suspend() {
  // 15.7 step 3: the PSP is always-on hardware and keeps its firmware through S0ix.
  if (s0ix_ || !loaded_) return true;
  loaded_ = false;   // the ring is stopped whatever the TAs answered
  status_ = psp_.suspend();
  if (status_ != PspFwStatus::kOk) [[unlikely]] return false;
  return true;
}

bool AmdNavi2xPspBlock::resume() {
  // 15.7 step 6: skipped after an S0ix suspend that left the firmware in place.
  if (s0ix_ && loaded_) return true;
  return load(true);
}

void AmdNavi2xPspBlock::hw_fini() {
  // The teardown is the suspend of 7.2; its outcome is kept in status() and changes nothing for the rest of the teardown.
  if (!loaded_) return;
  loaded_ = false;
  status_ = psp_.suspend();
}

}  // namespace hardware::amd_navi2x
