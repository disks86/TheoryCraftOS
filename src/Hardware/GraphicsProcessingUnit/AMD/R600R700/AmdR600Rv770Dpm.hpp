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

// Dynamic power management of the R7xx chips (RV770, RV730, RV710, RV740): docs/Hardware/AMD/R600R700.Dpm.md section 7. The SMC
// firmware runs the levels; the host fills the state table in SMC RAM and tells the SMC which software state to use.
//
//   - 7.1 set-up at driver load (the saved boot clock registers, the memory type, the ODT threshold, the PCIe gen 2 facts, ACPI power
//     management and ASPM as in 5.8), with the driver defaults of rv770_dpm_init;
//   - 7.3 / 7.4 the engine and memory clock blocks of a level in the three forms (RV770, RV730/RV710, RV740);
//   - 7.5 a software state, 7.6 the initial and ACPI states and the table header, 7.7 memory timing, 7.8 response times;
//   - 7.9 enable (with the late thermal enable), 7.10 state change, forced levels and the display gap, 7.11 disable, and the current
//     level.
//
// The level arithmetic (7.3 to 7.6) is a set of pure functions of the BIOS answers and the saved registers, so that its tests need no
// register model; the sequences (AmdR600Rv770Dpm) touch the registers, the SMC (AmdR600Smc, AmdR600SmcTables) and the BIOS. All of it
// runs in a thread (it sleeps in the waits) and is not re-entrant: the caller serialises enable, state changes and disable.
//
// Choices where section 8 reports a reference quirk (the evident intent is followed, as in AmdR600Rv6xxDpm): the engine PLL reference
// divider is ATOM's ref_div + 1 and the default 4 only when ATOM fails; the RV730/RV710 memory CLK_V goes to the second SS register; the
// RV740 ACPI state gets its MVDD before levels 1 and 2 are copied from level 0; the RV740 memory CLKV includes the fraction term.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmMath.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv6xxDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv770Voltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Smc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600SmcTable.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

// The register form of a chip's clock blocks: RV770, RV730 and RV710, RV740. False on the other chips.
enum class AmdR600Rv770Form : uint8_t { Rv770, Rv730, Rv740 };
[[nodiscard]] bool rv770_form(const AmdR600Chip& chip, AmdR600Rv770Form* out);

// 7.1 step 1 (and step 2): the boot clock registers. RV770 and RV740 use the mpll_ad/mpll_dq words, RV740 also mpll_ss1/mpll_ss2
// (MPLL_SS1 0x85C, MPLL_SS2 0x860); RV730/RV710 use the cg_mpll words and the CG_TCI_MPLL_SPREAD_SPECTRUM pair.
struct AmdR600Rv770Saved {
  uint32_t spll_func_cntl = 0, spll_func_cntl_2 = 0, spll_func_cntl_3 = 0, spll_ss = 0, spll_ss2 = 0;
  uint32_t mpll_ad_func_cntl = 0, mpll_ad_func_cntl_2 = 0, mpll_dq_func_cntl = 0, mpll_dq_func_cntl_2 = 0;
  uint32_t mpll_ss1 = 0, mpll_ss2 = 0;
  uint32_t cg_mpll_func_cntl = 0, cg_mpll_func_cntl_2 = 0, cg_mpll_func_cntl_3 = 0, cg_mpll_ss = 0, cg_mpll_ss2 = 0;
  uint32_t mclk_pwrmgt_cntl = 0, dll_cntl = 0;
  uint32_t s0_vid_lower_smio = 0;
};
void rv770_save_clocks(AmdR600Mmio& mmio, AmdR600Rv770Form form, AmdR600Rv770Saved* out);

// The facts the level arithmetic needs (7.1 and 7.9 step 9).
struct AmdR600Rv770Facts {
  AmdR600Rv770Form form = AmdR600Rv770Form::Rv770;
  bool gddr5 = false;
  bool pcie_gen2 = false;      // 7.1 step 5: the link can run gen 2
  bool booted_gen2 = false;    // ... and runs it now
  bool sclk_ss = false, mclk_ss = false;
  uint32_t sclk_reference_10khz = 0, mclk_reference_10khz = 0;
  AmdR600DpmPeriod bsp, bsp_high;   // the 1000 us and 200000 us sample periods at xclk
};

// 7.3: the engine clock block of clock `sclk` (10 kHz) over the saved registers. NoDividers when ATOM has none; FieldOverflow when the
// reference is 0 or a value does not fit its field (RV740: a zero post divider).
[[nodiscard]] AmdR600DpmStatus rv770_sclk_value(IAmdR600DpmBios& bios, const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved,
                                                uint32_t sclk, AmdR600SmcEngineClock* out);

