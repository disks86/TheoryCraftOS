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

// The DPM start-up, shut-down and state changes of the GFX7 discrete parts (Bonaire, Hawaii): docs/Hardware/AMD/SouthernSeaIslands.Dpm.md
// 5.9 "Start-up order" and 5.1, over the tables of AmdSiCiDpm (2.2 to 2.5, 5.2 to 5.10), the MC register table of 5.6 (AmdSiMcRegisters),
// the leakage patching of 5.5 (AmdSiLeakage) and the thermal controller of 5.11 (AmdSiThermal):
//
//   - from the video BIOS: how each rail is controlled (VDDC by a GPIO LUT, else SVI2; VDDCI and MVDD only with their platform caps, the
//     cap cleared when neither object exists), the voltage tables (GPIO: the LUT's voltages and pin patterns; SVI2: the voltages of the
//     on-memory-clock dependency tables, trimmed to the SMC slots), the GPIO pins of GPIO_Pin_LUT (VR-hot, AC/DC, PCC, 5.1), the PowerPlay
//     states with the PCIe capabilities they give, and the internal thermal sensor;
//   - the state adjustment before each change (battery clamps, memory-clock switching off with several displays or a short vertical blank,
//     the VCE clocks), the overdrive rebuild of the top level, the enable masks the state allows and the forced levels;
//   - AmdSiCiPower: enable (5.9 steps 1 to 10, including the firmware load and the SMC start), disable in the reverse order, the state
//     change with level freeze, the forced levels, the display-gap programme and the multimedia paths, under one lock.
//
// Facts the hardware document leaves open were taken from the reference drivers and are listed in the status file (open-gap table): the
// voltage-change-control defaults, the VoltageChangeTimeout value, the memory-arbiter F1 registers, the LCAC values of the memory-clock DPM
// start, the event source of the thermal auto-throttle, the display-gap formula and the vertical-blank limits of memory-clock switching.
// Where the drivers' code does not do what it evidently intends (the PCIe generation and lane arguments of the clock-info parse, the forced
// PCIe level that sends the enum), the intent is followed.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmSensors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiThermal.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_si {

// CISLANDS_MAX_HARDWARE_POWERLEVELS: a CI PowerPlay state has at most two levels the driver uses.
inline constexpr uint32_t kCiStateLevels = 2;
// The memory-arbiter register sets (MC_CG_ARB_FREQ_F0..F3).
inline constexpr uint8_t kCiArbF0 = 0x0A, kCiArbF1 = 0x0B, kCiArbF2 = 0x0C, kCiArbF3 = 0x0D;
// PCIe generation codes as the PowerPlay clock info and the link levels hold them (0 = 2.5, 1 = 5, 2 = 8 GT/s), and a system's mask of them.
inline constexpr uint8_t kCiPcieGen1 = 0, kCiPcieGen2 = 1, kCiPcieGen3 = 2;
inline constexpr uint8_t kCiSystemGen1 = 0x1, kCiSystemGen2 = 0x2, kCiSystemGen3 = 0x4;

enum class CiPowerStatus : uint8_t {
  Ok,
  NotCi,           // not Bonaire or Hawaii
  BadBios,         // the voltage object table, GPIO_Pin_LUT or a PowerPlay state could not be read
  NoStates,        // the PowerPlay table has neither a performance nor a battery state (no PCIe capabilities), or no state to run
  BadState,        // a state with no level
  BadTable,        // a GPIO voltage LUT whose pin patterns do not fit the SMC's 8-bit Smio fields
  SmcRunning,      // enable while the SMC runs (5.9: the start-up refuses, as the drivers do)
  NoFirmware,      // no SMC image
  SmcFailed,       // the SMC image did not load or start, or the SMC refused a message
  StartTimeout,    // FIRMWARE_FLAGS.INTERRUPTS_ENABLED never came up after the start
  DpmFailed,       // a table build or upload failed: dpm_error() says which
  ThermalFailed,   // the thermal controller refused (thermal_error())
  NotEnabled,      // an operation that needs DPM running
  LevelTimeout,    // a forced level the SMC did not report within the register timeout
};
const char* ci_power_status_name(CiPowerStatus status);

// ---------------------------------------------------------------------------------------------------------------------------------------
// From the video BIOS

