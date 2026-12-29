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

// Dynamic power management of the RS780 and RS880 IGPs: docs/Hardware/AMD/R600R700.Dpm.md section 6 (6.1 driver state from the
// IntegratedSystemInfo table, 6.2 enable, 6.3 state change, display configuration change, disable and the current engine clock), on top of
// the section 4 CG primitives that AmdR600Rv6xxDpm's dpm_cg namespace implements.
//
// The engine keeps one engine PLL step (entry 0) and lets the FVTHROT block move the feedback divider between a minimum and a maximum by
// load; the north-bridge voltage follows by PWM (or GPIO). Like the RV6xx engine it runs in a thread (it sleeps in the waits) and is not
// re-entrant: the caller serialises enable, state changes and disable.
//
// Choices where section 8 reports a reference quirk: the starting feedback divider is read from bits 12:5 of CG_SPLL_FUNC_CNTL (the
// position r600d.h gives; the mainline code reads bits 9:2), and the four PWM ranges go to RANGE0..RANGE3_PWM in order (the mainline code
// writes ranges 1 and 2 into all four fields). IntegratedSystemInfo revision 1 has no voltage-mode bit: its voltage control is the GPIO
// form (6.1 names the PWM bit for revision 2 only).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomIntegratedInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv6xxDpm.hpp"

namespace hardware::amd_r600 {

// 6.1: what the IntegratedSystemInfo table gives the engine. The "voltages" are PWM high times, not millivolts.
struct AmdR600Rs780Info {
  uint16_t cycles_in_period = 0;   // raw: bit 15 inverts the waveform
  uint16_t boot_voltage = 0, max_voltage = 0, min_voltage = 0;
  uint16_t inter_voltage_low = 0, inter_voltage_high = 0;   // revision 1 only
  uint32_t boot_mclk_10khz = 0;
  uint32_t system_config = 0;      // revision 2 only
  bool invert_pwm = false;
  bool pwm_voltage = false;        // PWM (true) or GPIO voltage control
  bool voltage_control = false;
  bool gfx_clock_gating = true;
  uint8_t revision = 0;
};
// False for a revision other than 1 and 2 (6.1: "another table revision is an error").
[[nodiscard]] bool rs780_system_info(const amd_atom::AtomLegacyIntegratedInfo& info, AmdR600Rs780Info* out);

// 6.2 step 10: the PWM feedback-divider ranges of a device and the four PWM ranges.
struct AmdR600Rs780PwmRanges {
  uint32_t fb_div[3] = {};
  uint32_t pwm[4] = {};
};
AmdR600Rs780PwmRanges rs780_pwm_ranges(uint16_t device, const AmdR600Rs780Info& info);

// 6.2 step 1 / 6.3 step 1: the first enabled CRTC and its refresh rate (0: the default 60 Hz).
struct AmdR600Rs780Display {
  uint32_t crtc = 0;
  uint32_t refresh_hz = 60;
};

struct AmdR600Rs780Config {
  uint32_t sclk_reference_10khz = 0;   // engine PLL reference clock (15.5): the current-clock readout
  AmdR600ThermalSource thermal = AmdR600ThermalSource::Internal;
};

// 6.2 step 14: FVTHROT_TARGET_REG and FVTHROT_CB1..CB4 for a refresh rate.
struct AmdR600Rs780Targets {
  uint32_t target = 0;
  uint32_t cb[4] = {};
};
AmdR600Rs780Targets rs780_targets(uint32_t refresh_hz);

// 6.3 step 5: a voltage code of a state as a PWM value (high and unknown map to the maximum, low to the minimum).
uint32_t rs780_pwm_of(AmdR600Rs780Voltage voltage, const AmdR600Rs780Info& info);

class AmdR600Rs780Dpm {
 public:
  AmdR600Rs780Dpm(AmdR600Mmio& mmio, IAmdR600DpmBios& bios, IAmdR600DpmHost& host, const AmdR600PowerTable& table,
                  const AmdR600Rs780Info& info, const AmdR600Rs780Config& config)
      : mmio_(mmio), bios_(bios), host_(host), table_(table), info_(info), config_(config) {}
  AmdR600Rs780Dpm(const AmdR600Rs780Dpm&) = delete;
  AmdR600Rs780Dpm& operator=(const AmdR600Rs780Dpm&) = delete;

  // Checks the table is an RS780 one and the PWM values fit their 12-bit fields; the current state becomes the boot state.
  [[nodiscard]] AmdR600DpmStatus init();
  // 6.2 with the boot state.
  [[nodiscard]] AmdR600DpmStatus enable(const AmdR600Rs780Display& display);
  // After the interrupt handler is installed, with an internal sensor (as 5.5 for RV6xx): the thermal range and the interrupt.
  void enable_thermal_interrupt();
  // 6.3: from the current state to `next`.
  [[nodiscard]] AmdR600DpmStatus set_state(const AmdR600PowerState& next, const AmdR600Rs780Display& display);
  // 6.3 "Display configuration change".
  void display_configuration(const AmdR600Rs780Display& display);
  // 6.3 "Disable".
  [[nodiscard]] AmdR600DpmStatus disable();
  // 6.3 "Current engine clock" (10 kHz); 0 when the feedback divider reads 0 or the reference clock is not configured.
  uint32_t current_engine_clock();

  bool initialised() const { return initialised_; }
  bool running() const { return running_; }
  const AmdR600PowerState& current() const { return current_; }
  const AmdR600Rs780Display& display() const { return display_; }
  uint32_t timeouts() const { return timeouts_; }

 private:
  [[nodiscard]] AmdR600DpmStatus init_power_state();
  void init_parameters();
  void preset_starting_fbdiv();
  void voltage_scaling_init();
  void clock_scaling(bool on);
  void voltage_scaling(bool on);
  void program_targets();
  void force_voltage(uint16_t pwm);
  void force_fbdiv(uint32_t fb_div);
  [[nodiscard]] AmdR600DpmStatus engine_clock_scaling(const AmdR600PowerState& next);
  void vblank_select();
  void voltage_scaling_for(const AmdR600PowerState& next);
  [[nodiscard]] AmdR600DpmStatus uvd_clocks(const AmdR600PowerState& next);
  static bool fixed_high(const AmdR600PowerState& s) {
    return s.min_voltage == AmdR600Rs780Voltage::High && s.max_voltage == AmdR600Rs780Voltage::High;
  }

  AmdR600Mmio& mmio_;
  IAmdR600DpmBios& bios_;
  IAmdR600DpmHost& host_;
  const AmdR600PowerTable& table_;
  AmdR600Rs780Info info_;
  AmdR600Rs780Config config_;
  AmdR600PowerState current_;
  AmdR600Rs780Display display_;
  uint32_t timeouts_ = 0;
  bool initialised_ = false, running_ = false;
};

}  // namespace hardware::amd_r600
