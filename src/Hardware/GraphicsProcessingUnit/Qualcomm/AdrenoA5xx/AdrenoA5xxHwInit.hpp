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

// The register sequences the CPU writes to an A5xx before and around the CP (docs/Hardware/Qualcomm/AdrenoA5xx.md 5, 7, 15):
//
//   write_clock_gating()   the hardware clock-gating table of 15, on or off (state capture turns it off)
//   static_init()          steps 1 to 25 of the hardware init, the CP_PROTECT table included
//   resume_gpu()           the A5xx part of resume, after the clocks and the GX domain are on
//   suspend_gpu()          the A5xx part of suspend, before the clocks and the GX domain go off
//
// All of them run with the GPU powered and clocked and nothing else touching its registers (the device serializes). Offsets are dword offsets
// (reg::), the space is the GPU's register window.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a5xx {

// --- Clock gating (15) ---
inline constexpr uint32_t kClockCntlOn = 0xAAA8AA00, kIsdbCntOn = 0x182, kIsdbCntOff = 0x180;
inline constexpr uint32_t kA540GpmuDelayOn = 0x770, kA540GpmuHystOn = 0x4;
void write_clock_gating(driver::IRegisterSpace& gpu, const ChipInfo& chip, bool on);

// --- CP_PROTECT (5) ---
struct ProtectRange {
  uint32_t first_register;
  uint32_t count;
};
// The 18 ranges of section 5, in slot order.
inline constexpr ProtectRange kProtectRanges[] = {
    {0x0004, 4},  {0x0008, 8},  {0x0010, 16}, {0x0020, 32}, {0x0040, 64}, {0x0080, 64},  {0xf800, 16},  {0xf400, 2},       {0x0800, 64},
    {0x0840, 8},  {0x0880, 32}, {0x0aa0, 1},  {0x0cc0, 1},  {0x0cf0, 2},  {0x0e68, 8},   {0x0e70, 16},  {0x0e80, 16},      {0x10000, 0x8000},
};
inline constexpr uint32_t kProtectEntries = sizeof(kProtectRanges) / sizeof(kProtectRanges[0]);
// The encoded entries (adreno_cs::protect_entry_old). False if a range cannot be encoded (never for the table above).
[[nodiscard]] bool protect_table(uint32_t (&out)[kProtectEntries]);

// --- Static init (7 steps 1 to 25) ---
inline constexpr uint64_t kUcheTrapBase = 0x0001ffffffff0000ull;
inline constexpr uint64_t kGmemBase = 0x00100000;   // UCHE_GMEM_RANGE_MIN, MSM_PARAM_GMEM_BASE
inline constexpr uint32_t kInterfaceHangCntl = (1u << 30) | 0xFFFF;
inline constexpr uint32_t kAhbCntl1 = 0xA6FFFFFF, kAhbCntl2 = 0x3F;
inline constexpr uint32_t kCpChickenRetentionFlops = 0x02000000;
inline constexpr uint32_t kUcheModeGlobalFilterOff = 1u << 29;

enum class InitStatus : uint8_t {
  Ok,
  BadHighestBankBit,   // hbb outside 13..16 (Linux stops with a BUG; the unit refuses)
  ProtectTable,        // the protect table could not be programmed
};
const char* init_status_name(InitStatus status);
// Steps 1 to 25 in the kernel's order, with every chip condition, clock gating on (step 18). Nothing is written when hbb is out of range.
[[nodiscard]] InitStatus static_init(driver::IRegisterSpace& gpu, const ChipInfo& chip, uint8_t hbb);

// The 12 *_ADDR_MODE_CNTL registers of step 24, in order.
inline constexpr uint32_t kAddrModeRegisters[] = {0x0860, 0x0bc1, 0x0c81, 0x0cc5, 0x0d01, 0x0e05, 0x0e41, 0x0e61, 0x0e80, 0x0ec1, 0x0f01, 0xf810};

// --- Resume and suspend (15) ---
inline constexpr uint32_t kGpmuPowerOn = 0x778000;
inline constexpr uint32_t kGpmuPowerStatusOn = 1u << 20;
inline constexpr uint64_t kGpmuPowerSettleUs = 3, kGpmuPowerTimeoutUs = 20, kGpmuPowerPollUs = 1;
inline constexpr uint32_t kClockCntlSpHalt = 0x55;
inline constexpr uint32_t kBlockResetVbifFifos = 0x003C0000;
inline constexpr uint64_t kVbifHaltTimeoutUs = 1'000'000, kVbifHaltPollUs = 10;

enum class PowerStatus : uint8_t {
  Ok,
  RbccuTimeout,   // GPMU_RBCCU_PWR_CLK_STATUS bit 20 did not come within 20 us
  SpTimeout,      // GPMU_SP_PWR_CLK_STATUS bit 20 did not come within 20 us
  VbifTimeout,    // VBIF_XIN_HALT_CTRL1 did not acknowledge every port within 1 s
};
const char* power_status_name(PowerStatus status);
// The A5xx part of resume. A530/A540: the RB/CCU domain, then the SP domain, through the GPMU (a timeout fails resume and leaves the domains as
// they are: the caller powers the GPU off). Other chips: SP input clock halted, clock gating on, the SP clock restarted.
[[nodiscard]] PowerStatus resume_gpu(driver::IRegisterSpace& gpu, const ChipInfo& chip, driver::ITimeSource& time);
// The A5xx part of suspend: the VBIF halt (its request is always taken back, also after a timeout) and, on A510/A530, the VBIF FIFO reset. A
// timeout is reported, and the remaining steps still run (power collapse follows either way).
[[nodiscard]] PowerStatus suspend_gpu(driver::IRegisterSpace& gpu, const ChipInfo& chip, driver::ITimeSource& time);

}  // namespace hardware::adreno_a5xx
