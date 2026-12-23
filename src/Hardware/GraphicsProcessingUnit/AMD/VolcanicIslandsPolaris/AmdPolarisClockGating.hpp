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
// System clock gating by direct register writes (docs/Hardware/AMD/VolcanicIslandsPolaris.md 15.4) on Fiji, Carrizo and Stoney, with the
// default features of 15.1: BIF light sleep (PCIE_CNTL2), HDP clock gating and light sleep, ROM clock gating (SMC CGTT_ROM_CLK_CTRL0),
// DRM light sleep (dword 0x157A bit 0), the nine MC clock-gating registers (Fiji), and the SDMA engines' clock gating and light sleep. A
// register is written only when its value changes. Tonga and Polaris gate the same blocks through the SMC (15.2, 15.3); Topaz and VegaM
// gate nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"

namespace hardware::amd_polaris {

enum class SystemGate : uint8_t { BifLs, HdpMgcg, HdpLs, RomMgcg, DrmLs, McMgcg, McLs, SdmaMgcg, SdmaLs, Count };
inline constexpr uint32_t system_gate_bit(SystemGate gate) { return 1u << static_cast<uint32_t>(gate); }
const char* system_gate_name(SystemGate gate);

inline constexpr uint32_t kDrmLightSleep = 0x157A;   // 15.4: DRM light sleep, bit 0

// The blocks 15.4 gives a direct sequence for on the chip: Fiji BIF LS, HDP, ROM, MC, SDMA; Carrizo and Stoney BIF LS, HDP, DRM LS,
// SDMA. 0 on the other chips.
uint32_t direct_system_gates(Chip chip);
// The 15.1 defaults among those: Fiji everything above; Carrizo and Stoney BIF LS, HDP MGCG+LS, SDMA MGCG+LS (DRM LS has a sequence
// but is not a default feature there).
uint32_t default_system_gates(Chip chip);

// Gates (`gate`) or ungates every block of `gates` that the chip has a direct sequence for; others are ignored. Returns the blocks
// handled.
uint32_t set_system_gating(AmdPolarisAccess& access, uint32_t gates, bool gate);

}  // namespace hardware::amd_polaris
