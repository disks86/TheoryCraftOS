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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAgp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyRegisters.hpp"

namespace hardware::amd_radeon {

namespace {
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAgpQuirks.inc"

namespace l = legacy::radeon_reg;

bool v3(uint32_t mode) { return (mode & agp::kV3Mode) != 0; }
}  // namespace

const char* agp_status_name(AgpStatus status) {
  switch (status) {
    case AgpStatus::Ok: return "ok";
    case AgpStatus::NotAgp: return "not AGP";
    case AgpStatus::Disabled: return "disabled";
    case AgpStatus::NoBridge: return "no bridge";
    case AgpStatus::SmallAperture: return "aperture under 32 MiB";
    case AgpStatus::EnableFailed: return "bridge refused the mode";
    case AgpStatus::NotEnabled: return "not enabled";
  }
  return "?";
}

ArrayView<const AgpQuirk> agp_quirks() { return ArrayView<const AgpQuirk>(kAgpQuirks, sizeof(kAgpQuirks) / sizeof(kAgpQuirks[0])); }

uint32_t agp_supported_mode(const AmdRadeonChip& chip, uint32_t agp_status, uint32_t bridge_mode) {
  if (chip.at_least(Family::RV380)) return bridge_mode;   // a PCIe chip behind a bridge chip: no AGP_STATUS
  return (agp_status | l::kRadeonAgpv3Mode) & bridge_mode;
}

uint32_t agp_default_rate(uint32_t mode) {
  if (v3(mode)) return (mode & l::kRadeonAgpv38xMode) != 0 ? 8 : 4;
  if ((mode & l::kRadeonAgp4xMode) != 0) return 4;
  if ((mode & l::kRadeonAgp2xMode) != 0) return 2;
  return 1;
}

uint32_t agp_quirk_rate(uint16_t host_vendor, uint16_t host_device, uint16_t gpu_device, uint16_t subsystem_vendor, uint16_t subsystem_device) {
  uint32_t rate = 0;
  for (const AgpQuirk& q : agp_quirks()) {
    const bool match = q.host_vendor == host_vendor && q.host_device == host_device && q.gpu_vendor == agp::kAtiVendor &&
                       q.gpu_device == gpu_device && q.subsystem_vendor == subsystem_vendor && q.subsystem_device == subsystem_device;
    rate = match ? q.rate : rate;   // the last match wins
  }
  return rate;
}

bool agp_forced_rate_valid(uint32_t mode, int32_t rate) {
  if (rate <= 0) return false;
  const uint32_t r = static_cast<uint32_t>(rate);
  if ((r & (r - 1)) != 0) return false;
  return v3(mode) ? (r >= 4 && r <= 8) : (r >= 1 && r <= 4);
}

uint32_t agp_mode_word(uint32_t mode, uint32_t rate) {
  uint32_t word = mode & ~agp::kRateBitsAndFastWrite;
  if (v3(mode)) {
    word |= rate == 8 ? l::kRadeonAgpv38xMode : l::kRadeonAgpv34xMode;
  } else {
    word |= rate == 4 ? l::kRadeonAgp4xMode : rate == 2 ? l::kRadeonAgp2xMode : l::kRadeonAgp1xMode;
  }
  return word;
}

AgpStatus AmdRadeonAgp::init(int32_t forced_rate, AgpSetup* out) {
  enabled_ = false;
  const AmdRadeonChip& chip = access_.chip();
  if (!chip.agp()) [[unlikely]] return AgpStatus::NotAgp;
  if (forced_rate == agp::kForceOff) return AgpStatus::Disabled;
  AgpBridgeInfo info;
  if (!bridge_.acquire(&info)) [[unlikely]] return AgpStatus::NoBridge;
  if (info.aperture_bytes < agp::kMinimumAperture) [[unlikely]] {
    bridge_.release();
    return AgpStatus::SmallAperture;
  }
  AgpSetup setup;
  const uint32_t status = chip.before(Family::RV380) ? access_.read(l::kRadeonAgpStatus) : 0;
  const uint32_t mode = agp_supported_mode(chip, status, info.mode);
  setup.rate = agp_default_rate(mode);
  const uint32_t quirk = agp_quirk_rate(info.host_vendor, info.host_device, chip.device_id(), chip.subsystem_vendor(), chip.subsystem_device());
  if (quirk != 0) {
    setup.rate = quirk;
    setup.quirk = true;
  }
  if (forced_rate != 0) {
    if (agp_forced_rate_valid(mode, forced_rate)) {
      setup.rate = static_cast<uint32_t>(forced_rate);
      setup.forced = true;
    } else {
      setup.forced_invalid = true;
    }
  }
  setup.mode = agp_mode_word(mode, setup.rate);
  if (!bridge_.enable(setup.mode)) [[unlikely]] {
    bridge_.release();
    return AgpStatus::EnableFailed;
  }
  setup.gtt.base = info.aperture_base;
  setup.gtt.size = info.aperture_bytes;
  if (chip.before(Family::R200)) (void)access_.update(l::kRadeonAgpCntl, agp::kCntlWorkaround, agp::kCntlWorkaround);
  setup_ = setup;
  enabled_ = true;
  *out = setup;
  return AgpStatus::Ok;
}

AgpStatus AmdRadeonAgp::resume() {
  if (!enabled_) [[unlikely]] return AgpStatus::NotEnabled;
  if (!bridge_.enable(setup_.mode)) [[unlikely]] return AgpStatus::EnableFailed;
  return AgpStatus::Ok;
}

}  // namespace hardware::amd_radeon
