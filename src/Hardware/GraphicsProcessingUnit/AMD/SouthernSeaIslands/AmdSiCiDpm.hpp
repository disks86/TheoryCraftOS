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

// The SMU7 state tables of the GFX7 discrete parts (Bonaire, Hawaii) and the SMC operations that work on them
// (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md sections 2 and 5, the SMU7_Discrete layouts of SouthernSeaIslands.Smc.md section 3, generated
// into AmdSiSmcLayouts.hpp, and the PowerTune defaults of SouthernSeaIslands.PowerTune.md section 5, generated into AmdSiCiPowerTune.hpp):
//
//   - the PowerPlay facts the tables are built from (ci_powerplay_from_bios: the VDDC / VDDCI / MVDD dependency tables, phase shedding, CAC
//     leakage, the UVD / VCE / SAMU / ACP limits, PowerTune, PPM, the fan sensitivity, the ULV voltage, the platform caps);
//   - the default DPM and PCIe tables, boot levels and the voltage tables of 2.2 (the SVI2 tables from the dependency tables);
//   - the graphics, memory and link levels of 2.3 / 2.4, the arbiter timings with the Hawaii patch, the ACPI level of 5.7, ULV of 5.8, the
//     multimedia levels of 5.10, the boot levels and header fields of 5.9 / 2.5, the BAPM fields of 5.3 and PmFuses of 5.2, all encoded
//     big-endian into the bytes the SMC takes (ci_build_tables: pure over the BIOS services below);
//   - AmdSiCiDpm: the upload into SMC RAM (the DPM table from SystemFlags on, the arbiter table, PmFuses), CG_ULV_PARAMETER, ULV, CAC,
//     power containment and its level (5.4), the UVD and VCE DPM paths with DPM_TABLE_475 (5.10).
//
// Where Dpm.md section 7 lists a quirk of the Linux code, the hardware intent is followed and the status file says so: PmFuses' TdcWaterfallCtl
// dword is read from the fuse table, the memory ACPI level's MinMvdd is looked up, an empty multimedia table gives no levels rather than a
// failed table for UVD and SAMU (amdgpu), and the ACP voltage is left unscaled as both drivers leave it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiPowerTune.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmLevels.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVideoClocks.hpp"
#include "Allocators/IAllocator.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// SMU7_Discrete level counts (Smc.md section 3).
inline constexpr uint32_t kCiGraphicsLevels = 8;
inline constexpr uint32_t kCiMemoryLevels = 6;
inline constexpr uint32_t kCiLinkLevels = 8;
inline constexpr uint32_t kCiPcieLevels = 6;        // 2.2 step 2
inline constexpr uint32_t kCiMultimediaLevels = 8;
inline constexpr uint32_t kCiVddcLevels = 8, kCiVddciLevels = 4, kCiMvddLevels = 4;
inline constexpr uint32_t kCiDependencyEntries = 16;   // what a dependency table may hold here (the levels are at most 8 of them)
inline constexpr uint32_t kCiFuseEntries = 8;          // 5.2: BapmVddCVid*[8], VddCVid[8]
// 2.1.
inline constexpr uint32_t kCiVoltageScale = 4;
inline constexpr uint16_t kCiGraphicsActivity = 30;
inline constexpr uint16_t kCiMemoryActivity = 10;
inline constexpr uint16_t kCiMemoryLevel0Activity = 0x1F;
inline constexpr uint32_t kCiMclkThreshold = 40000;   // strobe, stutter, EDC, EDC write
inline constexpr uint32_t kCiDeepSleepMinimum = 800;
inline constexpr uint32_t kCiMaxDeepSleepDividerId = 5;
inline constexpr uint32_t kCiUlvParameter = 0x00040035;
// 2.5.
inline constexpr uint16_t kCiVddcVddciDelta = 4000;
inline constexpr uint8_t kCiThermGpio = 17;
inline constexpr uint32_t kCiSclkStepSize = 0x4000;
inline constexpr uint8_t kCiNoGpio = 0x7F;
// 2.2 step 2.
inline constexpr uint32_t kCiLinkDownT = 5, kCiLinkUpT = 30;
// 5.2 / 5.3 / 5.10.
inline constexpr uint16_t kCiFuzzyFanDefault = 4836;
inline constexpr uint8_t kCiSviLoadLineTrim = 3;
inline constexpr uint8_t kCiGpuTjHyst = 8;
inline constexpr uint32_t kCiVceEncodeMinimum = 30000;
// The private feature mask of 5.4.
inline constexpr uint32_t kCiContainmentBapm = 0x1, kCiContainmentTdc = 0x2, kCiContainmentPkgPwr = 0x4;

