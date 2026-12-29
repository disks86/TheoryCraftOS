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

// Answers for the R600/R700 DPM sequences in place of the video BIOS (IAmdR600DpmBios) and the rest of the driver (IAmdR600DpmHost), with
// a log of every call and a switch per question to make it fail. The made-up rules (not from hardware): engine dividers ref_div 1, post
// divider nibbles 1 and 1 (post divider 4), feedback = clock / 100; memory dividers ref_div 1, feedback = clock / 100, post divider 2,
// enabled; the GPIO value of a voltage is mv / 25 with mask 0xFF (a voltage listed in `upper_pins` also drives pin 32); the regulator
// steps 25 mV from 800 to 1300 mV.
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv6xxDpm.hpp"

namespace amd_r600_test {

class FakeAmdR600DpmBios final : public hardware::amd_r600::IAmdR600DpmBios {
 public:
  bool fail_engine = false, fail_memory = false, fail_dram = false, fail_gpio = false, fail_step = false, fail_set_voltage = false;
  bool fail_clocks = false;
  bool gpio_controlled = true;
  bool engine_ss = false, memory_ss = false;
  uint32_t engine_ref_div = 1;
  uint32_t odd_ref_div_clock = 0;   // an engine clock whose dividers use reference divider engine_ref_div + 1
  uint16_t gpio_divisor = 25;                       // the GPIO value of a voltage is mv / gpio_divisor
  uint16_t range_min = 800, range_max = 1300, step_mv = 25;
  int fail_gpio_at = -1;                            // a voltage whose GPIO query fails (-1: none)
  bool zero_mv_pins = false;                        // answer voltage 0 (MVDD low) with value 0 instead of failing
  uint64_t mvdd_high_value = 0x30, mvdd_mask = 0x30; // the MVDD pins of value 0xFFFF (MVDD high)
  std::vector<uint16_t> upper_pins;
  hardware::amd_r600::AmdR600SpreadSpectrum ss{250, 30};   // 2.5 % at 30 (kHz)
  // R7xx memory dividers (Dpm 7.4): when set, memory_dividers answers these instead of the made-up rule above.
  bool r7xx_memory = false;
  hardware::amd_r600::AmdR600MemoryDividers memory{};
  // The VRAM module types (Dpm 7.1 step 4, 7.2); a module index without an entry has no answer.
  std::map<uint8_t, hardware::amd_r600::AmdR600MemoryType> module_types;
  std::vector<uint8_t> module_queries;
  // Calls.
  std::vector<uint32_t> dram_sclk, set_voltages, engine_clocks, memory_clocks, ss_lookups;
  std::vector<uint16_t> gpio_queries;
  std::vector<uint32_t> memory_clocks_asked;

  bool engine_dividers(uint32_t sclk, hardware::amd_r600::AmdR600EngineDividers* out) override {
    *out = {};
    if (fail_engine) return false;
    out->ref_div = sclk == odd_ref_div_clock && sclk != 0 ? engine_ref_div + 1 : engine_ref_div;
    out->fb_div = sclk / 100;
    out->post_div_high = 1;
    out->post_div_low = 1;
    out->post_div_enabled = true;
    return true;
  }
  bool memory_dividers(uint32_t mclk, hardware::amd_r600::AmdR600MemoryDividers* out) override {
    *out = {};
    if (fail_memory) return false;
    if (r7xx_memory) {
      *out = memory;
      memory_clocks_asked.push_back(mclk);
      return true;
    }
    out->ref_div = 1;
    out->fb_div = mclk / 100;
    out->post_div = 2;
    out->post_div_enabled = true;
    return true;
  }
  bool engine_dram_timings(uint32_t sclk, uint32_t) override {
    dram_sclk.push_back(sclk);
    return !fail_dram;
  }
  bool set_engine_clock(uint32_t sclk) override {
    engine_clocks.push_back(sclk);
    return !fail_clocks;
  }
  bool set_memory_clock(uint32_t mclk) override {
    memory_clocks.push_back(mclk);
    return !fail_clocks;
  }
  bool voltage_is_gpio(hardware::amd_r600::AmdR600VoltageType) override { return gpio_controlled; }
  bool voltage_gpio(hardware::amd_r600::AmdR600VoltageType, uint16_t mv, hardware::amd_r600::AmdR600VoltageGpio* out) override {
    *out = {};
    gpio_queries.push_back(mv);
    if (fail_gpio || int{mv} == fail_gpio_at) return false;
    if (mv == 0) {
      if (!zero_mv_pins) return false;
      out->value = 0;
      out->mask = mvdd_mask;
      return true;
    }
    if (mv == 0xFFFF) {
      out->value = mvdd_high_value;
      out->mask = mvdd_mask;
      return true;
    }
    out->value = mv / gpio_divisor;
    out->mask = 0xFF;
    for (uint16_t u : upper_pins) {
      if (u == mv) {
        out->value |= uint64_t{1} << 32;
        out->mask |= uint64_t{1} << 32;
      }
    }
    return true;
  }
  bool voltage_step(hardware::amd_r600::AmdR600VoltageType, uint16_t* mv) override {
    *mv = fail_step ? 0 : step_mv;
    return !fail_step;
  }
  bool voltage_range(hardware::amd_r600::AmdR600VoltageType, uint16_t* min_mv, uint16_t* max_mv) override {
    *min_mv = range_min;
    *max_mv = range_max;
    return !fail_step;
  }
  bool set_voltage(hardware::amd_r600::AmdR600VoltageType, uint16_t mv) override {
    set_voltages.push_back(mv);
    return !fail_set_voltage;
  }
  bool internal_ss(hardware::amd_r600::AmdR600SsClock clock, uint32_t clock_10khz, hardware::amd_r600::AmdR600SpreadSpectrum* out) override {
    *out = {};
    ss_lookups.push_back(clock_10khz);
    const bool on = clock == hardware::amd_r600::AmdR600SsClock::Engine ? engine_ss : memory_ss;
    if (!on) return false;
    *out = ss;
    return true;
  }
  bool memory_module_type(uint8_t index, hardware::amd_r600::AmdR600MemoryType* out) override {
    *out = hardware::amd_r600::AmdR600MemoryType::Unknown;
    module_queries.push_back(index);
    const auto it = module_types.find(index);
    if (it == module_types.end()) return false;
    *out = it->second;
    return true;
  }
};

class FakeAmdR600DpmHost final : public hardware::amd_r600::IAmdR600DpmHost {
 public:
  bool fail_uvd = false;
  std::vector<std::string> events;
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    events.push_back("uvd " + std::to_string(vclk) + " " + std::to_string(dclk));
    return !fail_uvd;
  }
  void thermal_interrupt(bool on) override { events.push_back(on ? "thermal on" : "thermal off"); }
};

}  // namespace amd_r600_test