// 7.4 helpers.
uint32_t rv770_ibias(uint32_t clkf);
[[nodiscard]] bool rv770_yclk_post_div(uint32_t post_div, uint32_t* code);   // 1, 2, 4, 8, 16 -> 0..4; false otherwise
[[nodiscard]] bool rv770_clkr(uint32_t ref_div, uint32_t* code);             // 1..5 -> 0, 16, 17, 20, 21; false otherwise
[[nodiscard]] bool rv740_decode_clkr(uint32_t clkr, uint32_t* ref_div);      // 0, 16..21 -> 1..5; false otherwise
uint32_t rv740_dll_speed(uint32_t mclk, bool gddr5);
uint8_t rv740_strobe_mode(uint32_t mclk);
uint8_t rv740_mc_flags(uint32_t mclk, bool initial);
inline constexpr uint32_t kRv740StrobeThreshold = 30000, kRv740EdcThreshold = 30000;
inline constexpr uint8_t kRv740StrobeEnable = 0x10, kRv740EdcRead = 0x01, kRv740EdcWrite = 0x02;

// 7.4: the memory clock block of clock `mclk` (10 kHz) into `level` (mclk770 or mclk730 by the form; RV740 with GDDR5 also strobeMode
// and mcFlags). NoDividers when ATOM has none; BadDividers when ATOM's reference or post divider is outside what the form accepts;
// FieldOverflow when a value does not fit its field.
[[nodiscard]] AmdR600DpmStatus rv770_mclk_value(IAmdR600DpmBios& bios, const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved,
                                                uint32_t mclk, AmdR600SmcLevel* level);

// 7.5: the activity threshold word of level i of a state with the given engine clocks.
uint32_t rv770_level_at(const AmdR600ActivityThresholds& thresholds, uint32_t level, const AmdR600Rv770Facts& facts);

// 7.5: a software state from a power state (all three levels must have nonzero clocks: BadState).
[[nodiscard]] AmdR600DpmStatus rv770_fill_state(IAmdR600DpmBios& bios, const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved,
                                                const AmdR600Rv770Voltages& voltages, const AmdR600PowerState& state, AmdR600SmcSwState* out);
// 7.6: the initial state from the boot state's low level and the saved registers, and the ACPI state from it.
[[nodiscard]] AmdR600DpmStatus rv770_initial_state(const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved,
                                                   const AmdR600Rv770Voltages& voltages, const AmdR600PowerState& boot, AmdR600SmcSwState* out);
[[nodiscard]] AmdR600DpmStatus rv770_acpi_state(const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved, const AmdR600Rv770Voltages& voltages,
                                                const AmdR600PowerTable& table, const AmdR600SmcSwState& initial, AmdR600SmcSwState* out);

// 7.7 RV770: the SQM ratio and refresh words (STATE0/POWERMODE0 from the boot engine clock) and the clock ATOM is asked for.
struct AmdR600Rv770MemoryTiming {
  uint32_t high_clock = 0, sqm_ratio = 0, refresh_rate = 0;
};
[[nodiscard]] bool rv770_memory_timing(uint32_t boot_sclk, const uint32_t (&sclk)[3], uint32_t ramcfg, uint32_t mc_seq_misc0,
                                       AmdR600Rv770MemoryTiming* out);
// The refresh value of engine clock `sclk` with the R7xx MC_ARB_RAMCFG (NOOFROWS bits 5:3) and MC_SEQ_MISC0 (bits 1:0), saturated to 8 bits.
uint32_t rv770_refresh_value(uint32_t sclk, uint32_t ramcfg, uint32_t mc_seq_misc0);

// ---------------------------------------------------------------------------------------------------------------------------------------

struct AmdR600Rv770Config {
  uint32_t xclk_10khz = 0;             // the engine reference clock (main document 15.5)
  uint32_t sclk_reference_10khz = 0;   // engine PLL reference clock
  uint32_t mclk_reference_10khz = 0;   // memory PLL reference clock
  AmdR600Rv770Sensor sensor = AmdR600Rv770Sensor::Internal;
  bool odt_switching = false;          // mobility chips (7.1 step 4; only RV730/RV710 use it)
  bool aspm = true;                    // 7.1 step 6 / 5.8
  bool dynamic_pcie_gen2 = true;
  bool gfx_clock_gating = true, mg_clock_gating = true;
  uint64_t timeout_us = kDefaultTimeoutUs;
};

