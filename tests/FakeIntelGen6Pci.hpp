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
// A PCI bus with the Sandy Bridge graphics function at 00:02.0 (docs/Hardware/Intel/Gen6SandyBridge.md sections 1 and 4): a 256-byte
// configuration space that keeps what is written, the read-only ID dword, write-one-to-clear status bits, two sizeable memory BARs (BAR 0
// 64-bit non-prefetchable, BAR 2 64-bit prefetchable: a write of ones reads back the size mask), an MSI capability at 0x90, and a log of
// every configuration write in order.
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace drivertest {

class FakeIntelGen6Pci final : public hardware::IPciBus {
 public:
  struct ConfigWrite {
    uint16_t offset;
    uint32_t value;
  };
  static constexpr uint16_t kMsi = 0x90;

  FakeIntelGen6Pci(uint16_t device_id, uint8_t revision, uint64_t bar0, uint64_t bar0_bytes, uint64_t bar2, uint64_t bar2_bytes,
                   hardware::PciAddress address = {0, 2, 0})
      : address_(address), bar_bytes_{bar0_bytes, 0, bar2_bytes, 0, 0, 0} {
    config_[0] = 0x8086u | (uint32_t{device_id} << 16);
    config_[2] = 0x03000000u | revision;
    config_[1] = 1u << 20;                      // status: capability list
    config_[0x34 >> 2] = kMsi;
    config_[kMsi >> 2] = 0x05u | (1u << 23);    // MSI, no next, 64-bit capable
    config_[4] = static_cast<uint32_t>(bar0) | 0x4u;
    config_[5] = static_cast<uint32_t>(bar0 >> 32);
    config_[6] = static_cast<uint32_t>(bar2) | 0xCu;
    config_[7] = static_cast<uint32_t>(bar2 >> 32);
    info_ = {address, 0x8086, device_id, 0x03, 0x00, 0x00};
  }

  // --- set-up and inspection
  void set_dword(uint16_t offset, uint32_t value) { std::lock_guard<std::mutex> g(lock_); config_[(offset & 0xFFu) >> 2] = value; }
  uint32_t dword(uint16_t offset) const { std::lock_guard<std::mutex> g(lock_); return config_[(offset & 0xFFu) >> 2]; }
  uint16_t command() const { return static_cast<uint16_t>(dword(0x04)); }
  bool msi_enabled() const { return ((dword(kMsi) >> 16) & 1u) != 0; }
  std::vector<ConfigWrite> writes() const { std::lock_guard<std::mutex> g(lock_); return writes_; }
  void clear_writes() { std::lock_guard<std::mutex> g(lock_); writes_.clear(); }
  void set_dead(bool dead) { std::lock_guard<std::mutex> g(lock_); dead_ = dead; }
  void drop_msi() { std::lock_guard<std::mutex> g(lock_); config_[1] &= ~(1u << 20); }

  // --- IPciBus
  const char* name() const override { return "fake-intel-gen6-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info_;
    return true;
  }
  uint32_t read32(hardware::PciAddress address, uint16_t offset) const override {
    std::lock_guard<std::mutex> g(lock_);
    if (dead_ || !mine(address) || (offset & 3u) != 0 || offset > 0xFC) return 0xFFFFFFFFu;
    return config_[offset >> 2];
  }
  void write32(hardware::PciAddress address, uint16_t offset, uint32_t value) const override {
    std::lock_guard<std::mutex> g(lock_);
    if (dead_ || !mine(address) || (offset & 3u) != 0 || offset > 0xFC) return;
    writes_.push_back({offset, value});
    const uint32_t index = offset >> 2;
    if (index == 0 || index == 2) return;   // IDs, class and revision: read-only
    if (index == 1) {
      const uint32_t status = (config_[1] >> 16) & ~(value >> 16);
      config_[1] = (status << 16) | (value & 0xFFFFu);
      return;
    }
    if (index >= 4 && index <= 9) {
      // A 64-bit BAR pair: the low dword keeps its type bits, the size mask decides which address bits stick.
      const uint32_t bar = (index - 4) & ~1u;
      const uint64_t bytes = bar_bytes_[bar];
      const uint64_t mask = bytes ? ~(bytes - 1u) : 0;
      if (((index - 4) & 1u) == 0) {
        config_[index] = (value & static_cast<uint32_t>(mask) & ~0xFu) | (config_[index] & 0xFu);
      } else {
        config_[index] = value & static_cast<uint32_t>(mask >> 32);
      }
      return;
    }
    config_[index] = value;
  }
  uint64_t memory_bar(hardware::PciAddress address, uint8_t index) const override {
    std::lock_guard<std::mutex> g(lock_);
    if (!mine(address) || index > 4) return 0;
    return (uint64_t{config_[5 + index]} << 32) | (config_[4 + index] & ~0xFu);
  }
  uint16_t find_capability(hardware::PciAddress address, uint8_t id) const override {
    std::lock_guard<std::mutex> g(lock_);
    if (dead_ || !mine(address) || (config_[1] & (1u << 20)) == 0) return 0;
    uint16_t at = static_cast<uint16_t>(config_[0x34 >> 2] & 0xFCu);
    for (uint32_t hops = 0; at != 0 && hops < 48; ++hops) {
      const uint32_t header = config_[at >> 2];
      if ((header & 0xFFu) == id) return at;
      at = static_cast<uint16_t>((header >> 8) & 0xFCu);
    }
    return 0;
  }

 private:
  bool mine(hardware::PciAddress a) const { return a.bus == address_.bus && a.device == address_.device && a.function == address_.function; }

  hardware::PciAddress address_;
  hardware::PciDeviceInfo info_{};
  uint64_t bar_bytes_[6];
  mutable std::mutex lock_;
  mutable uint32_t config_[64] = {};
  mutable std::vector<ConfigWrite> writes_;
  bool dead_ = false;
};

}  // namespace drivertest
