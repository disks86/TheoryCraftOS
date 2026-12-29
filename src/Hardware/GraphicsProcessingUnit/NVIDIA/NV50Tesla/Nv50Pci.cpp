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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pci.hpp"

namespace hardware::nv_nv50 {

namespace {
constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kBarIo = 1u << 0, kBarTypeMask = 3u << 1, kBarType64 = 2u << 1, kBarPrefetch = 1u << 3;
constexpr uint32_t kBarAddressMask = ~uint32_t{0xf};
constexpr uint64_t kMsiBase = 0xfee00000u, kMsiMaxDestination = 0xff;
constexpr uint8_t kLastBar = 5;
}  // namespace

const char* nv50_pci_status_name(Nv50PciStatus status) {
  switch (status) {
    case Nv50PciStatus::Ok: return "ok";
    case Nv50PciStatus::NoDevice: return "pci: function does not answer";
    case Nv50PciStatus::NotNvidia: return "pci: not an NVIDIA function";
    case Nv50PciStatus::BadBar0: return "pci: BAR0 missing or smaller than 16 MiB";
    case Nv50PciStatus::BadBar1: return "pci: no framebuffer BAR (BAR1)";
    case Nv50PciStatus::BadBar3: return "pci: no instance BAR (BAR3)";
  }
  return "pci: ?";
}

uint64_t Nv50PciConfig::read(uint64_t offset, uint8_t bytes) {
  if (!bus_ || offset >= 256 || (bytes != 1 && bytes != 2 && bytes != 4) || (offset & (bytes - 1)) != 0) [[unlikely]] return ~uint64_t{0};
  const uint32_t dword = bus_->read32(address_, static_cast<uint16_t>(offset & ~uint64_t{3}));
  const uint32_t shifted = dword >> (8 * (offset & 3));
  return bytes == 4 ? shifted : (shifted & ((1u << (8 * bytes)) - 1));
}

void Nv50PciConfig::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!bus_ || offset >= 256 || (bytes != 1 && bytes != 2 && bytes != 4) || (offset & (bytes - 1)) != 0) [[unlikely]] return;
  const uint16_t dword_offset = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_->write32(address_, dword_offset, static_cast<uint32_t>(value));
    return;
  }
  const uint32_t shift = 8 * static_cast<uint32_t>(offset & 3);
  const uint32_t mask = ((1u << (8 * bytes)) - 1) << shift;
  uint32_t current = bus_->read32(address_, dword_offset);
  if (dword_offset == kPciCommand) current &= 0xffffu;   // never write ones into the status half
  bus_->write32(address_, dword_offset, (current & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask));
}

bool nv50_pci_read_bar(driver::IRegisterSpace& config, uint8_t index, Nv50PciBar* out) {
  if (index > kLastBar) [[unlikely]] return false;
  const uint32_t reg = nv50_pci_bar_offset(index);
  const uint32_t low = config.read32(reg);
  if (low == kAllOnes || (low & kBarIo) != 0) [[unlikely]] return false;
  const bool wide = (low & kBarTypeMask) == kBarType64;
  if (wide && index == kLastBar) [[unlikely]] return false;
  const uint32_t high = wide ? config.read32(reg + 4) : 0;
  const uint16_t command = config.read16(kPciCommand);
  // Decoding off while the BAR holds all-ones, so that it claims no addresses meanwhile.
  config.write16(kPciCommand, static_cast<uint16_t>(command & ~(kPciCommandMemory | 1u)));
  config.write32(reg, kAllOnes);
  const uint32_t low_mask = config.read32(reg) & kBarAddressMask;
  uint32_t high_mask = kAllOnes;   // a 32-bit BAR: every bit above 31 is "size"
  if (wide) {
    config.write32(reg + 4, kAllOnes);
    high_mask = config.read32(reg + 4);
    config.write32(reg + 4, high);
  }
  config.write32(reg, low);
  config.write16(kPciCommand, command);
  if (low_mask == 0 && (!wide || high_mask == 0)) [[unlikely]] return false;   // nothing stuck at zero: unimplemented
  const uint64_t mask = (uint64_t{high_mask} << 32) | low_mask;
  const uint64_t bytes = ~mask + 1;
  if (bytes == 0 || (bytes & (bytes - 1)) != 0) [[unlikely]] return false;
  Nv50PciBar bar;
  bar.index = index;
  bar.wide = wide;
  bar.prefetchable = (low & kBarPrefetch) != 0;
  bar.base = (low & kBarAddressMask) | (uint64_t{high} << 32);
  bar.bytes = bytes;
  *out = bar;
  return true;
}

namespace {
// The first memory BAR at or after `index` that is assigned.
bool next_memory_bar(driver::IRegisterSpace& config, uint8_t index, Nv50PciBar* out) {
  for (uint8_t i = index; i <= kLastBar; ++i) {
    Nv50PciBar bar;
    if (!nv50_pci_read_bar(config, i, &bar)) continue;
    if (bar.base == 0) [[unlikely]] return false;
    *out = bar;
    return true;
  }
  return false;
}
}  // namespace

