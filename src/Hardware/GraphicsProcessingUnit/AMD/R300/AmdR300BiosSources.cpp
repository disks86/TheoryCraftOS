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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300BiosSources.hpp"

namespace hardware::amd_r300 {

namespace {

constexpr uint32_t kPcirSignature = 0x52494350u;   // "PCIR"
constexpr uint64_t kPcirPointer = 0x18, kPcirVendor = 0x04, kPcirDevice = 0x06, kPcirLength = 0x10, kPcirIndicator = 0x15;
constexpr uint64_t kPcirBytes = 0x18;
constexpr uint8_t kLastImage = 0x80;

// The chain walk of rom_chain_bytes over any byte source: `byte(offset)` for offsets below `size`.
template <typename Byte>
uint64_t chain_length(uint64_t size, Byte&& byte) {
  auto u16 = [&](uint64_t at) { return static_cast<uint32_t>(byte(at)) | static_cast<uint32_t>(byte(at + 1)) << 8; };
  uint64_t offset = 0;
  // At most 256 images: a chain that loops through zero-length images ends.
  for (uint32_t images = 0; images < 256; ++images) {
    if (offset > size || size - offset < kPcirPointer + 2) break;
    if (byte(offset) != 0x55 || byte(offset + 1) != 0xAA) break;
    const uint64_t pcir = offset + u16(offset + kPcirPointer);
    if (pcir > size || size - pcir < kPcirBytes) break;
    const uint32_t signature = u16(pcir) | u16(pcir + 2) << 16;
    if (signature != kPcirSignature) break;
    const uint64_t length = uint64_t{u16(pcir + kPcirLength)} * rom::kImageUnit;
    if (length == 0 || length > size - offset) break;
    offset += length;
    if ((byte(pcir + kPcirIndicator) & kLastImage) != 0) break;
  }
  return offset;
}

}  // namespace

uint64_t rom_chain_bytes(ConstByteView window) {
  return chain_length(window.size(), [&](uint64_t at) { return window[at]; });
}

bool rom_image_ids(ConstByteView image, uint16_t* vendor, uint16_t* device) {
  uint8_t header[2];
  ConstByteView part;
  if (!image.try_subview(kPcirPointer, 2, &part)) [[unlikely]] return false;
  header[0] = part[0], header[1] = part[1];
  const uint64_t pcir = uint64_t{header[0]} | uint64_t{header[1]} << 8;
  ConstByteView data;
  if (!image.try_subview(pcir, kPcirBytes, &data)) [[unlikely]] return false;
  const uint32_t signature = uint32_t{data[0]} | uint32_t{data[1]} << 8 | uint32_t{data[2]} << 16 | uint32_t{data[3]} << 24;
  if (signature != kPcirSignature) [[unlikely]] return false;
  *vendor = static_cast<uint16_t>(data[kPcirVendor] | data[kPcirVendor + 1] << 8);
  *device = static_cast<uint16_t>(data[kPcirDevice] | data[kPcirDevice + 1] << 8);
  return true;
}

bool AmdR300BiosSources::atrm(ByteBuffer& out) {
  // No ACPI namespace reaches a driver unit (DriverServices has none): status file, gap "ATRM and VFCT".
  out.clear();
  return false;
}

bool AmdR300BiosSources::vfct(ByteBuffer& out) {
  out.clear();
  return false;
}

bool AmdR300BiosSources::copy_chain(const MmioRegion& window, ByteBuffer& out) {
  out.clear();
  const uint64_t bytes = chain_length(window.length(), [&](uint64_t at) { return window.read8(at); });
  if (bytes == 0) return false;
  // The images are whole 512-byte units: dword reads cover them exactly.
  return out.append_filled(bytes, [&](ByteView target) {
    for (uint64_t at = 0; at < bytes; at += 4) {
      const uint32_t word = window.read32(at);
      target[at] = static_cast<uint8_t>(word), target[at + 1] = static_cast<uint8_t>(word >> 8);
      target[at + 2] = static_cast<uint8_t>(word >> 16), target[at + 3] = static_cast<uint8_t>(word >> 24);
    }
    return true;
  });
}

bool AmdR300BiosSources::expansion_rom(ByteBuffer& out) {
  out.clear();
  if (!config_.pci || !config_.mapper) [[unlikely]] return false;
  const IPciBus& pci = *config_.pci;
  const uint32_t saved = pci.read32(config_.function, rom::kRomBaseRegister);
  const uint64_t base = saved & rom::kRomAddressMask;
  if (base == 0 || saved == 0xFFFFFFFFu) return false;   // no ROM assigned (an ordinary outcome on IGPs)
  // The size probe (decode off while the register holds all ones), then the old value back.
  pci.write32(config_.function, rom::kRomBaseRegister, rom::kRomAddressMask);
  const uint32_t mask = pci.read32(config_.function, rom::kRomBaseRegister) & rom::kRomAddressMask;
  pci.write32(config_.function, rom::kRomBaseRegister, saved & ~rom::kRomEnable);
  if (mask == 0) [[unlikely]] {
    pci.write32(config_.function, rom::kRomBaseRegister, saved);
    return false;
  }
  uint64_t size = uint64_t{~mask} + 1;
  size &= 0xFFFFFFFFull;
  if (size == 0 || size > rom::kMaxWindowBytes) size = rom::kMaxWindowBytes;
  MmioRegion window;
  bool found = false;
  pci.write32(config_.function, rom::kRomBaseRegister, static_cast<uint32_t>(base) | rom::kRomEnable);
  if (config_.mapper->map_registers(base, size, &window)) found = copy_chain(window, out);
  pci.write32(config_.function, rom::kRomBaseRegister, saved);   // decode as the firmware left it
  if (!found) out.clear();
  return found;
}

bool AmdR300BiosSources::platform_rom(ByteBuffer& out) {
  out.clear();
  if (!config_.mapper) [[unlikely]] return false;
  MmioRegion window;
  if (!config_.mapper->map_registers(rom::kLegacyShadowBase, rom::kLegacyShadowBytes, &window)) return false;
  if (!copy_chain(window, out)) return false;
  uint16_t vendor = 0, device = 0;
  if (!rom_image_ids(out.view(), &vendor, &device) || vendor != config_.vendor_id || device != config_.device_id) {
    out.clear();   // another card's shadow (the boot display is often a different GPU)
    return false;
  }
  return true;
}

bool AmdR300BiosSources::read_aperture(ByteView out) {
  if (out.size() == 0 || config_.aperture.size() < out.size()) return false;
  return out.copy_from(config_.aperture.first(out.size()));
}

}  // namespace hardware::amd_r300
