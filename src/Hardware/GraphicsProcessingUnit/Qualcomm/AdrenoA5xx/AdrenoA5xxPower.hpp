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

// Power for the A5xx GPU node (docs/Hardware/Qualcomm/AdrenoA5xx.md 4, 7 "Power on", 15 "Suspend" step 3, "Runtime suspend"):
//
//   AdrenoA5xxPower      the resource sequence: GX power domain (none on the RPM-rail SoCs), the optional supplies `vdd` and `vddcx`, the core
//                        clock at the fast rate through the operating point, the `gfx-mem` bandwidth vote, `rbbmtimer` at 19.2 MHz, then every
//                        clock the node names; rolled back in reverse on a failure. Power off parks the core clock at 27 MHz, then disables the
//                        clocks, the supplies and the domain and drops the bandwidth vote.
//   AdrenoA5xxIdleTimer  runtime power management: the GPU may suspend once it has been idle for the chip's autosuspend delay (66 or 250 ms).
//
// Resource names are the binding's (section 4). A resource the platform answers Unsupported for is left as the firmware set it and counted in
// unsupported(); any other failure fails the sequence. Not synchronized: the device serializes power changes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"

static_assert(hardware::driver::PlatformDevice::kMaxReferences <= 32, "clock references are kept in a 32-bit mask");

namespace hardware::adreno_a5xx {

inline constexpr const char* kCoreClock = "core";
inline constexpr const char* kRbbmTimerClock = "rbbmtimer";
inline constexpr const char* kBandwidthPath = "gfx-mem";
inline constexpr const char* kSupplies[] = {"vdd", "vddcx"};

enum class PowerStep : uint8_t { None, Domain, Supply, OperatingPoint, CoreRate, Bandwidth, TimerRate, ClockEnable };
const char* power_step_name(PowerStep step);

struct PowerResult {
  driver::ResourceStatus status = driver::ResourceStatus::Ok;
  PowerStep step = PowerStep::None;   // the step that failed
  bool ok() const { return status == driver::ResourceStatus::Ok; }
};

// `opp-peak-kBps` (kilobytes per second) to the kilobits per second of IResourceControl::set_bandwidth, saturated at the field's limit.
constexpr uint32_t peak_kbytes_to_kbits(uint32_t kbytes) { return kbytes > 0xFFFFFFFFu / 8 ? 0xFFFFFFFFu : kbytes * 8; }

class AdrenoA5xxPower {
 public:
  AdrenoA5xxPower(driver::IResourceControl& resources, const driver::PlatformDevice& device) : resources_(resources), device_(device) {}

  // The power-on sequence at `fast` (the fast rate). On failure everything this call switched on is switched off again.
  [[nodiscard]] PowerResult power_on(const OperatingPoint& fast);
  // The power-off sequence. Every step runs even when one fails; the first failure is returned. Nothing happens when not on.
  [[nodiscard]] PowerResult power_off();
  // Frequency scaling (15): moves the powered GPU to `opp` (rate and voltage through the operating point, or the rate only where the platform has
  // no OPP support), then the `gfx-mem` vote to its bandwidth. A failing vote leaves the new rate set: the caller goes back to its old level.
  [[nodiscard]] PowerResult set_level(const OperatingPoint& opp);
  bool on() const { return on_; }
  // Calls answered Unsupported (left as the firmware set them) since construction.
  uint32_t unsupported() const { return unsupported_; }

 private:
  // Ok also for Unsupported (counted). False for any other answer.
  bool accept(driver::ResourceStatus status);
  bool has(driver::PlatformReferenceKind kind, const char* name) const;
  void undo(uint32_t clocks, bool bandwidth, uint32_t supplies, bool domain);

  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  bool on_ = false;
  bool domain_on_ = false;
  bool bandwidth_on_ = false;
  uint8_t supplies_on_ = 0;    // bit i: kSupplies[i]
  uint32_t clocks_on_ = 0;     // bit i: reference i is a clock this object enabled (kMaxReferences is 24)
  uint32_t unsupported_ = 0;
};

// Idle tracking for runtime suspend: busy() whenever work is submitted or retires, expired() once the GPU has been idle for the delay.
class AdrenoA5xxIdleTimer {
 public:
  explicit AdrenoA5xxIdleTimer(uint32_t delay_ms) : delay_us_(uint64_t{delay_ms} * 1000) {}
  void busy(uint64_t now_us) { last_busy_us_ = now_us; }
  // True when no work is pending and `now_us` is at least the delay after the last busy() (time going backwards counts as not expired).
  bool expired(uint64_t now_us, bool work_pending) const { return !work_pending && now_us >= last_busy_us_ && now_us - last_busy_us_ >= delay_us_; }
  uint64_t delay_us() const { return delay_us_; }

 private:
  uint64_t delay_us_;
  uint64_t last_busy_us_ = 0;
};

}  // namespace hardware::adreno_a5xx
