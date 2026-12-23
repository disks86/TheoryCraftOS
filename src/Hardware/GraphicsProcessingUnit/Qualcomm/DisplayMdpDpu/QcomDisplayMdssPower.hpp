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

// Power for the MDSS wrapper (docs/Hardware/Qualcomm/DisplayMdpDpu.md 4.3, 4.4, 4.5, 7.1 steps 1 to 3): the GDSC power domain, the
// wrapper's clocks in the device tree's order, the interconnect votes (`mdp0-mem` / `mdp1-mem` average 0, peak 400 MB/s; `cpu-cfg`
// with the SoC's peak), then the UBWC registers, which lose their value with the GDSC and are written after every power-up.
// A failure at any step undoes the steps before it in reverse order.
//
// Resources are taken through IResourceControl by the names the device tree gives them. A resource the platform answers
// `Unsupported` for (a GDSC left on by the firmware, a platform without an interconnect driver) is left as the firmware set it and
// recorded in unsupported(); it is never counted as switched.
//
// The device's power path owns the object and serializes its calls; they may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdss.hpp"

namespace hardware::qcom_display {

// 4.4: the wrapper's memory paths, peak 400 MB/s. IResourceControl votes in kilobits per second; the document's interconnect values
// are kilobytes per second.
inline constexpr uint32_t kMdssMemPeakKBps = 400'000;
constexpr uint32_t kbytes_to_kbits(uint32_t kbytes_per_s) { return kbytes_per_s > 0xffffffffu / 8 ? 0xffffffffu : kbytes_per_s * 8; }

enum class MdssPowerStep : uint8_t { None, PowerDomain, Clock, Bandwidth, Ubwc };

struct MdssPowerResult {
  MdssPowerStep failed_step = MdssPowerStep::None;
  driver::ResourceStatus resource = driver::ResourceStatus::Ok;   // the failing call's status (PowerDomain, Clock, Bandwidth)
  UbwcStatus ubwc = UbwcStatus::Ok;                               // Ubwc: the UBWC result
  bool ok() const { return failed_step == MdssPowerStep::None; }
};

class MdssPower {
 public:
  static constexpr uint32_t kMaxClocks = 8;
  // What unsupported() reports.
  static constexpr uint32_t kUnsupportedPowerDomain = 1u << 0, kUnsupportedBandwidth = 1u << 1, kUnsupportedClockFirst = 1u << 8;

  // `cpu_cfg_peak_kbytes`: the SoC's `cpu-cfg` peak (4.4; 0 = no vote). `ubwc`: the SoC's UBWC parameters.
  MdssPower(driver::IResourceControl& resources, const driver::PlatformDevice& device, Mdss& mdss, const UbwcConfig& ubwc, uint32_t cpu_cfg_peak_kbytes)
      : resources_(resources), device_(device), mdss_(mdss), ubwc_(ubwc), cpu_cfg_peak_(cpu_cfg_peak_kbytes) {}

  // 7.1 steps 1 to 3. Powering up twice is a no-op that answers Ok.
  [[nodiscard]] MdssPowerResult power_up();
  // The reverse: bandwidth votes to 0, clocks off in reverse order, the power domain off. Failures there are reported through the
  // count of calls that failed (the rest still runs).
  uint32_t power_down();
  bool powered() const { return powered_; }
  // Bits: kUnsupportedPowerDomain, kUnsupportedBandwidth, kUnsupportedClockFirst << n for the n-th clock reference.
  uint32_t unsupported() const { return unsupported_; }

 private:
  struct Path {
    const char* name;
    uint32_t peak_kbytes;
  };
  uint32_t paths(Path* out) const;   // the interconnect paths the device names, with their peaks
  void undo(uint32_t clocks_on, uint32_t paths_voted, bool domain_on);

  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  Mdss& mdss_;
  UbwcConfig ubwc_;
  uint32_t cpu_cfg_peak_;
  bool powered_ = false;
  bool domain_switched_ = false;
  uint32_t unsupported_ = 0;
  uint8_t clocks_switched_[kMaxClocks] = {};   // 1 when clock_enable answered Ok (so power_down must disable it)
  uint8_t paths_switched_[3] = {};
};

}  // namespace hardware::qcom_display
