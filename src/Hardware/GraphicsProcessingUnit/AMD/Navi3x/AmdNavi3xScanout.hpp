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

// The frame buffer the boot firmware left scanning out, and the VRAM reservation that keeps it (Navi3x.md 9.2 step 4, AmdgpuCore.md 9.2
// step 4), read from the display engine's registers through the DisplayCore unit (written against DisplayCore.md):
//
//   - the display engine: the IP discovery table's DCE_HWIP entry (Navi3x.md 12: DCN 3.1.4 and later), identified by DisplayCore with the
//     family the display core is told (ChipInfo::display_family, 1.2) and the external revision; DisplayCore's register table of that
//     version, its default segment bases with the entry's bases in their place (DCN 3.2 and later take them from IP discovery,
//     DisplayCore.md 4);
//   - the size: D1VGA_CONTROL.D1VGA_MODE_ENABLE set (a version without the register has no VGA block: off): the VGA allocation (AmdgpuCore.md 9.2 step 4: 8 MiB of VGA emulation plus a 1 MiB
//     frame buffer); else HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION.PRI_VIEWPORT_HEIGHT x HUBPREQ0_DCSURF_SURFACE_PITCH.PITCH x 4 bytes;
//   - the reservation: AmdgpuCore's stolen_vram (none on a VF, without display hardware, or when less than 8 MiB of VRAM would be left;
//     at most 9 MiB in the first part, the rest after it). The instance keeps both parts from VRAM offset 0 (BringUpConfig::reserved_bytes)
//     until the display is taken over (H1), so that the GART table, the PSP's TMR and ring and every other kernel buffer stay off the
//     frame buffer.
//
// Only registers are read; nothing is written. Threads: plain functions over the caller's register space.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"

namespace hardware::amd_navi3x {

enum class ScanoutStatus : uint8_t {
  kOk,               // measured (the reservation may still be empty: a VF, or too little VRAM)
  kNoDisplay,        // the discovery table lists no DCE_HWIP block: no display hardware, nothing to keep
  kUnknownDcn,       // DisplayCore does not know the DCN version, or it is not a DCN
  kMissingRegister,  // the version's table lacks the HUBP0 viewport or the HUBPREQ0 pitch, or a segment base of the three is unknown
  kImpossible,       // the registers give a frame buffer larger than VRAM (or one whose size overflows): not a programmed scan-out
};
const char* scanout_status_name(ScanoutStatus status);

// The display engine's identity and register placement (12).
struct DisplayRegisterSetup {
  amd_display::AmdDisplayIdentity identity;
  amd_display::AmdDisplaySegmentBases segments;
};
[[nodiscard]] ScanoutStatus display_register_setup(const amd_core::IpEntry& dce, const ChipInfo& chip, uint8_t external_revision,
                                                   uint16_t pci_device, DisplayRegisterSetup* out);

// AmdgpuCore.md 9.2 step 4: the VGA allocation (8 MiB of VGA emulation plus 1 MiB of frame buffer).
inline constexpr uint64_t kVgaAllocationBytes = 9ull << 20;
inline constexpr uint64_t kScanoutBytesPerPixel = 4;

struct FirmwareScanout {
  bool vga_mode = false;            // D1VGA_MODE_ENABLE
  uint32_t viewport_height = 0;     // PRI_VIEWPORT_HEIGHT (HUBP 0), lines
  uint32_t pitch_pixels = 0;        // PITCH (HUBPREQ 0), pixels
  uint64_t bytes = 0;
};
// 9.2 step 4 over a register map of the display engine. The viewport and pitch are read only when VGA mode is off.
[[nodiscard]] ScanoutStatus read_firmware_scanout(amd_display::AmdDisplayRegisterMap& map, FirmwareScanout* out);

struct ScanoutInputs {
  const amd_core::DiscoveryTable* table = nullptr;
  const ChipInfo* chip = nullptr;
  uint8_t external_revision = 0;
  uint16_t pci_device = 0;
  uint64_t vram_bytes = 0;
  bool virtual_function = false;
};
struct ScanoutReservation {
  ScanoutStatus status = ScanoutStatus::kNoDisplay;
  DisplayRegisterSetup display;     // valid unless kNoDisplay / kUnknownDcn
  FirmwareScanout scanout;
  amd_core::StolenVram stolen;      // what to keep from VRAM offset 0 (stolen.total() bytes)
};
// The whole of 9.2 step 4 for a GPU whose registers `mmio` maps (the register BAR, byte offsets). `inputs.table` and `inputs.chip` must be
// set (kNoDisplay otherwise).
[[nodiscard]] ScanoutReservation measure_scanout_reservation(driver::IRegisterSpace& mmio, const ScanoutInputs& inputs);

}  // namespace hardware::amd_navi3x
