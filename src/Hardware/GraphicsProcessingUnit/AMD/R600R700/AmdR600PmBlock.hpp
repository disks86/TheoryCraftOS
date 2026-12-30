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

// The power-management steps of the R600/R700 sequence driver (docs/Hardware/AMD/R600R700.md 7.2 "Suspend order" and the resume
// paragraph): what AmdR600Asic calls, implemented by AmdR600PowerManager (AmdR600Pm.hpp, where the order is described).
#pragma once
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"

namespace hardware::amd_r600 {

// What the sequence driver (AmdR600Asic) calls; see AmdR600Pm.hpp for the order.
class IAmdR600PowerManagement {
 public:
  virtual void prepare(const AmdR600Microcode& microcode) = 0;
  virtual void start() = 0;
  // `irq`: the interrupt counts of the installed handler (the thermal source is taken there).
  virtual void late_start(amd_radeon::AmdRadeonIrq& irq) = 0;
  virtual void stop() = 0;
  virtual void release() = 0;

 protected:
  IAmdR600PowerManagement() = default;
  ~IAmdR600PowerManagement() = default;
};

// The clocks the chip runs now (section 17 CURRENT_GPU_SCLK/MCLK), in 10 kHz units; false when nothing can say (DPM does not run).
class IAmdR600ClockReadout {
 public:
  [[nodiscard]] virtual bool current_clocks(uint32_t* sclk, uint32_t* mclk) = 0;

 protected:
  IAmdR600ClockReadout() = default;
  ~IAmdR600ClockReadout() = default;
};

}  // namespace hardware::amd_r600
