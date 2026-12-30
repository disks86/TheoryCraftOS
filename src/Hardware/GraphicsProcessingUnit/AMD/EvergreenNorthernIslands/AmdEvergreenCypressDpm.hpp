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

// Cypress DPM of the Evergreen discrete chips (Cedar, Redwood, Juniper, Cypress, Hemlock), docs/Hardware/AMD/EvergreenNorthernIslands.md
// 15.7 "Cypress DPM enable order" and "State change", built on the RV770 DPM of R600R700.Dpm.md section 7 (the RV740 clock forms, the
// state table of the Dpm companion section 1, the MC register table of section 2, the PPSMC messages of section 4).
//
// The SMC firmware runs three performance levels (low, medium, high) of one software state; the host fills the state table in SMC
// SRAM (initial, ACPI and driver states, big-endian), the MC register table (AC timings per memory-clock range, dynamic AC timing), the
// soft registers (response times), and tells the SMC which state to use. The ATOM work (engine and memory PLL dividers, the internal
// spread-spectrum entries, the DRAM timings for a clock pair, the AC timings for a memory clock) goes through IAmdEvergreenCypressAtom;
// AmdEvergreenCypressAtom implements it over the BIOS (AmdEvergreenCypressAtom.hpp).
//
// The pure parts (the register values of a level, the thresholds, the burst time, the refresh rate, the state-table and MC-table byte
// images) are free functions so that the tests can check them against the document; AmdEvergreenCypressDpm runs the sequences.
//
// Thread safety: every public call of AmdEvergreenCypressDpm takes one mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMicrocode.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSmcLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

namespace cy_dpm {
inline constexpr uint32_t kLevels = 3;                          // low, medium, high (RV770_SMC_PERFORMANCE_LEVELS_PER_SWSTATE)
inline constexpr uint32_t kMaxVoltageSteps = 32;                // MAX_NO_VREG_STEPS
inline constexpr uint32_t kStrobeThreshold = 40000;             // 10 kHz: strobe mode at or below
inline constexpr uint32_t kEdcReadThreshold = 40000, kEdcWriteThreshold = 40000;   // 10 kHz: EDC above
inline constexpr uint32_t kSampleInterval = 1000;               // us, RV770_ASI_DFLT (levels 0 and 1)
inline constexpr uint32_t kHighSampleInterval = 400000;         // us, the Cypress high-level interval (level 2)
inline constexpr uint32_t kVoltageChangeTiming = 0x00C00033;    // CG_FTV
inline constexpr uint32_t kRlp = 10, kRmp = 25, kLhp = 25, kLmp = 10, kActivityHysteresis = 5;   // R7xx defaults, R600_AH_DFLT
inline constexpr uint32_t kDefaultResponseUs = 1000;            // voltage and back-bias response time when the table gives 0
inline constexpr uint32_t kAcpiDelayUs = 15000, kVbiTimeoutUs = 100000;
inline constexpr uint32_t kMclkSwitchLimit = 460;               // soft register mclk_switch_lim = 460 x xclk / 100
inline constexpr uint32_t kMvddChangeTime = 1, kMcBlockDelay = 0xAA;
inline constexpr uint32_t kTclk10khz = 10000;                   // the fixed 100 MHz TCLK (R600R700.md 15.5)
inline constexpr uint32_t kTpc = 0x200, kSst = 0xC8, kGicst = 0x200;   // CG_TPC, CG_SSP, CG_GIT
inline constexpr uint32_t kTrendCoefficients = 15, kUtc0 = 0x24, kUtcN = 0x22;   // CG_FFCT_0 + 4i
inline constexpr uint8_t kArbF0 = 0x0A, kArbF1 = 0x0B, kArbF2 = 0x0C, kArbF3 = 0x0D;   // MC_CG_ARB_FREQ_F0 .. F3
inline constexpr uint8_t kSeqYclkSuspend = 0x04, kSeqDramconfS0 = 0x05, kSeqDramconfS1 = 0x06, kSeqYclkResume = 0x0A;   // MC_SEQ_CG
inline constexpr uint16_t kMvddHigh = 0xFFFF, kMvddLow = 0;
inline constexpr uint32_t kMvddSplit = 30000;                   // 10 kHz: MVDD low at or below (GDDR3 and DDR3 modules)
inline constexpr uint32_t kMcRegisters = 14;                    // the fixed MC register address list
inline constexpr uint32_t kMaxMcRanges = 16;                    // memory-clock ranges of the VBIOS memory-timing table
inline constexpr uint32_t kMaxMcEntries = 20;                   // entries of the MC register table (BTC: the VRAM_Info 2.1 ranges)
inline constexpr uint32_t kMcSetRegisters = 16;                 // SMC_EVERGREEN_MC_REGISTER_ARRAY_SIZE
inline constexpr uint32_t kMcSets = 5;                          // data[0..4]: boot, entry 0, low, medium, high
inline constexpr uint32_t kThermalMinMilliC = 90000, kThermalMaxMilliC = 120000;   // R600_TEMP_RANGE_MIN / MAX
inline constexpr uint32_t kCgtsSmCtrlCedar = 0x46944040, kCgtsSmCtrlRedwood = 0x6E944040, kCgtsSmCtrlOther = 0x81944BC0;
inline constexpr uint32_t kCgtsSmCtrlOff = 0x81F44BC0;
inline constexpr uint32_t kGrbmBroadcast = 0xC0000000;          // GRBM_GFX_INDEX: every SE and every instance
inline constexpr uint32_t kBifClientRequest = 0x0D;             // CG_BIF_REQ_AND_RSP.CG_CLIENT_REQ for dynamic PCIe gen 2
}  // namespace cy_dpm

