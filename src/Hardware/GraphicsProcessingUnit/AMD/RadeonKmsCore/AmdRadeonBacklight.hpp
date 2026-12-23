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

// The backlight device (docs/Hardware/AMD/RadeonKmsCore.Platform.md section 4): whether a native Radeon backlight is registered, and
// which path drives it (the legacy LVDS_GEN_CNTL field of AmdRadeonLegacyEncoders, or the ATOM tables of AmdRadeonAtomEncoder), or
// whether the platform's ACPI video backlight or the Apple gmux controller takes it; and the ATOM start-up level from the BIOS scratch.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"

namespace hardware::amd_radeon {

// Who drives the panel's backlight.
enum class BacklightOwner : uint8_t {
  Legacy,      // native, COMBIOS: LVDS_GEN_CNTL bits 15:8 (LegacyDisplay 5)
  Atom,        // native, ATOM: LCD1OutputControl or the transmitter table, level in BIOS_2 bits 15:8
  AcpiVideo,   // no native device: the ACPI video backlight
  AppleGmux,   // no radeon device: the gmux controller on the Apple 0x6741 boards
};

// The backlight type the PowerPC Mac platform reports for the panel.
enum class MacBacklightType : uint8_t { Unknown, Ati, Mnca, Other };

struct BacklightPolicyInput {
  int option = -1;                 // the "backlight" module option: 1 on, 0 off, -1 default
  bool ppc_mac_kernel = false;     // a kernel built for PowerPC Macs
  MacBacklightType mac_type = MacBacklightType::Unknown;
  bool atom = false;               // an ATOM BIOS (else COMBIOS)
  bool gpu_controls = false;       // ATOM firmware info: backlight controlled by the GPU (AtomBios.md 12.13)
  bool apple_imac12 = false;       // an iMac12,1 or iMac12,2 (from DMI; the family unit's)
};

// The owner of the backlight on `chip`.
BacklightOwner backlight_owner(const AmdRadeonChip& chip, const BacklightPolicyInput& in);

// The maximum level of the native device (both paths).
inline constexpr uint8_t kBacklightMaxLevel = 255;

// The level the ATOM device starts with: the one the BIOS left in BIOS_2 bits 15:8, a 0 there meaning "full" (255).
uint8_t atom_backlight_start_level(const AmdRadeonBiosScratch& scratch);

}  // namespace hardware::amd_radeon
