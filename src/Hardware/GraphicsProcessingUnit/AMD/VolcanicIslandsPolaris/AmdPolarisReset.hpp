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
// Resets of a GFX8 chip below the whole-device level (docs/Hardware/AMD/VolcanicIslandsPolaris.md 15.6): the graphics idle test, the
// graphics soft reset (steps 1 to 7: the kernel compute queues drained with dequeue request 2, gating off, the CP and RLC stopped
// without the idle waits, GMCON_DEBUG stall, the GRBM and SRBM reset pulses), and the memory-controller soft reset with the address
// map programmed again. Step 8 of the graphics reset (the bring-up of 7.4 again, then the gating) is the caller's.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGmc.hpp"

namespace hardware::amd_polaris {

inline constexpr uint32_t kQueueDrainDelayUs = 50;
inline constexpr uint32_t kGfxResetDelayUs = 100;
inline constexpr uint32_t kMcResetDelayUs = 50;

// GRBM_SOFT_RESET bits of step 5 and SRBM_SOFT_RESET bits of step 6.
inline constexpr uint32_t kGfxGrbmResetBits = reg::kGrbmSoftReset_SoftResetRlc.mask() | reg::kGrbmSoftReset_SoftResetGfx.mask() |
                                              reg::kGrbmSoftReset_SoftResetCp.mask() | reg::kGrbmSoftReset_SoftResetCpf.mask() |
                                              reg::kGrbmSoftReset_SoftResetCpc.mask() | reg::kGrbmSoftReset_SoftResetCpg.mask();
inline constexpr uint32_t kGfxSrbmResetBits = reg::kSrbmSoftReset_SoftResetGrbm.mask() | reg::kSrbmSoftReset_SoftResetSem.mask();

// The idle test of 15.6: GRBM_STATUS.GUI_ACTIVE clear and GRBM_STATUS2 exactly 0x8.
bool gfx_idle(uint32_t grbm_status, uint32_t grbm_status2);
// Polls the test every 1 us up to usec_timeout.
[[nodiscard]] bool wait_gfx_idle(AmdPolarisAccess& access);

// One reset pulse: OR `bits` into the register, read back, `delay_us`, clear them, read back, `delay_us`.
void soft_reset_pulse(AmdPolarisAccess& access, uint32_t index, uint32_t bits, uint32_t delay_us);

// What went wrong on the way; the reset pulses of steps 4 to 7 are applied whatever these say.
struct GfxResetReport {
  uint32_t queues_not_drained = 0;      // step 1: queues whose CP_HQD_ACTIVE did not clear
  GatingStatus power_gating = GatingStatus::Done, clock_gating = GatingStatus::Done;   // step 2
  CpStatus stop = CpStatus::Done;       // step 3
  bool clean() const {
    return queues_not_drained == 0 && power_gating == GatingStatus::Done && clock_gating == GatingStatus::Done && stop == CpStatus::Done;
  }
};
// 15.6 graphics soft reset, steps 1 to 7. `gating` gives the features to ungate (step 2) and the RLC safe-mode condition (step 3).
GfxResetReport gfx_soft_reset(AmdPolarisAccess& access, AmdPolarisCp& cp, const GfxConfig& gfx, const GatingContext& gating);

// Memory-controller soft reset. The bits: SOFT_RESET_VMC when SRBM_STATUS.VMC_BUSY is set, SOFT_RESET_MC when an MC busy bit
// (MCB_BUSY, MCB_NON_DISPLAY_BUSY, MCC_BUSY, MCD_BUSY) is set and the part is discrete. 0: nothing is busy.
uint32_t mc_soft_reset_bits(uint32_t srbm_status, bool apu);
enum class McResetResult : uint8_t { NotBusy, Reset, ProgramFailed };
// Reads SRBM_STATUS, pulses the bits (50 us), then programs the address map again (mc_program). Display access to memory must have
// been stopped by the caller (the display unit blanks its controllers). NotBusy: nothing written.
[[nodiscard]] McResetResult mc_soft_reset(AmdPolarisAccess& access, const McAddressMap& map);

}  // namespace hardware::amd_polaris
