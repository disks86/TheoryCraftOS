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

// The PSP's mode-1 reset as the reset path sees it (docs/Hardware/AMD/Navi2x.md 15.1 "through the SMU/PSP"; FirmwarePspSmu.md 15.9).
// AmdNavi2xPsp implements it. It is an interface of its own because FirmwarePspSmu's AmdFwPsp.hpp and AmdFwSmuPower.hpp both define
// amd_fw::kMode1WaitUs, so no translation unit can include the PSP and the SMU headers together (an integration request of the status file).
#pragma once

namespace hardware::amd_navi2x {

class IPspMode1Reset {
 public:
  // C2PMSG_64 = MODE1_RST and the variant's wait. False: the PSP did not take the command (not ready, or no such service).
  [[nodiscard]] virtual bool psp_mode1_reset() = 0;

 protected:
  constexpr IPspMode1Reset() = default;
  ~IPspMode1Reset() = default;
};

}  // namespace hardware::amd_navi2x
