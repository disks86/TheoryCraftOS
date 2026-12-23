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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPower.hpp"

namespace hardware::adreno_a6xx {

using driver::ResourceStatus;

bool wrapper_frequency_table(driver::IResourceControl& resources, const driver::PlatformDevice& gpu, adreno_gmu::FrequencyTable* out) {
  const uint64_t hz = resources.clock_rate(gpu, kCoreClock);
  if (hz == 0) [[unlikely]] return false;
  *out = adreno_gmu::FrequencyTable{};
  out->entry[0] = adreno_gmu::OperatingPoint{};
  out->entry[1] = adreno_gmu::OperatingPoint{};
  out->entry[1].hz = hz;
  out->count = 2;
  return true;
}

const char* wrapper_failure_name(WrapperFailure failure) {
  switch (failure) {
    case WrapperFailure::None: return "none";
    case WrapperFailure::Config: return "incomplete configuration";
    case WrapperFailure::Resource: return "resource";
    case WrapperFailure::Sptprac: return "SPTPRAC did not power on";
  }
  return "unknown";
}

AdrenoA6xxWrapperPower::AdrenoA6xxWrapperPower(const WrapperPowerConfig& config) : config_(config) {
  if (config_.complete()) wrapper_.bind(*config_.map, *config_.chip.gmu, *config_.time, config_.platform);
}

bool AdrenoA6xxWrapperPower::power_up() {
  if (!config_.complete()) [[unlikely]] {
    failure_ = WrapperFailure::Config;
    return false;
  }
  if (wrapper_.powered()) return true;
  failure_ = WrapperFailure::None;
  resource_ = ResourceStatus::Ok;
  // 15.2 resume steps 1-4; step 5's system cache: none on wrapper parts (9.6 step 1).
  const adreno_gmu::AdrenoGmuWrapperPower::Report report = wrapper_.power_up(config_.table, config_.target_hz, nullptr);
  if (!report.ok()) [[unlikely]] {
    failure_ = WrapperFailure::Resource;
    resource_ = report.resource;
    return false;
  }
  if (report.sptprac_failed) [[unlikely]] {
    // The holi SPTPRAC did not come up: take everything down again (the GPU's SP/TP would not answer).
    const adreno_gmu::AdrenoGmuWrapperPower::Report down = wrapper_.power_down(nullptr);
    halt_ = down.halt;
    failure_ = WrapperFailure::Sptprac;
    return false;
  }
  ++ups_;
  return true;
}

void AdrenoA6xxWrapperPower::power_down() {
  if (!wrapper_.powered()) return;
  const adreno_gmu::AdrenoGmuWrapperPower::Report report = wrapper_.power_down(nullptr);
  halt_ = report.halt;
  sptprac_off_failed_ = report.sptprac_failed;
  if (report.resource != ResourceStatus::Ok) [[unlikely]] {
    failure_ = WrapperFailure::Resource;
    resource_ = report.resource;
  }
}

void AdrenoA6xxWrapperPower::force_off() {
  power_down();
  if (!config_.complete()) [[unlikely]] {
    collapse_ = ResourceStatus::Failed;
    return;
  }
  // 15.6 step 3: the CX domain must collapse (it may have other users: the provider forces it), waited for up to 1 s.
  collapse_ = config_.platform.domains
                  ? config_.platform.domains->force_off_and_wait(*config_.platform.gmu, kCxDomain, adreno_gmu::kCxForceOffTimeoutUs)
                  : ResourceStatus::Unsupported;
}

}  // namespace hardware::adreno_a6xx
