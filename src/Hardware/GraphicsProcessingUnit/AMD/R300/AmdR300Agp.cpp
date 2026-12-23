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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Agp.hpp"

namespace hardware::amd_r300 {

using amd_radeon::AgpStatus;

BusFacts agp_fallback_bus(const BusFacts& bus) {
  BusFacts fallback = bus;
  fallback.agp_requested = false;
  return fallback;
}

AgpStatus AmdR300Agp::start(int32_t option, MemoryInputs* inputs) {
  enabled_ = false;
  setup_ = amd_radeon::AgpSetup();
  option_ = agp_mode_option(option);
  if (access_.chip().bus_type() != BusType::Agp) [[unlikely]] return AgpStatus::NotAgp;
  if (option_ == -1) return AgpStatus::Disabled;
  if (!bridge_) [[unlikely]] return AgpStatus::NoBridge;
  amd_radeon::AmdRadeonAgp agp(access_.radeon(), *bridge_);
  amd_radeon::AgpSetup setup;
  const AgpStatus status = agp.init(option_, &setup);
  if (status != AgpStatus::Ok) [[unlikely]] return status;
  setup_ = setup;
  enabled_ = true;
  inputs->agp_base = setup.gtt.base;
  inputs->agp_size = setup.gtt.size;
  return AgpStatus::Ok;
}

AgpStatus AmdR300Agp::resume() {
  if (!enabled_ || !bridge_) [[unlikely]] return AgpStatus::NotEnabled;
  const amd_radeon::AgpSetup before = setup_;
  // The bridge is acquired again by the negotiation: let go of the hold from before the suspend first.
  stop();
  MemoryInputs inputs;
  const AgpStatus status = start(option_, &inputs);
  if (status != AgpStatus::Ok) [[unlikely]] return status;
  // The aperture the MC was programmed with must not have moved: the GART window of 9.2 and every GTT address depend on it.
  if (setup_.gtt.base != before.gtt.base || setup_.gtt.size != before.gtt.size) [[unlikely]] {
    stop();
    return AgpStatus::NoBridge;
  }
  return AgpStatus::Ok;
}

void AmdR300Agp::stop() {
  if (enabled_ && bridge_) bridge_->release();
  enabled_ = false;
}

}  // namespace hardware::amd_r300
