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

// Hang detection, resets and temperature of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 15.1, 15.2, 15.3, 15.6 and the
// CRTC test of 12.2): what is hung from GRBM_STATUS, DMA_STATUS_REG, the MC bits of SRBM_STATUS and the CRTC counters; the soft
// reset with the GRBM and SRBM bit choice of each generation and the BIOS scratch hang flag; the reset through PCI configuration
// space with the R7xx clock bypass; the temperature read-out of RV6xx and R7xx and the thermal interrupt limits.
//
// The resume path that follows a reset (ATOM asic_init, golden registers, the start-up sequence of 7.2) is the caller's (the
// sequence driver). The SRBM_STATUS rows of 15.1 other than the MC bits (RLC, IH, semaphore, GRBM request, VMC) have no bit
// positions in the document; the caller can still ask for those blocks to be reset (AmdR600ResetMask), it is only the detection that
// is missing (status file, open gaps).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPowerCycle.hpp"

namespace hardware::amd_r600 {

// The blocks a reset covers (the reference's RADEON_RESET_* set).
struct AmdR600ResetMask {
  bool gfx = false;
  bool cp = false;
  bool dma = false;
  bool rlc = false;
  bool ih = false;
  bool sem = false;
  bool grbm = false;
  bool vmc = false;
  bool mc = false;        // reported by detection; reset only on discrete chips
  bool display = false;   // a CRTC is frozen (12.2): reported, no soft-reset bit
  bool any() const { return gfx || cp || dma || rlc || ih || sem || grbm || vmc || mc || display; }
};

// 12.2: read the CRTC's HV counter 10 times, 100 us apart; an enabled CRTC whose counter never changes is hung.
inline constexpr uint32_t kD1CrtcStatusHvCount = 0x60AC;   // AVIVO_D1CRTC_STATUS_HV_COUNT (RadeonKmsCore Registers), CRTC 2 at +0x800
bool crtc_hung(AmdR600Mmio& mmio, uint32_t crtc);

// 15.1.
AmdR600ResetMask detect_hang(AmdR600Mmio& mmio);

// 15.2 step 4: the bits of each register for a mask on this chip.
uint32_t grbm_reset_bits(const AmdR600Chip& chip, const AmdR600ResetMask& mask);
uint32_t srbm_reset_bits(const AmdR600Chip& chip, const AmdR600ResetMask& mask);

// The BIOS scratch hang flag (15.2 step 1): BIOS_SCRATCH_3 (R600_BIOS_0_SCRATCH 0x1724 + 3 * 4, AtomBios.md) bit 29.
inline constexpr uint32_t kBiosScratch3 = 0x1730;
inline constexpr uint32_t kAtomS3AsicGuiEngineHung = 0x20000000u;
void set_hang_flag(AmdR600Mmio& mmio, bool hung);

inline constexpr uint64_t kResetHaltDelayUs = 50'000;
inline constexpr uint64_t kResetPulseUs = 50;
inline constexpr uint64_t kResetSettleUs = 1'000;

struct AmdR600ResetResult {
  uint32_t grbm_bits = 0;    // what was pulsed
  uint32_t srbm_bits = 0;
  bool mc_idle = true;       // the MC idle wait of step 3 finished in time
  uint32_t mc_timeouts = 0;  // waits of MC stop/resume that ran out
};
// 15.2 steps 1 to 7 (the hang flag stays set; clear it with set_hang_flag(false) once the resume path succeeded). `vram_start` is the
// MC address VRAM starts at (for MC resume). Nothing is pulsed for an empty mask, but the CP is halted and the MC stopped and resumed.
AmdR600ResetResult soft_reset(AmdR600Mmio& mmio, const AmdR600ResetMask& mask, uint64_t vram_start);

// The PCI side the configuration reset needs (the integration supplies it).
class IAmdR600PciControl : public amd_radeon::IAmdRadeonPciConfig {
 public:
  virtual void set_bus_master(bool on) = 0;

 protected:
  IAmdR600PciControl() = default;
  ~IAmdR600PciControl() = default;
};
inline constexpr uint32_t kPciResetOffset = 0x7C;
inline constexpr uint32_t kPciResetValue = 0x39D5E86Bu;
inline constexpr uint64_t kPciResetMemsizeTimeoutUs = 100'000;

enum class AmdR600PciResetStatus : uint8_t { Ok, ConfigWriteFailed, NoReturn };
const char* pci_reset_status_name(AmdR600PciResetStatus status);
// 15.3 steps 1 to 7. NoReturn: CONFIG_MEMSIZE still read all-ones after the timeout (the chip did not come back).
[[nodiscard]] AmdR600PciResetStatus pci_config_reset(AmdR600Mmio& mmio, IAmdR600PciControl& pci, uint64_t timeout_us = kPciResetMemsizeTimeoutUs);

// 15.6: the chip temperature in millidegrees Celsius. False on R600 (no sensor read-out).
[[nodiscard]] bool read_temperature(AmdR600Mmio& mmio, int32_t* millicelsius);
// The decoders, for tests: RV6xx CG_THERMAL_STATUS.ASIC_T (9-bit two's complement, degrees), R7xx CG_MULT_THERMAL_STATUS.ASIC_T
// (10 bits, half degrees, saturated at 255).
int32_t decode_rv6xx_temperature(uint32_t asic_t);
int32_t decode_r7xx_temperature(uint32_t asic_t);
// 15.6 / 14.2: the high and low interrupt limits in CG_THERMAL_INT (DIG_THERM_INTH bits 15:8, DIG_THERM_INTL bits 23:16, degrees,
// clamped to 0..255). False on R600.
[[nodiscard]] bool set_thermal_limits(AmdR600Mmio& mmio, int32_t low_celsius, int32_t high_celsius);

}  // namespace hardware::amd_r600
