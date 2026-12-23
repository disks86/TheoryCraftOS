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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPci.hpp"

namespace hardware::nv_kepler {

namespace {

constexpr uint64_t kBar0Bytes = 0x1000000;   // section 4
constexpr uint32_t kBarIo = 1u << 0, kBarWide = 2u << 1, kBarTypeMask = 3u << 1, kBarPrefetch = 1u << 3;
constexpr uint32_t kBarAddressMask = ~uint32_t{0xf};

uint16_t command(const IPciBus& bus, PciAddress f) { return static_cast<uint16_t>(bus.read32(f, kNvKeplerPciCommand)); }
// The status half written as zeros (its bits clear on a one).
void set_command(const IPciBus& bus, PciAddress f, uint16_t value) { bus.write32(f, kNvKeplerPciCommand, value); }

// The first BAR at or after `from` that is an assigned memory BAR, skipping I/O and unimplemented ones.
bool next_memory_bar(const IPciBus& bus, PciAddress f, uint8_t from, NvKeplerPciBar* out) {
  for (uint8_t index = from; index < 6; ++index) {
    NvKeplerPciBar bar;
    if (!nvk_pci_read_bar(bus, f, index, &bar)) continue;
    *out = bar;
    return true;
  }
  return false;
}

}  // namespace

const char* nvk_pci_status_name(NvKeplerPciStatus status) {
  switch (status) {
    case NvKeplerPciStatus::Ok: return "ok";
    case NvKeplerPciStatus::NoDevice: return "pci: no device";
    case NvKeplerPciStatus::NotNvidia: return "pci: not an NVIDIA function";
    case NvKeplerPciStatus::BadBar0: return "pci: BAR0 missing, unassigned or below 16 MiB";
    case NvKeplerPciStatus::BadBar1: return "pci: no BAR1 (VRAM aperture)";
    case NvKeplerPciStatus::BadBar2: return "pci: no BAR2 (instance aperture)";
  }
  return "?";
}

bool nvk_pci_read_bar(const IPciBus& bus, PciAddress f, uint8_t index, NvKeplerPciBar* out) {
  if (out == nullptr || index > 5) [[unlikely]] return false;
  const uint16_t offset = nvk_pci_bar_offset(index);
  const uint32_t low = bus.read32(f, offset);
  if (low == 0xffffffffu) [[unlikely]] return false;   // dead function
  if ((low & kBarIo) != 0) return false;
  const bool wide = (low & kBarTypeMask) == kBarWide;
  if (wide && index > 4) [[unlikely]] return false;
  const uint32_t high = wide ? bus.read32(f, static_cast<uint16_t>(offset + 4)) : 0;

  // Sizing: decoding off, all ones written, the mask read, everything put back.
  const uint16_t saved_command = command(bus, f);
  set_command(bus, f, static_cast<uint16_t>(saved_command & ~kNvKeplerPciCommandMemory));
  bus.write32(f, offset, 0xffffffffu);
  const uint32_t mask_low = bus.read32(f, offset);
  uint32_t mask_high = 0xffffffffu;
  if (wide) {
    bus.write32(f, static_cast<uint16_t>(offset + 4), 0xffffffffu);
    mask_high = bus.read32(f, static_cast<uint16_t>(offset + 4));
    bus.write32(f, static_cast<uint16_t>(offset + 4), high);
  }
  bus.write32(f, offset, low);
  set_command(bus, f, saved_command);

  if ((mask_low & kBarAddressMask) == 0 && (!wide || mask_high == 0)) return false;   // unimplemented
  const uint64_t mask = (uint64_t{mask_high} << 32) | (mask_low & kBarAddressMask);
  const uint64_t bytes = ~mask + 1;
  if (bytes == 0 || (bytes & (bytes - 1)) != 0) [[unlikely]] return false;
  out->index = index;
  out->wide = wide;
  out->prefetchable = (low & kBarPrefetch) != 0;
  out->base = (uint64_t{high} << 32) | (low & kBarAddressMask);
  out->bytes = bytes;
  return true;
}

NvKeplerPciStatus nvk_pci_find_bars(const IPciBus& bus, PciAddress f, NvKeplerPciBars* out) {
  if (out == nullptr) [[unlikely]] return NvKeplerPciStatus::NoDevice;
  const uint32_t id = bus.read32(f, 0x00);
  if (id == 0xffffffffu) [[unlikely]] return NvKeplerPciStatus::NoDevice;
  if ((id & 0xffff) != kNvKeplerPciVendor) [[unlikely]] return NvKeplerPciStatus::NotNvidia;
  NvKeplerPciBars bars;
  if (!nvk_pci_read_bar(bus, f, 0, &bars.bar0) || bars.bar0.base == 0 || bars.bar0.bytes < kBar0Bytes) [[unlikely]] {
    return NvKeplerPciStatus::BadBar0;
  }
  const uint8_t after0 = static_cast<uint8_t>(bars.bar0.index + (bars.bar0.wide ? 2 : 1));
  if (!next_memory_bar(bus, f, after0, &bars.bar1) || bars.bar1.base == 0) [[unlikely]] return NvKeplerPciStatus::BadBar1;
  const uint8_t after1 = static_cast<uint8_t>(bars.bar1.index + (bars.bar1.wide ? 2 : 1));
  if (!next_memory_bar(bus, f, after1, &bars.bar2) || bars.bar2.base == 0) [[unlikely]] return NvKeplerPciStatus::BadBar2;
  *out = bars;
  return NvKeplerPciStatus::Ok;
}

bool nvk_pci_enable(const IPciBus& bus, PciAddress f, uint16_t* previous) {
  if (previous == nullptr) [[unlikely]] return false;
  if (bus.read32(f, 0x00) == 0xffffffffu) [[unlikely]] return false;
  const uint16_t before = command(bus, f);
  constexpr uint16_t kWanted = kNvKeplerPciCommandMemory | kNvKeplerPciCommandBusMaster;
  if ((before & kWanted) != kWanted) set_command(bus, f, static_cast<uint16_t>(before | kWanted));
  if ((command(bus, f) & kWanted) != kWanted) [[unlikely]] {
    set_command(bus, f, before);
    return false;
  }
  *previous = before;
  return true;
}

void nvk_pci_restore(const IPciBus& bus, PciAddress f, uint16_t previous) {
  constexpr uint16_t kBits = kNvKeplerPciCommandMemory | kNvKeplerPciCommandBusMaster;
  const uint16_t now = command(bus, f);
  const uint16_t restored = static_cast<uint16_t>((now & ~kBits) | (previous & kBits));
  if (restored != now) set_command(bus, f, restored);
}

NvKeplerPciSubsystemId nvk_pci_subsystem(const IPciBus& bus, PciAddress f) {
  const uint32_t value = bus.read32(f, kNvKeplerPciSubsystem);
  NvKeplerPciSubsystemId id;
  if (value == 0xffffffffu) [[unlikely]] return id;
  id.vendor = static_cast<uint16_t>(value);
  id.device = static_cast<uint16_t>(value >> 16);
  return id;
}

bool nvk_msi_address(uint64_t apic_id, uint64_t* address) {
#if defined(__x86_64__)
  if (address == nullptr || apic_id > 0xff) [[unlikely]] return false;
  *address = 0xfee00000ull | (apic_id << 12);
  return true;
#else
  (void)apic_id;
  (void)address;
  return false;
#endif
}

}  // namespace hardware::nv_kepler
