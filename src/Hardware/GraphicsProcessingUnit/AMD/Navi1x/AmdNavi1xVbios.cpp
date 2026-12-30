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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"

namespace hardware::amd_navi1x {

using amd_atom::AtomError;
using amd_atom::AtomSource;

bool AmdNavi1xVbiosSources::read(AtomSource source, ByteBuffer& out) {
  ++reads_[static_cast<uint32_t>(source) & 7];
  switch (source) {
    case AtomSource::VramBar: return !vram_.empty() && amd_atom::copy_vram_image(vram_, out) == AtomError::None;
    case AtomSource::RomPort: {
      const BlockLayout& smuio = layout_[Block::kSmuio];
      const BlockLayout& nbio = layout_[Block::kNbio];
      if (!smuio.present || smuio.base_count == 0 || !nbio.present) [[unlikely]] return false;
      const uint32_t nbio5 = nbio.base_count > 5 ? nbio.base[5] : 0;
      amd_atom::AtomRomPort port;
      const amd_atom::AtomIpVersion smuio_version{smuio.version.major, smuio.version.minor, smuio.version.revision};
      const amd_atom::AtomIpVersion nbio_version{nbio.version.major, nbio.version.minor, nbio.version.revision};
      if (amd_atom::rom_port_soc15(registers_, false, smuio_version, smuio.base[0], nbio_version, nbio5, &port) != AtomError::None) [[unlikely]]
        return false;
      return amd_atom::read_rom_port(registers_, port, out) == AtomError::None;
    }
    default: return false;   // ATRM, VFCT, SPM, ROM BAR, platform ROM, disabled ROM: no service for them in this unit
  }
}

amd_atom::AtomFetchResult fetch_vbios(driver::IRegisterSpace& registers, ConstByteView vram, const IpLayout& layout, bool posted, ByteBuffer& out,
                                      amd_atom::AmdAtomImage* image) {
  amd_atom::AtomFetchFacts facts;
  facts.posted = posted;
  facts.bar0_present = !vram.empty();
  const amd_atom::AtomFetchOrder order = amd_atom::fetch_order(amd_atom::AtomFetchPolicy::AmdgpuDiscrete, facts);
  AmdNavi1xVbiosSources sources(registers, vram, layout);
  amd_atom::AtomFetchResult result = amd_atom::fetch_image(amd_atom::AtomFetchPolicy::AmdgpuDiscrete, order, sources, out);
  if (!result.ok()) [[unlikely]] return result;
  const AtomError open = image->open(out.view());
  if (open != AtomError::None) [[unlikely]] result.error = open;
  return result;
}

void vbios_boot_clocks(const amd_atom::AmdAtomImage& image, BootClocks* out) {
  BootClocks clocks;
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(image, &info) == AtomError::None && info.boot_values_present) {
    clocks.gfx_10khz = info.boot_sclk_10khz;
    clocks.mem_10khz = info.boot_mclk_10khz;
  }
  amd_atom::AtomDisplayClocks display;
  if (amd_atom::read_display_clocks(image, &display) == AtomError::None) clocks.dcef_10khz = display.bootup_dcefclk_10khz;
  *out = clocks;
}

}  // namespace hardware::amd_navi1x
