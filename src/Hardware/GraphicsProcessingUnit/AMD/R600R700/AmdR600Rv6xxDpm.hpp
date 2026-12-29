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

// Dynamic power management of the RV6xx chips (RV610, RV630, RV620, RV635, RV670): docs/Hardware/AMD/R600R700.Dpm.md section 4 (the
// CG-block primitives and helper sequences, shared with RS780) and section 5 (5.1 set-up, 5.2 stepping table and spread spectrum, 5.3
// entries, 5.4 memory timing, 5.5 enable, 5.6 state change and forced levels, 5.7 thresholds, 5.8 PCIe, 5.9 disable).
//
// The arithmetic is AmdR600DpmMath's; the BIOS answers come through IAmdR600DpmBios; what the rest of the driver does for DPM (UVD clocks,
// the thermal interrupt) goes through IAmdR600DpmHost. All of it runs in a thread (it sleeps in the waits) and is not re-entrant: the
// caller serialises enable, state changes and disable (the power-management lock of the sequence driver).
//
// Choices where the document reports a reference quirk (section 8): the engine and memory PLL reference dividers come from ATOM (its
// ref_div + 1) and the default 4 only when ATOM fails; forcing PCIe gen 1 clears LC_GEN2_EN and keeps the other bits; the low voltage index
// is set to the low entry when low and medium VDDC differ; engine spread spectrum stays off unless the configuration asks for it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmMath.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PowerStates.hpp"

namespace hardware::amd_r600 {

// Section 4: performance levels and their CG slot (3 - n).
inline constexpr uint32_t kDpmLevelLow = 0, kDpmLevelMedium = 1, kDpmLevelHigh = 2, kDpmLevelCtxsw = 3;

enum class AmdR600DpmStatus : uint8_t {
  Ok,
  WrongEngine,      // the power table is not one of this engine (RV6xx, or RS780 for AmdR600Rs780Dpm)
  NotInitialised,   // init() has not succeeded
  AlreadyRunning,   // 5.5 step 1: GLOBAL_PWRMGT_EN is already set
  NotRunning,
  BadState,         // a level of the state has a zero engine or memory clock (RV6xx needs all three levels)
  NoDividers,       // ATOM gave no PLL dividers for a clock
  NoVoltageGpio,    // ATOM gave no GPIO setting for a voltage
  StepTableFull,    // the engine steps need more than 20 entries
  FieldOverflow,    // a computed value does not fit its register field
  BiosFailed,       // another ATOM call failed (DRAM timings, SetVoltage)
  UvdClocks,        // the UVD clocks could not be set
  Timeout,          // the sequencer did not reach a level
  DividerMismatch,  // RS780 6.3 step 3: the engine clocks do not share one reference and one post divider
  BadDividers,      // R7xx 7.4: ATOM's memory dividers are outside the range the form accepts (reference divider, post divider)
  VoltageNotInTable,// R7xx 7.2: no VDDC table entry reaches a level's voltage
  SmcFailed,        // R7xx: the SMC refused a load, a table upload or a message, or did not stop after Halt
  NoSmcImage,       // R7xx 7.9 step 14: no SMC firmware image
};
const char* dpm_status_name(AmdR600DpmStatus status);

// Section 4 "Thermal source".
enum class AmdR600ThermalSource : uint8_t { None, Internal, External, InternalAndExternal };
enum class AmdR600ForcedLevel : uint8_t { Auto, Low, High };

// What DPM asks of the rest of the driver.
class IAmdR600DpmHost {
 public:
  // Section 15.5 of the main document (the UPLL).
  [[nodiscard]] virtual bool set_uvd_clocks(uint32_t vclk_10khz, uint32_t dclk_10khz) = 0;
  // Section 14: the thermal interrupt sources 230 / 231 (AmdR600Irq).
  virtual void thermal_interrupt(bool on) = 0;

