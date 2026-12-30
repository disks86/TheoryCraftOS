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

// The Trinity/Richland (Aruba) DPM as the device runs it (docs/Hardware/AMD/EvergreenNorthernIslands.md 7.1 step 8, 15.7.4 and 15.8):
// the board facts from IntegratedSystemInfo, the PowerPlay states turned into the engine's requests, the engine (AmdEvergreenTrinityDpm)
// set up and enabled with the boot level, the late enable once the rings run, the state choice and change, the display change, suspend
// and resume.
//
// What is gathered (IntegratedSystemInfo crev 7, the only revision of these chips; another revision is refused, as the radeon driver
// refuses it):
//   - the boot engine clock (ulBootUpEngineClock) and the boot NB voltage index (usBootUpNBVoltage);
//   - the minimum engine clock (ulMinEngineClock), the valid engine clocks and the VID mapping (sAvail_SCLK);
//   - the auto-throttle temperature and hysteresis (ucHtcTmpLmt 203 and ucHtcHystLmt 5 when 0; the limit must lie above the
//     hysteresis);
//   - NB DPM (ucNBDPMEnable), the UMA channel count, and the four UVD DPM states (DPMState0..3 VCLK/DCLK FIDs, with ulDentistVCOFreq).
// The crystal clock is the engine PLL reference (the device's FirmwareInfo reference); HW_REV gives the override list's revision rule;
// BAPM is on for subsystem vendor 0x1462 only. The default display clock (DC CAC estimate) is FirmwareInfo's ulDefaultDispEngineClkFreq,
// 600 MHz when it is 0 or FirmwareInfo is missing (the DCE6 default).
//
// The state choice follows AmdEvergreenCypressPm's rules (cy_pick_state's order) with the Trinity conversion: every clock mode of the
// state is one engine level (up to five).
//
// VCE (13.2): while VCE encodes (set_vce_active), the PowerPlay VCE state of level 0 (the "AC, all" level the radeon driver always
// picks) gives every level of the running state a floor: its engine clock (the clock info its ucClockInfoIndex bits 5:0 name; bits 7:6
// are the state's P-state and not used) and the voltage index of the VCE clock/voltage limits (the first entry at or above both VCE
// clocks, else the last; 0 with no limits). After the engine change the VCE clocks follow the state: clock gating off and EVCLK/ECCLK
// set when they become non-zero, clock gating on and the clocks set to 0 when VCE goes idle, through the clock control the device
// attaches while its VCE rings run. Without the extended PowerPlay header's VCE table there is no VCE state.
//
// Thread safety: every public call takes one mutex; the environment is called under it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomIntegratedInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressPm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityDpm.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_evergreen {

enum class TnPmStatus : uint8_t {
  Ok,
  NotTrinity,       // not Aruba
  NoImage,          // the BIOS image does not open
  NoSystemInfo,     // IntegratedSystemInfo missing or unreadable
  BadSystemInfo,    // not crev 7, a boot clock of 0, a boot voltage index above 2 bits or without a VID, HTC not above its hysteresis
  NoBootState,      // no state converts
  NoMemory,
  SetupFailed,      // AmdEvergreenTrinityDpm::setup refused (dpm_status())
  EnableFailed,     // AmdEvergreenTrinityDpm::enable refused (dpm_status())
  NotEnabled,
  RingsBusy,
  StateFailed,      // AmdEvergreenTrinityDpm::set_state or late_enable failed (dpm_status())
  Unchanged,
  NoVce,            // set_vce_active(true) without a VCE state in the BIOS or without the VCE clock control attached
  VceClocksFailed,  // the engine state changed, but the VCE clocks of the new state could not be set
};
const char* tn_pm_status_name(TnPmStatus status);

// What the PM drives of the VCE block (the device's VCE rings, attached while they run).
class IAmdEvergreenVceClockControl {
 public:
  // Medium-grain clock gating of the VCE block.
  virtual void vce_mgcg(bool enable) = 0;
  // EVCLK and ECCLK (10 kHz; both 0 when VCE goes idle). False when they could not be set.
  [[nodiscard]] virtual bool vce_clocks(uint32_t evclk_10khz, uint32_t ecclk_10khz) = 0;

 protected:
  ~IAmdEvergreenVceClockControl() = default;
};

// The VCE state the PM runs while VCE encodes: its engine clock floor, its VCE clocks and its voltage index floor.
struct TnVceLevel {
  uint32_t sclk_10khz = 0;
  uint32_t evclk_10khz = 0, ecclk_10khz = 0;
  uint8_t vddc_index = 0;
};
// The voltage of the VCE clock/voltage limits for these clocks: the first limit whose clocks are both at or above them, else the last
// limit's; 0 for clocks of 0 or no limits.
uint16_t tn_vce_voltage(const amd_atom::AtomPplibVceTable& vce, uint32_t evclk_10khz, uint32_t ecclk_10khz);
// VCE state 0 of the table with its engine clock from the PowerPlay clock infos (Sumo layout). False when the table has no state, the
// clock info cannot be read, its engine clock is 0 or above 24 bits, or the voltage index is above 2 bits.
[[nodiscard]] bool tn_vce_level(const amd_atom::AtomPplibVceTable& vce, const amd_atom::AmdAtomPowerPlay& powerplay, TnVceLevel* out);

