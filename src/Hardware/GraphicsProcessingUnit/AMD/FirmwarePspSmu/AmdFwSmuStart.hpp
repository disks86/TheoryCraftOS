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

// The swsmu bring-up of docs/Hardware/AMD/FirmwarePspSmu.md section 7.3 (MP1 11 and later), in its order, its resume shortcut, and the MP1
// interrupt handling of section 14.2 that belongs to it (AllowIHHostInterrupt at bring-up, ReenableAcDcInterrupt after an AC/DC event, the
// fan-abnormal thresholds).
//
// Step 1 (the SMU image) is the PSP loader's (AmdFwPspLoader, section 7.2). The chip-specific parts the document leaves to the back end
// (the APU power-up of VCN, JPEG, MALL and graphics power gating with their per-chip arguments, the DPM tables, the thermal range from the
// power-play table) come through ISwsmuStartHooks from the family unit.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwThermal.hpp"

namespace hardware::amd_fw {

class ISwsmuStartHooks {
 public:
  // Step 4 (APUs): power up VCN and JPEG, set up MALL and graphics power gating, with the chip's messages and arguments.
  [[nodiscard]] virtual SmuStatus apu_power_up(AmdFwSmuControl& control) = 0;
  // Step 12: build the DPM tables (levels per clock) from the enabled features.
  [[nodiscard]] virtual SmuStatus build_dpm_tables(AmdFwSmuControl& control, uint64_t enabled_features) = 0;
  // Step 12: the thermal range of the power-play table: its minimum and the software shutdown temperature, in degrees C. False: unknown.
  [[nodiscard]] virtual bool thermal_range(int32_t* minimum_c, int32_t* shutdown_c) = 0;

 protected:
  constexpr ISwsmuStartHooks() = default;
  ~ISwsmuStartHooks() = default;
};

struct SwsmuStartConfig {
  bool apu = false;
  bool psp_loaded = true;           // the PSP loaded the firmware: EnableGfxImu waits for its answer (else it is sent asynchronously)
  bool gfxoff = true;               // EnableGfxImu argument 1
  bool scpm = false;                // the PSP delivered the power-play table; no allowed mask, no all-features messages
  bool wbrf = false;                // EnableUCLKShadow
  bool display_driver = true;       // else DALNotPresent
  bool acdc_gpio = false;           // the board signals AC/DC changes by GPIO (AllowIHHostInterrupt with the AC/DC feature)
  GpuBuffer driver_table;           // the driver table of driver_table_plan(): its CPU view and GPU address
  uint64_t tool_table_address = 0;  // 0: no tool table
  uint64_t dram_log_address = 0;    // the SMU memory pool, 0: none
  uint32_t dram_log_bytes = 0;
  ConstByteView pptable;            // the power-play table to upload (section 8.8 or the VBIOS); ignored with SCPM
  uint64_t allowed_features = ~uint64_t{0};
  ArrayView<const PcieLevel> pcie_levels;   // the firmware's PCIe table (empty: no override)
  PcieLevel pcie_cap;
  bool pcie_dpm = true;             // ppfeature::kPcieDpm
  uint32_t boot_dcefclk_10khz = 0;  // the VBIOS boot DCEFCLK (10 kHz units); 0: SetMinDeepSleepDcefclk is not sent
};

enum class SwsmuStartStep : uint8_t {
  None, Pmfw, Version, ApuPowerUp, Addresses, Pptable, Btc, AllowedFeatures, Pcie, EnableFeatures, ReadFeatures, DpmTables, Thermal,
  Interrupts, Display,
};
const char* swsmu_start_step_name(SwsmuStartStep step);

struct SwsmuStartReport {
  SwsmuStartStep failed_step = SwsmuStartStep::None;
  uint32_t if_version = 0;
  IfVersionCheck if_check = IfVersionCheck::Unknown;
  uint32_t smu_version = 0;
  uint64_t enabled_features = 0;
  int32_t thermal_minimum_c = 0, shutdown_c = 0;
  bool thermal_interrupts = false;
  bool mp1_interrupt = false;
  bool ih_host_interrupt_allowed = false;
  bool resumed_quickly = false;     // the resume shortcut of 7.3 was taken
};

// The decoded parts of GetSmuVersion: program 31:24, major 23:16, minor 15:8, debug 7:0.
struct SmuVersionParts {
  uint8_t program = 0, major = 0, minor = 0, debug = 0;
};
constexpr SmuVersionParts smu_version_parts(uint32_t v) {
  return SmuVersionParts{static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
}

class AmdFwSwsmuStart {
 public:
  // `thermal` and `mp1_interrupt` may be null when the chip has no THM layout or MP1 software interrupt in the document; the steps that
  // use them are then skipped.
  AmdFwSwsmuStart(IAmdFwDevice& device, const SmuTraits& traits, AmdFwSmuControl& control, ISwsmuStartHooks& hooks, AmdFwThermal* thermal,
                  AmdFwMp1Interrupt* mp1_interrupt)
      : device_(device), traits_(traits), control_(control), hooks_(hooks), thermal_(thermal), mp1_interrupt_(mp1_interrupt) {}
  AmdFwSwsmuStart(const AmdFwSwsmuStart&) = delete;
  AmdFwSwsmuStart& operator=(const AmdFwSwsmuStart&) = delete;

  // Steps 2 to 12. An interface-version mismatch stops the bring-up (NotSupported), as the checklist of section 18 asks.
  [[nodiscard]] SmuStatus start(const SwsmuStartConfig& config, SwsmuStartReport* report);
  // Resume from suspend: with DPM still running on MP1 11.0.7/11/12 and 11.5.0/2 only EnableAllSmuFeatures and the thermal interrupts are
  // redone; everywhere else (or with `dpm_running` false) the whole bring-up runs again.
  [[nodiscard]] SmuStatus resume(const SwsmuStartConfig& config, bool dpm_running, SwsmuStartReport* report);
  static bool quick_resume(IpVersion mp1);

  // 14.2: what the driver does after acknowledging an MP1 software interrupt with this context. ReenableAcDcInterrupt after AC/DC; fan
  // abnormal lowers DIG_THERM_INTH to the shutdown temperature plus
  // `fan_abnormal_offset_c` (at most 255), fan recovery restores it. Nothing for the other contexts.
  [[nodiscard]] SmuStatus handle_mp1_event(const Mp1Event& event, int32_t fan_abnormal_offset_c);

 private:
  [[nodiscard]] SmuStatus thermal_and_interrupts(const SwsmuStartConfig& config, SwsmuStartReport* report);
  bool has(swsmu::Message message) const;

  IAmdFwDevice& device_;
  const SmuTraits& traits_;
  AmdFwSmuControl& control_;
  ISwsmuStartHooks& hooks_;
  AmdFwThermal* thermal_;
  AmdFwMp1Interrupt* mp1_interrupt_;
  int32_t shutdown_c_ = 0;
};

}  // namespace hardware::amd_fw