// ---------------------------------------------------------------------------------------------------------------------------------
// The ATOM side.

// ComputeMemoryEnginePLL (V3 engine form, V5 memory form): the dividers as the table returns them (ref_div encoded as the table gives
// it: the engine form adds one, the memory form passes CLKR through).
struct CyDividers {
  uint32_t post_div = 0, ref_div = 0, whole_fb_div = 0, frac_fb_div = 0;
  bool enable_post_div = false, enable_dithen = false, vco_mode = false;
};
// An ASIC_InternalSS_Info entry: percentage in 0.01 %, rate in kHz (the engine and memory entries).
struct CySpread {
  uint32_t percentage = 0, rate = 0;
};

class IAmdEvergreenCypressAtom {
 public:
  [[nodiscard]] virtual bool engine_dividers(uint32_t sclk_10khz, CyDividers* out) = 0;
  [[nodiscard]] virtual bool memory_dividers(uint32_t mclk_10khz, bool strobe_mode, CyDividers* out) = 0;
  // The first internal spread-spectrum entry for that PLL whose range covers `vco_10khz`; false when there is none (no spread).
  virtual bool engine_spread(uint32_t vco_10khz, CySpread* out) = 0;
  virtual bool memory_spread(uint32_t vco_10khz, CySpread* out) = 0;
  // DynamicMemorySettings: the DRAM timings for the clock pair (into MC_ARB_DRAM_TIMING / _2), and the AC timings of the memory clock
  // (into the MC sequencer registers). False when the table is missing or failed.
  [[nodiscard]] virtual bool set_engine_dram_timings(uint32_t sclk_10khz, uint32_t mclk_10khz) = 0;
  [[nodiscard]] virtual bool set_ac_timing(uint32_t mclk_10khz) = 0;

 protected:
  IAmdEvergreenCypressAtom() = default;
  ~IAmdEvergreenCypressAtom() = default;
};

// ---------------------------------------------------------------------------------------------------------------------------------
// The board facts the DPM is set up with.

// A voltage table (GPIO LUT): the voltages in LUT order, each with the SMIO pins that select it.
struct CyVoltageTable {
  uint32_t count = 0;
  uint32_t mask_low = 0;
  struct Entry {
    uint16_t mv = 0;
    uint32_t smio_low = 0;
  } entries[cy_dpm::kMaxVoltageSteps];
};

