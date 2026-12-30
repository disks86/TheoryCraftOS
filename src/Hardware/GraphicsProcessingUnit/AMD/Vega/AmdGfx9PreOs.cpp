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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9PreOs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"

namespace hardware::amd_gfx9 {
namespace {

using amd_display::AmdDisplayField;
using amd_display::AmdDisplayVersion;

// The DisplayCore version a chip's display of 1.3 must come out as.
bool version_matches(Display display, AmdDisplayVersion version) {
  switch (display) {
    case Display::kDce12: return version == AmdDisplayVersion::Dce120;
    case Display::kDce12_1: return version == AmdDisplayVersion::Dce121;
    case Display::kDcn1_0: return version == AmdDisplayVersion::Dcn10;
    case Display::kDcn1_0_1: return version == AmdDisplayVersion::Dcn101;
    case Display::kDcn2_1: return version == AmdDisplayVersion::Dcn21;
    case Display::kNone: break;
  }
  return false;
}

// The DisplayCore map of the chip's display, or false (no display, or not the version 1.3 gives).
bool display_map_identity(const Identity& identity, uint32_t external_revision, amd_display::AmdDisplayIdentity* out) {
  const ChipInfo& info = chip_info(identity.chip);
  if (info.display == Display::kNone) return false;
  *out = amd_display::amd_display_identify_by_family(static_cast<uint16_t>(info.family), static_cast<uint8_t>(external_revision),
                                                     identity.device);
  return version_matches(info.display, out->version);
}

}  // namespace

bool legacy_vga_registers(driver::IRegisterSpace& registers, const Identity& identity, uint32_t external_revision, LegacyVgaRegisters* out) {
  *out = LegacyVgaRegisters{};
  amd_display::AmdDisplayIdentity display;
  if (!display_map_identity(identity, external_revision, &display)) [[unlikely]] return false;
  const amd_display::AmdDisplayRegisterMap map(registers, amd_display::amd_display_register_table(display.version),
                                               amd_display::amd_display_default_segments(display));
  uint64_t d1vga = 0;
  if (!map.offset(amd_display::AmdDisplayReg::DVgaControl, 1, &d1vga)) [[unlikely]] return false;
  constexpr uint64_t kBelow = uint64_t{kVgaRenderControlBelowD1Vga} * 4;
  if (d1vga < kBelow || d1vga > registers.length() || registers.length() - d1vga < 4) [[unlikely]] return false;
  out->hdp_control = d1vga - uint64_t{kVgaHdpControlBelowD1Vga} * 4;
  out->render_control = d1vga - kBelow;
  return true;
}

VgaReleaseStatus release_legacy_vga(driver::IRegisterSpace& registers, const Identity& identity, uint32_t external_revision) {
  if (chip_info(identity.chip).display == Display::kNone) return VgaReleaseStatus::kNoDisplay;
  LegacyVgaRegisters at;
  if (!legacy_vga_registers(registers, identity, external_revision, &at)) [[unlikely]] return VgaReleaseStatus::kUnknownDisplay;
  const uint32_t hdp = registers.read32(at.hdp_control);
  if (hdp == 0xFFFFFFFFu) [[unlikely]] return VgaReleaseStatus::kDeviceLost;
  if ((hdp & kVgaMemoryDisable) == 0) registers.write32(at.hdp_control, hdp | kVgaMemoryDisable);
  const uint32_t render = registers.read32(at.render_control);
  if (render == 0xFFFFFFFFu) [[unlikely]] return VgaReleaseStatus::kDeviceLost;
  if ((render & kVgaVstatusCntlMask) != 0) registers.write32(at.render_control, render & ~kVgaVstatusCntlMask);
  return VgaReleaseStatus::kOk;
}

void read_pre_os_display(driver::IRegisterSpace& registers, const Identity& identity, uint32_t external_revision, PreOsDisplay* out) {
  *out = PreOsDisplay{};
  if (chip_info(identity.chip).display == Display::kNone) return;
  amd_display::AmdDisplayIdentity display;
  if (!display_map_identity(identity, external_revision, &display)) [[unlikely]] return;
  amd_display::AmdDisplayRegisterMap map(registers, amd_display::amd_display_register_table(display.version),
                                         amd_display::amd_display_default_segments(display));
  // DisplayCore numbers the D<n>VGA_CONTROL registers from 1 (D1VGA_CONTROL is instance 1).
  uint32_t vga = 0;
  if (!map.read_field(AmdDisplayField::DVgaControl_DNVgaModeEnable, 1, &vga)) [[unlikely]] return;
  uint32_t width = 0, height = 0;
  if (amd_display::amd_display_is_dcn(display.version)) {
    if (!map.read_field(AmdDisplayField::DcsurfPriViewportDimension_PriViewportWidth, 0, &width) ||
        !map.read_field(AmdDisplayField::DcsurfPriViewportDimension_PriViewportHeight, 0, &height)) [[unlikely]] {
      return;
    }
  } else {
    uint32_t x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    if (!map.read_field(AmdDisplayField::GrphXStart_GrphXStart, 0, &x0) || !map.read_field(AmdDisplayField::GrphXEnd_GrphXEnd, 0, &x1) ||
        !map.read_field(AmdDisplayField::GrphYStart_GrphYStart, 0, &y0) || !map.read_field(AmdDisplayField::GrphYEnd_GrphYEnd, 0, &y1))
        [[unlikely]] {
      return;
    }
    // An end before its start is a surface the firmware never set up: nothing scanned out.
    width = x1 > x0 ? x1 - x0 : 0;
    height = y1 > y0 ? y1 - y0 : 0;
  }
  out->known = true;
  out->vga_mode = vga != 0;
  out->width = width;
  out->height = height;
}

}  // namespace hardware::amd_gfx9