struct CiVoltageSetup {
  CiVoltageControl vddc = CiVoltageControl::None, vddci = CiVoltageControl::None, mvdd = CiVoltageControl::None;
  // The PowerPlay platform caps with ATOM_PP_PLATFORM_CAP_VDDCI_CONTROL / _MVDDCONTROL cleared when the BIOS has no object for the rail.
  uint32_t platform_caps = 0;
  CiVoltageTable vddc_table, vddci_table, mvdd_table;
};
// The voltage control of each rail and its voltage table. BadBios when the voltage object table is there but cannot be walked (no table at
// all is "no control"); BadTable when a GPIO LUT has more entries than CiVoltageTable holds or a pattern above 8 bits.
[[nodiscard]] CiPowerStatus ci_voltage_setup(const amd_atom::AmdAtomImage& image, const CiPowerPlay& powerplay, CiVoltageSetup* out);
// The setup into the build inputs: the tables, the per-rail control, the VDDCI / MVDD "controlled" flags and the platform caps.
void ci_apply_voltage_setup(const CiVoltageSetup& setup, CiDpmInputs* in);

// The GPIO_Pin_LUT pins of 5.1 (bit shifts; kCiNoGpio when the pin is absent).
struct CiGpioPins {
  uint8_t vr_hot = kCiNoGpio;   // VDDC_VRHOT_GPIO_PINID: VRHotGpio, and the REGULATOR_HOT cap set (cleared when absent)
  uint8_t ac_dc = kCiNoGpio;    // PP_AC_DC_SWITCH_GPIO_PINID: AcDcGpio, and the HARDWAREDC cap set (cleared when absent)
  uint8_t pcc = kCiNoGpio;      // VDDC_PCC_GPIO_PINID: selects the CNB_PWRMGT_CNTL field 5.1 lists
  uint32_t platform_caps = 0;   // the caps given, with REGULATOR_HOT and HARDWAREDC set or cleared as above
};
// BadBios when GPIO_Pin_LUT is present but malformed; no table gives every pin absent.
[[nodiscard]] CiPowerStatus ci_gpio_pins(const amd_atom::AmdAtomImage& image, uint32_t platform_caps, CiGpioPins* out);
// The pins into the build inputs (the GPIO options and the platform caps).
void ci_apply_gpio_pins(const CiGpioPins& pins, CiDpmInputs* in);
// 5.1: CNB_PWRMGT_CNTL with the field the PCC pin's shift selects (0: GNB_SLOW_MODE 1, 1: GNB_SLOW_MODE 2, 2: GNB_SLOW, 3: FORCE_NB_PS1,
// 4: DPM_ENABLED); the register unchanged for an absent pin or another shift.
uint32_t ci_pcc_cnb_pwrmgt(uint8_t pcc_shift, uint32_t cnb_pwrmgt_cntl);

struct CiPowerLevel {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  uint8_t pcie_gen = 0;      // kCiPcieGen*
  uint16_t pcie_lanes = 0;
};
struct CiPowerState {
  uint32_t level_count = 0;
  CiPowerLevel levels[kCiStateLevels];
  uint16_t classification = 0, classification2 = 0;
  // The VCE state while encoding (rps->vce_active): its clocks raise level 0 (ci_apply_state_adjust_rules).
  bool vce_active = false;
  uint32_t vce_sclk_10khz = 0, vce_mclk_10khz = 0, evclk_10khz = 0, ecclk_10khz = 0;
  uint8_t ui_class() const { return static_cast<uint8_t>(classification & 0x7); }
  bool boot() const { return (classification & 0x0008) != 0; }
};
// The boot link and clocks (ci_dpm_init: vbios_boot_state): the FirmwareInfo boot clocks, PCIE_LC_SPEED_CNTL.LC_CURRENT_DATA_RATE and
// PCIE_LC_LINK_WIDTH_CNTL.LC_LINK_WIDTH_RD.
struct CiBootLink {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  uint8_t pcie_gen = 0;
  uint16_t pcie_lanes = 16;
};
// LC_LINK_WIDTH_RD to lanes: 1, 2, 4, 8, 12 for codes 1 to 5; 16 for 0, 6 and anything else (radeon ci_get_current_pcie_lane_number).
uint16_t ci_lanes_from_link_width(uint32_t link_width_rd);
// A system's generation mask from the highest link speed both ends support (PCIe link-speed code: 1 = 2.5, 2 = 5, 3 = 8 GT/s and up).
uint8_t ci_system_gen_mask(uint32_t max_link_speed);
// A level's generation from the table's: the table's generation when the system supports it, else the highest lower one it does.
uint8_t ci_level_pcie_gen(uint8_t system_gen_mask, uint8_t table_gen);
// A level's lanes: the table's count when it is a valid width (1, 2, 4, 8, 12, 16), else the boot lanes.
uint16_t ci_level_pcie_lanes(uint16_t boot_lanes, uint16_t table_lanes);

