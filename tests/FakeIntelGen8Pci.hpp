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

// Host tests only: the PCI configuration space of a Gen8 GPU (bus 0, device 2, function 0) behind a hardware::IPciBus, written from
// docs/Hardware/Intel/Gen8Broadwell.md 4.1 and 4.2 and the PCI rules for BARs and the MSI capability, not from the driver.
//
// Assumptions of this model:
//  1. Config space is 256 bytes of dwords. A BAR stores what is written ANDed with its size mask; its type bits (3:0) are read-only.
//     The upper dword of a 64-bit BAR stores what is written ANDed with the upper half of the mask (all bits for sizes below 4 GiB).
//  2. The status word (bits 31:16 of dword 0x04) is write-one-to-clear; `status` holds its value.
//  3. `sizing_decoded` counts all-ones writes to a BAR made while memory or I/O decoding is on.
//  4. The MSI capability (64-bit, no per-vector masking) sits at 0x90 when `has_msi`; its enable bit sticks unless `msi_refuses`.
//  5. `stuck_command` keeps the command register from changing.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace drivertest {

class FakeIntelGen8Pci final : public hardware::IPciBus {
 public:
  static constexpr uint16_t kMsiCapability = 0x90;
  static constexpr uint64_t kBar0Base = 0xf0000000ull;
  static constexpr uint64_t kBar2Base = 0xe0000000ull;

  struct Bar {
    uint32_t type_bits;   // bits 3:0 as the device reports them
    uint64_t size;        // 0: unimplemented
  };

  explicit FakeIntelGen8Pci(uint16_t device_id = 0x1616) : device_id_(device_id) {
    set_bar(0x10, {0x4, 16ull << 20}, kBar0Base);
    set_bar(0x18, {0xc, 256ull << 20}, kBar2Base);
    set_bar(0x20, {0x1, 64}, 0x3000);
    space_[0x00] = (uint32_t{device_id} << 16) | 0x8086u;
    space_[0x08] = 0x03000009;
    space_[0x04] = 0x00000000;
    space_[0x34] = kMsiCapability;
    space_[kMsiCapability] = (uint32_t{1u << 7} << 16) | 0x05;   // 64-bit capable, id 5, no next
  }

  void set_bar(uint32_t offset, Bar bar, uint64_t base) {
    std::lock_guard<std::mutex> g(m_);
    bars_[offset] = bar;
    const uint64_t mask = bar.size ? ~(bar.size - 1) : 0;
    space_[offset] = (static_cast<uint32_t>(base & mask) & ~0xFu) | bar.type_bits;
    if ((bar.type_bits & 0x6) == 0x4) {
      bars_[offset + 4] = Bar{0xFFFFFFFFu, bar.size};   // marks the upper dword
      space_[offset + 4] = static_cast<uint32_t>(base >> 32);
    }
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
  uint16_t command() const { return static_cast<uint16_t>(get32(0x04)); }

  bool dead = false;
  bool has_msi = true;
  bool msi_refuses = false;
  bool stuck_command = false;
  uint32_t status = 0;
  uint32_t status_clears = 0;
  uint32_t sizing_decoded = 0;
  uint32_t writes = 0;

  const char* name() const override { return "fake-gen8-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }

  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = hardware::PciDeviceInfo{{0, 2, 0}, 0x8086, device_id_, 0x03, 0x00, 0x00};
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
    auto* self = const_cast<FakeIntelGen8Pci*>(this);
    std::lock_guard<std::mutex> g(m_);
    ++self->writes;
    if (dead) return;
    if (offset == 0x04) {
      self->status_clears |= (value >> 16) & self->status;
      self->status &= ~(value >> 16);
      if (!stuck_command) self->space_[0x04] = value & 0xFFFFu;
      return;
    }
    if (offset == kMsiCapability) {
      uint32_t control = value >> 16;
      control = (control & 1u) | (1u << 7);   // only the enable bit is writable here (one vector, 64-bit)
      if (msi_refuses) control &= ~1u;
      self->space_[offset] = (control << 16) | 0x05;
      return;
    }
    const auto bar = bars_.find(offset);
    if (bar != bars_.end()) {
      if (bar->second.type_bits == 0xFFFFFFFFu) {   // the upper dword of a 64-bit BAR
        const uint64_t mask = ~(bar->second.size - 1);
        self->space_[offset] = value & static_cast<uint32_t>(mask >> 32);
        return;
      }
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
  uint16_t find_capability(hardware::PciAddress, uint8_t id) const override { return has_msi && id == 0x05 ? kMsiCapability : 0; }

 private:
  uint16_t device_id_;
  mutable std::mutex m_;
  std::map<uint32_t, uint32_t> space_;
  std::map<uint32_t, Bar> bars_;
};

}  // namespace drivertest
