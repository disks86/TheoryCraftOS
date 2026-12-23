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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaPci.hpp"

namespace hardware::vmw_svga {

namespace {
// The CPU view of a mapped window. Safe: the mapper returned the window for this range (identity in the kernel, host memory in a test), and it lives
// as long as the mapping, which the windows object keeps until the device is gone.
ByteView window_bytes(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(region.address()), region.length());
}
constexpr uint32_t kBarIo = 1u << 0;
constexpr uint32_t kBarIoMask = 0xFFFFFFFCu;
}  // namespace

const char* pci_bar_status_name(PciBarStatus status) {
  switch (status) {
    case PciBarStatus::Ok: return "ok";
    case PciBarStatus::NotPci: return "not an SVGA PCI function";
    case PciBarStatus::NoRegisters: return "register BAR not assigned";
    case PciBarStatus::NoVram: return "VRAM BAR not assigned";
  }
  return "?";
}

PciBarStatus VmwSvgaPciBars::decode(const IPciBus& bus, const PciDeviceInfo& function) {
  if (function.vendor_id != kPciVendor) [[unlikely]] return PciBarStatus::NotPci;
  if (function.device_id == kPciDeviceSvga2) {
    personality = Personality::Svga2;
    const uint32_t bar0 = bus.read32(function.address, kPciBar0);
    if ((bar0 & kBarIo) == 0 || (bar0 & kBarIoMask) == 0) [[unlikely]] return PciBarStatus::NoRegisters;
    registers = bar0 & kBarIoMask;
    vram = bus.memory_bar(function.address, 1);
    fifo = bus.memory_bar(function.address, 2);
  } else if (function.device_id == kPciDeviceSvga3) {
    personality = Personality::Svga3;
    registers = bus.memory_bar(function.address, 0);
    if (registers == 0) [[unlikely]] return PciBarStatus::NoRegisters;
    vram = bus.memory_bar(function.address, 2);
    fifo = 0;
  } else [[unlikely]] {
    return PciBarStatus::NotPci;
  }
  if (vram == 0) [[unlikely]] return PciBarStatus::NoVram;
  return PciBarStatus::Ok;
}

void VmwSvgaPciCommand::enable(Personality personality) {
  const uint32_t now = bus_.read32(function_, kPciCommand) & 0xFFFFu;   // (the status half is write-one-to-clear: never written back)
  if (!saved_) command_ = now;
  saved_ = true;
  const uint32_t want = kPciCommandMemory | kPciCommandBusMaster | (personality == Personality::Svga2 ? kPciCommandIo : 0u);
  if ((now & want) != want) bus_.write32(function_, kPciCommand, now | want);
}

void VmwSvgaPciCommand::restore() {
  if (!saved_) return;
  bus_.write32(function_, kPciCommand, command_);
  saved_ = false;
}

IVmwSvgaFifoMemory* VmwSvgaPciWindows::map_fifo(uint32_t bytes) {
  if (fifo_.valid() && fifo_.length() >= bytes) return &fifo_;
  if (mapper_ == nullptr || fifo_physical_ == 0 || bytes < 4) [[unlikely]] return nullptr;
  MmioRegion region;
  if (!mapper_->map_cached(fifo_physical_, bytes, &region) && !mapper_->map_registers(fifo_physical_, bytes, &region)) [[unlikely]] return nullptr;
  fifo_ = VmwSvgaMappedFifo(region);
  return &fifo_;
}

ByteView VmwSvgaPciWindows::map_vram(uint32_t bytes) {
  if (vram_.valid() && vram_.length() >= bytes) return window_bytes(vram_).first(bytes);
  if (mapper_ == nullptr || vram_physical_ == 0 || bytes == 0) [[unlikely]] return ByteView();
  MmioRegion region;
  if (!mapper_->map_registers(vram_physical_, bytes, &region)) [[unlikely]] return ByteView();
  (void)mapper_->combine_writes(vram_physical_, bytes);   // (false: it stays uncached, which only costs time)
  vram_ = region;
  return window_bytes(vram_).first(bytes);
}

#if defined(__x86_64__)

VmwSvgaPciMessages::VmwSvgaPciMessages(const IPciBus& bus, IRegisterMapper& mapper, PciAddress function, uint64_t destination)
    : function_(function), destination_(destination), msix_(bus, mapper), msi_(bus) {}

bool VmwSvgaPciMessages::program_message(uint32_t vector) {
  if (kind_ != 0 || vector > 0xFF || destination_ > 0xFF) [[unlikely]] return false;   // physical destination mode: an 8-bit APIC id
  const uint8_t vectors[1] = {static_cast<uint8_t>(vector)};
  if (msix_.table_size(function_) != 0 && msix_.enable(function_, vectors, 1, static_cast<uint32_t>(destination_))) {
    kind_ = 2;
    return true;
  }
  const uint64_t address = 0xFEE00000u | (destination_ << 12);   // fixed delivery to that core
  if (!msi_.enable(function_, address, static_cast<uint16_t>(vector))) [[unlikely]] return false;
  kind_ = 1;
  return true;
}

void VmwSvgaPciMessages::clear_message() {
  if (kind_ == 2) msix_.disable();
  if (kind_ == 1) msi_.disable();
  kind_ = 0;
}

#else

// No message interrupts on this architecture (DriverArchitecture.md 12): the unit polls.
VmwSvgaPciMessages::VmwSvgaPciMessages(const IPciBus& bus, IRegisterMapper& mapper, PciAddress function, uint64_t destination)
    : function_(function), destination_(destination) {
  (void)bus;
  (void)mapper;
  (void)function_;
  (void)destination_;
}

bool VmwSvgaPciMessages::program_message(uint32_t vector) {
  (void)vector;
  return false;
}

void VmwSvgaPciMessages::clear_message() { kind_ = 0; }

#endif

}  // namespace hardware::vmw_svga
