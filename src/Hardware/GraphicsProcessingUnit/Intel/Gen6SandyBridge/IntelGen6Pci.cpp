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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Pci.hpp"

namespace hardware::intel_gen6 {

namespace {
constexpr uint64_t kAllOnes64 = ~uint64_t{0};
bool width_ok(uint64_t offset, uint8_t bytes) {
  return (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8) && (offset % bytes) == 0 && offset < IntelGen6PciConfig::kBytes &&
         bytes <= IntelGen6PciConfig::kBytes - offset;
}
}  // namespace

uint64_t IntelGen6PciConfig::read(uint64_t offset, uint8_t bytes) {
  if (!bus_ || !width_ok(offset, bytes)) [[unlikely]] return kAllOnes64;
  if (bytes == 8) {
    const uint64_t low = bus_->read32(function_, static_cast<uint16_t>(offset));
    return low | (uint64_t{bus_->read32(function_, static_cast<uint16_t>(offset + 4))} << 32);
  }
  const uint32_t dword = bus_->read32(function_, static_cast<uint16_t>(offset & ~uint64_t{3}));
  const uint32_t shift = static_cast<uint32_t>(offset & 3u) * 8u;
  const uint64_t mask = bytes == 4 ? 0xFFFFFFFFull : ((uint64_t{1} << (8u * bytes)) - 1u);
  return (dword >> shift) & mask;
}

void IntelGen6PciConfig::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!bus_ || !width_ok(offset, bytes)) [[unlikely]] return;
  if (bytes == 8) {
    bus_->write32(function_, static_cast<uint16_t>(offset), static_cast<uint32_t>(value));
    bus_->write32(function_, static_cast<uint16_t>(offset + 4), static_cast<uint32_t>(value >> 32));
    return;
  }
  const uint16_t aligned = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_->write32(function_, aligned, static_cast<uint32_t>(value));
    return;
  }
  // A narrower write merges into its dword. For the command dword the status half is write-one-to-clear: write zeros there so that the
  // merge does not clear status bits it only read.
  const uint32_t shift = static_cast<uint32_t>(offset & 3u) * 8u;
  const uint32_t mask = ((1u << (8u * bytes)) - 1u) << shift;
  uint32_t dword = bus_->read32(function_, aligned);
  if (aligned == kPciCommand) dword &= 0x0000FFFFu;
  bus_->write32(function_, aligned, (dword & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask));
}

bool pci_bar_size(IntelGen6PciConfig& config, uint16_t offset, PciBar* out) {
  if (offset < 0x10 || offset > 0x24 || (offset & 3u) != 0) [[unlikely]] return false;
  const uint32_t low = config.read32(offset);
  if ((low & 1u) != 0) [[unlikely]] return false;   // I/O
  const bool is64 = ((low >> 1) & 3u) == 2u;
  if (is64 && offset == 0x24) [[unlikely]] return false;
  const uint32_t high = is64 ? config.read32(offset + 4u) : 0u;
  const uint16_t command = config.read16(kPciCommand);
  config.write16(kPciCommand, static_cast<uint16_t>(command & ~kPciCommandMemory));
  config.write32(offset, 0xFFFFFFFFu);
  if (is64) config.write32(offset + 4u, 0xFFFFFFFFu);
  const uint32_t low_mask = config.read32(offset);
  const uint32_t high_mask = is64 ? config.read32(offset + 4u) : 0xFFFFFFFFu;
  config.write32(offset, low);
  if (is64) config.write32(offset + 4u, high);
  config.write16(kPciCommand, command);
  const uint64_t mask = (uint64_t{high_mask} << 32) | (low_mask & ~uint64_t{0xF});
  if ((low_mask & ~uint32_t{0xF}) == 0 && (!is64 || high_mask == 0)) [[unlikely]] return false;   // not implemented
  const uint64_t bytes = ~mask + 1u;
  if (bytes == 0 || (bytes & (bytes - 1u)) != 0) [[unlikely]] return false;
  out->memory = true;
  out->is64 = is64;
  out->prefetchable = (low & 8u) != 0;
  out->base = (uint64_t{high} << 32) | (low & ~uint64_t{0xF});
  out->bytes = bytes;
  return true;
}

bool msi_address(uint64_t apic_id, uint64_t* address) {
  if (apic_id > kMsiMaxDestination) [[unlikely]] return false;
  *address = kMsiBase | (apic_id << 12);
  return true;
}

}  // namespace hardware::intel_gen6
