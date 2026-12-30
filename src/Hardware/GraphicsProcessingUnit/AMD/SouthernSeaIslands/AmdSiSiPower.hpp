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

// The DPM start-up, shut-down and state changes of the GFX6 discrete parts (Tahiti, Pitcairn, Cape Verde, Oland, Hainan):
// docs/Hardware/AMD/SouthernSeaIslands.md 15.4 and SouthernSeaIslands.Dpm.md 1.3 / 4.8, over the tables of AmdSiSiDpm (1.3 to 1.9), the
// timing registers of AmdSiDpmTiming (1.2), PowerTune (AmdSiPowerTune, 4.1 to 4.8), the leakage patch (AmdSiLeakage, 4.9), the MC register
// table (AmdSiMcRegisters, 4.10) and the thermal controller (AmdSiThermal, 4.11):
//
//   - from the video BIOS: the voltage tables of VOLTAGE_OBJECT_INFO (VDDC by a GPIO LUT, else SVI2 with the SVD / SVC pins; VDDCI by a GPIO
//     LUT, else SVI2; MVDD and the VDDC phase-shedding LUT by GPIO), and the PowerPlay states with their levels (VDDC leakage ids patched,
//     the boot state carrying the BIOS boot clocks and voltages), the ACPI level, the ULV level and the AC limit;
//   - AmdSiSiPower: enable (the 15.4 / 4.8 start-up order up to the thermal controller), disable in the drivers' reverse order, the state
//     change of 4.8 (the 13 steps), the forced levels and the display-gap programme, one operation at a time under one lock.
//
// Facts the hardware document leaves open were taken from the reference drivers and are listed in the status file (open-gap table): the GFX6
// message parameter register (SMC_SCRATCH0), the soft-register offsets of the response times, the response-time constants, the deep-sleep
// clock select, the UVD default clocks of version-1 non-clock entries, the auto-throttle event source and the forced-level messages. Where
// the drivers do not do what they evidently intend (the PCIe generation argument of the clock-info parse, the minimum VDDC of the table that
// is never lowered), the intent is followed. PCIe performance requests go through ACPI, which this driver does not have: as a radeon kernel
// without ACPI, it makes none.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmSensors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPowerTune.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSiDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiThermal.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_si {

// The soft registers the start-up and the state change write beyond those of AmdSiSiDpm (SMC_SIslands_SoftRegisters, from the reference
// drivers' sislands_smc.h; Dpm.md names crtc_index, the two block values and the lane width).
namespace si_soft {
inline constexpr uint32_t kMclkChgTimeout = 0x00;
inline constexpr uint32_t kDelayVreg = 0x0C;
inline constexpr uint32_t kDelayAcpi = 0x28;
inline constexpr uint32_t kMvddChgTime = 0x60;
inline constexpr uint32_t kMcBlockDelay = 0x98;
inline constexpr uint32_t kCrtcIndex = 0xC4;
inline constexpr uint32_t kMclkChangeBlockCpMin = 0xC8;
inline constexpr uint32_t kMclkChangeBlockCpMax = 0xCC;
}  // namespace si_soft

// si_program_response_times (the reference drivers' constants): the voltage response time (PowerPlay usVoltageTime, 1000 us when 0), the
// ACPI delay and the vertical-blank time-out, each converted to xclk ticks as time * xclk / 100; mc_block_delay 0xAA; mvdd_chg_time 1.
inline constexpr uint32_t kSiVoltageResponseDefaultUs = 1000, kSiAcpiDelayUs = 15000, kSiVbiTimeoutUs = 100000, kSiMcBlockDelay = 0xAA;
// The UVD clocks a version-1 non-clock entry of a UVD state stands for (RV770_DEFAULT_VCLK_FREQ / _DCLK_FREQ, 10 kHz).
inline constexpr uint32_t kSiUvdDefaultVclk = 53300, kSiUvdDefaultDclk = 40000;
// The digital thermal sensor as the DPM event source of the thermal auto-throttle (RADEON_DPM_EVENT_SRC_DIGITAL).
inline constexpr uint32_t kSiDpmEventSourceDigital = 2;
// si_program_ds_registers: MISC_CLK_CNTL.DEEP_SLEEP_CLK_SEL (0x10 would be Tahiti A0, which no product carries).
inline constexpr uint32_t kSiDeepSleepClockSelect = 1;