 protected:
  IAmdR600DpmHost() = default;
  ~IAmdR600DpmHost() = default;
};

struct AmdR600Rv6xxConfig {
  uint32_t sclk_reference_10khz = 0;   // engine PLL reference clock (15.5)
  uint32_t mclk_reference_10khz = 0;   // memory PLL reference clock
  AmdR600ThermalSource thermal = AmdR600ThermalSource::Internal;
  bool aspm = true;                    // the `aspm` option of 5.8 (L0s, L1, PLL off in L1 as the platform allows)
  bool engine_spread_spectrum = false; // 5.1 / section 8: off, the reference reports it hangs the chips
  uint64_t level_timeout_us = kDefaultTimeoutUs;
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// Section 4 primitives (CG block of RV6xx and RS780, RV6xx offsets).
namespace dpm_cg {
inline constexpr uint32_t kLevels = 4;
constexpr uint32_t slot(uint32_t level) { return 3 - (level & 3); }
constexpr uint32_t profile_register(uint32_t level) { return 0x6FC + 4 * slot(level); }   // CTXSW_PROFILE_INDEX + 4 x (3 - n)

void level_enable(AmdR600Mmio& mmio, uint32_t level, bool on);
bool level_enabled(AmdR600Mmio& mmio, uint32_t level);
void level_voltage_index(AmdR600Mmio& mmio, uint32_t level, uint32_t index);
void level_mclk_index(AmdR600Mmio& mmio, uint32_t level, uint32_t index);
void level_sclk_index(AmdR600Mmio& mmio, uint32_t level, uint32_t index);
void level_watermark(AmdR600Mmio& mmio, uint32_t level, bool high);
void level_pcie_gen2(AmdR600Mmio& mmio, uint32_t level, bool on);
bool level_pcie_gen2(AmdR600Mmio& mmio, uint32_t level);
void set_entry_level(AmdR600Mmio& mmio, uint32_t level);   // DYN_PWR_ENTER_INDEX
// TARGET then CURRENT equal to `level`; false on timeout.
[[nodiscard]] bool wait_level(AmdR600Mmio& mmio, uint32_t level, uint64_t timeout_us);
[[nodiscard]] bool wait_level_left(AmdR600Mmio& mmio, uint32_t level, uint64_t timeout_us);

// Voltage pins of entry `entry`: pins 0-31 in CTXSW_VID_LOWER_GPIO_CNTL + 4 x (3 - entry), pins 32-34 in VID_UPPER_GPIO_CNTL.
void voltage_pins(AmdR600Mmio& mmio, uint32_t entry, uint64_t pins);
void voltage_pin_mask(AmdR600Mmio& mmio, uint64_t mask);       // LOWER_GPIO_ENABLE / UPPER_GPIO_ENABLE
void release_static_pins(AmdR600Mmio& mmio, uint64_t mask);    // clear in GPIOPAD_MASK, GPIOPAD_EN, GPIOPAD_A
// Back-bias of levels low, medium and high (VID_UPPER_GPIO_CNTL bits 15, 14, 13).
void backbias_level(AmdR600Mmio& mmio, uint32_t level, bool on);

void write_step(AmdR600Mmio& mmio, uint32_t entry, const AmdR600StepEntry& step);
void invalidate_steps(AmdR600Mmio& mmio, const AmdR600StepRange& range);

void activity_thresholds(AmdR600Mmio& mmio, uint32_t cg_rt, uint32_t cg_lt);
void stop_moving(AmdR600Mmio& mmio);   // every threshold 0xFFFF
void trend_defaults(AmdR600Mmio& mmio);   // CG_FFCT_0..14 and auto trend mode

// The helper sequences. start_sequencer: `memory` also hands the memory clock back to DPM (RV6xx; RS780 only the engine clock). Returns
// the number of waits that ran out (vertical blank, SPLL_CHG_STATUS); the sequence continues as the reference does.
uint32_t start_sequencer(AmdR600Mmio& mmio, bool memory);
void stop_sequencer(AmdR600Mmio& mmio);
void gfx_clock_gating_on(AmdR600Mmio& mmio);
[[nodiscard]] bool gfx_clock_gating_off(AmdR600Mmio& mmio);   // false: the RLC never answered
// Milli-degrees C, clamped to 0..255 degrees.
void thermal_range(AmdR600Mmio& mmio, int32_t low_mc, int32_t high_mc);
void thermal_source(AmdR600Mmio& mmio, AmdR600ThermalSource source);
void thermal_protection(AmdR600Mmio& mmio, bool on);
}  // namespace dpm_cg

// 5.2: the spread-spectrum register values for a VCO (10 kHz), the reference per divider (reference / (ref_div + 1)) and an entry. False
// when the reference or rate is 0 or a value does not fit CLKV / CLKS.
struct AmdR600SsValues {
  uint32_t clk_v = 0, clk_s = 0;
};
[[nodiscard]] bool rv6xx_spread_spectrum(uint32_t vco, uint32_t per_ref, const AmdR600SpreadSpectrum& ss, uint32_t fb_scale, AmdR600SsValues* out);
// 5.2: VCO = reference x ((fb_div & ~1) << scale) / (ref_div + 1).
uint32_t rv6xx_vco(uint32_t reference_10khz, uint32_t fb_div, uint32_t ref_div, uint32_t fb_scale);

// 5.3: the per-level indices of a state.
struct AmdR600Rv6xxLevels {
  uint32_t sclk[3] = {};
  uint32_t mclk_entries[4] = {};   // low, medium, high, high
  uint16_t vddc_entries[4] = {};
  bool backbias[3] = {}, gen2[3] = {};
  uint8_t mclk_index[3] = {}, vddc_index[3] = {};
  uint8_t sclk_index[3] = {};      // filled by the stepping table
};
AmdR600Rv6xxLevels rv6xx_levels(const AmdR600PowerState& state);

class AmdR600Rv6xxDpm {
 public:
  AmdR600Rv6xxDpm(AmdR600Mmio& mmio, IAmdR600DpmBios& bios, IAmdR600DpmHost& host, const AmdR600PowerTable& table,
                  const AmdR600Rv6xxConfig& config)
      : mmio_(mmio), bios_(bios), host_(host), table_(table), config_(config) {}
  AmdR600Rv6xxDpm(const AmdR600Rv6xxDpm&) = delete;
  AmdR600Rv6xxDpm& operator=(const AmdR600Rv6xxDpm&) = delete;

