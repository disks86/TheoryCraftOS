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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint8_t kIpsPipe = 0;
constexpr uint64_t kIpsPollUs = 100;

}  // namespace

bool ips_supported(const Chip& chip) { return (chip.platform == Platform::Haswell && chip.ult) || chip.platform == Platform::Broadwell; }

uint32_t ips_blockers(const Chip& chip, const IpsCandidate& c) {
  uint32_t blockers = 0;
  blockers |= ips_supported(chip) ? 0u : kIpsNotSupported;
  blockers |= c.pipe == kIpsPipe ? 0u : kIpsNotPipeA;
  blockers |= c.pipe_bpp <= kIpsMaxPipeBpp ? 0u : kIpsPipeTooDeep;
  blockers |= c.plane_enabled ? 0u : kIpsNoPlane;
  if (chip.platform == Platform::Broadwell) {
    // In 64 bits: the rates are kHz values that fit 32 bits, their products with 100 do not.
    const bool fits = uint64_t{c.pixel_rate_khz} * 100u <= uint64_t{c.cdclk_khz} * kIpsCdclkPercent;
    blockers |= fits ? 0u : kIpsPixelRate;
  }
  return blockers;
}

bool ips_blocks_split_gamma_load(const Chip& chip) { return chip.platform == Platform::Haswell && ips_supported(chip); }

bool IntelDisplayLegacyIps::read_state() {
  enabled_ = ips_supported(io_.chip()) && (io_.read(reg::kIpsCtl) & reg::kIpsEnable) != 0;
  return enabled_;
}

DisplayStatus IntelDisplayLegacyIps::enable(const IpsCandidate& candidate) {
  if (!ips_supported(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (ips_blockers(io_.chip(), candidate) != 0) [[unlikely]] return DisplayStatus::WrongState;
  if (enabled_) return DisplayStatus::Ok;
  // One vblank after the plane came on.
  const DisplayStatus waited = wait_frames(io_, kIpsPipe, 1);
  if (waited != DisplayStatus::Ok) [[unlikely]] return waited;
  if (io_.platform() == Platform::Broadwell) {
    if (!io_.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
    const SidebandStatus s = io_.sideband()->pcode_write(pcode::kIpsControl, pcode::kIpsEnable | pcode::kIpsPcodeControl);
    if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
    // The document: do not rely on IPS_CTL reading back on Broadwell.
    enabled_ = true;
    return DisplayStatus::Ok;
  }
  io_.write(reg::kIpsCtl, reg::kIpsEnable);
  if (!io_.wait(reg::kIpsCtl, reg::kIpsEnable, reg::kIpsEnable, kIpsHswEnableTimeoutUs, kIpsPollUs)) [[unlikely]] {
    io_.write(reg::kIpsCtl, 0);
    io_.post(reg::kIpsCtl);
    return DisplayStatus::Timeout;
  }
  enabled_ = true;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyIps::disable(bool pipe_running) {
  if (!ips_supported(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!enabled_) return DisplayStatus::Ok;
  if (io_.platform() == Platform::Broadwell) {
    if (!io_.sideband()) [[unlikely]] return DisplayStatus::NoSideband;
    const SidebandStatus s = io_.sideband()->pcode_write(pcode::kIpsControl, 0);
    if (s != SidebandStatus::Ok) [[unlikely]] return from_sideband(s);
    if (!io_.wait(reg::kIpsCtl, reg::kIpsEnable, 0, kIpsBdwDisableTimeoutUs, kIpsPollUs)) [[unlikely]] return DisplayStatus::Timeout;
  } else {
    io_.write(reg::kIpsCtl, 0);
    io_.post(reg::kIpsCtl);
  }
  enabled_ = false;
  // One vblank before the plane may be disabled.
  return wait_frames(io_, kIpsPipe, 1, pipe_running);
}

}  // namespace hardware::intel_display_legacy
