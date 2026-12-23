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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Pci.hpp"

namespace hardware::intel_gen3 {

namespace {

uint64_t width_mask(uint8_t bytes) { return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (bytes * 8u)) - 1u; }

bool access_ok(uint64_t offset, uint8_t bytes) {
  const bool width = bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8;
  return width && offset < 256 && bytes <= 256 - offset && (offset & (bytes - 1u)) == 0;
}

}  // namespace

uint64_t IntelGen3PciConfig::read(uint64_t offset, uint8_t bytes) {
  if (!bus_ || !access_ok(offset, bytes)) [[unlikely]] return width_mask(bytes);
  if (bytes == 8) {
    const uint64_t low = bus_->read32(address_, static_cast<uint16_t>(offset));
    return low | (uint64_t{bus_->read32(address_, static_cast<uint16_t>(offset + 4))} << 32);
  }
  const uint32_t dword = bus_->read32(address_, static_cast<uint16_t>(offset & ~uint64_t{3}));
  return (dword >> ((offset & 3u) * 8u)) & width_mask(bytes);
}

void IntelGen3PciConfig::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!bus_ || !access_ok(offset, bytes)) [[unlikely]] return;
  if (bytes == 8) {
    bus_->write32(address_, static_cast<uint16_t>(offset), static_cast<uint32_t>(value));
    bus_->write32(address_, static_cast<uint16_t>(offset + 4), static_cast<uint32_t>(value >> 32));
    return;
  }
  const uint16_t aligned = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_->write32(address_, aligned, static_cast<uint32_t>(value));
    return;
  }
  const uint32_t shift = static_cast<uint32_t>(offset & 3u) * 8u;
  const uint32_t mask = static_cast<uint32_t>(width_mask(bytes)) << shift;
  const uint32_t old = bus_->read32(address_, aligned);
  bus_->write32(address_, aligned, (old & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask));
}

bool pci_memory_bar_size(driver::IRegisterSpace& config, uint8_t index, uint64_t* bytes) {
  *bytes = 0;
  if (index > 5) [[unlikely]] return false;
  const uint32_t at = pci_bar_offset(index);
  const uint32_t original = config.read32(at);
  if (original == 0xFFFFFFFFu) [[unlikely]] return false;   // no device
  if ((original & 1u) != 0) [[unlikely]] return false;      // I/O BAR
  const bool wide = ((original >> 1) & 3u) == 2;
  if (wide && index == 5) [[unlikely]] return false;
  const uint32_t original_high = wide ? config.read32(at + 4) : 0;

  const uint16_t command = config.read16(kPciCommand);
  config.write16(kPciCommand, static_cast<uint16_t>(command & ~kPciCommandMemory));
  config.write32(at, 0xFFFFFFFFu);
  const uint32_t low = config.read32(at);
  uint32_t high = 0xFFFFFFFFu;
  if (wide) {
    config.write32(at + 4, 0xFFFFFFFFu);
    high = config.read32(at + 4);
    config.write32(at + 4, original_high);
  }
  config.write32(at, original);
  config.write16(kPciCommand, command);

  uint64_t mask = (uint64_t{wide ? high : 0xFFFFFFFFu} << 32) | (low & ~uint32_t{0xF});
  if ((low & ~uint32_t{0xF}) == 0 && (!wide || high == 0)) [[unlikely]] return false;   // unimplemented
  if (!wide) mask |= 0xFFFFFFFF00000000ull;
  *bytes = ~mask + 1u;
  return *bytes != 0;
}

}  // namespace hardware::intel_gen3