enum class CiDpmStatus : uint8_t {
  Ok,
  NotCi,           // not Bonaire or Hawaii
  BadTable,        // a dependency table with more entries than kCiDependencyEntries, or a BIOS table that could not be read
  NoLevels,        // an empty VDDC-on-engine-clock or VDDC-on-memory-clock table
  TooManyLevels,   // more distinct clocks than the SMC table has levels, or a voltage table above its slots
  BadClock,        // a memory level at 0, an engine or reference clock of 0
  NoDivider,       // the video BIOS gave no engine dividers, memory-PLL parameters or post divider for a clock
  DoesNotFit,      // a divider, spread value or voltage beyond its field
  BadSpread,       // a spread-spectrum entry with a rate of 0, or one that gives CLK_S = 0
  NoArbiterTiming, // DynamicMemorySettings failed for a clock pair
  EmptyMultimedia, // an empty VCE or ACP table (5.10)
  BadFuses,        // 5.2: a CAC leakage table that does not match the VDDC-on-engine-clock table, or a zero min / max VID
  NoMemory,        // the BIOS scratch space of ci_powerplay_from_bios
  SmcFailed,       // the SMC refused a message, or a write left its RAM
  NoFirmwareTable, // the firmware header gives no DPM, arbiter, fuse or soft-register table, or one that does not fit SMC RAM
  NotUploaded,     // an operation that needs the tables in SMC RAM before upload()
};
const char* ci_dpm_status_name(CiDpmStatus status);

// ---------------------------------------------------------------------------------------------------------------------------------------
// PowerPlay facts

