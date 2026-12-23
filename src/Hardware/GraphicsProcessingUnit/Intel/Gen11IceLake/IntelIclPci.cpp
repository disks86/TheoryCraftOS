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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPci.hpp"

namespace hardware::intel_icl {

namespace {
constexpr uint32_t kBarIo = 1u << 0;
constexpr uint32_t kBarType64 = 2u << 1;
constexpr uint32_t kBarTypeMask = 3u << 1;
constexpr uint32_t kBarAddressMask = ~0xFu;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kMsiBase = 0xFEE00000u;
constexpr uint64_t kMsiMaxDestination = 0xFF;
}  // namespace

uint64_t IntelIclPciConfig::read(uint64_t offset, uint8_t bytes) {
  if (!bus_ || offset >= 256 || bytes == 0 || bytes > 4 || offset % bytes != 0) [[unlikely]] return ~uint64_t{0};
  const uint16_t dword = static_cast<uint16_t>(offset & ~uint64_t{3});
  const uint32_t value = bus_->read32(address_, dword) >> (8 * (offset & 3));
  return bytes == 4 ? value : (value & ((1u << (8 * bytes)) - 1));
}

void IntelIclPciConfig::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!bus_ || offset >= 256 || bytes == 0 || bytes > 4 || offset % bytes != 0) [[unlikely]] return;
  const uint16_t dword = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_->write32(address_, dword, static_cast<uint32_t>(value));
    return;
  }
  const uint32_t shift = 8 * static_cast<uint32_t>(offset & 3);
  const uint32_t mask = ((1u << (8 * bytes)) - 1) << shift;
  uint32_t current = bus_->read32(address_, dword);
  if (dword == kPciCommand) current &= 0xFFFFu;   // the status half: write-one-to-clear bits are written as 0
  bus_->write32(address_, dword, (current & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask));
}

bool pci_memory_bar_size(driver::IRegisterSpace& config, uint8_t index, uint64_t* bytes) {
  if (index > 5) [[unlikely]] return false;
  const uint32_t low_offset = pci_bar_offset(index);
  const uint32_t low = config.read32(low_offset);
  if (low == kAllOnes || (low & kBarIo) != 0) [[unlikely]] return false;
  const bool wide = (low & kBarTypeMask) == kBarType64;
  if (wide && index > 4) [[unlikely]] return false;
  const uint32_t high = wide ? config.read32(low_offset + 4) : 0;
  const uint16_t command = config.read16(kPciCommand);
  // Decoding off while the BAR holds all-ones, so that it claims no addresses meanwhile.
  config.write16(kPciCommand, static_cast<uint16_t>(command & ~kPciCommandMemory));
  config.write32(low_offset, kAllOnes);
  const uint32_t low_mask = config.read32(low_offset) & kBarAddressMask;
  uint32_t high_mask = 0xFFFFFFFFu;   // a 32-bit BAR: the size lies below 4 GiB
  if (wide) {
    config.write32(low_offset + 4, kAllOnes);
    high_mask = config.read32(low_offset + 4);
    config.write32(low_offset + 4, high);
  }
  config.write32(low_offset, low);
  config.write16(kPciCommand, command);
  if (low_mask == 0 && (!wide || high_mask == 0)) [[unlikely]] return false;   // unimplemented: no address bit stuck
  const uint64_t mask = (uint64_t{high_mask} << 32) | low_mask;
  *bytes = ~mask + 1;
  return *bytes != 0;
}

bool pci_memory_bar_base(driver::IRegisterSpace& config, uint8_t index, uint64_t* base) {
  if (index > 5) [[unlikely]] return false;
  const uint32_t low = config.read32(pci_bar_offset(index));
  if (low == kAllOnes || (low & kBarIo) != 0) [[unlikely]] return false;
  const bool wide = (low & kBarTypeMask) == kBarType64;
  if (wide && index > 4) [[unlikely]] return false;
  uint64_t value = low & kBarAddressMask;
  if (wide) value |= uint64_t{config.read32(pci_bar_offset(index) + 4)} << 32;
  if (value == 0) [[unlikely]] return false;   // not assigned
  *base = value;
  return true;
}

bool pci_enable_device(driver::IRegisterSpace& config, uint16_t* previous) {
  const uint16_t command = config.read16(kPciCommand);
  if (command == 0xFFFF) [[unlikely]] return false;
  *previous = command;
  const uint16_t wanted = static_cast<uint16_t>(command | kPciCommandMemory | kPciCommandBusMaster);
  if (wanted != command) config.write16(kPciCommand, wanted);
  return (config.read16(kPciCommand) & (kPciCommandMemory | kPciCommandBusMaster)) == (kPciCommandMemory | kPciCommandBusMaster);
}

void pci_restore_command(driver::IRegisterSpace& config, uint16_t previous) {
  const uint16_t current = config.read16(kPciCommand);
  if (current == 0xFFFF) [[unlikely]] return;
  // Only the two bits this unit set go back; INTx disable and the rest belong to whoever changed them since (PciMsi).
  const uint16_t mine = kPciCommandMemory | kPciCommandBusMaster;
  const uint16_t restored = static_cast<uint16_t>((current & ~mine) | (previous & mine));
  if (restored != current) config.write16(kPciCommand, restored);
}

bool msi_address(uint64_t apic_id, uint64_t* address) {
  if (apic_id > kMsiMaxDestination) [[unlikely]] return false;
  *address = kMsiBase | (apic_id << 12);
  return true;
}

bool IntelIclMsi::program_message(uint32_t vector) {
  uint64_t address = 0;
  if (vector > 0xFF || !msi_address(destination_, &address)) [[unlikely]] return false;
  return msi_.enable(function_, address, static_cast<uint16_t>(vector));
}

}  // namespace hardware::intel_icl
