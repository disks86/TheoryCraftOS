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

// Hang detection and reset of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.1 - 15.3: the reset mask gathered from the status
// registers (with the display hang test), the soft reset of the masked blocks with its posting read-backs (6.2), the reset through PCI
// configuration space (CP, DMA and RLC stopped, clocks in bypass, bus mastering off, MC stopped, the config write, the wait for the
// memory-size register to come back) and the reset policy that chooses between them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"

namespace hardware::amd_evergreen {

// 15.1: the blocks of a reset mask.
namespace reset {
inline constexpr uint32_t kGfx = 1u << 0, kCompute = 1u << 1, kDma = 1u << 2, kCp = 1u << 3, kGrbm = 1u << 4, kDma1 = 1u << 5,
                          kRlc = 1u << 6, kSem = 1u << 7, kIh = 1u << 8, kVmc = 1u << 9, kMc = 1u << 10, kDisplay = 1u << 11;
inline constexpr uint32_t kDisplayRounds = 10;
inline constexpr uint64_t kDisplayRoundUs = 100;
inline constexpr uint64_t kSettleUs = 50;
}  // namespace reset

// 15.1, the display hang test: true if a CRTC with CRTC_MASTER_EN kept the same CRTC_STATUS_HV_COUNT for 10 rounds 100 us apart.
bool display_hung(AmdEvergreenHardware& hw);
// 15.1: the reset mask (MC busy is not a hang and is never in the result).
uint32_t check_soft_reset(AmdEvergreenHardware& hw);
// Whether a mask means that a ring's engine is hung (the lockup test of a ring runs only then): GFX and compute rings on GFX, compute
// or CP; DMA0 on DMA; DMA1 on DMA1.
bool reset_mask_covers_ring(uint32_t mask, amd_radeon::RingIndex ring);

// What a soft reset saw (for the log).
struct SoftResetReport {
  uint32_t grbm_bits = 0, srbm_bits = 0;
  bool mc_idle = true;                  // step 2: the MC idle wait ended in time (a time-out is only logged)
  // Cayman path: the fault registers logged in step 1.
  uint32_t fault_addr[2] = {}, fault_status[2] = {};
};
// 15.2 with `mask`; nothing at all for an empty mask. `vram_start` is the MC address of VRAM for mc_resume.
void soft_reset(AmdEvergreenHardware& hw, uint32_t mask, uint64_t vram_start, SoftResetReport* report);

// The PCI function of the GPU (the registration implements it over the PCI configuration space; the tests with a fake).
class IAmdEvergreenPciFunction {
 public:
  // 15.3 step 3: clear the command register's bus-master bit (read-modify-write).
  [[nodiscard]] virtual bool clear_bus_master() = 0;
  // 15.3 step 4: the config reset (the 0x39d5e86b write to configuration offset 0x7c of RadeonKmsCore's power_cycle constants).
  [[nodiscard]] virtual bool config_reset() = 0;

 protected:
  ~IAmdEvergreenPciFunction() = default;
};

enum class PciResetResult : uint8_t { Ok, ConfigFailed, Timeout };
// 15.3 step 2: the engine and memory clocks switched to bypass (nothing on an IGP). False if the SPLL change did not complete within
// usec_timeout (the sequence goes on, as the driver's does).
[[nodiscard]] bool clock_bypass(AmdEvergreenHardware& hw);
// 15.3 steps 1 - 5.
[[nodiscard]] PciResetResult pci_config_reset(AmdEvergreenHardware& hw, IAmdEvergreenPciFunction& pci);

struct ResetOptions {
  bool hard = false;              // a "hard" request: straight to the PCI config reset
  bool hard_reset_option = false; // the radeon.hard_reset option (Evergreen path: PCI config reset when the soft reset did not help)
  uint64_t vram_start = 0;
};
struct ResetReport {
  uint32_t first_mask = 0;        // what the first check found
  uint32_t after_soft = 0;        // what remained after the soft reset
  uint32_t final_mask = 0;        // the Evergreen path's final check (0 on the Cayman path, which does not make it)
  bool soft_reset = false, pci_reset = false;
  PciResetResult pci_result = PciResetResult::Ok;
  bool bios_flag_cleared = false;
  SoftResetReport soft;
};
// 15.3, the ASIC reset policy. True when the GPU is not left hung: the PCI reset (if one ran) succeeded, and on the Evergreen path the
// final check found nothing.
[[nodiscard]] bool asic_reset(AmdEvergreenHardware& hw, IAmdEvergreenPciFunction& pci, const ResetOptions& options, ResetReport* report);

}  // namespace hardware::amd_evergreen