struct CyBoard {
  uint32_t spll_reference_10khz = 0;    // FirmwareInfo: engine PLL reference
  uint32_t mpll_reference_10khz = 0;    // FirmwareInfo: memory PLL reference
  bool vddc_control = false;            // VDDC is GPIO-controlled (the table below is used)
  bool vddci_control = false;
  bool mvdd_control = false;            // MVDDC is GPIO-controlled
  CyVoltageTable vddc, vddci;
  uint8_t memory_type = 0;              // the VRAM module's ucMemoryType & 0xF0 (MVDD split: GDDR3 0x30 / DDR3 0xB0 only)
  bool memory_info = false;             // the module's memory type was read
  uint8_t thermal_controller = 0;       // PowerPlay thermal controller type
  uint32_t platform_caps = 0;           // PowerPlay ulPlatformCaps
  uint16_t voltage_response_us = 0, backbias_response_us = 0;
  bool engine_ss = false, memory_ss = false;   // the BIOS has internal engine / memory spread-spectrum entries
  // From the power table: the ACPI state's low level (0: no ACPI state) and the VDDC range over every level.
  uint16_t acpi_vddc = 0, acpi_vddci = 0;
  bool acpi_pcie_gen2 = false;
  uint16_t min_vddc = 0, max_vddc = 0;
  // Dynamic AC timing: the upper memory clock of each VBIOS memory-timing range of the module (0 ranges: dynamic AC timing off).
  uint32_t mclk_range_count = 0;
  uint32_t mclk_ranges[cy_dpm::kMaxMcRanges] = {};
  bool lombok = false;                  // the BTC "Lombok" boards (soft register is_asic_lombok)
};

// One level of a state (10 kHz, mV) and the clock info's flags (power_state::kFlagPcieGen2, kFlagBackbias).
struct CyLevel {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  uint16_t vddc = 0, vddci = 0;
  uint32_t flags = 0;
};
struct CyState {
  CyLevel levels[cy_dpm::kLevels];   // low, medium, high
  bool disallow_on_dc = false;       // ATOM_PPLIB_DISALLOW_ON_DC
  uint32_t vclk_10khz = 0, dclk_10khz = 0;   // the state's UVD clocks (0: UVD not used)
  bool uvd = false;                  // a UVD state (UVDSTATE, HDSTATE, HD2STATE, SDSTATE or the MVC class 2 bit): BTC's activity values
};

// The BTC additions (15.7.1; AmdEvergreenBtcDpm.hpp): the ULV level, the VBIOS MC register table, the stutter threshold, the clock-gating
// options. Unused on the Cypress chips.
struct CyBtcBoard {
  bool ulv = false;                     // a PowerPlay state carries the ULV class 2 bit; its first mode is the ULV level
  CyLevel ulv_level;
  // The VBIOS memory-clock table (VRAM_Info 2.1); null: no dynamic AC timing. It must outlive the engine's use (the controller owns it).
  const amd_atom::AtomMcRegisterTable* vbios_mc = nullptr;
  uint32_t stutter_threshold_10khz = 0; // btc_stutter_threshold: 30000 on the Lombok boards, 0 (stutter off) otherwise
  bool gfx_clock_gating = true, mg_clock_gating = true;
  bool light_sleep = false;             // system light sleep (the sysls sequences; off by default on BTC)
  bool uvd_high_speed = true;           // smu_uvd_hs: the activity values of a UVD state
};

// BTC: why the VBIOS MC register table did not give a table (AmdEvergreenBtcDpm.hpp, btc_mc_table).
enum class BtcMcStatus : uint8_t {
  Ok,
  NoRanges,          // no VBIOS table, or no range for the module
  TooManyRanges,     // more ranges than the SMC table can index
  TooManyRegisters,  // more than 16 registers change between ranges
};

// ---------------------------------------------------------------------------------------------------------------------------------
// The SMC state table (Dpm companion section 1) as host values.