enum class SiPowerStatus : uint8_t {
  Ok,
  NotGfx6,           // not Tahiti, Pitcairn, Cape Verde, Oland or Hainan
  NoVoltageControl,  // VDDC neither by a GPIO LUT nor over SVI2: no level can be given a voltage
  BadBios,           // the voltage object table or a PowerPlay state could not be read
  BadTable,          // an MVDD GPIO LUT without entries
  NoStates,          // no boot state, or neither a performance nor a battery state
  BadState,          // a state with no level or more than kSiMaxPerformanceLevels
  SmcRunning,        // enable while the SMC runs (the drivers refuse it too)
  NoFirmware,        // no SMC image
  SmcFailed,         // the SMC image did not load or start, a write left its RAM, or the SMC refused a message
  NoFirmwareTable,   // the firmware header gives no state, soft-register, arbiter or SPLL table
  DpmFailed,         // a table build failed: dpm_error() says which
  ThermalFailed,     // the thermal controller refused (thermal_error())
  NotEnabled,        // an operation that needs DPM running
};
const char* si_power_status_name(SiPowerStatus status);

// ---------------------------------------------------------------------------------------------------------------------------------------
// From the video BIOS

struct SiVoltageSetup {
  bool vddc_gpio = false, vddc_svi2 = false, vddci_gpio = false, vddci_svi2 = false, mvdd_gpio = false, phase_lut = false;
  uint8_t svd_gpio_id = 0, svc_gpio_id = 0;   // the VDDC SVID2 object's pins
  SiVoltageTable vddc, vddci, mvdd, phase;
};
// si_dpm_init's object probes and si_construct_voltage_tables: VDDC from its GPIO LUT (the 32 highest entries) or, without one, the SVI2
// table of the VDDC-on-memory-clock dependency; VDDCI the same with the VDDCI-on-memory-clock table; MVDD from its GPIO LUT; the VDDC
// phase-shedding LUT (dropped when empty or above 32 entries). NoVoltageControl without a VDDC object; BadBios when the voltage object table
// is there but cannot be walked or an object cannot be read; BadTable for an MVDD LUT without entries.
[[nodiscard]] SiPowerStatus si_voltage_setup(const amd_atom::AmdAtomImage& image, const CiPowerPlay& powerplay, SiVoltageSetup* out);
// The setup into the facts: the tables, the svi2 / vddci_control / mvdd_control / phase_shed_control options and the SVI2 pins, then the
// phase-shedding validation (si_resolve_phase_shedding).
void si_apply_voltage_setup(const SiVoltageSetup& setup, SiDpmFacts* facts);

// The BIOS boot values (FirmwareInfo; radeon_atombios_get_default_voltages) and the boot PCIe generation (PCIE_LC_SPEED_CNTL).
struct SiBootValues {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  uint16_t vddc_mv = 0, vddci_mv = 0, mvdd_mv = 0;
  uint8_t pcie_gen = 0;
};
// A PowerPlay state as the state change takes it: the levels and the link width of its non-clock caps.
struct SiStateRequest {
  SiPowerState state;
  uint16_t pcie_lanes = 16;
};
struct SiPowerStates {
  bool has_performance = false, has_battery = false, has_boot = false;
  SiStateRequest performance, battery, boot;   // the first state of each kind
  bool has_ac_level = false;
  SiPowerLevel ac_level;                       // the last level of a performance-class state (si_parse_pplib_clock_info's AC limit)
  bool has_acpi = false;
  uint16_t acpi_vddc_mv = 0, acpi_vddci_mv = 0;
  uint8_t acpi_pcie_gen = 0;
  uint16_t max_vddc_mv = 0;                    // over every level, before the boot patch
  bool ulv_present = false;
  SiPowerLevel ulv;                            // level 0 of a state classed ULV
  uint16_t boot_mvdd_mv = 0;
};
// The VDDC of a level: a leakage id (4.9) the list has replaced by its voltage, anything else as it is.
uint16_t si_level_vddc(uint16_t vddc, const LeakageList& leakage);
// si_parse_power_table / si_parse_pplib_clock_info: every state with at most kSiMaxPerformanceLevels levels (clock indices beyond the
// clock-info array skipped), each level's engine and memory clock, VDDC (leakage-patched), VDDCI and PCIe generation (the table's limited by
// the system's), the UVD clocks of the non-clock entry, the ACPI, ULV and AC levels, the highest VDDC, and the boot state patched with the
// boot values. BadBios when a state, its non-clock or a clock info cannot be read.
[[nodiscard]] SiPowerStatus si_power_states(const amd_atom::AmdAtomPowerPlay& powerplay, const SiBootValues& boot, uint8_t system_gen_mask,
                                            const LeakageList& leakage, SiPowerStates* out);
