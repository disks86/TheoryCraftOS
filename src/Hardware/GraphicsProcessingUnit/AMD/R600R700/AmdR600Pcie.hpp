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

// The PCIe link of an R600/R700 (docs/Hardware/AMD/R600R700.md section 15.4): the gen 2 (5 GT/s) switch in its R6xx and R7xx forms,
// with the link-width renegotiation of step 1, the de-emphasis test of RV670/RV620/RV635, the target link speed written through the
// configuration-space mirror at MMIO 0x4000 (MM_CFGREGS_CNTL), and the lane-count change.
//
// The PCIe port registers go through AmdR600Mmio's PCIE_PORT_INDEX/DATA pair (6.2).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"

namespace hardware::amd_r600 {

enum class AmdR600Gen2Result : uint8_t {
  Switched,          // the speed change was requested (the link retrains to 5 GT/s)
  Skipped,           // the chip or board is not eligible (IGP, not PCIe, X2 board, R600 itself, bus without 5 GT/s)
  AlreadyGen2,       // R6xx: LC_CURRENT_DATA_RATE already shows gen 2
  OtherSideNoGen2,   // the upstream port never sent or does not support gen 2 (LC_UPCONFIGURE_DIS set)
  Deemphasis,        // RV670/RV620/RV635: SELECTABLE_DEEMPHASIS set, the link stays at gen 1
};
const char* gen2_result_name(AmdR600Gen2Result result);

// What the PCI layer knows about the bus: whether the upstream link supports 5 GT/s.
struct AmdR600PcieBus {
  bool supports_5gt = false;
};

// MMIO mirror of the configuration space (15.4 step 6) and the Link Control 2 offset inside it.
inline constexpr uint32_t kMmConfigMirror = 0x4000;
inline constexpr uint32_t kLinkCntl2Mirror = kMmConfigMirror + 0x88;
inline constexpr uint32_t kGen2ExtraRegister = 0x541C;   // step 5: |= 0x8
inline constexpr uint32_t kTargetLinkSpeed5Gt = 2;

// 15.4 for this chip's generation.
AmdR600Gen2Result enable_pcie_gen2(AmdR600Mmio& mmio, const AmdR600PcieBus& bus);

// Lane-count codes of PCIE_LC_LINK_WIDTH_CNTL: 0, 1, 2, 4, 8, 12, 16 lanes are 0 to 6. False for any other count.
[[nodiscard]] bool lane_code(uint32_t lanes, uint32_t* code);
// The current width from the read-back field (0 for a code that names no width).
uint32_t pcie_lanes(AmdR600Mmio& mmio);
enum class AmdR600LaneResult : uint8_t { Changed, Skipped, BadCount };
// 15.4 "Lane count change". Skipped on IGPs, X2 boards and non-PCIe boards.
AmdR600LaneResult set_pcie_lanes(AmdR600Mmio& mmio, uint32_t lanes);

}  // namespace hardware::amd_r600
