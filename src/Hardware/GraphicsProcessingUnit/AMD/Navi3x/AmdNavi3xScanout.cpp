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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xScanout.hpp"

namespace hardware::amd_navi3x {

using amd_display::AmdDisplayField;
using amd_display::AmdDisplayReg;

namespace {
constexpr uint32_t kD1 = 1;   // the D{n} registers count from 1 (D1VGA_CONTROL); HUBP / HUBPREQ from 0
}  // namespace

const char* scanout_status_name(ScanoutStatus status) {
  switch (status) {
    case ScanoutStatus::kOk: return "ok";
    case ScanoutStatus::kNoDisplay: return "no display hardware";
    case ScanoutStatus::kUnknownDcn: return "unknown display engine";
    case ScanoutStatus::kMissingRegister: return "display register missing";
    case ScanoutStatus::kImpossible: return "scan-out larger than VRAM";
  }
  return "?";
}

ScanoutStatus display_register_setup(const amd_core::IpEntry& dce, const ChipInfo& chip, uint8_t external_revision, uint16_t pci_device,
                                     DisplayRegisterSetup* out) {
  *out = DisplayRegisterSetup{};
  const amd_display::AmdDisplayIdentity identity = amd_display::amd_display_identify_by_ip(
      dce.version.major, dce.version.minor, dce.version.revision, chip.display_family, external_revision, pci_device);
  if (!amd_display::amd_display_is_dcn(identity.version)) [[unlikely]] return ScanoutStatus::kUnknownDcn;
  DisplayRegisterSetup setup;
  setup.identity = identity;
  setup.segments = amd_display::amd_display_default_segments(identity);
  // DCN 3.2 and later take their bases from IP discovery (DisplayCore.md 4): the entry's bases replace the defaults it lists.
  const uint32_t stored = dce.base_count;
  const uint32_t listed = stored < amd_display::kAmdDisplaySegments ? stored : amd_display::kAmdDisplaySegments;
  for (uint32_t i = 0; i < listed; ++i) {
    setup.segments.base[i] = dce.base[i];
    setup.segments.known[i] = true;
  }
  *out = setup;
  return ScanoutStatus::kOk;
}

ScanoutStatus read_firmware_scanout(amd_display::AmdDisplayRegisterMap& map, FirmwareScanout* out) {
  *out = FirmwareScanout{};
  // D1VGA_CONTROL is instance 1 of D{n}VGA_CONTROL. A version without the register (DCN 3.5 and later) has no VGA block, so its VGA
  // mode is off (DisplayCore's own bring-up only touches the D{n}VGA_CONTROL registers a version has, DisplayCore.md 7.2 step 2).
  uint32_t vga = 0;
  if (map.has(AmdDisplayReg::DVgaControl, kD1) &&
      !map.read_field(AmdDisplayField::DVgaControl_DNVgaModeEnable, kD1, &vga)) [[unlikely]] {
    return ScanoutStatus::kMissingRegister;
  }
  FirmwareScanout s;
  if (vga != 0) {
    s.vga_mode = true;
    s.bytes = kVgaAllocationBytes;
    *out = s;
    return ScanoutStatus::kOk;
  }
  if (!map.read_field(AmdDisplayField::DcsurfPriViewportDimension_PriViewportHeight, 0, &s.viewport_height) ||
      !map.read_field(AmdDisplayField::DcsurfSurfacePitch_Pitch, 0, &s.pitch_pixels)) [[unlikely]] {
    return ScanoutStatus::kMissingRegister;
  }
  uint64_t pixels = 0, bytes = 0;
  if (__builtin_mul_overflow(uint64_t{s.viewport_height}, uint64_t{s.pitch_pixels}, &pixels) ||
      __builtin_mul_overflow(pixels, kScanoutBytesPerPixel, &bytes)) [[unlikely]] {
    return ScanoutStatus::kImpossible;
  }
  s.bytes = bytes;
  *out = s;
  return ScanoutStatus::kOk;
}

ScanoutReservation measure_scanout_reservation(driver::IRegisterSpace& mmio, const ScanoutInputs& in) {
  ScanoutReservation r;
  if (in.table == nullptr || in.chip == nullptr) [[unlikely]] return r;
  const amd_core::IpEntry* dce = in.table->find(amd_core::Ip::kDce);
  if (dce == nullptr) return r;   // no display hardware (AmdgpuCore.md 9.2 step 4: no reservation)
  r.status = display_register_setup(*dce, *in.chip, in.external_revision, in.pci_device, &r.display);
  if (r.status != ScanoutStatus::kOk) [[unlikely]] return r;
  amd_display::AmdDisplayRegisterMap map(mmio, amd_display::amd_display_register_table(r.display.identity.version), r.display.segments);
  r.status = read_firmware_scanout(map, &r.scanout);
  if (r.status != ScanoutStatus::kOk) [[unlikely]] return r;
  if (r.scanout.bytes > in.vram_bytes) [[unlikely]] {
    r.status = ScanoutStatus::kImpossible;
    return r;
  }
  amd_core::StolenVramInput stolen;
  stolen.virtual_function = in.virtual_function;
  stolen.has_display = true;
  stolen.scanout_bytes = r.scanout.bytes;
  stolen.vram_bytes = in.vram_bytes;
  // The 9 MiB minimum is for Vega 10, Raven, Renoir and Apple boards with VRAM at MC 0 (AmdgpuCore.md 9.2 step 4): no GC 11 part, and no
  // Apple machine carries a GC 11 GPU.
  stolen.keep_9mib = false;
  r.stolen = amd_core::stolen_vram(stolen);
  return r;
}

}  // namespace hardware::amd_navi3x