struct CiPowerStates {
  bool has_performance = false, has_battery = false, has_boot = false;
  CiPowerState performance, battery, boot;   // the first state of each kind; the boot state's levels carry the boot clocks and link
  CiPcieCaps pcie;
  uint8_t acpi_pcie_gen = 0;
};
// ci_parse_power_table / ci_parse_pplib_clock_info: every state (at most kCiStateLevels levels each; clock indices beyond the clock-info
// array are skipped), the PCIe capabilities of the battery and performance states (one kind copies the other; neither is NoStates), the
// boot state patched with the boot clocks and link. BadBios when a state, its non-clock or a clock info cannot be read.
[[nodiscard]] CiPowerStatus ci_power_states(const amd_atom::AmdAtomPowerPlay& powerplay, const CiBootLink& boot, uint8_t system_gen_mask,
                                            CiPowerStates* out);

// The facts the adjustment of a requested state takes (ci_apply_state_adjust_rules).
struct CiAdjustInputs {
  bool ac_power = true;
  uint32_t active_crtcs = 0;
  bool vblank_too_short = false;
  uint32_t dc_max_sclk_10khz = 0, dc_max_mclk_10khz = 0;   // the MaxOnDc limits (0: the AC limits, i.e. no clamp)
};
// Memory-clock switching needs a vertical blank of at least 450 us (GDDR5) or 300 us, and at most 120 Hz (ci_dpm_vblank_too_short).
bool ci_vblank_too_short(bool gddr5, uint32_t refresh_hz, uint32_t vblank_us);
// The adjusted state: on battery every level clamped to the DC clocks; level 0's engine clock its own, its memory clock the top level's
// when memory-clock switching is off (several CRTCs or a short blank) else its own, both raised to the VCE state's while encoding; level 1
// not below level 0 (the memory clocks the other way round with switching off). BadState for a state with no level.
[[nodiscard]] CiPowerStatus ci_adjust_state(const CiPowerState& requested, const CiAdjustInputs& in, CiPowerState* out);

struct CiLevelMasks {
  uint32_t sclk = 0, mclk = 0, pcie = 0;
};
// ci_trim_dpm_states: a level is allowed when its clock lies between the state's first and last level (PCIe: generation and lanes both, the
// later duplicates of an allowed pair dropped).
CiLevelMasks ci_level_masks(const CiTables& tables, const CiPowerState& state);

enum class CiForcedLevel : uint8_t { Auto, Low, High };

// The display facts of the display-gap programme (ci_program_display_gap).
struct CiDisplayConfig {
  uint32_t active_crtcs = 0;
  uint32_t refresh_hz = 0;    // 0: 60
  uint32_t vblank_us = 0xFFFFFFFF;   // 0xFFFFFFFF: no display (500 us is used)
};

// Everything enable() takes beyond the hardware: the build inputs (voltage setup, pins and options applied), the states, the facts of the
// SMC programme, and the MC register table (when `dynamic_ac_timing`).
struct CiPowerSetup {
  CiDpmInputs inputs;
  CiPowerStates states;
  CiGpioPins pins;
  bool thermal_protection = false;   // the PowerPlay thermal controller is the internal one (ci_dpm_init: int_thermal_type)
  bool sclk_deep_sleep = true;       // caps_sclk_ds
  bool dynamic_ac_timing = false;    // the MC register table was prepared (mc_prepare_register_table)
  McRegisterTable mc;
  FanParameters fan;
  uint32_t xclk_10khz = 0;
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// The SMC side

class AmdSiCiPower final : public IAmdSiDpmSensors {
 public:
  AmdSiCiPower(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, IAmdSiCiEngineHooks* hooks = nullptr);
  AmdSiCiPower(const AmdSiCiPower&) = delete;
  AmdSiCiPower& operator=(const AmdSiCiPower&) = delete;

