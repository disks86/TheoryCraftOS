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

// The video BIOS of a Navi 1x chip for the power-play table of 15.6 and the boot clocks, fetched with the AtomBios unit's amdgpu discrete
// order (AtomBios.md 7.1.1): the sources this unit can reach on its own are the first 256 KB of the VRAM BAR (a posted chip) and the SMUIO
// ROM index/data port (7.1.2, SMUIO 11.0.x of IP discovery; NBIO 2.3 has no REGS_ROM_OFFSET_CTRL, so the flash is read from 0). ATRM, VFCT,
// the ROM BAR and the platform ROM need services the driver contract does not lend (integration request in the status file): they read as
// absent, and the next source is tried.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPower.hpp"

namespace hardware::amd_navi1x {

class AmdNavi1xVbiosSources final : public amd_atom::IAtomImageSources {
 public:
  // `vram` is the CPU view of BAR 0 (empty when not mapped); `registers` the register BAR.
  AmdNavi1xVbiosSources(driver::IRegisterSpace& registers, ConstByteView vram, const IpLayout& layout)
      : registers_(registers), vram_(vram), layout_(layout) {}
  [[nodiscard]] bool read(amd_atom::AtomSource source, ByteBuffer& out) override;
  uint32_t reads(amd_atom::AtomSource source) const { return reads_[static_cast<uint32_t>(source) & 7]; }

 private:
  driver::IRegisterSpace& registers_;
  ConstByteView vram_;
  const IpLayout& layout_;
  uint32_t reads_[8] = {};
};

// Fetches the image into `out` in the amdgpu discrete order and opens `image` over it. `posted`: the chip ran its VBIOS (RCC_CONFIG_MEMSIZE
// is not 0), which makes the VRAM copy a candidate.
[[nodiscard]] amd_atom::AtomFetchResult fetch_vbios(driver::IRegisterSpace& registers, ConstByteView vram, const IpLayout& layout, bool posted,
                                                    ByteBuffer& out, amd_atom::AmdAtomImage* image);

// The boot clocks of the image (firmware_info: graphics and memory; smu_info through the display clocks: DCEF). The others stay 0 (no table
// of the document gives them for Navi 1x: status file).
void vbios_boot_clocks(const amd_atom::AmdAtomImage& image, BootClocks* out);

}  // namespace hardware::amd_navi1x
