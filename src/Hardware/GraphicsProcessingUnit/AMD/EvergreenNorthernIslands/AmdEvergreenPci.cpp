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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPci.hpp"

namespace hardware::amd_evergreen {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kBarIo = 1u, kBarTypeMask = 3u << 1, kBarType64 = 2u << 1, kBarAddressMask = ~uint32_t{0xF};
constexpr uint8_t kLastBar = 5;
constexpr uint32_t kStatusHalf = 0xFFFF0000u;
}  // namespace

void AmdEvergreenPciFunction::write_command(uint32_t command_bits) {
  // The upper half is the status register, whose error bits are cleared by writing ones: write zeros there.
  write32(pci::kCommand, command_bits & ~kStatusHalf);
}

bool AmdEvergreenPciFunction::read_bar(uint8_t index, PciBarInfo* out) {
  if (index > kLastBar) [[unlikely]] return false;
  const uint16_t reg = static_cast<uint16_t>(pci::kBar0 + index * 4);
  const uint32_t low = read32(reg);
  if (low == kAllOnes || (low & kBarIo) != 0) [[unlikely]] return false;
  const bool wide = (low & kBarTypeMask) == kBarType64;
  if (wide && index == kLastBar) [[unlikely]] return false;
  const uint32_t high = wide ? read32(static_cast<uint16_t>(reg + 4)) : 0;
  const uint32_t command = read32(pci::kCommand) & ~kStatusHalf;
  // Decoding off while the BAR holds all-ones, so that it claims no addresses meanwhile.
  write_command(command & ~(pci::kCommandMemory | 1u));
  write32(reg, kAllOnes);
  const uint32_t low_mask = read32(reg) & kBarAddressMask;
  uint32_t high_mask = kAllOnes;
  if (wide) {
    write32(static_cast<uint16_t>(reg + 4), kAllOnes);
    high_mask = read32(static_cast<uint16_t>(reg + 4));
    write32(static_cast<uint16_t>(reg + 4), high);
  }
  write32(reg, low);
  write_command(command);
  if (low_mask == 0 && (!wide || high_mask == 0)) [[unlikely]] return false;
  const uint64_t mask = (uint64_t{high_mask} << 32) | low_mask;
  const uint64_t bytes = ~mask + 1;
  if (bytes == 0 || (bytes & (bytes - 1)) != 0) [[unlikely]] return false;
  out->base = (low & kBarAddressMask) | (uint64_t{high} << 32);
  out->bytes = bytes;
  out->wide = wide;
  return true;
}

bool AmdEvergreenPciFunction::find_bars(PciBarInfo* vram, PciBarInfo* registers) {
  PciBarInfo aperture, mmio;
  if (!read_bar(0, &aperture) || aperture.base == 0) [[unlikely]] return false;
  const uint8_t next = aperture.wide ? 2 : 1;
  if (!read_bar(next, &mmio) || mmio.base == 0) [[unlikely]] return false;
  *vram = aperture;
  *registers = mmio;
  return true;
}

bool AmdEvergreenPciFunction::enable_memory() {
  const uint32_t command = read32(pci::kCommand);
  if (command == kAllOnes) [[unlikely]] return false;
  if ((command & pci::kCommandMemory) == 0) write_command(command | pci::kCommandMemory);
  return (read32(pci::kCommand) & pci::kCommandMemory) != 0;
}

bool AmdEvergreenPciFunction::set_bus_master(bool on) {
  const uint32_t command = read32(pci::kCommand);
  if (command == kAllOnes) [[unlikely]] return false;
  const uint32_t wanted = on ? (command | pci::kCommandBusMaster) : (command & ~pci::kCommandBusMaster);
  if (wanted != command) write_command(wanted);
  return ((read32(pci::kCommand) & pci::kCommandBusMaster) != 0) == on;
}