struct CySmcVoltage {
  uint16_t value = 0;
  uint8_t index = 0;
};
struct CySmcLevel {
  uint8_t arb = 0, ac_index = 0, display_watermark = 0, gen2_pcie = 0, gen2_xsp = 0, backbias = 0, strobe_mode = 0, mc_flags = 0;
  uint32_t at = 0, bsp = 0;
  // RV770_SMC_SCLK_VALUE
  uint32_t spll_func_cntl = 0, spll_func_cntl_2 = 0, spll_func_cntl_3 = 0, spll_ss = 0, spll_ss_2 = 0, sclk = 0;
  // RV7XX_SMC_MCLK_VALUE (mclk770 form)
  uint32_t mpll_ad = 0, mpll_ad_2 = 0, mpll_dq = 0, mpll_dq_2 = 0, mclk_pwrmgt = 0, dll_cntl = 0, mpll_ss1 = 0, mpll_ss2 = 0, mclk = 0;
  CySmcVoltage vddc, mvdd, vddci;
  uint8_t state_flags = 0;
};
struct CySmcSwState {
  uint8_t flags = 0;
  CySmcLevel levels[cy_dpm::kLevels];
};
struct CySmcStateTable {
  uint8_t thermal_protect_type = 0, system_flags = 0, max_vddc_index = 0, extra_flags = 0;
  uint8_t high_smio[cy_dpm::kMaxVoltageSteps] = {};
  uint32_t low_smio[cy_dpm::kMaxVoltageSteps] = {};
  uint8_t high_mask[4] = {};
  uint32_t low_mask[4] = {};
  CySmcSwState initial, acpi, driver, ulv;
};

// The byte images (big-endian, the layout of smc_layout). False when `out` is not exactly the structure's size.
[[nodiscard]] bool cy_serialize_state(const CySmcSwState& state, ByteView out);
[[nodiscard]] bool cy_serialize_table(const CySmcStateTable& table, ByteView out);

