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

// The PSP side of the GC 11 mode-1 reset (AmdNavi3xReset.hpp), on its own because AmdFwPsp.hpp and AmdFwSmuPower.hpp cannot share a
// translation unit.
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xReset.hpp"

namespace hardware::amd_navi3x {

PspResetResult psp_mode1_reset(amd_fw::AmdFwPsp& psp) {
  const amd_fw::PspStatus status = psp.mode1_reset();
  if (status == amd_fw::PspStatus::Ok) return PspResetResult::kOk;
  return status == amd_fw::PspStatus::NotSupported ? PspResetResult::kNotSupported : PspResetResult::kFailed;
}

}  // namespace hardware::amd_navi3x
