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

// The PSP block of the GFX10.3 bring-up (docs/Hardware/AMD/Navi2x.md 7.1 step 4, 8, 18 item 5) as the bring-up sees it.
//
// The PSP block lives in its own files (AmdNavi2xPspBlock) behind this interface because FirmwarePspSmu's AmdFwPsp.hpp and
// AmdFwSmuPower.hpp both define amd_fw::kMode1WaitUs, so no file may include both the PSP's and the SMU's headers; the bring-up, which
// holds the SMU, reaches the PSP only through this header (integration request in docs/Hardware/Status/AMD/Navi2x.md).
#pragma once
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"

namespace hardware::amd_navi2x {

class IAmdNavi2xPspBlock : public amd_core::IAmdBlock {
 public:
  // Before the sequencer's suspend or resume: whether the transition is S0ix (15.7: the PSP is then neither suspended nor loaded again).
  virtual void set_s0ix(bool s0ix) = 0;
  // The firmware is in place (set by hardware init and resume, cleared by suspend and hardware fini).
  virtual bool loaded() const = 0;
  // The last load put the SMU image in (FirmwarePspSmu.md 7.2 step 11).
  virtual bool smu_image_loaded() const = 0;
  // The function the PSP request describes (a virtual function's PSP skips what the host loads).
  virtual bool for_virtual_function() const = 0;

 protected:
  constexpr IAmdNavi2xPspBlock() = default;
  ~IAmdNavi2xPspBlock() = default;
};

}  // namespace hardware::amd_navi2x