// The board facts the controller keeps: the engine's configuration and the adjust rules' inputs.
struct TnBoardFacts {
  TnDpmConfig dpm;
  TnAdjustInput adjust;
};

// IntegratedSystemInfo into the board facts. `xclk_10khz` is the crystal clock, `hw_rev` HW_REV.ATI_REV_ID.
[[nodiscard]] TnPmStatus tn_board_from_info(const amd_atom::AtomLegacyIntegratedInfo& info, Family family, uint32_t hw_rev,
                                            uint32_t xclk_10khz, uint16_t subsystem_vendor, TnBoardFacts* out);
// One PowerPlay state as the engine's request: one level per clock mode (false for no mode, more than five, a clock of 0 or above 24
// bits, or a voltage index above 2 bits).
[[nodiscard]] bool tn_request_from_power_state(const PowerState& state, TnRequest* out);
// cy_pick_state's check for the Trinity conversion.
bool tn_state_converts(const PowerState& state, uint16_t max_vddc_mv);

class AmdEvergreenTrinityPm final {
 public:
  AmdEvergreenTrinityPm(allocators::IAllocator& allocator, AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll,
                        IAmdEvergreenCypressPmEnvironment& env);
  ~AmdEvergreenTrinityPm();
  AmdEvergreenTrinityPm(const AmdEvergreenTrinityPm&) = delete;
  AmdEvergreenTrinityPm& operator=(const AmdEvergreenTrinityPm&) = delete;

  // 7.1 step 8: the board facts read, the engine set up (setup_asic) and enabled with the boot level. The table is copied. On any
  // failure nothing stays enabled and the caller runs the profile method instead.
  [[nodiscard]] TnPmStatus init(ConstByteView bios, const PowerStateTable& table, uint32_t xclk_10khz, uint16_t subsystem_vendor);
  // After the ring tests: clock and power gating, the thermal interrupt range.
  [[nodiscard]] TnPmStatus late_enable();
  // The state choice and, when it differs from the running one, the change: the rings idle, the watermarks, the engine's change.
  [[nodiscard]] TnPmStatus apply();
  [[nodiscard]] TnPmStatus set_user_state(CyUserState user);
  // Battery/AC: the state choice and BAPM (boards with BAPM).
  [[nodiscard]] TnPmStatus set_power_source(bool on_ac);
  [[nodiscard]] TnPmStatus set_uvd_active(bool active);
  // VCE starts or stops encoding: the state is applied again with or without the VCE floors and clocks. NoVce when turning it on
  // without a VCE state or without the clock control.
  [[nodiscard]] TnPmStatus set_vce_active(bool active);
  // The device's VCE clock control while its rings run (nullptr when they stop: VCE counts as idle again and the clocks as 0, the
  // device's VCE start sets its own encode clocks).
  void attach_vce(IAmdEvergreenVceClockControl* control);
  bool vce_available() const;
  TnVceLevel vce_level() const;
  [[nodiscard]] TnPmStatus force_level(TnForcedLevel level);
  // The display configuration changed: DC_CAC_VALUE for the active displays at the default display clock (apply() does the same when
  // the active CRTCs differ from the last ones it saw).
  void display_changed();
  // 15.8 step 1 and the driver's stop.
  void disable();
  // 15.8 resume (after ASIC_Init and the golden registers): set up and enabled again with the boot level.
  [[nodiscard]] TnPmStatus resume();

  bool enabled() const;
  TnDpmStatus dpm_status() const;
  uint32_t current_state() const;
  TnState current_levels() const;
  // The engine clock running now (the level CURRENT_STATE names; the boot clock while DPM is off).
  uint32_t current_sclk();
  void watermark_clocks(WatermarkClocks* high, WatermarkClocks* low) const;
  TnBoardFacts board() const;
  const PowerStateTable* table() const { return table_.get(); }
  const AmdEvergreenTrinityDpm* engine() const { return dpm_.get(); }

 private:
  [[nodiscard]] TnPmStatus apply_locked();
  [[nodiscard]] TnPmStatus enable_locked();
  void display_locked(uint32_t active_crtcs);

  allocators::IAllocator& allocator_;
  AmdEvergreenHardware& hw_;
  IAmdEvergreenEnginePll& pll_;
  IAmdEvergreenCypressPmEnvironment& env_;
  mutable kernel::Mutex lock_;
  UniquePointer<PowerStateTable> table_;
  UniquePointer<AmdEvergreenIgpUvdClocks> uvd_clocks_;
  UniquePointer<AmdEvergreenTrinityDpm> dpm_;
  TnBoardFacts board_;
  uint32_t dispclk_10khz_ = 0;
  uint32_t display_mask_ = 0;
  bool display_known_ = false;
  bool enabled_ = false;
  TnDpmStatus dpm_status_ = TnDpmStatus::Ok;
  CyPickInput pick_;
  uint32_t current_ = 0;
  bool current_known_ = false;     // false after an enable: the boot level runs, which is no table state
  // VCE.
  TnVceLevel vce_level_;
  bool vce_available_ = false;
  bool vce_active_ = false;        // asked for
  bool vce_applied_ = false;       // the running state was adjusted with it
  IAmdEvergreenVceClockControl* vce_control_ = nullptr;
  uint32_t vce_evclk_ = 0, vce_ecclk_ = 0;   // the VCE clocks this PM last set
};

}  // namespace hardware::amd_evergreen
