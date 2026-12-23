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

// A recording IAmdDisplayVbios: every command-table call in order, each one able to fail on request.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVbios.hpp"

namespace amd_display_test {

class FakeAmdDisplayVbios final : public hardware::amd_display::IAmdDisplayVbios {
 public:
  using Gating = hardware::amd_display::AmdVbiosPipeGating;
  using Action = hardware::amd_display::AmdVbiosTransmitterAction;

  bool accelerated = false;
  std::vector<std::string> calls;                      // "gate 1 init", "phy 0 enable", "pclk 1 1485000", "dce dispclk 600000"
  std::vector<hardware::amd_display::AmdVbiosTransmitter> transmitters;
  std::vector<hardware::amd_display::AmdVbiosPixelClock> pixel_clocks;
  std::string fail_on;                                 // a call whose text starts with this fails
  uint32_t dce_clock_answer_khz = 0;                   // 0: report what was asked

  bool accelerated_mode() override { return accelerated; }
  bool enable_disp_power_gating(uint32_t controller, Gating action) override {
    static const char* const kNames[] = {"init", "enable", "disable"};
    return record("gate " + std::to_string(controller) + " " + kNames[uint32_t(action)]);
  }
  bool transmitter_control(const hardware::amd_display::AmdVbiosTransmitter& t, Action action) override {
    static const char* const kNames[] = {"init", "enable", "disable", "panel-on", "panel-off"};
    transmitters.push_back(t);
    return record("phy " + std::to_string(t.transmitter) + " " + kNames[uint32_t(action)]);
  }
  bool set_pixel_clock(const hardware::amd_display::AmdVbiosPixelClock& clock) override {
    pixel_clocks.push_back(clock);
    return record("pclk " + std::to_string(clock.otg) + " " + std::to_string(clock.clock_100hz));
  }
  bool set_dce_clock(hardware::amd_display::AmdVbiosDceClock clock, uint32_t khz, uint32_t* actual_khz) override {
    const bool ok = record(std::string("dce ") + (clock == hardware::amd_display::AmdVbiosDceClock::Dispclk ? "dispclk " : "dprefclk ") +
                           std::to_string(khz));
    if (ok && actual_khz != nullptr) *actual_khz = dce_clock_answer_khz != 0 ? dce_clock_answer_khz : khz;
    return ok;
  }

  size_t index_of(const std::string& call) const {
    for (size_t i = 0; i < calls.size(); ++i) {
      if (calls[i] == call) return i;
    }
    return SIZE_MAX;
  }

 private:
  bool record(std::string call) {
    const bool fail = !fail_on.empty() && call.compare(0, fail_on.size(), fail_on) == 0;
    calls.push_back(std::move(call));
    return !fail;
  }
};

}  // namespace amd_display_test