Nv50PciStatus nv50_pci_find_bars(driver::IRegisterSpace& config, Nv50PciBars* out) {
  const uint32_t id = config.read32(kPciId);
  if (id == kAllOnes) [[unlikely]] return Nv50PciStatus::NoDevice;
  if ((id & 0xffffu) != kNvidiaVendor) [[unlikely]] return Nv50PciStatus::NotNvidia;
  Nv50PciBars bars;
  if (!nv50_pci_read_bar(config, 0, &bars.bar0) || bars.bar0.base == 0 || bars.bar0.bytes < kNv50Bar0Bytes) [[unlikely]] {
    return Nv50PciStatus::BadBar0;
  }
  if (!next_memory_bar(config, static_cast<uint8_t>(bars.bar0.index + (bars.bar0.wide ? 2 : 1)), &bars.bar1)) [[unlikely]] {
    return Nv50PciStatus::BadBar1;
  }
  if (!next_memory_bar(config, static_cast<uint8_t>(bars.bar1.index + (bars.bar1.wide ? 2 : 1)), &bars.bar3)) [[unlikely]] {
    return Nv50PciStatus::BadBar3;
  }
  *out = bars;
  return Nv50PciStatus::Ok;
}

bool nv50_pci_enable(driver::IRegisterSpace& config, uint16_t* previous) {
  const uint16_t command = config.read16(kPciCommand);
  if (command == 0xffff) [[unlikely]] return false;
  *previous = command;
  constexpr uint16_t kBits = kPciCommandMemory | kPciCommandBusMaster;
  if ((command & kBits) != kBits) config.write16(kPciCommand, static_cast<uint16_t>(command | kBits));
  if ((config.read16(kPciCommand) & kBits) == kBits) return true;
  nv50_pci_restore(config, command);   // a function that will not decode is left as it was found
  return false;
}

void nv50_pci_restore(driver::IRegisterSpace& config, uint16_t previous) {
  const uint16_t current = config.read16(kPciCommand);
  if (current == 0xffff) [[unlikely]] return;
  constexpr uint16_t kBits = kPciCommandMemory | kPciCommandBusMaster;
  const uint16_t restored = static_cast<uint16_t>((current & ~kBits) | (previous & kBits));
  if (restored != current) config.write16(kPciCommand, restored);
}

bool nv50_pci_suspend(driver::IRegisterSpace& config, driver::ITimeSource& time, uint16_t pm, Nv50PciSaved* out) {
  *out = Nv50PciSaved{};
  if (config.read32(kPciId) == 0xffffffffu) [[unlikely]] return false;
  for (uint32_t i = 0; i < 16; ++i) out->header[i] = config.read32(4 * i);
  out->pm = pm;
  out->valid = true;
  // Disable: no decoding, no bus mastering.
  constexpr uint16_t kDecode = 0x1 | kPciCommandMemory | kPciCommandBusMaster;
  const uint16_t command = static_cast<uint16_t>(out->header[1]);
  if ((command & kDecode) != 0) config.write16(kPciCommand, static_cast<uint16_t>(command & ~kDecode));
  if (pm != 0 && pm <= 0xfc - kPciPmControl) {
    const uint16_t control = config.read16(pm + kPciPmControl);
    config.write16(pm + kPciPmControl, static_cast<uint16_t>((control & ~kPciPmStateMask) | kPciPmD3hot));
    out->d3 = true;
  }
  time.delay_us(kPciD3EntryUs);
  return true;
}

bool nv50_pci_resume(driver::IRegisterSpace& config, driver::ITimeSource& time, const Nv50PciSaved& saved) {
  if (!saved.valid) [[unlikely]] return false;
  if (saved.d3) {
    const uint16_t control = config.read16(saved.pm + kPciPmControl);
    if (control == 0xffff) [[unlikely]] return false;
    config.write16(saved.pm + kPciPmControl, static_cast<uint16_t>(control & ~kPciPmStateMask));
    time.delay_us(kPciD3ExitUs);
    if ((config.read16(saved.pm + kPciPmControl) & kPciPmStateMask) != 0) [[unlikely]] return false;
  }
  if (config.read32(kPciId) != saved.header[0]) [[unlikely]] return false;
  // From the top of the header down to the command word (as Linux restores it: BARs before decoding comes back on).
  for (uint32_t i = 15; i >= 2; --i) {
    if (config.read32(4 * i) != saved.header[i]) config.write32(4 * i, saved.header[i]);
  }
  config.write16(kPciCommand, static_cast<uint16_t>(saved.header[1]));
  return true;
}

void nv50_pci_msi_rearm(driver::IRegisterSpace& config) { config.write8(kPciMsiRearm, kPciMsiRearmValue); }

bool nv50_msi_address(uint64_t apic_id, uint64_t* address) {
#if defined(__x86_64__) || defined(__i386__)
  if (apic_id > kMsiMaxDestination) [[unlikely]] return false;
  *address = kMsiBase | (apic_id << 12);
  return true;
#else
  // No platform here numbers PCI messages with a fixed address (no ITS on AArch64, no message interrupts on RISC-V and LoongArch:
  // DriverArchitecture.md section 12); allocate_message_line() is empty there, so this is never reached with a line.
  (void)apic_id;
  (void)address;
  (void)kMsiBase;
  (void)kMsiMaxDestination;
  return false;
#endif
}

bool Nv50PciMsi::program_message(uint32_t vector) {
  uint64_t address = 0;
  if (vector > 0xff || !nv50_msi_address(destination_, &address)) [[unlikely]] return false;
  return msi_.enable(function_, address, static_cast<uint16_t>(vector));
}

}  // namespace hardware::nv_nv50