// The states into the facts: the boot state and its MVDD and PCIe generation, the ACPI values, the lowest VDDC (the lowest entry of the VDDC
// voltage table, Dpm.md 1.9) and the highest, ULV, and the AC / DC limits (si_clock_voltage_limits). NoStates without a boot state or without
// a performance or battery state; call after si_apply_voltage_setup.
[[nodiscard]] SiPowerStatus si_apply_power_states(const SiPowerStates& states, uint8_t boot_pcie_gen, SiDpmFacts* facts);

// ---------------------------------------------------------------------------------------------------------------------------------------
// The SMC side

// What the state change needs from blocks outside DPM. Every call happens with the SMC running and the DPM lock held.
class IAmdSiSiPowerHooks {
 public:
  virtual ~IAmdSiSiPowerHooks() = default;
  // The UVD clocks of a new state (radeon_set_uvd_clocks), before or after the engine-clock change as 4.8 steps 3 and 9 decide.
  [[nodiscard]] virtual bool set_uvd_clocks(uint32_t vclk_10khz, uint32_t dclk_10khz) = 0;
  // The VCE clocks (si_set_vce_clock: the VCE MGCG off while either is not 0, on otherwise).
  [[nodiscard]] virtual bool set_vce_clocks(uint32_t evclk_10khz, uint32_t ecclk_10khz) = 0;
  // radeon_set_pcie_lanes then radeon_get_pcie_lanes: the link width after the request.
  virtual uint32_t set_pcie_lanes(uint32_t lanes) = 0;
};

struct SiPowerSetup {
  SiDpmFacts facts;
  SiPowerTunePowerPlay powertune;            // leakage_vddc is set by enable() from the array below
  uint32_t leakage_vddc_count = 0;
  uint16_t leakage_vddc[kCiDependencyEntries] = {};
  bool thermal_protection = false;           // rdev->pm.int_thermal_type != NONE
  uint32_t voltage_response_time_us = 0;     // PowerPlay usVoltageTime (0: kSiVoltageResponseDefaultUs)
  bool dynamic_ac_timing = false;            // the MC register table below was prepared (4.10 steps 1 to 6)
  McRegisterTable mc;
  FanParameters fan;
  uint32_t xclk_10khz = 0;                   // the timer reference clock of 15.5
  SiStateRequest boot;                       // the state current after the start-up
};

// The display facts a state change takes (rdev->pm.dpm.new_active_crtcs and the first active CRTC's watermarks).
struct SiDisplayState {
  uint32_t active_crtc_mask = 0;   // bit n: CRTC n
  uint32_t crtc_index = 0;         // the first active CRTC
  uint32_t wm_high = 0, wm_low = 0, line_time = 0;   // its watermarks and line time (ns); line_time 0: no block values written
};
struct SiChangeInputs {
  SiAdjustInputs adjust;           // the 1.3 inputs (AC power, the display configuration, the display clock, the VCE minimum)
  SiDisplayState display;
};

enum class SiForcedLevel : uint8_t { Auto, Low, High };

class AmdSiSiPower final : public IAmdSiDpmSensors {
 public:
  AmdSiSiPower(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, uint16_t device_id, IAmdSiSiPowerHooks* hooks = nullptr);
  AmdSiSiPower(const AmdSiSiPower&) = delete;
  AmdSiSiPower& operator=(const AmdSiSiPower&) = delete;

  // si_dpm_setup_asic / si_dpm_enable: STATIC_PM_EN; voltage control; the MC register table the caller prepared (dynamic AC timing off
  // without one); thermal protection; the timing registers of 1.2 (BSP, GIT, TP, TPP, SSTP, the display gap, CG_FTV, spread spectrum); the
  // firmware load and its header; the arbiter switch F0 to F1; the state table with its soft registers, ULV registers and arbiter sets; the
  // SPLL table; the arbiter index; the MC register table; PowerTune (4.8 steps 2 to 5: a failing step turns its features off, the start
  // goes on); the response times and deep-sleep registers; the SMC start; NoDisplay; engine-clock control; the DPM start; the thermal
  // auto-throttle source; the thermal controller. The boot state is then current. `bios` is kept for the state changes and must outlive
  // DPM. A failure after the firmware load stops the SMC again.
  [[nodiscard]] SiPowerStatus enable(const SiPowerSetup& setup, const AmdSiFirmwareImage& smc_image, IAmdSiCiPmBios& bios);
  // si_dpm_disable: the thermal controller, ULV, CG_FTV, thermal protection, containment, CAC, spread spectrum, the auto-throttle source,
  // the DPM stop, ResetToDefaults, the SMC stop, the arbiter back on F0. Every step runs; the first failure is returned. Nothing when the SMC
  // does not run.
  [[nodiscard]] SiPowerStatus disable();
  // si_dpm_set_power_state with the adjustment of 1.3 before it (4.8 steps 1 to 13).
  [[nodiscard]] SiPowerStatus set_power_state(const SiStateRequest& requested, const SiChangeInputs& inputs);
  // si_dpm_force_performance_level: SetEnabledLevels / SetForcedLevels with the current state's level count.
  [[nodiscard]] SiPowerStatus force_level(SiForcedLevel level);
  // 1.2 step 6 at a display change (AmdSiDpmTiming's update_display_gap: the gaps, the slow-select CRTC, HasDisplay / NoDisplay).
  [[nodiscard]] SiPowerStatus display_changed(uint32_t active_crtc_mask);

