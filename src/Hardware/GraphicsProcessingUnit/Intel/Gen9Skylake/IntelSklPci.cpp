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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPci.hpp"

namespace hardware::intel_skl {

namespace {

constexpr uint32_t kStatusHalf = 0xFFFF0000u;   // the status word of dword 0x04: write-one-to-clear
constexpr uint32_t kMsiBase = 0xFEE00000u;
constexpr uint32_t kMaxApicId = 0xFF;

}  // namespace

// ---------------------------------------------------------------- configuration space

uint64_t IntelSklConfigSpace::read(uint64_t offset, uint8_t bytes) {
  const bool width_ok = bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8;
  if (!width_ok || offset >= pci::kConfigBytes || bytes > pci::kConfigBytes - offset) [[unlikely]] return ~uint64_t{0};
  if (bytes == 8) return read(offset, 4) | (read(offset + 4, 4) << 32);
  // A narrower access may not cross its dword.
  if ((offset & 3) + bytes > 4) [[unlikely]] return ~uint64_t{0};
  const uint32_t dword = bus_->read32(function_, static_cast<uint16_t>(offset & ~uint64_t{3}));
  const uint32_t shifted = dword >> (8 * (offset & 3));
  const uint32_t mask = bytes == 4 ? 0xFFFFFFFFu : (1u << (8 * bytes)) - 1u;
  return shifted & mask;
}

void IntelSklConfigSpace::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  const bool width_ok = bytes == 1 || bytes == 2 || bytes == 4;
  if (!width_ok || offset >= pci::kConfigBytes || bytes > pci::kConfigBytes - offset || (offset & 3) + bytes > 4) [[unlikely]] return;
  const uint16_t aligned = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_->write32(function_, aligned, static_cast<uint32_t>(value));
    return;
  }
  const uint32_t shift = 8 * static_cast<uint32_t>(offset & 3);
  const uint32_t mask = ((1u << (8 * bytes)) - 1u) << shift;
  uint32_t dword = bus_->read32(function_, aligned);
  // Writing back what the status word read would clear its pending bits: zeros there, unless the write targets them.
  if (aligned == pci::kCommand) dword &= ~kStatusHalf;
  dword = (dword & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask);
  bus_->write32(function_, aligned, dword);
}

// ---------------------------------------------------------------- BARs

bool read_memory_bar(const IPciBus& bus, PciAddress function, uint8_t index, IntelSklBar* out) {
  if (!out || index > 5) [[unlikely]] return false;
  const uint16_t reg = static_cast<uint16_t>(pci::kBar0 + 4u * index);
  const uint32_t low = bus.read32(function, reg);
  if (low == 0xFFFFFFFFu) [[unlikely]] return false;   // no function, or it lost power
  if (low & 1u) [[unlikely]] return false;             // an I/O BAR
  const bool is64 = (low & 0x6u) == 0x4u;
  if (is64 && index == 5) [[unlikely]] return false;
  const uint32_t high = is64 ? bus.read32(function, static_cast<uint16_t>(reg + 4)) : 0;
  // Sizing: decoding off while the BAR holds ones, so the device does not answer at the probe pattern (PCI Local Bus 3.0 6.2.5.1).
  const uint32_t command = bus.read32(function, pci::kCommand) & 0xFFFFu;
  bus.write32(function, pci::kCommand, command & ~uint32_t{pci::kCommandMemory | pci::kCommandIo});
  bus.write32(function, reg, 0xFFFFFFFFu);
  const uint32_t size_low = bus.read32(function, reg);
  uint32_t size_high = 0xFFFFFFFFu;
  if (is64) {
    bus.write32(function, static_cast<uint16_t>(reg + 4), 0xFFFFFFFFu);
    size_high = bus.read32(function, static_cast<uint16_t>(reg + 4));
    bus.write32(function, static_cast<uint16_t>(reg + 4), high);
  }
  bus.write32(function, reg, low);
  bus.write32(function, pci::kCommand, command);
  const uint64_t mask = (uint64_t{is64 ? size_high : 0xFFFFFFFFu} << 32) | (size_low & ~0xFu);
  const uint64_t size = mask == 0 ? 0 : (~mask + 1) & (is64 ? ~uint64_t{0} : 0xFFFFFFFFull);
  const uint64_t base = (uint64_t{high} << 32) | (low & ~0xFu);
  if (size == 0 || base == 0) [[unlikely]] return false;   // unimplemented, or the firmware did not place it
  out->base = base;
  out->bytes = size;
  out->is64 = is64;
  out->prefetchable = (low & 0x8u) != 0;
  return true;
}

// ---------------------------------------------------------------- command register

bool IntelSklPciFunction::enable() {
  const uint32_t dword = bus_.read32(function_, pci::kCommand);
  if (dword == 0xFFFFFFFFu) [[unlikely]] return false;
  if (!changed_) saved_ = static_cast<uint16_t>(dword);
  const uint16_t wanted = static_cast<uint16_t>(dword | pci::kCommandMemory | pci::kCommandBusMaster);
  bus_.write32(function_, pci::kCommand, wanted);   // the status half written as zeros: nothing cleared
  changed_ = true;
  const uint16_t now = static_cast<uint16_t>(bus_.read32(function_, pci::kCommand));
  if ((now & (pci::kCommandMemory | pci::kCommandBusMaster)) != (pci::kCommandMemory | pci::kCommandBusMaster)) [[unlikely]] {
    restore();
    return false;
  }
  return true;
}

void IntelSklPciFunction::restore() {
  if (!changed_) return;
  bus_.write32(function_, pci::kCommand, saved_);
  changed_ = false;
}

// ---------------------------------------------------------------- MSI

bool msi_address(uint64_t apic_id, uint64_t* address) {
  if (!address || apic_id > kMaxApicId) [[unlikely]] return false;
  // Gen9 GPUs are built into x86 processors; another architecture's message address is not known here, so the GT polls there.
#if defined(__x86_64__) || defined(__i386__)
  constexpr bool kX86 = true;
#else
  constexpr bool kX86 = false;
#endif
  *address = kMsiBase | (apic_id << 12);
  return kX86;
}

bool IntelSklMsi::program_message(uint32_t vector) {
  uint64_t address = 0;
  if (!msi_address(destination_, &address)) [[unlikely]] return false;
  if (vector > 0xFFu) [[unlikely]] return false;
  if (msi_.enabled()) msi_.disable();
  return msi_.enable(function_, address, static_cast<uint16_t>(vector));
}

}  // namespace hardware::intel_skl
