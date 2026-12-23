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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBacklight.hpp"

namespace hardware::amd_radeon {

namespace {
constexpr uint16_t kAppleVendor = 0x106b;
constexpr uint16_t kGmuxDevice = 0x6741;
// The Fujitsu Amilo Xi 2550: its backlight is not wired to the GPU.
constexpr uint16_t kAmiloDevice = 0x9583, kAmiloVendor = 0x1734, kAmiloSubsystem = 0x1107;
}  // namespace

BacklightOwner backlight_owner(const AmdRadeonChip& chip, const BacklightPolicyInput& in) {
  // The Apple boards with the gmux controller own their backlight there; no radeon device at all (not even ACPI video).
  if (chip.subsystem_vendor() == kAppleVendor && chip.device_id() == kGmuxDevice && !in.apple_imac12) return BacklightOwner::AppleGmux;
  const bool wanted = in.option == 1 || (in.option == -1 && (chip.at_least(Family::R600) || in.ppc_mac_kernel));
  if (!wanted) return BacklightOwner::AcpiVideo;
  if (chip.device_id() == kAmiloDevice && chip.subsystem_vendor() == kAmiloVendor && chip.subsystem_device() == kAmiloSubsystem)
    return BacklightOwner::AcpiVideo;
  if (in.atom) return in.gpu_controls ? BacklightOwner::Atom : BacklightOwner::AcpiVideo;
  if (in.ppc_mac_kernel && in.mac_type != MacBacklightType::Ati && in.mac_type != MacBacklightType::Mnca) return BacklightOwner::AcpiVideo;
  return BacklightOwner::Legacy;
}

uint8_t atom_backlight_start_level(const AmdRadeonBiosScratch& scratch) {
  const uint8_t level = scratch.backlight_level();
  return level == 0 ? kBacklightMaxLevel : level;
}

}  // namespace hardware::amd_radeon
