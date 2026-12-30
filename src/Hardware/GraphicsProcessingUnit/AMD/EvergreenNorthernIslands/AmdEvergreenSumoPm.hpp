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

// The Sumo/Palm DPM as the device runs it (docs/Hardware/AMD/EvergreenNorthernIslands.md 7.1 step 8, 15.7.3 and 15.8): the board facts
// from IntegratedSystemInfo, the PowerPlay states turned into the engine's requests, the engine (AmdEvergreenSumoDpm) set up and
// enabled with the boot level, the late enable once the rings run, the state choice and change, suspend and resume.
//
// What is gathered (IntegratedSystemInfo crev 6, the only revision of these chips; another revision is refused, as the radeon driver
// refuses it):
//   - the boot engine clock (ulBootUpEngineClock) and the boot NB voltage index (usBootUpNBVoltage): the boot and ACPI level;
//   - the minimum engine clock (ulMinEngineClock) and the valid engine clocks (sAvail_SCLK, the strictly rising entries);
//   - the auto-throttle temperature (ucHtcTmpLmt, 203 when 0; it must lie above ucHtcHystLmt, 5 when 0);
//   - boost (EnableBoost, ulBoostEngineCLock, ulBoostVid_2bit, the margins and TDP limits).
// The crystal clock is the engine PLL reference (the device's FirmwareInfo reference), HW_REV gives Palm's UVD power-gating rule.
//
// The state choice follows AmdEvergreenCypressPm's rules (cy_pick_state's order: UVD classes when UVD runs, then the user's UI class and
// the others, the default state last), with the Sumo conversion: every clock mode of the state is one engine level (up to five).
//
// Thread safety: every public call takes one mutex; the environment is called under it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomIntegratedInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSumoDpm.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_evergreen {

enum class SumoPmStatus : uint8_t {
  Ok,
  NotSumo,          // not Palm, Sumo or Sumo2
  NoImage,          // the BIOS image does not open
  NoSystemInfo,     // IntegratedSystemInfo missing or unreadable
  BadSystemInfo,    // not crev 6, a boot clock of 0, a boot voltage index above 2 bits, HTC not above its hysteresis, bad boost values
  NoBootState,      // no state converts
  NoMemory,
  SetupFailed,      // AmdEvergreenSumoDpm::setup refused (dpm_status())
  EnableFailed,     // AmdEvergreenSumoDpm::enable refused (dpm_status())
  NotEnabled,
  RingsBusy,
  StateFailed,      // AmdEvergreenSumoDpm::set_state failed (dpm_status())
  Unchanged,
};
const char* sumo_pm_status_name(SumoPmStatus status);

// IntegratedSystemInfo into the engine's configuration (the chip's defaults of sumo_default_config first).
[[nodiscard]] SumoPmStatus sumo_config_from_info(const amd_atom::AtomLegacyIntegratedInfo& info, Family family, uint32_t hw_rev,
                                                 uint32_t xclk_10khz, SumoDpmConfig* out);
// One PowerPlay state as the engine's request: one level per clock mode (false for no mode, more than five, or a level the engine
// refuses).
[[nodiscard]] bool sumo_request_from_power_state(const PowerState& state, SumoRequest* out);
// The state to run (cy_pick_state's rules with the Sumo conversion). False only when not even the default state converts.
[[nodiscard]] bool sumo_pick_state(const PowerStateTable& table, const CyPickInput& input, uint32_t* index);

class AmdEvergreenSumoPm final {
 public:
  AmdEvergreenSumoPm(allocators::IAllocator& allocator, AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll,
                     IAmdEvergreenCypressPmEnvironment& env);
  ~AmdEvergreenSumoPm();
  AmdEvergreenSumoPm(const AmdEvergreenSumoPm&) = delete;
  AmdEvergreenSumoPm& operator=(const AmdEvergreenSumoPm&) = delete;

  // 7.1 step 8: the board facts read, the engine set up (setup_asic) and enabled with the boot level. The table is copied. On any
  // failure nothing stays enabled and the caller runs the profile method instead.
  [[nodiscard]] SumoPmStatus init(ConstByteView bios, const PowerStateTable& table, uint32_t xclk_10khz);
  // After the ring tests: clock and power gating, and the thermal interrupt range (0 .. 255 degrees).
  [[nodiscard]] SumoPmStatus late_enable();
  // The state choice and, when it differs from the running one, the change: the watermarks, the rings idle, the engine's change.
  [[nodiscard]] SumoPmStatus apply();
  [[nodiscard]] SumoPmStatus set_user_state(CyUserState user);
  [[nodiscard]] SumoPmStatus set_power_source(bool on_ac);
  [[nodiscard]] SumoPmStatus set_uvd_active(bool active);
  // 15.8 step 1 and the driver's stop.
  void disable();
  // 15.8 resume (after ASIC_Init and the golden registers): set up and enabled again with the boot level.
  [[nodiscard]] SumoPmStatus resume();

  bool enabled() const;
  SumoDpmStatus dpm_status() const;
  uint32_t current_state() const;
  SumoState current_levels() const;
  // The engine clock running now (the level CURR_INDEX names; the boot clock while DPM is off). The IGP's memory clock is not the GPU's.
  uint32_t current_sclk();
  void watermark_clocks(WatermarkClocks* high, WatermarkClocks* low) const;
  SumoDpmConfig config() const;
  const PowerStateTable* table() const { return table_.get(); }
  const AmdEvergreenSumoDpm* engine() const { return dpm_.get(); }

 private:
  [[nodiscard]] SumoPmStatus apply_locked();
  [[nodiscard]] SumoPmStatus enable_locked();

  allocators::IAllocator& allocator_;
  AmdEvergreenHardware& hw_;
  IAmdEvergreenEnginePll& pll_;
  IAmdEvergreenCypressPmEnvironment& env_;
  mutable kernel::Mutex lock_;
  UniquePointer<PowerStateTable> table_;
  UniquePointer<AmdEvergreenIgpUvdClocks> uvd_clocks_;
  UniquePointer<AmdEvergreenSumoDpm> dpm_;
  SumoDpmConfig config_;
  bool enabled_ = false;
  SumoDpmStatus dpm_status_ = SumoDpmStatus::Ok;
  CyPickInput pick_;
  uint32_t current_ = 0;
  bool current_known_ = false;     // false after an enable: the boot level runs, which is no table state
};

}  // namespace hardware::amd_evergreen
