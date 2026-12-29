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

// Host tests only: the PCI configuration space of a Gen7 GPU (bus 0, device 2, function 0) behind a hardware::IPciBus, written from
// docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 4 and the PCI rules for BARs, not from the driver.
//
// Assumptions of this model:
//  1. Config space is 256 bytes of dwords. A BAR stores what is written ANDed with its size mask; its type bits (2:0, 3) are read-only.
//     The upper half of a 64-bit BAR stores every bit (the BARs here are below 4 GiB of size).
//  2. The status word (bits 31:16 of dword 0x04) is write-one-to-clear; `status` holds its value.
//  3. `sizing_decoded` counts all-ones writes to a BAR made while I/O or memory decoding is on (a driver that sizes with decoding on
//     makes the device answer at a garbage address meanwhile).
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace drivertest {

class FakeIntelGen7Pci final : public hardware::IPciBus {
 public:
  struct Bar {
    uint32_t type_bits;   // bits 3:0 as the device reports them
    uint64_t size;        // 0: unimplemented
  };

  FakeIntelGen7Pci() {
    // Defaults of section 4: BAR 0 64-bit memory 4 MiB, BAR 2 64-bit prefetchable 256 MiB, BAR 4 I/O.
    set_bar(0x10, {0x4, 4ull << 20}, 0xf0000000ull);
    set_bar(0x18, {0xc, 256ull << 20}, 0xe0000000ull);
    set_bar(0x20, {0x1, 0}, 0);
    space_[0x20] = 0x3001;   // an I/O BAR
    space_[0x00] = 0x01628086;
    space_[0x08] = 0x03000009;
    space_[0x04] = 0x00000007;
  }

  void set_bar(uint32_t offset, Bar bar, uint64_t base) {
    std::lock_guard<std::mutex> g(m_);
    bars_[offset] = bar;
    const uint64_t mask = bar.size ? ~(bar.size - 1) : 0;
    space_[offset] = static_cast<uint32_t>((base & mask) & ~uint64_t{0xF}) | bar.type_bits;
    if ((bar.type_bits & 0x6) == 0x4) space_[offset + 4] = static_cast<uint32_t>(base >> 32);
  }
  void set16(uint32_t offset, uint16_t value) {
    std::lock_guard<std::mutex> g(m_);
    uint32_t& d = space_[offset & ~3u];
    const uint32_t shift = (offset & 2u) * 8;
    d = (d & ~(0xFFFFu << shift)) | (uint32_t{value} << shift);
  }
  void set32(uint32_t offset, uint32_t value) {
    std::lock_guard<std::mutex> g(m_);
    space_[offset] = value;
  }
  uint32_t get32(uint32_t offset) const {
    std::lock_guard<std::mutex> g(m_);
    const auto found = space_.find(offset);
    return found == space_.end() ? 0 : found->second;
  }

  bool dead = false;
  uint32_t status = 0;            // the W1C status word
  uint32_t status_clears = 0;     // bits cleared by writes of one
  uint32_t sizing_decoded = 0;
  uint32_t writes = 0;

  // --- IHardware / IBus
  const char* name() const override { return "fake-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }

  // --- IPciBus
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = hardware::PciDeviceInfo{{0, 2, 0}, 0x8086, 0x0162, 0x03, 0x00, 0x00};
    return true;
  }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override {
    std::lock_guard<std::mutex> g(m_);
    if (dead) return 0xFFFFFFFFu;
    const auto found = space_.find(offset);
    uint32_t value = found == space_.end() ? 0 : found->second;
    if (offset == 0x04) value = (value & 0xFFFFu) | (status << 16);
    return value;
  }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    auto* self = const_cast<FakeIntelGen7Pci*>(this);
    std::lock_guard<std::mutex> g(m_);
    ++self->writes;
    if (dead) return;
    if (offset == 0x04) {
      self->status_clears |= (value >> 16) & self->status;
      self->status &= ~(value >> 16);
      self->space_[0x04] = value & 0xFFFFu;
      return;
    }
    const auto bar = bars_.find(offset);
    if (bar != bars_.end()) {
      if (value == 0xFFFFFFFFu && (self->space_[0x04] & 3u) != 0) ++self->sizing_decoded;
      const uint64_t mask = bar->second.size ? ~(bar->second.size - 1) : 0;
      self->space_[offset] = (value & static_cast<uint32_t>(mask) & ~0xFu) | bar->second.type_bits;
      return;
    }
    self->space_[offset] = value;
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t index) const override {
    const uint32_t offset = 0x10 + 4u * index;
    const uint32_t low = get32(offset);
    if (low & 1u) return 0;
    uint64_t base = low & ~0xFu;
    if ((low & 6u) == 4u) base |= uint64_t{get32(offset + 4)} << 32;
    return base;
  }
  // The MSI capability (id 5) at `msi_capability` when it is not 0 (its dwords are plain configuration storage).
  uint16_t find_capability(hardware::PciAddress, uint8_t id) const override { return id == 0x05 ? msi_capability : 0; }
  uint16_t msi_capability = 0;

 private:
  mutable std::mutex m_;
  std::map<uint32_t, uint32_t> space_;
  std::map<uint32_t, Bar> bars_;
};

}  // namespace drivertest
