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

// A PCI bus with one function: an R300-R500 Radeon (or any device) with a 256-byte configuration space that keeps what is written,
// the read-only ID dword, the status half of the command dword as write-one-to-clear, a capability list, memory BARs, and a log of
// every configuration write (offset, value) in order. An optional observer sees each write (a board harness uses it to tell its
// register model that bus mastering changed).
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace drivertest {

class FakeAmdR300Pci final : public hardware::IPciBus {
 public:
  struct ConfigWrite {
    uint16_t offset;
    uint32_t value;
  };

  FakeAmdR300Pci(uint16_t device_id, hardware::PciAddress address = {1, 0, 0}) : address_(address) {
    config_[0] = 0x1002u | (uint32_t{device_id} << 16);
    config_[2] = 0x03000000u;   // display controller, VGA
    info_ = {address, 0x1002, device_id, 0x03, 0x00, 0x00};
  }

  // --- set-up
  void set_dword(uint16_t offset, uint32_t value) { std::lock_guard<std::mutex> g(lock_); config_[(offset & 0xFFu) >> 2] = value; }
  uint32_t dword(uint16_t offset) const { std::lock_guard<std::mutex> g(lock_); return config_[(offset & 0xFFu) >> 2]; }
  void set_bar(uint8_t index, uint64_t base) { std::lock_guard<std::mutex> g(lock_); if (index < 6) bars_[index] = base; }
  // A 32-bit memory BAR that answers the size probe: the base register keeps only the address bits above the size, and the low
  // flag bits (3: prefetchable, 2:1 type 0, 0: memory) are read-only.
  void set_sized_bar(uint8_t index, uint32_t base, uint32_t bytes, bool prefetchable) {
    std::lock_guard<std::mutex> g(lock_);
    if (index >= 6 || bytes == 0 || (bytes & (bytes - 1)) != 0) return;
    bars_[index] = base;
    bar_bytes_[index] = bytes;
    sized_ = true;
    bar_flags_[index] = prefetchable ? 0x8u : 0u;
    config_[4 + index] = (base & ~(bytes - 1)) | bar_flags_[index];
  }
  // The expansion ROM base register (0x30): address bits above the size, bit 0 the decode enable.
  void set_rom(uint32_t base, uint32_t bytes) {
    std::lock_guard<std::mutex> g(lock_);
    rom_bytes_ = bytes;
    config_[0x30 >> 2] = base & ~(bytes - 1) & 0xFFFFF800u;
  }
  bool rom_decoding() const { return (dword(0x30) & 1u) != 0; }
  uint32_t config_write_count() const { std::lock_guard<std::mutex> g(lock_); return static_cast<uint32_t>(writes_.size()); }
  // Adds a capability (id) at `offset` (dword aligned, 0x40..0xF8), chained after the previous one.
  void add_capability(uint8_t id, uint16_t offset) {
    std::lock_guard<std::mutex> g(lock_);
    config_[1] |= 1u << 20;   // status: capability list
    if (last_cap_ == 0) {
      config_[0x34 >> 2] = offset;
    } else {
      config_[last_cap_ >> 2] = (config_[last_cap_ >> 2] & ~0xFF00u) | (uint32_t{offset} << 8);
    }
    config_[offset >> 2] = (config_[offset >> 2] & ~0xFFFFu) | id;
    last_cap_ = offset;
  }
  void on_write(std::function<void(uint16_t offset, uint32_t value)> observer) { std::lock_guard<std::mutex> g(lock_); observer_ = std::move(observer); }
  std::vector<ConfigWrite> writes() const { std::lock_guard<std::mutex> g(lock_); return writes_; }
  void clear_writes() { std::lock_guard<std::mutex> g(lock_); writes_.clear(); }
  bool bus_master() const { return (dword(0x04) & 4u) != 0; }
  uint32_t foreign_accesses() const { std::lock_guard<std::mutex> g(lock_); return foreign_; }

  // --- IPciBus
  const char* name() const override { return "fake-amd-r300-pci"; }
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
    if (!mine(address) || (offset & 3u) != 0 || offset > 0xFC) { ++foreign_; return 0xFFFFFFFFu; }
    return config_[offset >> 2];
  }
  void write32(hardware::PciAddress address, uint16_t offset, uint32_t value) const override {
    std::function<void(uint16_t, uint32_t)> observer;
    {
      std::lock_guard<std::mutex> g(lock_);
      if (!mine(address) || (offset & 3u) != 0 || offset > 0xFC) { ++foreign_; return; }
      writes_.push_back({offset, value});
      const uint32_t index = offset >> 2;
      if (index == 0) return;   // IDs: read-only
      if (index >= 4 && index < 10 && bar_bytes_[index - 4] != 0) {
        config_[index] = (value & ~(bar_bytes_[index - 4] - 1) & ~0xFu) | bar_flags_[index - 4];
      } else if (index >= 4 && index < 10 && sized_ && config_[index] == 0) {
        // On a board with sized BARs, one that is not implemented is hard-wired to zero (PCI 6.2.5.1).
      } else if (index == (0x30 >> 2) && rom_bytes_ != 0) {
        config_[index] = (value & ~(rom_bytes_ - 1) & 0xFFFFF800u) | (value & 1u);
      } else if (index == 1) {
        const uint32_t status = (config_[1] >> 16) & ~(value >> 16);   // write-one-to-clear
        config_[1] = (status << 16) | (value & 0xFFFFu);
      } else {
        config_[index] = value;
      }
      observer = observer_;
    }
    if (observer) observer(offset, value);
  }
  uint64_t memory_bar(hardware::PciAddress address, uint8_t index) const override {
    std::lock_guard<std::mutex> g(lock_);
    return mine(address) && index < 6 ? bars_[index] : 0;
  }
  uint16_t find_capability(hardware::PciAddress address, uint8_t id) const override {
    std::lock_guard<std::mutex> g(lock_);
    if (!mine(address) || (config_[1] & (1u << 20)) == 0) return 0;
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
  mutable std::mutex lock_;
  mutable uint32_t config_[64] = {};
  mutable std::vector<ConfigWrite> writes_;
  mutable uint32_t foreign_ = 0;
  uint64_t bars_[6] = {};
  uint32_t bar_bytes_[6] = {};
  bool sized_ = false;
  uint32_t bar_flags_[6] = {};
  uint32_t rom_bytes_ = 0;
  uint16_t last_cap_ = 0;
  std::function<void(uint16_t, uint32_t)> observer_;
};

}  // namespace drivertest