  bool enabled();
  // IAmdSiDpmSensors: the level TARGET_AND_CURRENT_PROFILE_INDEX.CURRENT_STATE_INDEX names in the state the SMC runs, the SMC's thermal
  // sensor (15.5).
  bool dpm_running() override { return enabled(); }
  [[nodiscard]] bool current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz) override;
  [[nodiscard]] bool temperature(int32_t* millicelsius) override;
  // The state the SMC runs (as adjusted), taken under the lock; false while DPM is off (nothing written).
  [[nodiscard]] bool snapshot(SiPowerState* state);
  SiDpmStatus dpm_error() const { return dpm_error_; }
  ThermalStatus thermal_error() const { return thermal_error_; }
  SiPowerTuneStatus powertune_error() const { return powertune_error_; }
  bool dynamic_ac_timing() const { return dynamic_ac_timing_; }
  SiForcedLevel forced_level() const { return forced_; }
  AmdSiPowerTune& powertune() { return powertune_; }
  AmdSiThermal& thermal() { return thermal_; }

 private:
  [[nodiscard]] SiPowerStatus send(uint32_t message);
  [[nodiscard]] SiPowerStatus send(uint32_t message, uint32_t argument);
  [[nodiscard]] SiPowerStatus dpm_status(SiDpmStatus status);
  [[nodiscard]] SiPowerStatus enable_locked(const SiPowerSetup& setup, const AmdSiFirmwareImage& smc_image);
  [[nodiscard]] SiPowerStatus disable_locked();
  [[nodiscard]] SiPowerStatus change_locked(const SiStateRequest& requested, const SiChangeInputs& inputs);
  [[nodiscard]] SiPowerStatus read_header();
  [[nodiscard]] SiPowerStatus write_soft(uint32_t offset, uint32_t value);
  [[nodiscard]] SiPowerStatus write_bytes(uint32_t address, ConstByteView bytes);
  [[nodiscard]] SiPowerStatus write_arbiter_set(uint32_t index, const SiArbSet& set);
  [[nodiscard]] SiPowerStatus upload_state_table(const SiStateTable& table);
  [[nodiscard]] SiPowerStatus upload_driver_state(const SiPowerState& state, const SiLevelContext& ctx);
  [[nodiscard]] SiPowerStatus restrict_levels();
  [[nodiscard]] SiPowerStatus force_locked(SiForcedLevel level);
  [[nodiscard]] SiPowerStatus halt();
  [[nodiscard]] SiPowerStatus resume();
  [[nodiscard]] SiPowerStatus program_response_times();
  [[nodiscard]] SiPowerStatus powertune_status(SiPowerTuneStatus status);
  SiMcSlotClocks mc_slots(const SiPowerState& state) const;
  bool ulv_supported() const;

  AmdSiRegisterAccess& access_;
  AmdSiSmc& smc_;
  Chip chip_;
  IAmdSiSiPowerHooks* hooks_;
  kernel::Mutex mutex_;   // one DPM operation at a time; taken before AmdSiPowerTune's and AmdSiThermal's own locks, never after
  AmdSiPowerTune powertune_;
  AmdSiThermal thermal_;
  IAmdSiCiPmBios* bios_ = nullptr;
  SiPowerSetup setup_;
  SiStateTable table_;
  uint8_t bytes_[kSiStateTableBytes];   // scratch for the encodings (the state table is the largest)
  uint32_t state_start_ = 0, soft_start_ = 0, arb_start_ = 0, spll_start_ = 0;
  SiPowerState current_;
  uint16_t current_lanes_ = 16;
  SiForcedLevel forced_ = SiForcedLevel::Auto;
  bool enabled_ = false;
  bool dynamic_ac_timing_ = false;
  SiDpmStatus dpm_error_ = SiDpmStatus::Ok;
  ThermalStatus thermal_error_ = ThermalStatus::Ok;
  SiPowerTuneStatus powertune_error_ = SiPowerTuneStatus::Ok;
};
static_assert(kSiSpllTableBytes <= kSiStateTableBytes && kSiArbSetBytes <= kSiStateTableBytes);

}  // namespace hardware::amd_si
