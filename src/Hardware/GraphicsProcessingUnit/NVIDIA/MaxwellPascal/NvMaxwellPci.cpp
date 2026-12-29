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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPci.hpp"

namespace hardware::nv_maxwell {

namespace {

constexpr uint16_t bar_offset(uint8_t index) { return static_cast<uint16_t>(0x10 + 4u * index); }
constexpr uint32_t kBarIo = 1u << 0, kBarType = 0x6, kBarType64 = 0x4, kBarPrefetch = 1u << 3;

uint16_t command_of(const IPciBus& bus, PciAddress function) { return static_cast<uint16_t>(bus.read32(function, kNvMaxwellPciCommand)); }
void write_command(const IPciBus& bus, PciAddress function, uint16_t command) {
  bus.write32(function, kNvMaxwellPciCommand, command);   // status half written as zero: nothing cleared
}

// The first assigned memory BAR at `from` or later.
bool next_bar(const IPciBus& bus, PciAddress function, uint8_t from, NvMaxwellPciBar* out) {
  for (uint8_t index = from; index < 6; ++index) {
    NvMaxwellPciBar bar;
    if (nvmaxwell_pci_read_bar(bus, function, index, &bar)) {
      *out = bar;
      return true;
    }
    const uint32_t raw = bus.read32(function, bar_offset(index));
    if ((raw & kBarIo) == 0 && (raw & kBarType) == kBarType64) ++index;   // skip the upper half of a 64-bit BAR
  }
  return false;
}

}  // namespace

const char* nvmaxwell_pci_status_name(NvMaxwellPciStatus status) {
  switch (status) {
    case NvMaxwellPciStatus::Ok: return "ok";
    case NvMaxwellPciStatus::NoDevice: return "pci: no device";
    case NvMaxwellPciStatus::NotNvidia: return "pci: not an NVIDIA function";
    case NvMaxwellPciStatus::BadBar0: return "pci: BAR0 missing or too small";
    case NvMaxwellPciStatus::BadBar1: return "pci: no BAR1";
    case NvMaxwellPciStatus::BadBar2: return "pci: no BAR2";
  }
  return "pci: ?";
}

bool nvmaxwell_pci_read_bar(const IPciBus& bus, PciAddress function, uint8_t index, NvMaxwellPciBar* out) {
  if (!out || index > 5) [[unlikely]] return false;
  const uint32_t low = bus.read32(function, bar_offset(index));
  if (low == 0xffffffffu || (low & kBarIo) != 0) return false;
  const bool wide = (low & kBarType) == kBarType64;
  if (wide && index > 4) [[unlikely]] return false;
  const uint32_t high = wide ? bus.read32(function, bar_offset(index + 1)) : 0;

  // Size: all-ones written with memory decoding off, read back, the registers and the command put back.
  const uint16_t command = command_of(bus, function);
  write_command(bus, function, static_cast<uint16_t>(command & ~kNvMaxwellPciCommandMemory));
  bus.write32(function, bar_offset(index), 0xffffffffu);
  const uint32_t size_low = bus.read32(function, bar_offset(index));
  uint32_t size_high = 0xffffffffu;
  if (wide) {
    bus.write32(function, bar_offset(index + 1), 0xffffffffu);
    size_high = bus.read32(function, bar_offset(index + 1));
    bus.write32(function, bar_offset(index + 1), high);
  }
  bus.write32(function, bar_offset(index), low);
  write_command(bus, function, command);

  const uint64_t mask = (uint64_t{wide ? size_high : 0xffffffffu} << 32) | (size_low & ~0xfu);
  const uint64_t bytes = ~mask + 1;
  const uint64_t base = (uint64_t{high} << 32) | (low & ~0xfu);
  if ((size_low & ~0xfu) == 0 || bytes == 0 || (bytes & (bytes - 1)) != 0 || base == 0) return false;
  out->index = index;
  out->wide = wide;
  out->prefetchable = (low & kBarPrefetch) != 0;
  out->base = base;
  out->bytes = bytes;
  return true;
}

NvMaxwellPciStatus nvmaxwell_pci_find_bars(const IPciBus& bus, PciAddress function, NvMaxwellPciBars* out) {
  if (!out) [[unlikely]] return NvMaxwellPciStatus::NoDevice;
  *out = NvMaxwellPciBars{};
  const uint32_t id = bus.read32(function, 0);
  if (id == 0xffffffffu) [[unlikely]] return NvMaxwellPciStatus::NoDevice;
  if ((id & 0xffff) != kNvMaxwellPciVendor) [[unlikely]] return NvMaxwellPciStatus::NotNvidia;
  if (!nvmaxwell_pci_read_bar(bus, function, 0, &out->bar0) || out->bar0.bytes < kNvMaxwellBar0Bytes) [[unlikely]]
    return NvMaxwellPciStatus::BadBar0;
  const uint8_t after0 = static_cast<uint8_t>(out->bar0.index + (out->bar0.wide ? 2 : 1));
  if (!next_bar(bus, function, after0, &out->bar1)) [[unlikely]] return NvMaxwellPciStatus::BadBar1;
  const uint8_t after1 = static_cast<uint8_t>(out->bar1.index + (out->bar1.wide ? 2 : 1));
  if (!next_bar(bus, function, after1, &out->bar2)) [[unlikely]] return NvMaxwellPciStatus::BadBar2;
  out->has_bar2 = true;
  return NvMaxwellPciStatus::Ok;
}

bool nvmaxwell_pci_enable(const IPciBus& bus, PciAddress function, uint16_t* previous) {
  const uint32_t raw = bus.read32(function, kNvMaxwellPciCommand);
  if (raw == 0xffffffffu) [[unlikely]] return false;
  const uint16_t before = static_cast<uint16_t>(raw);
  if (previous) *previous = before;
  constexpr uint16_t kBits = kNvMaxwellPciCommandMemory | kNvMaxwellPciCommandBusMaster;
  write_command(bus, function, static_cast<uint16_t>(before | kBits));
  if ((command_of(bus, function) & kBits) != kBits) [[unlikely]] {
    write_command(bus, function, before);
    return false;
  }
  return true;
}

void nvmaxwell_pci_restore(const IPciBus& bus, PciAddress function, uint16_t previous) {
  constexpr uint16_t kBits = kNvMaxwellPciCommandMemory | kNvMaxwellPciCommandBusMaster;
  const uint16_t now = command_of(bus, function);
  write_command(bus, function, static_cast<uint16_t>((now & ~kBits) | (previous & kBits)));
}

NvMaxwellPciSubsystem nvmaxwell_pci_subsystem(const IPciBus& bus, PciAddress function) {
  const uint32_t raw = bus.read32(function, kNvMaxwellPciSubsystem);
  NvMaxwellPciSubsystem out;
  if (raw == 0xffffffffu) return out;
  out.vendor = static_cast<uint16_t>(raw);
  out.device = static_cast<uint16_t>(raw >> 16);
  return out;
}

bool nvmaxwell_msi_address(uint64_t apic_id, uint64_t* address) {
  if (!address || apic_id > 0xff) [[unlikely]] return false;
  *address = 0xfee00000ull | (apic_id << 12);
  return true;
}

}  // namespace hardware::nv_maxwell
