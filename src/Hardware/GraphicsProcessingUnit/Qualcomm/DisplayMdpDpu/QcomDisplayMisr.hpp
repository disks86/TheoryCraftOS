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

// The frame CRC (MISR) of an LM or an INTF (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.5 and section 18 item 16). Both blocks share
// the MISR_CTRL layout; only the offsets and the input select differ.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace misr_reg {
inline constexpr uint32_t kFrameCountOne = 1u, kEnable = 1u << 8, kStatus = 1u << 9, kStatusClear = 1u << 10, kFreeRun = 1u << 31;
inline constexpr uint32_t kInputSelectShift = 24;
inline constexpr uint8_t kInputLm = 0, kInputIntf = 1;
}  // namespace misr_reg

enum class MisrRead : uint8_t { Signature, NotEnabled, NotReady };

// Clear status and the old signature, a write barrier, then free-running collection of one frame with `input_select`.
inline void misr_setup(driver::IRegisterSpace& space, uint32_t ctrl, uint8_t input_select) {
  space.write32(ctrl, misr_reg::kStatusClear);
  io_store_barrier();
  space.write32(ctrl, misr_reg::kFreeRun | misr_reg::kEnable | field(input_select, misr_reg::kInputSelectShift, 4) | misr_reg::kFrameCountOne);
}

// Reads the signature when MISR is enabled and the signature is valid.
[[nodiscard]] inline MisrRead misr_collect(driver::IRegisterSpace& space, uint32_t ctrl, uint32_t signature, uint32_t* value) {
  *value = 0;
  const uint32_t control = space.read32(ctrl);
  if ((control & misr_reg::kEnable) == 0) return MisrRead::NotEnabled;
  if ((control & misr_reg::kStatus) == 0) return MisrRead::NotReady;   // collection still running: part of normal operation
  *value = space.read32(signature);
  return MisrRead::Signature;
}

}  // namespace hardware::qcom_display
