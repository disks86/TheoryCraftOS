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
// The steps before the engines (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.0 and 7.1, with the quirks of 16.1): the video BIOS read
// with the ROM disabled, the "needs reset on init" decision, the power-gating permission of Carrizo, the Polaris 10 board quirk test,
// and the common block (system clock-gating table, doorbell aperture).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

inline constexpr uint16_t kAppleVendorId = 0x106B;

// 7.0 step 2 (discrete parts): save BUS_CNTL, D1VGA_CONTROL, D2VGA_CONTROL, VGA_RENDER_CONTROL and SMC ROM_CNTL; clear
// BUS_CNTL.BIOS_ROM_DIS, the VGA mode-enable and timing-select bits of both VGA controls and VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL; set
// ROM_CNTL.SCK_OVERWRITE; read the ROM through the SMC ROM_INDEX / ROM_DATA pair (6.1); restore everything (also on failure). False on
// an APU (its image comes from ACPI) or for a size that is not whole dwords: nothing is touched.
[[nodiscard]] bool read_disabled_rom(AmdPolarisAccess& access, ByteView out);

enum class ResetReason : uint8_t { None, AppleNoFramebuffer, QuirkTable, SmcRunning };
const char* reset_reason_name(ResetReason reason);
// 16.1: Polaris 11 device 67EF with the Apple subsystem vendor and (subsystem device, revision) (0190, E3), (018F, C2) or (017A, C7).
bool reset_quirk(const Identity& identity);
// 7.0 step 3: (a) Apple subsystem and MC_VM_FB_LOCATION.FB_BASE 0, (b) the quirk table, (c) on a discrete part the SMC already runs
// (SMC_SYSCON_CLOCK_CNTL_0.ck_disable 0 and SMC_PC_C >= 0x20100).
ResetReason needs_reset_on_init(AmdPolarisAccess& access, const Identity& identity);

// 16.1: Carrizo at rev_id 0 gets no power gating unless it is a Bristol Ridge.
inline bool power_gating_allowed(Chip chip, uint32_t rev_id, const Variants& variants) {
  return chip != Chip::Carrizo || rev_id != 0 || variants.bristol_ridge;
}

// 16.1: Polaris 10 device 67DF revision C7 with subsystem 1002:0B37, 1043:04A8 or 1680:9480 needs two voltage-regulator writes through
// the BIOS's hardware-assisted I2C: register 0x1E = 0xDD, register 0x1F = 0xD0. Section 16.1 of this document names line 0x10 and slave
// 0x96; AtomBios.md 16 (the table of board quirks) names slave 0x10 (8-bit form) on line id 0x96, the order of amdgpu's call
// (slave address first, then line). The AtomBios form is used: its 12.7 describes the ProcessI2cChannelTransaction parameter the values
// go into (status file, open gaps: the two documents disagree).
bool polaris10_regulator_quirk(const Identity& identity);
struct I2cWrite {
  uint8_t line, address, reg, value;   // line id, 8-bit slave address, register, value
};
inline constexpr I2cWrite kPolaris10RegulatorWrites[] = {{0x96, 0x10, 0x1E, 0xDD}, {0x96, 0x10, 0x1F, 0xD0}};

// 7.1 steps 1 and 3 (step 2, ASPM, is 15.5): the system clock-gating table of the chip, then BIF_DOORBELL_APER_EN = 1 on discrete
// parts.
void common_init(AmdPolarisAccess& access);
// 7.6 / 15.7 counterpart of step 3: the doorbell aperture off again (discrete parts).
void common_fini(AmdPolarisAccess& access);

}  // namespace hardware::amd_polaris
