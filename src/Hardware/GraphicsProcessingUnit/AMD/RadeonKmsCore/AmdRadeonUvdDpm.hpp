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

// UVD power gating and UVD DPM of the Sea Islands parts (docs/Hardware/AMD/RadeonKmsCore.md 13.1, "Power gating and UVD DPM"): the CI DPM
// boot level, enabled-level mask and memory-clock level 0 while UVD runs, and the KV DPM gate/ungate order with its UVD DPM update.
// The SMU is the family's (IAmdRadeonSmu: its message mailbox and SMC SRAM access); the message numbers are the PPSMC ones of
// FirmwarePspSmu.SmuMessages.md. The caller holds its power-management lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

namespace smc_msg {
inline constexpr uint32_t kUvdPowerOff = 0x60, kUvdPowerOn = 0x61;
inline constexpr uint32_t kUvdDpmSetEnabledMask = 0x12d, kMclkDpmSetEnabledMask = 0x146;
inline constexpr uint32_t kUvdDpmEnable = 0x154, kUvdDpmDisable = 0x155;
}  // namespace smc_msg
inline constexpr uint32_t kCiDpmTable475 = 0x3f768;   // UVD boot level in bits 31:24
inline constexpr uint32_t kKvUvdAllLevels = 0x1f;

class IAmdRadeonSmu {
 public:
  // False: the SMU did not answer OK.
  [[nodiscard]] virtual bool smc_message(uint32_t message) = 0;
  [[nodiscard]] virtual bool smc_message_with_parameter(uint32_t message, uint32_t parameter) = 0;
  // A dword of the SMC's SRAM. False: outside the SRAM.
  [[nodiscard]] virtual bool smc_read(uint32_t address, uint32_t* value) = 0;
  [[nodiscard]] virtual bool smc_write(uint32_t address, uint32_t value) = 0;

 protected:
  IAmdRadeonSmu() = default;
  ~IAmdRadeonSmu() = default;
};

// --- CI DPM (Bonaire, Hawaii).
// The UVD boot level: 0 when the SMU table supports UVD DPM or the UVD table is empty, else the last entry.
uint32_t ci_uvd_boot_level(bool smu_uvd_dpm, uint32_t entries);
// The enabled UVD levels: every level whose voltage is at most `max_vddc`; without UVD DPM only the highest such level. 0: none.
uint32_t ci_uvd_enabled_mask(ArrayView<const uint32_t> voltages, uint32_t max_vddc, bool uvd_dpm);

class AmdRadeonCiUvdDpm {
 public:
  // `mclk_mask`: the memory-clock levels enabled while UVD is idle.
  explicit AmdRadeonCiUvdDpm(uint32_t mclk_mask) : mclk_mask_(mclk_mask) {}
  // UVD becomes active: the boot level into DPM_TABLE_475 bits 31:24, the enabled mask (UVDDPM_SetEnabledMask), memory level 0 out of the
  // memory-clock mask (MCLKDPM_SetEnabledMask) if it was in it, then UVDDPM_Enable. Inactive: memory level 0 back if it was taken out,
  // then UVDDPM_Disable. SmuFailed on the first message the SMU refuses (the state stays as it was before that message).
  [[nodiscard]] UvdStatus set_active(IAmdRadeonSmu& smu, bool active, uint32_t boot_level, uint32_t enabled_mask);
  uint32_t mclk_mask() const { return mclk_mask_; }
  bool active() const { return active_; }

 private:
  uint32_t mclk_mask_;
  bool active_ = false;
  bool took_level0_ = false;
};

// --- KV DPM (Kaveri, Kabini, Mullins).
inline uint32_t kv_uvd_dpm_mask(uint32_t boot_level, bool all_levels) { return all_levels ? kKvUvdAllLevels : 1u << (boot_level & 31); }

struct KvUvdPowerGate {
  AmdRadeonRing* ring = nullptr;   // the UVD ring (for the start after ungating)
  uint64_t ring_address = 0;
  uint32_t boot_level = 0;
  bool all_levels = false;         // the UVD DPM table allows every level
  uint32_t active_streams = 0;     // decode streams counted as active
};
// Gate: stop UVD, clock gating off, UVD DPM off (UVDDPM_Disable), UVDPowerOFF. Busy (nothing done) while streams are active.
// Ungate: UVDPowerON, 4.2 resume, start (the ring restarted at the read-back pointer), clock gating on, UVD DPM on (the mask through
// UVDDPM_SetEnabledMask, then UVDDPM_Enable). Unsupported on other chips.
[[nodiscard]] UvdStatus kv_uvd_power_gate(AmdRadeonUvd& uvd, AmdRadeonRegisterAccess& access, IAmdRadeonSmu& smu, bool gate,
                                          const KvUvdPowerGate& state);

}  // namespace hardware::amd_radeon
