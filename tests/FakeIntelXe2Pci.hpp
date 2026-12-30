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

// The PCI configuration space of one Xe2/Xe3 function, for the instance test (IntelXe2InstanceTest). Written from the PCI Local Bus
// Specification 3.0, not from the unit:
//   - 0x00 vendor and device, 0x04 command (bit 1 memory decoding, bit 2 bus mastering, bit 10 INTx disable), 0x08 revision and class;
//   - BARs at 0x10 + 4n: a memory BAR's low bits are read-only (bit 0 = 0 memory, bits 2:1 = 2 for 64-bit, bit 3 prefetchable); the
//     address bits below the BAR's size read 0, so writing all-ones and reading back gives the size mask (6.2.5.1); a 64-bit BAR's
//     upper dword is the next register. A BAR of size 0 is not implemented and reads 0;
//   - no capability list (status bit 4 clear): the function has no MSI, so the driver polls.
// Assumptions of this model: no I/O BARs, no expansion ROM, only dword accesses (as IPciBus has). Every write is recorded so that the
// test can check the command register and the BARs end as they began.
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace drivertest {

class FakeIntelXe2Pci final : public hardware::IPciBus {
 public:
  struct Bar {
    uint64_t base = 0, size = 0;
    bool prefetchable = false;
  };
  struct Write {
    uint16_t offset = 0;
    uint32_t value = 0;
  };

  FakeIntelXe2Pci(uint16_t device, uint8_t revision, uint8_t class_code = 0x03, uint8_t subclass = 0x00) {
    info_.address = hardware::PciAddress{0, 2, 0};
    info_.vendor_id = 0x8086;
    info_.device_id = device;
    info_.class_code = class_code;
    info_.subclass = subclass;
    info_.prog_if = 0;
    config_[0] = 0x8086u | uint32_t{device} << 16;
    config_[2] = revision | uint32_t{subclass} << 16 | uint32_t{class_code} << 24;
  }
  // A 64-bit memory BAR in slots n and n + 1.
  void set_bar(uint8_t n, uint64_t base, uint64_t size, bool prefetchable) {
    bars_[n] = Bar{base, size, prefetchable};
    bar_value_[n] = base;
  }
  hardware::PciDeviceInfo info() const { return info_; }
  uint32_t command() const {
    std::lock_guard<std::mutex> g(mutex_);
    return config_[1] & 0xFFFF;
  }
  uint64_t bar_value(uint8_t n) const {
    std::lock_guard<std::mutex> g(mutex_);
    return bar_value_[n];
  }
  std::vector<Write> writes() const {
    std::lock_guard<std::mutex> g(mutex_);
    return writes_;
  }
  // While decoding is off a BAR's size may be read; a BAR write while memory decoding is on is a driver error (6.2.5.1).
  uint32_t violations() const {
    std::lock_guard<std::mutex> g(mutex_);
    return violations_;
  }

  // IHardware
  const char* name() const override { return "fake-xe2-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  // IBus
  uint32_t device_count() const override { return 1; }
  // IPciBus
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0 || !out) return false;
    *out = info_;
    return true;
  }
  uint32_t read32(hardware::PciAddress address, uint16_t offset) const override {
    std::lock_guard<std::mutex> g(mutex_);
    if (!mine(address) || offset >= 256 || (offset & 3)) return 0xFFFFFFFFu;
    if (offset >= 0x10 && offset < 0x28) return bar_read((offset - 0x10) / 4);
    return config_[offset / 4];
  }
  void write32(hardware::PciAddress address, uint16_t offset, uint32_t value) const override {
    std::lock_guard<std::mutex> g(mutex_);
    if (!mine(address) || offset >= 256 || (offset & 3)) return;
    writes_.push_back(Write{offset, value});
    if (offset == 0x04) {
      config_[1] = (config_[1] & 0xFFFF0000u) | (value & 0x0507u);   // memory, I/O, bus master, INTx disable
      return;
    }
    if (offset >= 0x10 && offset < 0x28) return bar_write((offset - 0x10) / 4, value);
  }
  uint64_t memory_bar(hardware::PciAddress address, uint8_t index) const override {
    std::lock_guard<std::mutex> g(mutex_);
    if (!mine(address) || index > 5) return 0;
    const uint8_t n = index & ~1u;
    return bars_[n].size ? bar_value_[n] : 0;
  }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }

 private:
  bool mine(hardware::PciAddress a) const { return a.bus == 0 && a.device == 2 && a.function == 0; }
  // Register r of the six: even = the low dword of a 64-bit BAR, odd = its high dword.
  uint32_t bar_read(uint32_t r) const {
    const uint8_t n = static_cast<uint8_t>(r & ~1u);
    const Bar& b = bars_[n];
    if (b.size == 0) return 0;
    const uint64_t value = bar_value_[n] & ~(b.size - 1);
    if (r & 1) return static_cast<uint32_t>(value >> 32);
    return (static_cast<uint32_t>(value) & ~0xFu) | (2u << 1) | (b.prefetchable ? 8u : 0u);
  }
  void bar_write(uint32_t r, uint32_t value) const {
    const uint8_t n = static_cast<uint8_t>(r & ~1u);
    if (bars_[n].size == 0) return;
    if (config_[1] & 2u) ++violations_;
    uint64_t& v = bar_value_[n];
    v = (r & 1) ? (v & 0xFFFFFFFFull) | uint64_t{value} << 32 : (v & ~0xFFFFFFFFull) | (value & ~0xFu);
  }

  hardware::PciDeviceInfo info_{};
  mutable std::mutex mutex_;
  mutable uint32_t config_[64] = {};
  Bar bars_[6];
  mutable uint64_t bar_value_[6] = {};
  mutable std::vector<Write> writes_;
  mutable uint32_t violations_ = 0;
};

}  // namespace drivertest
