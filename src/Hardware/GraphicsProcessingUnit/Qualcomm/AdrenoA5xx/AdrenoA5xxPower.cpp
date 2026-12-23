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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPower.hpp"

namespace hardware::adreno_a5xx {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

const char* power_step_name(PowerStep step) {
  switch (step) {
    case PowerStep::None: return "none";
    case PowerStep::Domain: return "power domain";
    case PowerStep::Supply: return "supply";
    case PowerStep::OperatingPoint: return "operating point";
    case PowerStep::CoreRate: return "core clock rate";
    case PowerStep::Bandwidth: return "bandwidth vote";
    case PowerStep::TimerRate: return "rbbmtimer rate";
    case PowerStep::ClockEnable: return "clock enable";
  }
  return "unknown";
}

bool AdrenoA5xxPower::accept(ResourceStatus status) {
  if (status == ResourceStatus::Unsupported) {
    ++unsupported_;
    return true;
  }
  return status == ResourceStatus::Ok;
}

bool AdrenoA5xxPower::has(PlatformReferenceKind kind, const char* name) const { return device_.reference(kind, StringView(name)) != nullptr; }

// Only what answered Ok is switched off again: a resource the platform cannot switch (Unsupported) stays as the firmware left it.
void AdrenoA5xxPower::undo(uint32_t clocks, bool bandwidth, uint32_t supplies, bool domain) {
  for (uint32_t i = device_.reference_count; i-- > 0;)
    if (clocks & (1u << i)) (void)resources_.clock_disable(device_, device_.references[i].name.view());
  if (bandwidth) (void)resources_.set_bandwidth(device_, StringView(kBandwidthPath), 0, 0);
  for (uint32_t i = sizeof(kSupplies) / sizeof(kSupplies[0]); i-- > 0;)
    if (supplies & (1u << i)) (void)resources_.supply_disable(device_, StringView(kSupplies[i]));
  if (domain) (void)resources_.power_off(device_, StringView());
}

PowerResult AdrenoA5xxPower::power_on(const OperatingPoint& fast) {
  PowerResult result;
  if (on_) return result;
  uint32_t clocks = 0, supplies = 0;
  bool domain = false, bandwidth = false;
  auto fail = [&](ResourceStatus status, PowerStep step) {
    undo(clocks, bandwidth, supplies, domain);
    result.status = status;
    result.step = step;
    return result;
  };
  // GX domain: the node's only power domain (MSM8937/8953/8976, MSM8996). Without one (MSM8998, SDM630/636/660) the rail follows the OPP level.
  if (device_.reference_count_of(PlatformReferenceKind::PowerDomain) != 0) {
    const ResourceStatus s = resources_.power_on(device_, StringView());
    if (!accept(s)) [[unlikely]] return fail(s, PowerStep::Domain);
    domain = s == ResourceStatus::Ok;
  }
  for (uint32_t i = 0; i < sizeof(kSupplies) / sizeof(kSupplies[0]); ++i) {
    if (!has(PlatformReferenceKind::Supply, kSupplies[i])) continue;   // optional supplies
    const ResourceStatus s = resources_.supply_enable(device_, StringView(kSupplies[i]));
    if (!accept(s)) [[unlikely]] return fail(s, PowerStep::Supply);
    if (s == ResourceStatus::Ok) supplies |= 1u << i;
  }
  // The core clock at the fast rate through the OPP (which also sets the voltage); a platform without OPP support gets the rate only.
  ResourceStatus s = resources_.set_operating_point(device_, fast.hz, fast.microvolt);
  if (s == ResourceStatus::Unsupported) {
    ++unsupported_;
    s = resources_.clock_set_rate(device_, StringView(kCoreClock), fast.hz);
    if (!accept(s)) [[unlikely]] return fail(s, PowerStep::CoreRate);
  } else if (s != ResourceStatus::Ok) [[unlikely]] {
    return fail(s, PowerStep::OperatingPoint);
  }
  if (has(PlatformReferenceKind::Interconnect, kBandwidthPath)) {
    s = resources_.set_bandwidth(device_, StringView(kBandwidthPath), 0, peak_kbytes_to_kbits(fast.peak_kbps));
    if (!accept(s)) [[unlikely]] return fail(s, PowerStep::Bandwidth);
    bandwidth = s == ResourceStatus::Ok;
  }
  if (has(PlatformReferenceKind::Clock, kRbbmTimerClock)) {
    s = resources_.clock_set_rate(device_, StringView(kRbbmTimerClock), kRbbmTimerHz);
    if (!accept(s)) [[unlikely]] return fail(s, PowerStep::TimerRate);
  }
  // Every named clock, together, in the node's order.
  for (uint32_t i = 0; i < device_.reference_count; ++i) {
    const driver::PlatformReference& r = device_.references[i];
    if (r.kind != PlatformReferenceKind::Clock) continue;
    s = resources_.clock_enable(device_, r.name.view());
    if (!accept(s)) [[unlikely]] return fail(s, PowerStep::ClockEnable);
    if (s == ResourceStatus::Ok) clocks |= 1u << i;
  }
  on_ = true;
  domain_on_ = domain;
  bandwidth_on_ = bandwidth;
  supplies_on_ = static_cast<uint8_t>(supplies);
  clocks_on_ = clocks;
  return result;
}

PowerResult AdrenoA5xxPower::set_level(const OperatingPoint& opp) {
  PowerResult result;
  if (!on_) [[unlikely]] {
    result.status = ResourceStatus::Failed;
    result.step = PowerStep::OperatingPoint;
    return result;
  }
  ResourceStatus s = resources_.set_operating_point(device_, opp.hz, opp.microvolt);
  if (s == ResourceStatus::Unsupported) {
    ++unsupported_;
    s = resources_.clock_set_rate(device_, StringView(kCoreClock), opp.hz);
    if (!accept(s)) [[unlikely]] {
      result.status = s;
      result.step = PowerStep::CoreRate;
      return result;
    }
  } else if (s != ResourceStatus::Ok) [[unlikely]] {
    result.status = s;
    result.step = PowerStep::OperatingPoint;
    return result;
  }
  if (has(PlatformReferenceKind::Interconnect, kBandwidthPath)) {
    s = resources_.set_bandwidth(device_, StringView(kBandwidthPath), 0, peak_kbytes_to_kbits(opp.peak_kbps));
    if (!accept(s)) [[unlikely]] {
      result.status = s;
      result.step = PowerStep::Bandwidth;
      return result;
    }
    bandwidth_on_ = bandwidth_on_ || s == ResourceStatus::Ok;
  }
  return result;
}

PowerResult AdrenoA5xxPower::power_off() {
  PowerResult result;
  if (!on_) return result;
  auto note = [&](ResourceStatus s, PowerStep step) {
    if (!accept(s) && result.ok()) [[unlikely]] {
      result.status = s;
      result.step = step;
    }
  };
  // Park the core clock at 27 MHz, then the clocks in reverse order, the supplies, the domain, and the bandwidth vote last.
  if (has(PlatformReferenceKind::Clock, kCoreClock)) note(resources_.clock_set_rate(device_, StringView(kCoreClock), kParkingRateHz), PowerStep::CoreRate);
  for (uint32_t i = device_.reference_count; i-- > 0;)
    if (clocks_on_ & (1u << i)) note(resources_.clock_disable(device_, device_.references[i].name.view()), PowerStep::ClockEnable);
  for (uint32_t i = sizeof(kSupplies) / sizeof(kSupplies[0]); i-- > 0;)
    if (supplies_on_ & (1u << i)) note(resources_.supply_disable(device_, StringView(kSupplies[i])), PowerStep::Supply);
  if (domain_on_) note(resources_.power_off(device_, StringView()), PowerStep::Domain);
  if (bandwidth_on_) note(resources_.set_bandwidth(device_, StringView(kBandwidthPath), 0, 0), PowerStep::Bandwidth);
  on_ = false;
  domain_on_ = bandwidth_on_ = false;
  supplies_on_ = 0;
  clocks_on_ = 0;
  return result;
}

}  // namespace hardware::adreno_a5xx
