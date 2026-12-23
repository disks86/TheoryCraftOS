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

// The eDP panel power sequencer (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.4): VDD, panel power and the backlight enable
// with the eDP timings T1-T12.
//
//   init(vbt delays)     the delays (the larger of firmware and VBT, else the eDP limits), programmed: ON/OFF delays with the
//                        backlight steps at 1, the power cycle in PP_DIVISOR (Sunrise Point) or PP_CONTROL [8:4]
//   vdd_get / vdd_put    force VDD for AUX to a panel that is off; the release is deferred by 5 power cycles (run_deferred)
//   panel_on / panel_off, backlight_on / backlight_off   the sequences, with the waits the driver times itself (T8, T9, T11+T12)
//
// Registers at 0xC7200 + 0x100 x instance. Every operation holds the object's mutex; the waits sleep, so no caller may hold a spin lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

// eDP delays in 100 µs units, as the VBT (block 27) and the registers give them.
struct PpsDelays {
  uint32_t t1_t3 = 0;     // power up
  uint32_t t8 = 0;        // power on to backlight on
  uint32_t t9 = 0;        // backlight off to power down
  uint32_t t10 = 0;       // power down
  uint32_t t11_t12 = 0;   // power cycle
  constexpr bool operator==(const PpsDelays& o) const {
    return t1_t3 == o.t1_t3 && t8 == o.t8 && t9 == o.t9 && t10 == o.t10 && t11_t12 == o.t11_t12;
  }
};

enum class [[nodiscard]] PpsStatus : uint8_t {
  Ok,
  NoInstance,          // this PCH has no such PPS instance
  Timeout,             // PP_STATUS never reached the wanted state (5 s)
  DeviceNotAnswering,  // PP_STATUS read all-ones
};
const char* pps_status_name(PpsStatus status);

class IntelDisplaySklPps {
 public:
  static constexpr uint32_t kBase = 0xC7200, kStride = 0x100;
  static constexpr uint32_t kStatus = 0x00, kControl = 0x04, kOnDelays = 0x08, kOffDelays = 0x0C, kDivisor = 0x10;
  // PP_STATUS
  static constexpr uint32_t kOn = 1u << 31, kSequenceMask = 3u << 28, kCycleActive = 1u << 27, kStateMask = 0xFu, kStateOnIdle = 0x8u;
  // PP_CONTROL
  static constexpr uint32_t kForceVdd = 1u << 3, kBacklightEnable = 1u << 2, kReset = 1u << 1, kPowerOn = 1u << 0;
  static constexpr uint32_t kCycleShift = 4, kCycleMask = 0x1Fu << 4;
  static constexpr uint32_t kDelayMask = 0x1FFFu;
  // SOUTH_CHICKEN1 bit 2: the second PPS instance's IO (Ice Point to Alder Point). SOUTH_DSPCLK_GATE_D bit 29: DPLS unit gate disable.
  static constexpr uint32_t kSouthChicken1 = 0xC2000, kSecondPpsIo = 1u << 2;
  static constexpr uint32_t kSouthDspclkGateD = 0xC2020, kDplsGateDisable = 1u << 29;
  // The eDP limits used when firmware and VBT both give 0 (100 µs), and the panel quirk's power cycle.
  static constexpr PpsDelays kSpecLimits{2100, 500, 500, 5000, 5100};
  static constexpr uint32_t kLongCycleQuirk = 13000;
  static constexpr uint64_t kStatusTimeoutUs = 5'000'000, kStatusPollUs = 10'000;
  static constexpr uint32_t kVddLingerCycles = 5;

  IntelDisplaySklPps(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, PchType pch, uint8_t instance)
      : r_(registers), time_(time), info_(info), pch_(pch), instance_(instance) {}

  // Instances per platform: two on Broxton/Gemini Lake, Ice Point to Alder Point and MTL PCH or later; one on DG1/DG2 and the
  // version 9 PCHs; none without a south display.
  [[nodiscard]] static uint8_t instance_count(const DisplayInfo& info, PchType pch);
  [[nodiscard]] bool exists() const { return instance_ < instance_count(info_, pch_); }
  [[nodiscard]] uint32_t reg(uint32_t offset) const { return kBase + kStride * instance_ + offset; }

  // Reads the firmware's delays, merges the VBT's, programs the result. `long_cycle_quirk`: the panel quirk (T11+T12 = 1300 ms).
  // `rawclk_khz`: the raw clock (Sunrise Point's reference divider). On Ice Point to Alder Point instance 1 also routes its IO.
  [[nodiscard]] PpsStatus init(const PpsDelays& vbt, bool long_cycle_quirk, uint32_t rawclk_khz);
  // What the firmware had programmed (100 µs units; the power cycle decoded from its field), read by init().
  const PpsDelays& firmware_delays() const { return firmware_; }
  // The delays in use.
  const PpsDelays& delays() const { return delays_; }
  // The power cycle field value: ceil(ms / 100) + 1, in 100 ms units.
  [[nodiscard]] static uint32_t cycle_field(uint32_t t11_t12);
  [[nodiscard]] uint64_t power_cycle_us() const { return uint64_t(cycle_field(delays_.t11_t12) - 1) * 100'000; }

  // VDD for AUX: the first user forces it (waiting out the power cycle and the power-up delay when the panel is off); the last one
  // schedules its release 5 power cycles later.
  [[nodiscard]] PpsStatus vdd_get();
  void vdd_put();
  // Releases VDD when the deferred time has come (or at once with `now`); *due_in_us: how long until it is due (0 when nothing waits).
  void run_deferred(bool now, uint64_t* due_in_us = nullptr);

  [[nodiscard]] PpsStatus panel_on();
  [[nodiscard]] PpsStatus panel_off();
  // Waits T8 from power-on, then sets the backlight enable (the PWM is IntelDisplaySklBacklight's).
  void backlight_on();
  // Clears the backlight enable; panel_off() waits T9 from here.
  void backlight_off();

  [[nodiscard]] bool panel_powered();
  [[nodiscard]] bool vdd_forced();

 private:
  PpsStatus wait_status(uint32_t mask, uint32_t value);
  PpsStatus wait_power_cycle();
  void wait_since(uint64_t since_us, uint64_t delay_us);
  void vdd_release_locked();

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  PchType pch_;
  uint8_t instance_;
  kernel::Mutex mutex_;
  PpsDelays firmware_, delays_;
  uint32_t vdd_users_ = 0;
  bool vdd_release_pending_ = false;
  uint64_t vdd_release_at_us_ = 0;
  uint64_t power_off_us_ = 0, power_on_us_ = 0, backlight_off_us_ = 0;
};

}  // namespace hardware::intel_display_skl