  // 5.1 (the power table is already parsed).
  [[nodiscard]] AmdR600DpmStatus init();
  // 5.8 set-up: ACPI power management, then L0s, L1 and PLL-off-in-L1 as the platform capabilities and `aspm` allow.
  void setup_asic();
  // 5.5 with the boot state.
  [[nodiscard]] AmdR600DpmStatus enable();
  // 5.5 last paragraph: after the interrupt handler is installed, with an internal sensor.
  void enable_thermal_interrupt();
  // 5.6: from the current state to `next`.
  [[nodiscard]] AmdR600DpmStatus set_state(const AmdR600PowerState& next);
  // 5.6 "Forcing a level".
  [[nodiscard]] AmdR600DpmStatus force_level(AmdR600ForcedLevel level);
  // 5.6 "Display configuration change": bit 0 CRTC 1 active, bit 1 CRTC 2 active.
  void display_configuration(uint32_t active_crtcs);
  // 5.9.
  [[nodiscard]] AmdR600DpmStatus disable();

  bool initialised() const { return initialised_; }
  bool running() const { return running_; }
  const AmdR600PowerState& current() const { return current_; }
  const AmdR600Rv6xxLevels& levels() const { return hw_; }
  AmdR600ForcedLevel forced() const { return forced_; }
  // 5.1 facts.
  bool voltage_control() const { return voltage_control_; }
  bool memory_spread_spectrum() const { return mclk_ss_; }
  bool engine_spread_spectrum() const { return sclk_ss_; }
  bool step_vddc() const { return step_vddc_; }
  uint32_t sclk_ref_div() const { return sclk_ref_div_; }
  uint32_t mclk_ref_div() const { return mclk_ref_div_; }
  uint32_t fb_scale() const { return fb_scale_; }
  uint32_t bsp() const { return bsp_; }
  // Waits that ran out in sequences that go on regardless (vertical blank, SPLL change).
  uint32_t timeouts() const { return timeouts_; }

 private:
  [[nodiscard]] AmdR600DpmStatus check_state(const AmdR600PowerState& s) const;
  [[nodiscard]] AmdR600DpmStatus sclk_pair_of(uint32_t clock, AmdR600SclkPair* out);
  [[nodiscard]] AmdR600DpmStatus write_pair(uint32_t entry, const AmdR600SclkPair& pair);
  [[nodiscard]] AmdR600DpmStatus write_steps(uint32_t from_clock, uint32_t to_clock, uint32_t start, uint32_t* last);
  [[nodiscard]] AmdR600DpmStatus stepping_table();
  [[nodiscard]] AmdR600DpmStatus mclk_entry(uint32_t entry, uint32_t clock);
  [[nodiscard]] AmdR600DpmStatus voltage_entry(uint32_t entry, uint16_t mv);
  [[nodiscard]] AmdR600DpmStatus entries(bool except_lowest);
  void backbias_entries();
  void engine_ss(uint32_t level);
  void memory_ss();
  [[nodiscard]] AmdR600DpmStatus memory_timing();
  void program_level(uint32_t level);
  void program_vid_rt_and_timers();
  void program_thresholds();
  void display_gap(bool on);
  void enable_levels_after_switch();
  [[nodiscard]] AmdR600DpmStatus switch_to_low();
  [[nodiscard]] AmdR600DpmStatus step_voltage(uint16_t from, uint16_t to);
  void voltage_wait();
  void dynamic_pcie_gen2(const AmdR600PowerState& state, bool on);
  void force_pcie_gen1();
  void pcie_gen2_support();
  void bif_dynamic_gen2(bool on);

  AmdR600Mmio& mmio_;
  IAmdR600DpmBios& bios_;
  IAmdR600DpmHost& host_;
  const AmdR600PowerTable& table_;
  AmdR600Rv6xxConfig config_;

  AmdR600PowerState current_;
  AmdR600Rv6xxLevels hw_;
  AmdR600ActivityThresholds thresholds_;
  AmdR600ForcedLevel forced_ = AmdR600ForcedLevel::Auto;
  uint64_t pin_mask_ = 0;
  uint32_t sclk_ref_div_ = dpm_default::kReferenceDivider, mclk_ref_div_ = dpm_default::kReferenceDivider;
  uint32_t fb_scale_ = 0, bsp_ = 0, timeouts_ = 0;
  bool initialised_ = false, running_ = false;
  bool voltage_control_ = false, sclk_ss_ = false, mclk_ss_ = false, dynamic_ss_ = false, step_vddc_ = false;
  bool thermal_protection_ = false, backbias_ = false;
};

}  // namespace hardware::amd_r600