// The MC register table (Dpm companion section 2): the fixed address list (the _LP shadow as s0, the register as s1), the values of
// each range read after the VBIOS programmed it, and the valid mask (a register is uploaded only when some two adjacent ranges differ).
struct CyMcRegisterTable {
  uint32_t last = 0;
  struct Address {
    uint16_t s0 = 0, s1 = 0;   // dword indices (byte offset >> 2)
  } addresses[cy_dpm::kMcSetRegisters];
  uint32_t entry_count = 0;
  struct Entry {
    uint32_t mclk_max = 0;
    uint32_t data[cy_dpm::kMcSetRegisters] = {};
  } entries[cy_dpm::kMaxMcEntries];
  uint32_t valid = 0;
};
// The fourteen pairs of the Cypress list (RAS/CAS/MISC timings, read/write controls, EMRS/MRS/MRS1 to their _LP shadows, MISC1,
// RESERVE_M, MISC3 to themselves).
void cy_mc_address_list(CyMcRegisterTable* table);
// Bit i set when register i's value changes between any two adjacent entries.
uint32_t cy_mc_valid_mask(const CyMcRegisterTable& table);
// The entry whose range holds `mclk` (the first with mclk <= mclk_max; the last when the clock is above every range; 0 for no entry).
uint32_t cy_mc_entry_for(const CyMcRegisterTable& table, uint32_t mclk_10khz);
// One SMC register set (64 bytes): the valid registers of the entry packed in order, big-endian.
[[nodiscard]] bool cy_serialize_mc_set(const CyMcRegisterTable& table, uint32_t entry, ByteView out);
// The 388-byte table: `last` (the number of valid registers), the packed address pairs, and the five sets: data[0] the entry of the
// boot state's low memory clock, data[1] entry 0 (BTC with a ULV level: the entry of the ULV memory clock, the set its ACIndex 1 names),
// data[2..4] the entries of the boot state's low, medium and high memory clocks.
[[nodiscard]] bool cy_serialize_mc_table(const CyMcRegisterTable& table, const CyState& boot, ByteView out, const CyLevel* ulv = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------
// The level rules (R600R700.Dpm.md 7.3-7.8 with the Cypress values).

// R600R700.md 15.5: the engine reference after CG_CLKPIN_CNTL (TCLK, crystal / 4, or the crystal).
uint32_t cy_xclk(uint32_t cg_clkpin_cntl, uint32_t spll_reference_10khz);
// The MC parameter index of a memory clock (strobe and non-strobe ranges; Barts and later use other non-strobe bounds).
uint8_t cy_mclk_frequency_ratio(bool barts_or_later, uint32_t mclk_10khz, bool strobe_mode);
// The level's strobeMode byte: GDDR5 only; strobe at or below the threshold (ratio | SMC_STROBE_ENABLE), else the non-strobe ratio.
uint8_t cy_strobe_mode(bool gddr5, bool barts_or_later, uint32_t mclk_10khz);
// MPLL IBIAS from the whole feedback divider (VCO = clkf x the memory reference; the 100 MHz and 27 MHz reference tables).
uint32_t cy_ibias(uint32_t mpll_reference_10khz, uint32_t clkf);
// The DLL_SPEED code of R600R700.Dpm.md 7.4 step 3.
uint32_t cy_dll_speed(bool gddr5, uint32_t mclk_10khz);
// The decoded MPLL reference divider (7.4 step 2); 0 for an encoding the document does not list.
uint32_t cy_decoded_reference_divider(uint32_t encoded);
// MC_ARB_BURST_TIME state value: r = 4 x m x sclk / (mclk / 2) with m = 1 for GDDR5, else 2; r <= 4: 0; r < 8: r - 4; else r / 2 capped at
// 18. 0 for a memory clock below 2 (nothing to divide by).
uint32_t cy_burst_time(bool gddr5, uint32_t sclk_10khz, uint32_t mclk_10khz);
// MC_ARB_RFSH_RATE value for an engine clock (7.7 / 5.4): rows = 2^(NOOFROWS + 10), rate = 2^((MC_SEQ_MISC0 & 3) + 3).
uint32_t cy_refresh_rate(uint32_t mc_arb_ramcfg, uint32_t mc_seq_misc0, uint32_t sclk_10khz);
// 7.5 thresholds: the aT word of each level from the three engine clocks and the two BSP period values. False when a denominator is 0
// or a parameter is above 100. The activity parameters (RLP, RMP, LHP, LMP) are the R7xx defaults unless given (BTC: btc_activity).
struct CyActivity {
  uint32_t rlp = cy_dpm::kRlp, rmp = cy_dpm::kRmp, lhp = cy_dpm::kLhp, lmp = cy_dpm::kLmp;
};
[[nodiscard]] bool cy_thresholds(const CyState& state, uint32_t bsp, uint32_t high_bsp, uint32_t at[cy_dpm::kLevels],
                                 const CyActivity& activity = CyActivity());
// The voltage index of the first table entry at or above `mv` (and that entry's voltage); false when there is none.
[[nodiscard]] bool cy_voltage_lookup(const CyVoltageTable& table, uint16_t mv, CySmcVoltage* out);
// Keeps the last 32 entries of a longer table (cypress_trim_voltage_table_to_fit_state_table).
void cy_trim_voltage_table(CyVoltageTable* table, uint32_t source_count);

// The clock registers saved at set-up (7.1 step 1, RV740 form).
struct CyClockRegisters {
  uint32_t spll_func_cntl = 0, spll_func_cntl_2 = 0, spll_func_cntl_3 = 0, spll_ss = 0, spll_ss_2 = 0;
  uint32_t mpll_ad = 0, mpll_ad_2 = 0, mpll_dq = 0, mpll_dq_2 = 0, mclk_pwrmgt = 0, dll_cntl = 0, mpll_ss1 = 0, mpll_ss2 = 0;
};

enum class CyDpmStatus : uint8_t {
  Ok,
  NotSetUp,        // enable before setup
  NotEvergreen,    // the chip is not one of the Cypress-DPM chips (Cedar .. Hemlock, and the BTC chips Barts, Turks, Caicos)
  AlreadyEnabled,  // GLOBAL_PWRMGT_EN was set
  NotEnabled,      // a state change, force or display change while DPM is off
  BadVoltageTable, // voltage control with an empty or too long table
  BadState,        // a level with a clock of 0, a voltage the table cannot hold, or thresholds with a zero denominator
  NoDivider,       // the ATOM divider computation failed, or gave a reference divider the document does not decode
  AtomFailed,      // DynamicMemorySettings failed
  SmcFirmware,     // the SMC firmware did not load
  NoTables,        // the firmware header has no state table, soft registers or MC register table
  SramFailed,      // a table did not fit the SMC SRAM
  SmcFailed,       // a message the sequence needs failed or got no answer
  SmcBusy,         // the SMC did not stop after Halt
};
const char* cy_dpm_status_name(CyDpmStatus status);

enum class CyForcedLevel : uint8_t { Auto, Low, High };

class AmdEvergreenCypressDpm {
 public:
  AmdEvergreenCypressDpm(AmdEvergreenHardware& hw, AmdEvergreenSmc& smc, AmdEvergreenSmcSram& sram, IAmdEvergreenCypressAtom& atom)
      : hw_(hw), smc_(smc), sram_(sram), atom_(atom) {}
  AmdEvergreenCypressDpm(const AmdEvergreenCypressDpm&) = delete;
  AmdEvergreenCypressDpm& operator=(const AmdEvergreenCypressDpm&) = delete;

  // cypress_dpm_setup_asic: the board facts kept, the clock registers and S0_VID_LOWER_SMIO_CNTL saved, the memory type (GDDR5) and the
  // PCIe gen 2 status read, ACPI power management on (STATIC_PM_EN). `uvd` may be null (UVD clocks are then left to the caller).
  void setup(const CyBoard& board, amd_radeon::IAmdRadeonUvdClocks* uvd);
  // BTC (Barts, Turks, Caicos): the additions of 15.7.1, before enable(). Ignored on the Cypress chips.
  void setup_btc(const CyBtcBoard& btc);

  // The 15.7 enable order with `boot` as the initial and driver state: restore CG; refuse if DPM is on; VDDC control and the voltage
  // tables; MVDD configuration; dynamic AC timing (address list, force S0, the AC timings of every range, force S1); back-bias; spread
  // spectrum; thermal protection; BSP, GIT, TP, TPP, SSTP, engine speed, display gap, VC; dynamic PCIe gen 2; the SMC firmware, the table
  // locations, the state table, the MC register table; response times; SMC start; NoDisplay; SCLK and MCLK control; GLOBAL_PWRMGT_EN;
  // GFX and MG clock gating; the thermal auto-throttle source. On a failure after the SMC was loaded the SMC is put back into reset.
  [[nodiscard]] CyDpmStatus enable(const AmdEvergreenFirmware& firmware, const CyState& boot);
  // rv770_dpm_late_enable with the internal sensor: the thermal range (90 .. 120 C) and EnableThermalInterrupt. NotEnabled before
  // enable; Ok and nothing done without an internal sensor.
  [[nodiscard]] CyDpmStatus late_enable();
  // 15.7 disable: VC cleared, thermal protection and dynamic PCIe gen 2 off, GFX and MG clock gating off, DPM stopped (TwoLevelsDisabled,
  // GLOBAL_PWRMGT_EN cleared, SCLK/MPLL_PWRMGT_OFF set), SMC stopped, spread spectrum off, MC forced to S1 (dynamic AC timing), the
  // software-selected SMIO restored. Nothing when DPM is not on.
  void disable();
  bool enabled() const;

  // The state change of 15.7: NoForcedLevel + TwoLevelsDisabled; UVD clocks first when the high engine clock drops; Halt and wait;
  // the software state and the MC register sets uploaded; the memory timing parameters; Resume; SwitchToSwState (its failure is not an
  // error, R600R700.Dpm.md 7.10 step 7); UVD clocks after otherwise. BTC (15.7.1): DisableULV and the boot state's arbiter set 0 first;
  // the activity values of a UVD state and the uvd_enabled soft register after Halt; ULV enabled after the switch when the new state's
  // low memory clock and VDDCI are the ULV level's (its DRAM timings, refresh rate and burst time into arbiter set 0, EnableULV).
  [[nodiscard]] CyDpmStatus set_state(const CyState& state);
  // 7.10 "Forcing a level".
  [[nodiscard]] CyDpmStatus force_level(CyForcedLevel level);
  // The display configuration change: the display gaps by the active CRTC count, DCCG_DISP1_SLOW_SELECT moved to an active CRTC, and
  // HasDisplay / NoDisplay.
  [[nodiscard]] CyDpmStatus display_changed(uint32_t active_crtc_mask);

  // What the last enable built (the tests compare it with the document).
  CySmcStateTable table() const;
  CyMcRegisterTable mc_table() const;
  bool dynamic_ac_timing() const;
  bool ulv_enabled() const;          // BTC: EnableULV was sent after the last switch
  // BTC: why dynamic AC timing is off (Ok while it is on; NoRanges also when the board has no VBIOS table).
  BtcMcStatus btc_mc_status() const;
  bool btc() const { return btc_; }
  bool gddr5() const;
  uint32_t xclk() const;
  CyState current() const;

 private:
  [[nodiscard]] CyDpmStatus sclk_value(uint32_t sclk, CySmcLevel* level);
  [[nodiscard]] CyDpmStatus mclk_value(uint32_t mclk, bool strobe, bool dll_on, CySmcLevel* level);
  [[nodiscard]] CyDpmStatus level_value(const CyLevel& in, uint8_t watermark, CySmcLevel* out);
  [[nodiscard]] CyDpmStatus state_value(const CyState& state, CySmcSwState* out);
  [[nodiscard]] CyDpmStatus ulv_state();
  [[nodiscard]] bool btc_mc_registers();
  void btc_arb_set0(const CyLevel& level);
  void btc_clock_gating(bool enable);
  [[nodiscard]] CyDpmStatus initial_state(const CyState& boot);
  [[nodiscard]] CyDpmStatus acpi_state();
  void mvdd_value(uint32_t mclk, CySmcVoltage* out) const;
  [[nodiscard]] bool voltage_tables();
  void mvdd_configuration();
  [[nodiscard]] bool read_ac_timings();
  void force_mc_s0(const CyState& boot);
  void force_mc_s1(const CyState& boot);
  void wait_for_mc_sequencer(uint8_t value);
  void mc_config_all();
  [[nodiscard]] bool wait_mc_powerstate(bool set);
  void program_response_times();
  [[nodiscard]] bool soft_register(uint32_t offset, uint32_t value);
  [[nodiscard]] CyDpmStatus memory_timing(const CyState& state);
  void gfx_clock_gating(bool on);
  void mg_clock_gating(bool on);
  void spread_spectrum(bool on);
  void dynamic_pcie_gen2(bool on);
  void stop_dpm();
  void reset_smio();
  [[nodiscard]] bool message(uint8_t id);
  void update(uint32_t reg, uint32_t mask, uint32_t value);
  uint32_t read(uint32_t reg);
  void write(uint32_t reg, uint32_t value);
  [[nodiscard]] CyDpmStatus enable_locked(const AmdEvergreenFirmware& firmware, const CyState& boot);
  void set_uvd(const CyState& state);

  AmdEvergreenHardware& hw_;
  AmdEvergreenSmc& smc_;
  AmdEvergreenSmcSram& sram_;
  IAmdEvergreenCypressAtom& atom_;
  amd_radeon::IAmdRadeonUvdClocks* uvd_ = nullptr;
  mutable kernel::Mutex lock_;
  bool set_up_ = false;
  bool enabled_ = false;
  CyBoard board_;
  CyClockRegisters clocks_;
  uint32_t s0_smio_ = 0;
  bool gddr5_ = false;
  bool pcie_gen2_ = false, boot_in_gen2_ = false;
  uint32_t xclk_ = 0;
  uint32_t bsp_ = 0, high_bsp_ = 0, dsp_ = 0, psp_ = 0;   // BSP periods and the CG_BSP words of the two intervals
  bool vddc_control_ = false, vddci_control_ = false, mvdd_control_ = false;
  uint8_t mvdd_high_index_ = 0, mvdd_low_index_ = 1;
  uint32_t mvdd_split_ = 0;
  bool dynamic_ac_timing_ = false;
  bool dll_default_on_ = false;
  bool gfx_clock_gating_ = false;
  uint16_t state_table_ = 0, soft_registers_ = 0, mc_register_table_ = 0;
  CySmcStateTable table_;
  CyMcRegisterTable mc_;
  // BTC.
  bool btc_ = false;
  CyBtcBoard btc_board_;
  bool ulv_on_ = false;
  BtcMcStatus btc_mc_status_ = BtcMcStatus::Ok;
  CyState boot_, current_;
};

}  // namespace hardware::amd_evergreen