  // 5.9 start-up order: the PCC field (5.1); voltage control and the tables; the MC register table; spread spectrum, thermal protection,
  // SSTP, display gap, voltage change control; the firmware load, its header, the arbiter switch F0 to F1; the SMC tables (AmdSiCiDpm), the
  // arbiter index, the MC register slots and PmFuses; the SMC start, the VR-hot interrupt, NoDisplay, engine-clock control; ULV, the
  // deep-sleep master switch, the DPM start; CAC, power containment, the containment level; the thermal auto-throttle source; the thermal
  // controller. The boot state is then current. `bios` and `dividers` are kept for the overdrive rebuilds of set_power_state() and must
  // outlive DPM. A failure after the firmware load stops the SMC again.
  [[nodiscard]] CiPowerStatus enable(const CiPowerSetup& setup, const AmdSiFirmwareImage& smc_image, IAmdSiCiPmBios& bios,
                                     IAmdSiClockDividers& dividers);
  // ci_dpm_disable: UVD off, the thermal controller, protection, containment, CAC, spread spectrum, the auto-throttle source, the DPM stop,
  // deep sleep, ULV, voltage change control, ResetToDefaults, the SMC stop, the arbiter back on F0. Every step runs; the first failure is
  // returned. Nothing when the SMC does not run.
  [[nodiscard]] CiPowerStatus disable();
  // ci_dpm_set_power_state: the state adjusted, the overdrive levels found, the levels frozen, rebuilt and uploaded (with the MC sets and the
  // arbiter timings), the VCE DPM following the state, the levels unfrozen and the enable masks uploaded.
  [[nodiscard]] CiPowerStatus set_power_state(const CiPowerState& requested, const CiAdjustInputs& adjust);
  // ci_dpm_force_performance_level: High / Low the highest / lowest allowed PCIe, engine and memory level, each waited for in
  // TARGET_AND_CURRENT_PROFILE_INDEX(_1); Auto unforces PCIe and uploads the state's masks again.
  [[nodiscard]] CiPowerStatus force_level(CiForcedLevel level);
  // ci_program_display_gap: DISP_GAP, CG_DISPLAY_GAP_CNTL2, PreVBlankGap and VBlankTimeout, then HasDisplay for exactly one CRTC, else
  // NoDisplay.
  [[nodiscard]] CiPowerStatus display_changed(const CiDisplayConfig& display);
  // 5.10 through AmdSiCiDpm, on AC or battery.
  [[nodiscard]] CiPowerStatus uvd_dpm(bool on, bool ac_power);
  [[nodiscard]] CiPowerStatus vce_dpm(bool on, bool ac_power);

  bool enabled();
  // IAmdSiDpmSensors: the engine and memory levels TARGET_AND_CURRENT_PROFILE_INDEX (SMC 0xC0200014) names, CURR_SCLK_INDEX into the
  // engine-clock DPM table and CURR_MCLK_INDEX into the memory-clock one the SMC runs (0 for an index past a table), and the SMC's thermal
  // sensor (15.5).
  bool dpm_running() override { return enabled(); }
  [[nodiscard]] bool current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz) override;
  [[nodiscard]] bool temperature(int32_t* millicelsius) override;
  // The state the SMC runs (its levels as adjusted), taken under the lock; false while DPM is off (nothing written).
  [[nodiscard]] bool snapshot(CiPowerState* state);
  CiDpmStatus dpm_error() const { return dpm_error_; }
  ThermalStatus thermal_error() const { return thermal_error_; }
  // The masks uploaded last (the forced ones while a level is forced).
  CiLevelMasks masks() const { return masks_; }
  CiForcedLevel forced_level() const { return forced_; }
  bool dynamic_ac_timing() const { return dynamic_ac_timing_; }
  AmdSiCiDpm& dpm() { return dpm_; }
  AmdSiThermal& thermal() { return thermal_; }

 private:
  [[nodiscard]] CiPowerStatus send(uint32_t message);
  [[nodiscard]] CiPowerStatus send(uint32_t message, uint32_t argument);
  [[nodiscard]] CiPowerStatus dpm_status(CiDpmStatus status);
  [[nodiscard]] CiPowerStatus enable_locked(const CiPowerSetup& setup, const AmdSiFirmwareImage& smc_image);
  [[nodiscard]] CiPowerStatus start_dpm();
  [[nodiscard]] CiPowerStatus stop_dpm();
  [[nodiscard]] CiPowerStatus disable_locked();
  [[nodiscard]] CiPowerStatus upload_masks();
  [[nodiscard]] CiPowerStatus wait_index(uint32_t address, driver::RegisterField field, uint32_t level);
  [[nodiscard]] CiPowerStatus force_locked(CiForcedLevel level);
  [[nodiscard]] bool copy_arbiter_set(uint8_t from, uint8_t to);
  void program_vc(bool on);
  CiMcLevelClocks mc_levels(const CiTables& tables) const;

  AmdSiRegisterAccess& access_;
  AmdSiSmc& smc_;
  Chip chip_;
  kernel::Mutex mutex_;   // one DPM operation at a time; taken before AmdSiCiDpm's and AmdSiThermal's own locks, never after
  AmdSiCiDpm dpm_;
  AmdSiThermal thermal_;
  IAmdSiCiPmBios* bios_ = nullptr;
  IAmdSiClockDividers* dividers_ = nullptr;
  CiPowerSetup setup_;
  CiTables tables_;       // the tables the SMC runs
  CiTables rebuilt_;      // scratch for an overdrive rebuild
  CiPowerState current_;
  CiLevelMasks state_masks_, masks_;
  CiForcedLevel forced_ = CiForcedLevel::Auto;
  uint32_t overdrive_sclk_ = 0, overdrive_mclk_ = 0;
  bool enabled_ = false;
  bool dynamic_ac_timing_ = false;
  CiDpmStatus dpm_error_ = CiDpmStatus::Ok;
  ThermalStatus thermal_error_ = ThermalStatus::Ok;
};

}  // namespace hardware::amd_si