class AmdR600Rv770Dpm {
 public:
  AmdR600Rv770Dpm(AmdR600Mmio& mmio, AmdR600Smc& smc, IAmdR600DpmBios& bios, IAmdR600DpmHost& host, const AmdR600PowerTable& table,
                  const AmdR600Rv770Config& config)
      : mmio_(mmio), smc_(smc), tables_(smc, mmio.chip()), bios_(bios), host_(host), table_(table), config_(config) {}
  AmdR600Rv770Dpm(const AmdR600Rv770Dpm&) = delete;
  AmdR600Rv770Dpm& operator=(const AmdR600Rv770Dpm&) = delete;

  // 7.1 (the power table is already parsed).
  [[nodiscard]] AmdR600DpmStatus init();
  // 7.1 step 6: ACPI power management, then L0s, L1 and PLL-off-in-L1 as the platform capabilities and `aspm` allow (5.8).
  void setup_asic();
  // 7.9 with the boot state; `smc_image` is the SMC firmware (section 8.4 of the main document).
  [[nodiscard]] AmdR600DpmStatus enable(ConstByteView smc_image);
  // 7.9 "Late enable": with an internal sensor, after the interrupt handler is installed.
  [[nodiscard]] AmdR600DpmStatus enable_thermal_interrupt();
  // 7.10.
  [[nodiscard]] AmdR600DpmStatus set_state(const AmdR600PowerState& next);
  [[nodiscard]] AmdR600DpmStatus force_level(AmdR600ForcedLevel level);
  // 7.10 "Display configuration change": bit 0 CRTC 1 active, bit 1 CRTC 2 active.
  void display_configuration(uint32_t active_crtcs);
  // 7.11.
  [[nodiscard]] AmdR600DpmStatus disable();
  // The level the SMC runs now (CURRENT_PROFILE_INDEX), its engine and memory clocks; false when DPM is not running or the index is not
  // 0 to 2.
  [[nodiscard]] bool current_clocks(uint32_t* sclk, uint32_t* mclk);

  bool initialised() const { return initialised_; }
  bool running() const { return running_; }
  const AmdR600PowerState& current() const { return current_; }
  AmdR600ForcedLevel forced() const { return forced_; }
  const AmdR600Rv770Facts& facts() const { return facts_; }
  const AmdR600Rv770Saved& saved() const { return saved_; }
  const AmdR600Rv770Voltages& voltages() const { return voltages_; }
  const AmdR600SmcStateTable& state_table() const { return smc_table_; }
  uint32_t ref_div() const { return ref_div_; }
  uint32_t odt_threshold() const { return odt_threshold_; }
  AmdR600MemoryType memory_type() const { return memory_type_; }
  bool voltage_control() const { return voltage_control_; }
  bool mvdd_control() const { return voltages_.mvdd_control(); }
  // Messages whose failure the document says to log only (7.10 step 7 SwitchToSwState, 7.11 step 4 TwoLevelsDisabled).
  uint32_t logged_failures() const { return logged_failures_; }
  AmdR600SmcStatus last_smc_status() const { return last_smc_; }

 private:
  [[nodiscard]] AmdR600DpmStatus send(AmdR600SmcMessage message);
  [[nodiscard]] AmdR600DpmStatus build_table();
  [[nodiscard]] AmdR600DpmStatus memory_timing(const AmdR600PowerState& state);
  void odt_values(bool dc);
  void bif_dynamic_gen2(bool on);
  void start_dpm();
  void stop_dpm();
  void thermal_source();
  void gfx_clock_gating(bool on);
  void mg_clock_gating(bool on);
  void spread_spectrum(bool on);
  void restore_sw_smio();

  AmdR600Mmio& mmio_;
  AmdR600Smc& smc_;
  AmdR600SmcTables tables_;
  IAmdR600DpmBios& bios_;
  IAmdR600DpmHost& host_;
  const AmdR600PowerTable& table_;
  AmdR600Rv770Config config_;

  AmdR600Rv770Facts facts_;
  AmdR600Rv770Saved saved_;
  AmdR600Rv770Voltages voltages_;
  AmdR600SmcStateTable smc_table_;
  AmdR600PowerState current_;
  AmdR600ForcedLevel forced_ = AmdR600ForcedLevel::Auto;
  AmdR600MemoryType memory_type_ = AmdR600MemoryType::Unknown;
  AmdR600SmcStatus last_smc_ = AmdR600SmcStatus::Ok;
  uint32_t ref_div_ = dpm_default::kReferenceDivider, odt_threshold_ = 0, logged_failures_ = 0;
  uint8_t odt_dq_dc_ = 0, odt_dq_ac_ = 0, odt_qs_dc_ = 0, odt_qs_ac_ = 0;
  bool initialised_ = false, running_ = false, thermal_interrupt_ = false;
  bool voltage_control_ = false, mvdd_requested_ = false, backbias_ = false, thermal_protection_ = false;
};

}  // namespace hardware::amd_r600