bool AmdEvergreenPciFunction::config_reset() {
  if (read32(0) == kAllOnes) [[unlikely]] return false;
  write32(pci::kConfigResetOffset, pci::kConfigResetValue);
  return true;
}

bool AmdEvergreenPciFunction::max_read_request(uint32_t* bytes) {
  const uint16_t cap = bus_.find_capability(address_, pci::kCapabilityPcie);
  if (cap == 0) [[unlikely]] return false;
  const uint32_t control = read32(static_cast<uint16_t>(cap + pci::kPcieDeviceControl));
  *bytes = 128u << ((control & pci::kMaxReadRequestMask) >> pci::kMaxReadRequestShift);
  return true;
}

bool AmdEvergreenPciFunction::set_max_read_request(uint32_t bytes) {
  const uint16_t cap = bus_.find_capability(address_, pci::kCapabilityPcie);
  // 128 .. 4096, a power of two.
  if (cap == 0 || bytes < 128 || bytes > 4096 || (bytes & (bytes - 1)) != 0) [[unlikely]] return false;
  const uint32_t code = static_cast<uint32_t>(__builtin_ctz(bytes) - 7);
  const uint16_t reg = static_cast<uint16_t>(cap + pci::kPcieDeviceControl);
  const uint32_t dword = read32(reg);
  // Device Control is the low half; the high half is Device Status, whose error bits are write-one-to-clear.
  const uint32_t control = (dword & 0xFFFFu & ~pci::kMaxReadRequestMask) | (code << pci::kMaxReadRequestShift);
  write32(reg, control);
  return true;
}

bool AmdEvergreenPciFunction::find_upstream_bridge(PciAddress* out) const {
  if (address_.bus == 0) return false;   // on the root bus: the root complex, no bridge function to read
  const uint32_t count = bus_.device_count();
  for (uint32_t i = 0; i < count; ++i) {
    PciDeviceInfo info;
    if (!bus_.pci_device(i, &info)) continue;
    if (((bus_.read32(info.address, pci::kHeaderType) >> 16) & 0x7F) != 1) continue;
    const uint32_t numbers = bus_.read32(info.address, pci::kBusNumbers);
    if (((numbers >> 8) & 0xFF) == address_.bus) {
      *out = info.address;
      return true;
    }
  }
  return false;
}

PcieLinkFacts AmdEvergreenPciFunction::link_facts() {
  PcieLinkFacts facts;
  facts.pcie = bus_.find_capability(address_, pci::kCapabilityPcie) != 0;
  PciAddress bridge;
  if (facts.pcie && find_upstream_bridge(&bridge)) {
    const uint16_t cap = bus_.find_capability(bridge, pci::kCapabilityPcie);
    if (cap != 0) {
      const uint32_t speed = bus_.read32(bridge, static_cast<uint16_t>(cap + pci::kPcieLinkCapabilities)) & 0xF;
      facts.bridge_5gt = speed >= 2;
      facts.bridge_8gt = speed >= 3;
    }
  }
  return facts;
}

bool AmdEvergreenPciFunction::rom_bar(uint64_t* base, uint64_t* bytes) {
  const uint32_t original = read32(pci::kRomAddress);
  if (original == kAllOnes) [[unlikely]] return false;
  write32(pci::kRomAddress, pci::kRomAddressMask);
  const uint32_t mask = read32(pci::kRomAddress) & pci::kRomAddressMask;
  write32(pci::kRomAddress, original);
  if (mask == 0 || (original & pci::kRomAddressMask) == 0) [[unlikely]] return false;
  *base = original & pci::kRomAddressMask;
  *bytes = uint64_t{~mask} + 1;
  return true;
}

void AmdEvergreenPciFunction::set_rom_enabled(bool on) {
  const uint32_t value = read32(pci::kRomAddress);
  const uint32_t wanted = on ? (value | pci::kRomEnable) : (value & ~pci::kRomEnable);
  if (wanted != value) write32(pci::kRomAddress, wanted);
}

}  // namespace hardware::amd_evergreen
