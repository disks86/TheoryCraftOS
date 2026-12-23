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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdssPower.hpp"

namespace hardware::qcom_display {

using driver::PlatformReference;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;

uint32_t MdssPower::paths(Path* out) const {
  uint32_t n = 0;
  if (device_.reference(PlatformReferenceKind::Interconnect, "mdp0-mem") != nullptr) out[n++] = Path{"mdp0-mem", kMdssMemPeakKBps};
  if (device_.reference(PlatformReferenceKind::Interconnect, "mdp1-mem") != nullptr) out[n++] = Path{"mdp1-mem", kMdssMemPeakKBps};
  if (cpu_cfg_peak_ != 0 && device_.reference(PlatformReferenceKind::Interconnect, "cpu-cfg") != nullptr) out[n++] = Path{"cpu-cfg", cpu_cfg_peak_};
  return n;
}

void MdssPower::undo(uint32_t clocks_on, uint32_t paths_voted, bool domain_on) {
  Path list[3];
  (void)paths(list);
  for (uint32_t i = paths_voted; i > 0; --i)
    if (paths_switched_[i - 1] != 0) (void)resources_.set_bandwidth(device_, list[i - 1].name, 0, 0);
  uint32_t index = 0;
  const PlatformReference* clocks[kMaxClocks] = {};
  for (const PlatformReference& r : device_.reference_view())
    if (r.kind == PlatformReferenceKind::Clock && index < kMaxClocks) clocks[index++] = &r;
  for (uint32_t i = clocks_on; i > 0; --i)
    if (clocks_switched_[i - 1] != 0) (void)resources_.clock_disable(device_, clocks[i - 1]->name.view());
  if (domain_on && domain_switched_) (void)resources_.power_off(device_, "");
  for (uint8_t& c : clocks_switched_) c = 0;
  for (uint8_t& p : paths_switched_) p = 0;
  domain_switched_ = false;
}

MdssPowerResult MdssPower::power_up() {
  MdssPowerResult result;
  if (powered_) return result;
  unsupported_ = 0;
  // 1. The GDSC (the device's power domain), when the device tree names one.
  const bool has_domain = device_.reference(PlatformReferenceKind::PowerDomain, "") != nullptr;
  if (has_domain) {
    const ResourceStatus status = resources_.power_on(device_, "");
    if (status == ResourceStatus::Unsupported) {
      unsupported_ |= kUnsupportedPowerDomain;
    } else if (status != ResourceStatus::Ok) [[unlikely]] {
      result.failed_step = MdssPowerStep::PowerDomain, result.resource = status;
      return result;
    } else {
      domain_switched_ = true;
    }
  }
  // 2. The wrapper clocks, in the device tree's order.
  if (device_.reference_count_of(PlatformReferenceKind::Clock) > kMaxClocks) [[unlikely]] {
    undo(0, 0, has_domain);
    result.failed_step = MdssPowerStep::Clock, result.resource = ResourceStatus::NotFound;
    return result;
  }
  uint32_t clock = 0;
  for (const PlatformReference& r : device_.reference_view()) {
    if (r.kind != PlatformReferenceKind::Clock) continue;
    const ResourceStatus status = resources_.clock_enable(device_, r.name.view());
    if (status == ResourceStatus::Unsupported) {
      unsupported_ |= kUnsupportedClockFirst << clock;
    } else if (status != ResourceStatus::Ok) [[unlikely]] {
      undo(clock, 0, has_domain);
      result.failed_step = MdssPowerStep::Clock, result.resource = status;
      return result;
    } else {
      clocks_switched_[clock] = 1;
    }
    ++clock;
  }
  // 3. The interconnect votes.
  Path list[3];
  const uint32_t path_count = paths(list);
  for (uint32_t i = 0; i < path_count; ++i) {
    const ResourceStatus status = resources_.set_bandwidth(device_, list[i].name, 0, kbytes_to_kbits(list[i].peak_kbytes));
    if (status == ResourceStatus::Unsupported) {
      unsupported_ |= kUnsupportedBandwidth;
    } else if (status != ResourceStatus::Ok) [[unlikely]] {
      undo(clock, i, has_domain);
      result.failed_step = MdssPowerStep::Bandwidth, result.resource = status;
      return result;
    } else {
      paths_switched_[i] = 1;
    }
  }
  // 4. 7.1 steps 2 and 3: the UBWC registers (the GDSC lost them).
  const UbwcStatus ubwc = mdss_.program_ubwc(ubwc_);
  if (ubwc != UbwcStatus::Ok && ubwc != UbwcStatus::NotWritten) [[unlikely]] {
    undo(clock, path_count, has_domain);
    result.failed_step = MdssPowerStep::Ubwc, result.ubwc = ubwc;
    return result;
  }
  result.ubwc = ubwc;
  powered_ = true;
  return result;
}

uint32_t MdssPower::power_down() {
  if (!powered_) return 0;
  uint32_t failures = 0;
  Path list[3];
  const uint32_t path_count = paths(list);
  for (uint32_t i = path_count; i > 0; --i) {
    if (paths_switched_[i - 1] == 0) continue;
    failures += resources_.set_bandwidth(device_, list[i - 1].name, 0, 0) != ResourceStatus::Ok;
    paths_switched_[i - 1] = 0;
  }
  const PlatformReference* clocks[kMaxClocks] = {};
  uint32_t count = 0;
  for (const PlatformReference& r : device_.reference_view())
    if (r.kind == PlatformReferenceKind::Clock && count < kMaxClocks) clocks[count++] = &r;
  for (uint32_t i = count; i > 0; --i) {
    if (clocks_switched_[i - 1] == 0) continue;
    failures += resources_.clock_disable(device_, clocks[i - 1]->name.view()) != ResourceStatus::Ok;
    clocks_switched_[i - 1] = 0;
  }
  if (domain_switched_) {
    failures += resources_.power_off(device_, "") != ResourceStatus::Ok;
    domain_switched_ = false;
  }
  powered_ = false;
  return failures;
}

}  // namespace hardware::qcom_display
