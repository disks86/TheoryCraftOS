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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPci.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint32_t kBarMemoryType64 = 2u << 1;   // bits 2:1 = 2: a 64-bit memory BAR
constexpr uint32_t kBarTypeMask = 7u;            // bit 0 I/O, bits 2:1 type
constexpr uint32_t kBarPrefetchable = 1u << 3;

// The command register alone: a write of zero to the status half leaves its write-one-to-clear bits.
void write_command(const IPciBus& bus, PciAddress address, uint32_t command) { bus.write32(address, kPciCommand, command & 0xFFFFu); }

uint64_t bar_base(uint32_t low, uint32_t high) { return (uint64_t{high} << 32) | (low & ~0xFu); }

}  // namespace

uint64_t size_bar64(const IPciBus& bus, PciAddress address, uint16_t offset, bool* prefetchable) {
  const uint32_t low = bus.read32(address, offset);
  const uint32_t high = bus.read32(address, static_cast<uint16_t>(offset + 4));
  if ((low & kBarTypeMask) != kBarMemoryType64) [[unlikely]] return 0;
  *prefetchable = (low & kBarPrefetchable) != 0;
  bus.write32(address, offset, 0xFFFFFFFFu);
  bus.write32(address, static_cast<uint16_t>(offset + 4), 0xFFFFFFFFu);
  const uint32_t mask_low = bus.read32(address, offset);
  const uint32_t mask_high = bus.read32(address, static_cast<uint16_t>(offset + 4));
  bus.write32(address, offset, low);
  bus.write32(address, static_cast<uint16_t>(offset + 4), high);
  const uint64_t mask = bar_base(mask_low, mask_high);
  if (mask == 0) [[unlikely]] return 0;
  return ~mask + 1;   // the lowest writable address bit
}

XeHpgStatus enable_pci(const XeHpgIdentity& identity, const IPciBus& bus, PciAddress address, driver::ITimeSource& time, XeHpgBars* out) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (bus.read32(address, 0) == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  XeHpgBars bars;
  bars.dma_address_bits = facts(identity.entry->family).dma_address_bits;

  // D0 first: in D3hot only the configuration space answers.
  const uint16_t pm = bus.find_capability(address, kPciCapabilityPm);
  if (pm != 0) {
    const uint16_t pmcsr = static_cast<uint16_t>(pm + kPciPmControl);
    const uint32_t control = bus.read32(address, pmcsr);
    if (control == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
    if ((control & kPciPmStateMask) != 0) {
      bars.was_d3 = true;
      // State D0; PME status (write-one-to-clear) written 0, the PM capability's other bits kept.
      bus.write32(address, pmcsr, control & ~(kPciPmStateMask | kPciPmPmeStatus));
      time.delay_us(kD3hotRecoveryUs);
      if ((bus.read32(address, pmcsr) & kPciPmStateMask) != 0) [[unlikely]] return XeHpgStatus::Timeout;
    }
  }

  const uint32_t command = bus.read32(address, kPciCommand) & 0xFFFFu;
  write_command(bus, address, command & ~(kPciCommandMemory | kPciCommandBusMaster));   // no decoding while the BARs are sized
  bool prefetch0 = false, prefetch2 = false;
  const uint32_t low0 = bus.read32(address, kPciBar0), high0 = bus.read32(address, kPciBar0 + 4);
  const uint32_t low2 = bus.read32(address, kPciBar2), high2 = bus.read32(address, kPciBar2 + 4);
  bars.bar0_bytes = size_bar64(bus, address, kPciBar0, &prefetch0);
  bars.bar2_bytes = size_bar64(bus, address, kPciBar2, &prefetch2);
  bars.bar0 = bar_base(low0, high0);
  bars.bar2 = bar_base(low2, high2);
  const bool bad = bars.bar0_bytes < kBar0MinBytes || bars.bar2_bytes == 0 || !prefetch2 || bars.bar0 == 0 || bars.bar2 == 0 ||
                   (!identity.dg2_class() && bars.bar2_bytes <= kStolenWindowOffset);
  if (bad) [[unlikely]] {
    write_command(bus, address, command);
    return XeHpgStatus::Invalid;
  }
  write_command(bus, address, command | kPciCommandMemory | kPciCommandBusMaster);
  *out = bars;
  return XeHpgStatus::Ok;
}

void disable_bus_master(const IPciBus& bus, PciAddress address) {
  const uint32_t command = bus.read32(address, kPciCommand) & 0xFFFFu;
  write_command(bus, address, command & ~kPciCommandBusMaster);
}

}  // namespace hardware::intel_xehpg
