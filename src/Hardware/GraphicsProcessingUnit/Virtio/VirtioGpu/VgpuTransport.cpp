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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuTransport.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuTransportRegisters.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

// ------------------------------------------------------------------------------------------------------------------------------ common

bool VgpuTransport::reset(driver::ITimeSource& time) {
  write_status(0);
  // The read also flushes the device's writes and pending MSI-X messages (section 5). A device that lost power reads all-ones and never 0.
  return driver::IRegisterSpace::poll(time, kResetTimeoutUs, kResetPollUs, [&] { return status() == 0; });
}

bool VgpuTransport::read_config(uint32_t offset, ArrayView<uint32_t> out) {
  const uint64_t bytes = out.size() * 4;
  if (offset > config_length() || bytes > config_length() - offset || (offset & 3) != 0) [[unlikely]] return false;
  for (uint32_t attempt = 0; attempt < kGenerationRetries; ++attempt) {
    const uint32_t before = config_generation();
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = read_config32(offset + static_cast<uint32_t>(i * 4));
    if (config_generation() == before) return true;
  }
  return false;
}

// ------------------------------------------------------------------------------------------------------------------------------ virtio-mmio

VgpuMmioTransport::Probe VgpuMmioTransport::probe() {
  if (window_.length() < kMmioConfig) [[unlikely]] return Probe::TooSmall;
  const uint32_t magic = window_.read32(kMmioMagicValue);
  if (magic == 0xFFFF'FFFFu) [[unlikely]] return Probe::Dead;
  if (magic != kMmioMagic) [[unlikely]] return Probe::BadMagic;
  version_ = window_.read32(kMmioVersion);
  // Version 1 is the legacy register layout (GuestPageSize, QueuePFN); a virtio-gpu driver needs version 2 (section 4). Linux accepts up to 3.
  if (version_ == 1) [[unlikely]] return Probe::LegacyVersion;
  if (version_ < 2 || version_ > 3) [[unlikely]] return Probe::BadVersion;
  // Device ID 0 is a placeholder slot without a device; any other ID belongs to another driver.
  if (window_.read32(kMmioDeviceID) != kDeviceIdGpu) return Probe::NotGpu;
  return Probe::Ok;
}

uint8_t VgpuMmioTransport::status() { return static_cast<uint8_t>(window_.read32(kMmioStatus)); }
void VgpuMmioTransport::write_status(uint8_t status) { window_.write32(kMmioStatus, status); }

uint64_t VgpuMmioTransport::device_features() {
  window_.write32(kMmioDeviceFeaturesSel, 0);
  const uint32_t low = window_.read32(kMmioDeviceFeatures);
  window_.write32(kMmioDeviceFeaturesSel, 1);
  const uint32_t high = window_.read32(kMmioDeviceFeatures);
  return uint64_t{low} | (uint64_t{high} << 32);
}

void VgpuMmioTransport::write_driver_features(uint64_t features) {
  window_.write32(kMmioDriverFeaturesSel, 0);
  window_.write32(kMmioDriverFeatures, static_cast<uint32_t>(features));
  window_.write32(kMmioDriverFeaturesSel, 1);
  window_.write32(kMmioDriverFeatures, static_cast<uint32_t>(features >> 32));
}

uint16_t VgpuMmioTransport::queue_max_size(uint16_t index) {
  window_.write32(kMmioQueueSel, index);
  const uint32_t max = window_.read32(kMmioQueueNumMax);
  return max > 0xFFFFu ? 0xFFFF : static_cast<uint16_t>(max);
}

bool VgpuMmioTransport::enable_queue(uint16_t index, uint16_t size, uint64_t descriptors, uint64_t driver, uint64_t device, uint16_t) {
  window_.write32(kMmioQueueSel, index);
  if (window_.read32(kMmioQueueReady) != 0) [[unlikely]] return false;   // already live: the device was not reset
  window_.write32(kMmioQueueNum, size);
  window_.write32(kMmioQueueDescLow, static_cast<uint32_t>(descriptors));
  window_.write32(kMmioQueueDescHigh, static_cast<uint32_t>(descriptors >> 32));
  window_.write32(kMmioQueueAvailLow, static_cast<uint32_t>(driver));
  window_.write32(kMmioQueueAvailHigh, static_cast<uint32_t>(driver >> 32));
  window_.write32(kMmioQueueUsedLow, static_cast<uint32_t>(device));
  window_.write32(kMmioQueueUsedHigh, static_cast<uint32_t>(device >> 32));
  window_.write32(kMmioQueueReady, 1);
  return window_.read32(kMmioQueueReady) == 1;
}

void VgpuMmioTransport::notify(uint16_t index) { window_.write32(kMmioQueueNotify, index); }

uint32_t VgpuMmioTransport::take_interrupt_status() {
  const uint32_t pending = window_.read32(kMmioInterruptStatus);
  if (pending == 0xFFFF'FFFFu) [[unlikely]] return 0;   // gone: nothing to acknowledge
  const uint32_t causes = pending & (kInterruptQueue | kInterruptConfig);
  if (causes != 0) window_.write32(kMmioInterruptACK, causes);
  return causes;
}

uint32_t VgpuMmioTransport::config_length() const {
  const uint64_t length = window_.length();
  return length <= kMmioConfig ? 0 : static_cast<uint32_t>(length - kMmioConfig > 0xFFFF'FFFFu ? 0xFFFF'FFFFu : length - kMmioConfig);
}

uint32_t VgpuMmioTransport::read_config32(uint32_t offset) {
  if (offset > config_length() || config_length() - offset < 4) [[unlikely]] return 0xFFFF'FFFFu;
  return window_.read32(kMmioConfig + offset);
}

void VgpuMmioTransport::write_config32(uint32_t offset, uint32_t value) {
  if (offset > config_length() || config_length() - offset < 4) [[unlikely]] return;
  window_.write32(kMmioConfig + offset, value);
}

uint32_t VgpuMmioTransport::config_generation() { return window_.read32(kMmioConfigGeneration); }

bool VgpuMmioTransport::shared_memory(uint8_t id, VgpuSharedMemory* out) {
  window_.write32(kMmioSHMSel, id);
  const uint64_t length = window_.read64_split(kMmioSHMLenLow);
  if (length == ~uint64_t{0}) return false;   // "the selected region does not exist"
  const uint64_t base = window_.read64_split(kMmioSHMBaseLow);
  if (length == 0 || base > ~uint64_t{0} - length) [[unlikely]] return false;   // wraps: not usable
  *out = {base, length};
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------ PCI

namespace {
constexpr uint16_t kPciCommand = 0x04;
constexpr uint16_t kPciBar0 = 0x10;
constexpr uint16_t kPciCapabilityPointer = 0x34;
constexpr uint32_t kPciStatusCapabilities = 1u << 4;   // in the status register, the upper half of the dword at 0x04
constexpr uint32_t kPciCommandMemory = 1u << 1;
// The smallest window of each structure the unit uses: common configuration up to queue_device; one ISR byte; num_capsets in the device
// configuration (blob_alignment is read only when the window holds it).
constexpr uint64_t kCommonMinimum = kCommonQueueDevice + kCommonQueueDeviceBytes;
constexpr uint64_t kDeviceMinimum = 0x10;
}  // namespace

uint8_t VgpuPciTransport::config_byte(uint16_t offset) const {
  const uint32_t dword = services_.pci->read32(function_.address, static_cast<uint16_t>(offset & ~3u));
  return static_cast<uint8_t>(dword >> (8 * (offset & 3u)));
}

uint64_t VgpuPciTransport::bar_size(uint8_t index) const {
  if (index > 5) [[unlikely]] return 0;
  const IPciBus& pci = *services_.pci;
  const uint16_t reg = static_cast<uint16_t>(kPciBar0 + 4 * index);
  const uint32_t low = pci.read32(function_.address, reg);
  if (low & 1u) return 0;   // I/O BAR
  const bool wide = ((low >> 1) & 3u) == 2u;
  if (wide && index == 5) [[unlikely]] return 0;
  const uint32_t command = pci.read32(function_.address, kPciCommand);
  pci.write32(function_.address, kPciCommand, (command & 0xFFFFu) & ~kPciCommandMemory);   // decoding off while the BAR holds the probe
  pci.write32(function_.address, reg, 0xFFFF'FFFFu);
  uint64_t mask = pci.read32(function_.address, reg) & ~0xFu;
  pci.write32(function_.address, reg, low);
  if (wide) {
    const uint16_t high_reg = static_cast<uint16_t>(reg + 4);
    const uint32_t high = pci.read32(function_.address, high_reg);
    pci.write32(function_.address, high_reg, 0xFFFF'FFFFu);
    mask |= uint64_t{pci.read32(function_.address, high_reg)} << 32;
    pci.write32(function_.address, high_reg, high);
  } else {
    mask |= 0xFFFF'FFFF'0000'0000ull;
  }
  pci.write32(function_.address, kPciCommand, command & 0xFFFFu);
  if ((mask & 0xFFFF'FFF0ull) == 0) return 0;   // not implemented
  return ~mask + 1;
}

bool VgpuPciTransport::map(const Capability& capability, driver::MmioRegisterSpace& storage, driver::IRegisterSpace** out) {
  const uint64_t base = services_.pci->memory_bar(function_.address, capability.bar);
  if (base == 0 || base > ~uint64_t{0} - capability.offset) [[unlikely]] return false;
  driver::IRegisterSpace* space = driver::driver_register_space(services_, base + capability.offset, capability.length, storage);
  if (!space || space->length() < capability.length) [[unlikely]] return false;
  *out = space;
  return true;
}

VgpuPciTransport::Open VgpuPciTransport::open() {
  if (!services_.pci) [[unlikely]] return Open::NoCapabilities;
  const IPciBus& pci = *services_.pci;
  if (((pci.read32(function_.address, kPciCommand) >> 16) & kPciStatusCapabilities) == 0) [[unlikely]] return Open::NoCapabilities;
  uint64_t bar_sizes[6] = {};
  bool bar_sized[6] = {};
  uint16_t at = config_byte(kPciCapabilityPointer) & 0xFCu;
  for (uint32_t walked = 0; at >= 0x40 && walked < kMaxCapabilities; ++walked) {
    const uint8_t id = config_byte(at);
    const uint16_t next = config_byte(static_cast<uint16_t>(at + 1)) & 0xFCu;
    if (id == kCapVendorId) {
      const uint8_t cap_len = config_byte(static_cast<uint16_t>(at + kCapCapLen));
      const uint8_t type = config_byte(static_cast<uint16_t>(at + kCapCfgType));
      Capability c;
      c.present = true;
      c.at = at;
      c.bar = config_byte(static_cast<uint16_t>(at + kCapBar));
      c.id = config_byte(static_cast<uint16_t>(at + kCapId));
      c.offset = pci.read32(function_.address, static_cast<uint16_t>(at + kCapOffset));
      c.length = pci.read32(function_.address, static_cast<uint16_t>(at + kCapLength));
      const bool known = type == kCfgTypeCommon || type == kCfgTypeNotify || type == kCfgTypeIsr || type == kCfgTypeDevice || type == kCfgTypeSharedMemory;
      if (known) {
        if (cap_len < 16 || c.bar > 5) [[unlikely]] return Open::BadCapability;
        if (type == kCfgTypeSharedMemory) {
          if (cap_len < 24) [[unlikely]] return Open::BadCapability;
          c.offset |= uint64_t{pci.read32(function_.address, static_cast<uint16_t>(at + kCapOffsetHi))} << 32;
          c.length |= uint64_t{pci.read32(function_.address, static_cast<uint16_t>(at + kCapLengthHi))} << 32;
        }
        if (type == kCfgTypeNotify && cap_len < 20) [[unlikely]] return Open::BadCapability;
        if (!bar_sized[c.bar]) {
          bar_sizes[c.bar] = bar_size(c.bar);
          bar_sized[c.bar] = true;
        }
        // The window must lie inside its BAR (section 4: the Linux driver rejects a shared memory region that overflows or does not fit).
        const uint64_t size = bar_sizes[c.bar];
        const bool fits = c.offset <= size && c.length <= size - c.offset;
        if (type == kCfgTypeSharedMemory) {
          if (fits && c.length != 0 && shm_count_ < kMaxSharedRegions) shm_[shm_count_++] = c;   // a malformed region is just not there
        } else {
          if (!fits) [[unlikely]] return Open::OutsideBar;
          Capability* slot = type == kCfgTypeCommon ? &common_cap_ : type == kCfgTypeNotify ? &notify_cap_ : type == kCfgTypeIsr ? &isr_cap_ : &device_cap_;
          if (!slot->present) {   // the first capability of a type is the one to use
            *slot = c;
            if (type == kCfgTypeNotify) notify_multiplier_ = pci.read32(function_.address, static_cast<uint16_t>(at + kCapNotifyOffMultiplier));
          }
        }
      }
    }
    at = next;
  }
  if (!common_cap_.present) [[unlikely]] return Open::MissingCommon;
  if (!notify_cap_.present) [[unlikely]] return Open::MissingNotify;
  if (!isr_cap_.present) [[unlikely]] return Open::MissingIsr;
  if (!device_cap_.present) [[unlikely]] return Open::MissingDevice;
  if (common_cap_.length < kCommonMinimum || isr_cap_.length < 1 || device_cap_.length < kDeviceMinimum || notify_cap_.length < 2) [[unlikely]]
    return Open::BadCapability;
  if (!map(common_cap_, common_storage_, &common_) || !map(notify_cap_, notify_storage_, &notify_) || !map(isr_cap_, isr_storage_, &isr_) ||
      !map(device_cap_, device_storage_, &device_)) [[unlikely]]
    return Open::NotMapped;
  // Memory decoding on (the firmware may have left it off), keeping the rest of the command register.
  const uint32_t command = pci.read32(function_.address, kPciCommand) & 0xFFFFu;
  if ((command & kPciCommandMemory) == 0) pci.write32(function_.address, kPciCommand, command | kPciCommandMemory);
  return Open::Ok;
}

uint8_t VgpuPciTransport::status() { return common_->read8(kCommonDeviceStatus); }
void VgpuPciTransport::write_status(uint8_t status) { common_->write8(kCommonDeviceStatus, status); }

uint64_t VgpuPciTransport::device_features() {
  common_->write32(kCommonDeviceFeatureSelect, 0);
  const uint32_t low = common_->read32(kCommonDeviceFeature);
  common_->write32(kCommonDeviceFeatureSelect, 1);
  const uint32_t high = common_->read32(kCommonDeviceFeature);
  return uint64_t{low} | (uint64_t{high} << 32);
}

void VgpuPciTransport::write_driver_features(uint64_t features) {
  common_->write32(kCommonDriverFeatureSelect, 0);
  common_->write32(kCommonDriverFeature, static_cast<uint32_t>(features));
  common_->write32(kCommonDriverFeatureSelect, 1);
  common_->write32(kCommonDriverFeature, static_cast<uint32_t>(features >> 32));
}

uint16_t VgpuPciTransport::num_queues() { return common_->read16(kCommonNumQueues); }

uint16_t VgpuPciTransport::queue_max_size(uint16_t index) {
  if (index >= num_queues()) return 0;
  common_->write16(kCommonQueueSelect, index);
  return common_->read16(kCommonQueueSize);
}

bool VgpuPciTransport::enable_queue(uint16_t index, uint16_t size, uint64_t descriptors, uint64_t driver, uint64_t device, uint16_t vector) {
  common_->write16(kCommonQueueSelect, index);
  if (common_->read16(kCommonQueueEnable) != 0) [[unlikely]] return false;
  common_->write16(kCommonQueueSize, size);
  common_->write16(kCommonQueueMsixVector, vector);
  if (common_->read16(kCommonQueueMsixVector) != vector) [[unlikely]] return false;   // the device could not take the vector (0xffff back)
  common_->write64_split(kCommonQueueDesc, descriptors);
  common_->write64_split(kCommonQueueDriver, driver);
  common_->write64_split(kCommonQueueDevice, device);
  // The notification address of this queue (section 5): it must lie inside the notify window.
  // Kept, so that a notification is one write (and never touches queue_select, which belongs to set-up).
  if (index >= kMaxQueues) [[unlikely]] return false;
  const uint64_t offset = uint64_t{common_->read16(kCommonQueueNotifyOff)} * notify_multiplier_;
  if (offset > notify_->length() || notify_->length() - offset < 2) [[unlikely]] return false;
  notify_offsets_[index] = offset;
  notify_ready_[index] = true;
  common_->write16(kCommonQueueEnable, 1);
  return true;
}

void VgpuPciTransport::notify(uint16_t index) {
  if (index >= kMaxQueues || !notify_ready_[index]) [[unlikely]] return;
  notify_->write16(notify_offsets_[index], index);
}

uint32_t VgpuPciTransport::take_interrupt_status() {
  const uint8_t pending = isr_->read8(0);   // the read clears it
  if (pending == 0xFF) [[unlikely]] return 0;
  return pending & (kInterruptQueue | kInterruptConfig);
}

uint32_t VgpuPciTransport::read_config32(uint32_t offset) {
  if (offset > config_length() || config_length() - offset < 4) [[unlikely]] return 0xFFFF'FFFFu;
  return device_->read32(offset);
}

void VgpuPciTransport::write_config32(uint32_t offset, uint32_t value) {
  if (offset > config_length() || config_length() - offset < 4) [[unlikely]] return;
  device_->write32(offset, value);
}

uint32_t VgpuPciTransport::config_generation() { return common_->read8(kCommonConfigGeneration); }

bool VgpuPciTransport::shared_memory(uint8_t id, VgpuSharedMemory* out) {
  for (uint32_t i = 0; i < shm_count_; ++i) {
    const Capability& c = shm_[i];
    if (c.id != id) continue;
    const uint64_t base = services_.pci->memory_bar(function_.address, c.bar);
    if (base == 0 || base > ~uint64_t{0} - c.offset || base + c.offset > ~uint64_t{0} - c.length) [[unlikely]] return false;
    *out = {base + c.offset, c.length};
    return true;
  }
  return false;
}

bool VgpuPciTransport::set_config_vector(uint16_t vector) {
  common_->write16(kCommonConfigMsixVector, vector);
  return common_->read16(kCommonConfigMsixVector) == vector;
}

}  // namespace hardware::virtio_gpu