struct CiClockVoltage {
  uint32_t clock_10khz = 0;
  uint16_t voltage_mv = 0;
};
struct CiDependencyTable {
  uint32_t count = 0;
  CiClockVoltage entries[kCiDependencyEntries];
};
struct CiPhaseShedding {
  uint16_t voltage_mv = 0;
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
};
struct CiCacLeakage {
  uint16_t vddc = 0;
  uint32_t leakage = 0;
  uint16_t vddc1 = 0, vddc2 = 0, vddc3 = 0;
};
struct CiUvdLimit {
  uint32_t vclk_10khz = 0, dclk_10khz = 0;
  uint16_t voltage_mv = 0;
};
struct CiPowerTune {
  bool present = false;
  uint8_t revision = 0;
  uint16_t tdp = 0, configurable_tdp = 0, tdc = 0, low_cac_leakage = 0, high_cac_leakage = 0;
  uint16_t maximum_power_delivery_limit = 0;   // revision 1 and later
};
struct CiPpm {
  bool present = false;
  uint32_t dgpu_tdp = 0, tj_max = 0;
};
struct CiPowerPlay {
  uint32_t platform_caps = 0;
  uint16_t ulv_voltage_mv = 0;              // 5.8: usBackbiasTime; 0 means no ULV
  bool ulv_state = false;                   // 5.1: a state carries ATOM_PPLIB_CLASSIFICATION2_ULV (with a ULV voltage, the tables get ULV)
  CiDependencyTable vddc_on_sclk, vddci_on_mclk, vddc_on_mclk, mvdd_on_mclk;
  uint32_t phase_count = 0;
  CiPhaseShedding phase[kCiDependencyEntries];
  uint32_t cac_count = 0;
  bool cac_three_voltages = false;          // the records hold vddc1..3 (the BIOS's new CAC voltage format)
  CiCacLeakage cac[kCiDependencyEntries];
  uint32_t uvd_count = 0;
  CiUvdLimit uvd[kCiMultimediaLevels];
  CiDependencyTable vce, samu, acp;        // VCE: evclk and its voltage
  CiPowerTune power_tune;
  CiPpm ppm;
  uint16_t fan_output_sensitivity = 0;
  uint16_t dc_max_vddc = 0;                  // the MaxOnDc limit's VDDC (0 without the table); the AC limit is the top VDDC-on-engine-clock entry (5.5)
  uint16_t dc_max_vddci = 0;                 // the MaxOnDc limit's VDDCI, patched by the VDDCI leakage list (5.5); the AC limit is the top VDDCI-on-memory-clock entry
  uint32_t dc_max_sclk_10khz = 0, dc_max_mclk_10khz = 0;   // the MaxOnDc limit's engine and memory clocks (0 without the table)
};
// From an opened PowerPlay table. A table the header does not carry is empty; a present one that cannot be read is BadTable, and so is one with
// more entries than the structure keeps (multimedia: kCiMultimediaLevels, the others kCiDependencyEntries). NoMemory when the scratch space
// (several KB, from `allocator`) cannot be had.
[[nodiscard]] CiDpmStatus ci_powerplay_from_bios(const amd_atom::AmdAtomPowerPlay& powerplay, allocators::IAllocator& allocator, CiPowerPlay* out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// The video BIOS services the levels need (Dpm.md "AtomBIOS" calls).

struct CiEngineDividers {
  uint32_t fb_div = 0;        // ATOM_S_MPLL_FB_DIVIDER as returned: integer << 16 | fraction
  uint32_t ref_div = 0;       // ucPllRefDiv
  uint32_t pll_post_div = 0;  // ucPllPostDiv: the VCO is sclk * this
  uint32_t post_divider = 0;  // the clock dword's ucPostDiv: SclkDid
};
struct CiMemoryPll {
  uint32_t clkf = 0, clkfrac = 0, vco_mode = 0, bwcntl = 0, post_div = 0, yclk_sel = 0, dll_speed = 0;
  bool qdr = false;
};
struct CiSpread {
  uint32_t rate = 0, percentage = 0;
};
struct CiArbTiming {
  uint32_t dram_timing = 0, dram_timing2 = 0;
  uint8_t burst_time = 0;
};
class IAmdSiCiPmBios {
 public:
  virtual ~IAmdSiCiPmBios() = default;
  // ComputeMemoryEnginePLL with COMPUTE_GPUCLK_INPUT_FLAG_SCLK.
  [[nodiscard]] virtual bool engine_dividers(uint32_t sclk_10khz, CiEngineDividers* out) = 0;
  // ComputeMemoryClockParam.
  [[nodiscard]] virtual bool memory_pll(uint32_t mclk_10khz, bool strobe, CiMemoryPll* out) = 0;
  // ASIC_InternalSS_Info entries for the engine (at the VCO) and the memory (at the nominal frequency); false when there is none.
  [[nodiscard]] virtual bool engine_spread(uint32_t vco_10khz, CiSpread* out) = 0;
  [[nodiscard]] virtual bool memory_spread(uint32_t nominal_10khz, CiSpread* out) = 0;
  // DynamicMemorySettings for the pair, then MC_ARB_DRAM_TIMING, MC_ARB_DRAM_TIMING2 and MC_ARB_BURST_TIME bits 4:0 read back.
  [[nodiscard]] virtual bool arbiter_timing(uint32_t sclk_10khz, uint32_t mclk_10khz, CiArbTiming* out) = 0;
};

// The video BIOS implementation over the interpreter (null: every service fails) and the registers the arbiter values are read from.
// `firmware_capability` is FirmwareInfo's usFirmwareCapability (the engine / memory spread support bits).
class AmdSiAtomCiPmBios final : public IAmdSiCiPmBios {
 public:
  AmdSiAtomCiPmBios(amd_atom::AmdAtomInterpreter* interpreter, const amd_atom::AmdAtomImage& image, AmdSiRegisterAccess& access,
                    uint32_t firmware_capability)
      : interpreter_(interpreter), image_(image), access_(access), firmware_capability_(firmware_capability) {}
  [[nodiscard]] bool engine_dividers(uint32_t sclk_10khz, CiEngineDividers* out) override;
  [[nodiscard]] bool memory_pll(uint32_t mclk_10khz, bool strobe, CiMemoryPll* out) override;
  [[nodiscard]] bool engine_spread(uint32_t vco_10khz, CiSpread* out) override;
  [[nodiscard]] bool memory_spread(uint32_t nominal_10khz, CiSpread* out) override;
  [[nodiscard]] bool arbiter_timing(uint32_t sclk_10khz, uint32_t mclk_10khz, CiArbTiming* out) override;

 private:
  amd_atom::AmdAtomInterpreter* interpreter_;
  const amd_atom::AmdAtomImage& image_;
  AmdSiRegisterAccess& access_;
  uint32_t firmware_capability_;
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// Inputs of the table build

enum class CiVoltageControl : uint8_t { None, Gpio, Svi2 };
struct CiVoltageEntry {
  uint16_t value_mv = 0;
  uint32_t smio_low = 0;   // GPIO: the pin pattern of this voltage
};
struct CiVoltageTable {
  uint32_t count = 0;
  CiVoltageEntry entries[kCiDependencyEntries];
  uint32_t mask_low = 0;   // GPIO: the pins the patterns use (SmioMask*)
};
// The SVI2 voltage table of a dependency table: its voltages in order, no pins; trimmed to the `slots` highest entries when longer.
CiVoltageTable ci_svi2_voltage_table(const CiDependencyTable& dependency, uint32_t slots);

struct CiPcieCaps {
  uint8_t powersave_min_gen = 0, powersave_max_gen = 0, performance_min_gen = 0, performance_max_gen = 0;   // 0 = gen 1
  uint16_t powersave_min_lanes = 0, powersave_max_lanes = 0, performance_min_lanes = 0, performance_max_lanes = 0;
};
// The clock registers read when the driver starts (CG_SPLL_*, MPLL_*, DLL_CNTL, MCLK_PWRMGT_CNTL).
struct CiClockRegisters {
  uint32_t spll_func_cntl = 0, spll_func_cntl_2 = 0, spll_func_cntl_3 = 0, spll_func_cntl_4 = 0, spll_spread = 0, spll_spread_2 = 0;
  uint32_t dll_cntl = 0, mclk_pwrmgt_cntl = 0, mpll_ad_func_cntl = 0, mpll_dq_func_cntl = 0, mpll_func_cntl = 0, mpll_func_cntl_1 = 0,
           mpll_func_cntl_2 = 0, mpll_ss1 = 0, mpll_ss2 = 0;
};
struct CiMemoryFacts {
  uint32_t mc_seq_misc0 = 0, mc_seq_misc5 = 0, mc_seq_misc6 = 0, mc_seq_misc7 = 0;
  uint32_t dpg_pipe_stutter_control = 0;
  uint32_t active_crtcs = 0;
  bool uvd_active = false;
  bool dll_default_on = false;   // GDDR5 outside strobe mode: the driver's default (off)
};
struct CiDpmOptions {
  bool sclk_spread = false, mclk_spread = false;   // the ASIC spread table has engine / memory entries
  bool sclk_deep_sleep = true;
  bool phase_shed_control = true;
  bool power_containment = true;
  bool bapm = true;          // 5.1: off on Hawaii
  bool tdc_limit = true;
  bool pkg_pwr_limit = true;
  bool cac = true;
  bool uvd_dpm = true;
  bool mclk_dpm = true;      // 2.1: off on 0x6658 with the older MC microcode
  bool stutter = true;
  bool fps_limits = false;
  bool vddci_controlled = false, mvdd_controlled = false;
  CiVoltageControl voltage_control = CiVoltageControl::Svi2;   // VDDC
  // How VDDCI and MVDD are controlled (ci_dpm_init): their voltage levels carry GPIO patterns only under GPIO control.
  CiVoltageControl vddci_control = CiVoltageControl::None, mvdd_control = CiVoltageControl::None;
  uint8_t vr_hot_gpio = kCiNoGpio, ac_dc_gpio = kCiNoGpio;   // the BIOS GPIO pin shifts
};
// 5.1 / 2.1 per chip and board: BAPM off on Hawaii, memory-clock DPM off on 0x6658 with `old_mc_firmware`.
CiDpmOptions ci_default_options(Chip chip, uint16_t device_id, bool old_mc_firmware);
// PowerTune companion section 5 by device (5.1): Hawaii XT, Hawaii Pro, Saturn XT, else Bonaire XT.
const tables::CiPowerTuneDefaults& ci_power_tune_defaults(uint16_t device_id);

struct CiBootState {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;     // the BIOS boot clocks (FirmwareInfo)
  uint16_t vddc_mv = 0, vddci_mv = 0, mvdd_mv = 0;
  uint32_t state_sclk_10khz = 0, state_mclk_10khz = 0;   // the PowerPlay boot state's level 0 (5.9)
};

struct CiDpmInputs {
  Chip chip = Chip::Bonaire;
  uint16_t device_id = 0;
  uint8_t revision = 0;
  CiPowerPlay powerplay;
  CiBootState boot;
  uint16_t acpi_vddc_mv = 0, acpi_vddci_mv = 0;   // the PowerPlay ACPI state's voltages; 0 when the table has none
  CiPcieCaps pcie;
  uint32_t spll_reference_10khz = 0, mpll_reference_10khz = 0;
  CiClockRegisters clocks;
  CiMemoryFacts memory;
  CiVoltageTable vddc, vddci, mvdd;
  CiDpmOptions options;
  // ci_populate_and_upload_sclk_mclk_dpm_levels (DPMTABLE_OD_UPDATE_*): a state whose top clock is not a level of the default table puts it
  // in place of the top level's clock. 0 keeps the table's clock.
  uint32_t overdrive_sclk_10khz = 0, overdrive_mclk_10khz = 0;
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// The built tables

struct CiDpmLevel {
  uint32_t value = 0;     // clock (10 kHz) or, for PCIe, the generation
  uint32_t param = 0;     // PCIe: lanes
  bool enabled = false;
};
struct CiDpmLevels {
  uint32_t count = 0;
  CiDpmLevel levels[kCiGraphicsLevels];
  uint32_t enabled_mask() const;
};
struct CiTables {
  CiDpmLevels sclk, mclk, pcie;
  uint8_t graphics_boot_level = 0, memory_boot_level = 0;
  uint32_t uvd_count = 0, vce_count = 0, acp_count = 0, samu_count = 0;
  bool ulv = false;
  uint8_t dpm[2024] = {};          // SMU7_Discrete_DpmTable, big-endian
  uint8_t arbiter[576] = {};       // SMU7_Discrete_MCArbDramTimingTable
  uint8_t fuses[76] = {};          // SMU7_Discrete_PmFuses (meaningful with power containment)
  bool fuses_valid = false;
};

// 2.2: the default DPM tables (distinct clocks of the VDDC dependency tables, the first level of each enabled) and the six PCIe levels.
[[nodiscard]] CiDpmStatus ci_default_dpm_tables(const CiDpmInputs& in, CiTables* out);
// 2.4: the Hawaii MC_ARB_DRAM_TIMING2 patch (ci_register_patching_mc_arb); the value unchanged on other boards and memory clocks.
uint32_t ci_patch_arb_timing2(uint16_t device_id, uint8_t revision, uint32_t mc_seq_misc0, uint32_t sclk_10khz, uint32_t mclk_10khz,
                              uint32_t timing2);
// 5.2 VID of a voltage (SVI2, 6.25 mV steps); 0 above 1550 mV.
constexpr uint8_t ci_convert_to_vid(uint32_t mv) { return mv * 4 > 6200 ? 0 : static_cast<uint8_t>((6200 - 4 * mv) / 25); }
// 2.3: the deep-sleep divider id of an engine clock.
uint8_t ci_deep_sleep_divider_id(uint32_t sclk_10khz);
// r600_encode_pci_lane_width: 1, 2, 4, 8, 12, 16 lanes to 1..6; any other count to 0.
uint8_t ci_encode_lanes(uint32_t lanes);

// The whole SMC table set of 5.9: every level, the ACPI and ULV levels, the multimedia levels, arbiter timings, boot levels, the header
// fields of 2.5, BAPM and PmFuses. Nothing is written to the hardware; `bios` is asked for the dividers, PLL parameters, spreads and timings.
[[nodiscard]] CiDpmStatus ci_build_tables(const CiDpmInputs& in, IAmdSiCiPmBios& bios, IAmdSiClockDividers& multimedia_dividers, CiTables* out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// The SMC side

// The video engine's part of 5.10 (null while no VCE engine is driven).
class IAmdSiCiEngineHooks {
 public:
  virtual ~IAmdSiCiEngineHooks() = default;
  virtual void vce_clock_gating(bool gate) = 0;
};

class AmdSiCiDpm {
 public:
  AmdSiCiDpm(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip, IAmdSiCiEngineHooks* hooks = nullptr);
  AmdSiCiDpm(const AmdSiCiDpm&) = delete;
  AmdSiCiDpm& operator=(const AmdSiCiDpm&) = delete;

  // 5.9 / 2.5: the firmware header's tables (DpmTable, SoftRegisters, mcArbDramTimingTable, PmFuseTable), then the DPM table from SystemFlags
  // on (everything but the three PID controllers), the arbiter table and, with power containment, PmFuses (its TdcWaterfallCtl dword read
  // from the fuse table first, the three bytes after it kept); CG_ULV_PARAMETER when the tables have ULV. The inputs are kept for the run-time
  // operations below. Stops at the first failure.
  [[nodiscard]] CiDpmStatus upload(const CiDpmInputs& in, const CiTables& tables);
  // 5.8: EnableULV / DisableULV when the tables have ULV; nothing otherwise.
  [[nodiscard]] CiDpmStatus enable_ulv(bool enable);
  // 5.4: EnableCac / DisableCac with the CAC option.
  [[nodiscard]] CiDpmStatus enable_cac(bool enable);
  // 5.4: the containment steps in order, keeping the feature mask; disable sends TDCLimitDisable, DisableDTE, PkgPwrLimitDisable for the set
  // flags (every one tried; the first failure returned) and clears it.
  [[nodiscard]] CiDpmStatus enable_power_containment(bool enable);
  // 5.4 ci_power_control_set_level: OverDriveSetTargetTdp with (100 - adjustment) * usConfigurableTDP / 100 watts. Nothing without the
  // containment option. An adjustment above 100 is held at 100.
  [[nodiscard]] CiDpmStatus set_power_level(uint32_t adjustment_percent);
  // 5.10: UVD on / off, on AC or battery (the AC or DC maximum VDDC limits the mask).
  [[nodiscard]] CiDpmStatus uvd_dpm(bool on, bool ac_power);
  // 5.10: VCE encoding starts / stops (the clock gating through the hooks).
  [[nodiscard]] CiDpmStatus vce_dpm(bool on, bool ac_power);

  // ci_dpm_set_power_state: the GraphicsLevel array and its count (`graphics`), the MemoryLevel array and its count (`memory`) of rebuilt
  // tables, and with either the arbiter table (ci_program_memory_timing_parameters).
  [[nodiscard]] CiDpmStatus upload_levels(const CiTables& tables, bool graphics, bool memory);
  // ci_upload_dpm_level_enable_mask: SCLKDPM_SetEnabledMask and MCLKDPM_SetEnabledMask with the masks a state allows; a mask of 0 is not sent
  // (as the drivers do). While UVD runs memory level 0 stays off (5.10), and comes back when UVD stops.
  [[nodiscard]] CiDpmStatus set_enabled_masks(uint32_t sclk_mask, uint32_t mclk_mask);
  // A 32-bit field of SMU7_SoftRegisters (big-endian in SMC RAM).
  [[nodiscard]] CiDpmStatus write_soft_register(uint32_t offset, uint32_t value);

  bool uploaded() const { return uploaded_; }
  bool uvd_on() const { return uvd_on_; }
  bool vce_on() const { return vce_on_; }
  uint32_t graphics_enable_mask() const { return sclk_mask_; }
  uint32_t dpm_table_start() const { return dpm_table_; }
  uint32_t soft_registers_start() const { return soft_registers_; }
  uint32_t arbiter_table_start() const { return arbiter_table_; }
  uint32_t fuse_table_start() const { return fuse_table_; }
  uint32_t containment_features() const { return containment_; }
  uint32_t memory_enable_mask() const { return mclk_mask_; }
  bool ulv_enabled() const { return ulv_enabled_; }
  // The masks the multimedia paths sent last (5.10 step 2).
  uint32_t uvd_mask() const { return uvd_mask_; }
  uint32_t vce_mask() const { return vce_mask_; }
  uint8_t vce_boot_level() const { return vce_boot_level_; }

 private:
  [[nodiscard]] CiDpmStatus send(uint32_t message);
  [[nodiscard]] CiDpmStatus send(uint32_t message, uint32_t argument);
  [[nodiscard]] CiDpmStatus header_table(Smu7HeaderField field, uint32_t bytes, uint32_t* address);
  // 5.10 step 2: the entries, from the top, whose voltage is at most the AC or DC limit; with `all` every such entry, else only the highest.
  uint32_t multimedia_mask(const uint16_t* voltages, uint32_t count, bool ac_power, bool all) const;
  void set_boot_level_field(uint32_t shift, uint8_t level);

  AmdSiRegisterAccess& access_;
  AmdSiSmc& smc_;
  Chip chip_;
  IAmdSiCiEngineHooks* hooks_;
  kernel::Mutex mutex_;   // one operation at a time on the SMC tables and the state below

  bool uploaded_ = false;
  uint32_t dpm_table_ = 0, soft_registers_ = 0, arbiter_table_ = 0, fuse_table_ = 0;
  CiDpmOptions options_;
  CiPowerTune power_tune_;
  uint16_t ac_max_vddc_ = 0, dc_max_vddc_ = 0;   // 5.10: the limits of the multimedia masks
  uint32_t uvd_count_ = 0, vce_count_ = 0;
  uint16_t uvd_voltage_[kCiMultimediaLevels] = {};
  uint16_t vce_voltage_[kCiMultimediaLevels] = {};
  uint32_t vce_clock_[kCiMultimediaLevels] = {};
  bool vce_on_ = false, uvd_on_ = false;
  bool has_ulv_ = false, ulv_enabled_ = false;
  uint32_t containment_ = 0;
  bool cac_enabled_ = false;
  uint32_t mclk_mask_ = 0, sclk_mask_ = 0;
  bool mclk_level0_cleared_ = false;
  uint32_t uvd_mask_ = 0, vce_mask_ = 0;
  uint8_t vce_boot_level_ = 0;
};

}  // namespace hardware::amd_si
