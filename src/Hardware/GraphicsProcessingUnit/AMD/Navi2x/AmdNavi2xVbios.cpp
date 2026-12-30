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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVbios.hpp"

namespace hardware::amd_navi2x {
namespace {

amd_atom::AtomIpVersion atom_version(IpVersion v) {
  amd_atom::AtomIpVersion out;
  out.major = v.major;
  out.minor = v.minor;
  out.revision = v.revision;
  return out;
}

// Copies `bytes` (a multiple of 4) of a register window from offset 0 with 32-bit reads (an expansion ROM answers dword reads).
bool copy_window(driver::IRegisterSpace& window, uint64_t bytes, ByteBuffer& out) {
  out.clear();
  return out.append_filled(bytes, [&window](ByteView dest) {
    for (uint64_t at = 0; at < dest.size(); at += 4) {
      const uint32_t word = static_cast<uint32_t>(window.read(at, 4));
      for (uint32_t i = 0; i < 4; ++i) dest[at + i] = static_cast<uint8_t>(word >> (8 * i));
    }
    return true;
  });
}

}  // namespace

const char* vbios_status_name(VbiosStatus status) {
  switch (status) {
    case VbiosStatus::kOk: return "ok";
    case VbiosStatus::kNoImage: return "no video BIOS image";
    case VbiosStatus::kNotAtomfirmware: return "video BIOS without atomfirmware firmware_info";
    case VbiosStatus::kOutOfMemory: return "out of memory";
  }
  return "unknown";
}

bool AmdNavi2xVbiosSources::read(amd_atom::AtomSource source, ByteBuffer& out) {
  switch (source) {
    case amd_atom::AtomSource::VramBar: return read_vram(out);
    case amd_atom::AtomSource::RomBar: return read_rom_bar(out);
    case amd_atom::AtomSource::RomPort: return read_rom_port(out);
    // ATRM / VFCT (ACPI) and the platform ROM: no driver service reaches them (header; integration request R8). SPM is for APUs'
    // carve-out on amdgpu discrete parts with system memory as VRAM, which GC 10.3 dGPUs are not; DisabledRom exists for SI/CIK/VI only.
    case amd_atom::AtomSource::Atrm:
    case amd_atom::AtomSource::Vfct:
    case amd_atom::AtomSource::PlatformRom:
    case amd_atom::AtomSource::Spm:
    case amd_atom::AtomSource::DisabledRom: return false;
  }
  return false;
}

bool AmdNavi2xVbiosSources::read_vram(ByteBuffer& out) {
  out.clear();
  if (!in_.mmio) [[unlikely]] return false;
  if (!out.put_zeros(amd_atom::kVramImageBytes)) [[unlikely]] return false;
  if (!in_.mmio->vram_read(0, out.writable_view(), in_.aperture)) [[unlikely]] {
    out.clear();
    return false;
  }
  return true;
}

bool AmdNavi2xVbiosSources::read_rom_bar(ByteBuffer& out) {
  out.clear();
  const driver::DriverServices* services = in_.services;
  if (!services || !services->pci) [[unlikely]] return false;
  const IPciBus& pci = *services->pci;
  const uint32_t saved = pci.read32(in_.function, pcirom::kRomBaseOffset);
  const uint32_t base = saved & pcirom::kRomAddressMask;
  if (base == 0 || saved == 0xFFFFFFFFu) return false;   // no ROM, or no ROM address assigned: an ordinary absence
  // Size the window: all ones in the address bits with decoding off, read back, restore.
  pci.write32(in_.function, pcirom::kRomBaseOffset, pcirom::kRomAddressMask);
  const uint32_t probe = pci.read32(in_.function, pcirom::kRomBaseOffset) & pcirom::kRomAddressMask;
  pci.write32(in_.function, pcirom::kRomBaseOffset, saved);
  if (probe == 0) [[unlikely]] return false;
  // The lowest address bit that stuck is the window's size (x & -x isolates it).
  uint64_t window = probe & (0u - probe);
  window = window > pcirom::kMaxWindow ? pcirom::kMaxWindow : window;
  driver::IRegisterSpace* rom = driver::driver_register_space(*services, base, window, rom_storage_);
  if (!rom || rom->length() < window) [[unlikely]] return false;

  pci.write32(in_.function, pcirom::kRomBaseOffset, saved | pcirom::kRomEnable);
  bool ok = false;
  const uint32_t head = static_cast<uint32_t>(rom->read(0, 4));
  const uint64_t image = uint64_t{(head >> 16) & 0xFF} * pcirom::kImageUnit;
  if ((head & 0xFFFF) == 0xAA55 && image != 0) {
    ok = copy_window(*rom, image < window ? image : window, out);
  }
  pci.write32(in_.function, pcirom::kRomBaseOffset, saved);
  if (!ok) out.clear();
  return ok;
}

bool AmdNavi2xVbiosSources::read_rom_port(ByteBuffer& out) {
  out.clear();
  if (!in_.mmio || !in_.identity || in_.apu) return false;   // APUs have no ROM port (5.2)
  amd_atom::AtomRomPort port;
  const Navi2xIdentity& id = *in_.identity;
  if (amd_atom::rom_port_soc15(in_.mmio->space(), false, atom_version(id.smuio), id.smuio_segment0, atom_version(id.nbio), id.nbio_segment5,
                               &port) != amd_atom::AtomError::None) [[unlikely]] {
    return false;
  }
  if (amd_atom::read_rom_port(in_.mmio->space(), port, out) != amd_atom::AtomError::None) {
    out.clear();
    return false;
  }
  return true;
}

void AmdNavi2xVbios::clear() {
  bytes_.clear();
  image_ = amd_atom::AmdAtomImage();
  info_ = amd_atom::AtomFirmwareInfo();
  fetch_ = amd_atom::AtomFetchResult();
}

VbiosStatus AmdNavi2xVbios::read(amd_atom::IAtomImageSources& sources, bool posted, bool removable, bool apu) {
  clear();
  amd_atom::AtomFetchFacts facts;
  facts.posted = posted;
  facts.removable = removable;
  facts.bar0_present = true;
  const amd_atom::AtomFetchPolicy policy = apu ? amd_atom::AtomFetchPolicy::AmdgpuApu : amd_atom::AtomFetchPolicy::AmdgpuDiscrete;
  fetch_ = amd_atom::fetch_image(policy, amd_atom::fetch_order(policy, facts), sources, bytes_);
  if (!fetch_.ok()) [[unlikely]] {
    bytes_.clear();
    return fetch_.error == amd_atom::AtomError::OutOfMemory ? VbiosStatus::kOutOfMemory : VbiosStatus::kNoImage;
  }
  return open_current();
}

VbiosStatus AmdNavi2xVbios::adopt(ConstByteView image) {
  clear();
  if (!bytes_.append(image)) [[unlikely]] return VbiosStatus::kOutOfMemory;
  return open_current();
}

VbiosStatus AmdNavi2xVbios::open_current() {
  if (image_.open(bytes_.view()) != amd_atom::AtomError::None) [[unlikely]] {
    clear();
    return VbiosStatus::kNoImage;
  }
  if (amd_atom::read_firmware_info(image_, &info_) != amd_atom::AtomError::None || !info_.atomfirmware) [[unlikely]] {
    clear();
    return VbiosStatus::kNotAtomfirmware;
  }
  return VbiosStatus::kOk;
}

}  // namespace hardware::amd_navi2x
