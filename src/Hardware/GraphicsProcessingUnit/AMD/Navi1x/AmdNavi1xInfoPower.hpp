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

// INFO's SMU side (docs/Hardware/AMD/Navi1x.md 17 over 15.6) on AmdNavi1xPower:
//
//   - DPM is on while the SMU runs;
//   - GPU_TEMP: the metrics table's edge temperature in millidegrees;
//   - STABLE_PSTATE_GFX_SCLK / _MCLK: the profiling clocks of 15.6 (1300 and 625 MHz), PEAK_PSTATE_GFX_SCLK: the peak graphics clock of
//     15.6 by PCI revision (none on Cyan Skillfish), PEAK_PSTATE_GFX_MCLK: the highest memory DPM level; all in 10 kHz units;
//   - the current clocks, load, power and voltages are EINVAL: the firmware unit's metrics reader does not expose those fields
//     (integration request R8 in the status file);
//   - the GFXOFF bracket of 15.4 around READ_MMR_REG.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPower.hpp"

namespace hardware::amd_navi1x {

class AmdNavi1xInfoPower final : public IAmdNavi1xInfoPower {
 public:
  AmdNavi1xInfoPower(AmdNavi1xPower& power, const ChipInfo& chip, uint8_t pci_revision)
      : power_(power), chip_(chip), pci_revision_(pci_revision) {}

  bool dpm_enabled() override { return power_.running(); }
  [[nodiscard]] int read_sensor(amd_core::InfoSensor sensor, uint32_t* value) override;
  [[nodiscard]] bool begin_gfx_access() override;
  void end_gfx_access() override;

 private:
  AmdNavi1xPower& power_;
  const ChipInfo& chip_;
  uint8_t pci_revision_;
};

}  // namespace hardware::amd_navi1x
