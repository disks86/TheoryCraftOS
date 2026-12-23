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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Device.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Reset.hpp"

namespace hardware::amd_r600 {

AmdR600ProbeFacts read_probe_facts(const IPciBus& pci, const PciDeviceInfo& device) {
  AmdR600ProbeFacts facts;
  facts.device_id = device.device_id;
  const uint32_t subsystem = pci.read32(device.address, kPciSubsystemOffset);
  facts.subsystem_vendor = static_cast<uint16_t>(subsystem);
  facts.subsystem_device = static_cast<uint16_t>(subsystem >> 16);
  facts.agp_capability = pci.find_capability(device.address, kPciCapabilityAgp) != 0;
  facts.pcie_capability = pci.find_capability(device.address, kPciCapabilityPciExpress) != 0;
  return facts;
}

AmdR600Device::AmdR600Device(const driver::DriverBindContext& context) : context_(context) {
  (void)name_.assign(StringView("AMD R600/R700"));
}

bool AmdR600Device::fail(const char* status) {
  mmio_ = UniquePointer<AmdR600Mmio>();
  registers_ = nullptr;
  started_ = false;
  status_ = status;
  return false;
}

bool AmdR600Device::start() {
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci || !context_.is_pci()) [[unlikely]] return fail("missing services");
  const PciDeviceInfo& pci = context_.pci_device;
  if (pci.vendor_id != kAmdVendorId) [[unlikely]] return fail("not an AMD device");
  // 1.2, 1.3: the chip from the device id, the bus from the capabilities.
  if (!AmdR600Chip::identify(read_probe_facts(*services.pci, pci), &chip_)) [[unlikely]] return fail("not an R600/R700 device");
  // 4: BAR 2 holds the registers; the first 64 KiB are always there, the rest goes through MM_INDEX/MM_DATA (AmdR600Mmio).
  const uint64_t base = services.pci->memory_bar(pci.address, AmdR600Chip::kRegisterBar);
  if (base == 0) [[unlikely]] return fail("no register BAR");
  registers_ = driver::driver_register_space(services, base, AmdR600Chip::kMinRegisterAperture, register_storage_);
  if (!registers_) [[unlikely]] return fail("cannot map the registers");
  mmio_ = UniquePointer<AmdR600Mmio>::make(*services.allocator, *registers_, chip_, *services.time);
  if (!mmio_) [[unlikely]] return fail("out of memory");
  if (!read_facts()) [[unlikely]] return fail("not answering");
  name_.clear();
  if (!name_.append(StringView("AMD ")) || !name_.append(StringView(chip_.product())) || !name_.append(StringView(" (")) ||
      !name_.append(StringView(chip_.family_name())) || !name_.append(StringView(")"))) [[unlikely]] {
    (void)name_.assign(StringView(chip_.family_name()));
  }
  status_ = "identified";
  started_ = true;
  return true;
}

bool AmdR600Device::read_facts() {
  // A card that fell off the bus (or never woke) reads all-ones; GRBM_STATUS never does on a live chip (bits 31:30 are not both set
  // with every reserved bit).
  if (mmio_->read(r6::kGrbmStatus) == 0xFFFFFFFFu) [[unlikely]] return false;
  // 9.1. BAR 0's length is not needed for the probe (the visible part is for the CPU mapping): 0.
  AmdR600MemoryConfig memory;
  if (read_memory_config(*mmio_, 0, &memory) != AmdR600MemoryStatus::Ok) [[unlikely]] return false;
  memory_ = memory;
  return true;
}

int32_t AmdR600Device::temperature_millicelsius() {
  int32_t millicelsius = -1;
  if (!started_ || !mmio_) [[unlikely]] return -1;
  if (!read_temperature(*mmio_, &millicelsius)) return -1;   // R600 itself has no read-out (15.6)
  return millicelsius;
}

bool AmdR600Device::resume() {
  if (!started_ || !mmio_) [[unlikely]] return false;
  // Nothing was kept in the device; read the facts again (the GPU may have lost its power) and check that it answers.
  if (!read_facts()) [[unlikely]] {
    status_ = "not answering";
    return false;
  }
  status_ = "identified";
  return true;
}

void AmdR600Device::stop() {
  // Nothing was enabled: give the window back.
  mmio_ = UniquePointer<AmdR600Mmio>();
  registers_ = nullptr;
  started_ = false;
  status_ = "stopped";
}

}  // namespace hardware::amd_r600
