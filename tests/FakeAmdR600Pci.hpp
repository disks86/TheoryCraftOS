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

// A PCI bus with one R600/R700 function for the registration tests of the R600/R700 unit (docs/Hardware/AMD/R600R700.md 1.2, 4): the
// id dword, the class dword, the subsystem ids at 0x2C, a capability list (AGP 0x02, PCI Express 0x10), the memory BARs, and a count of
// configuration writes (the probe must make none) and of accesses to other functions. Capability registers (0x40 and up) keep what is
// written, so an MSI capability (PciMsi) reads back its message and enable bit. It also lends the register model of BAR 2 to
// the unit through IRegisterSpaceSource, so the unit is driven through the registry as on the machine (DriverArchitecture.md 3.14).
#pragma once
#include <stdint.h>
#include <mutex>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"

namespace drivertest {

class FakeAmdR600Pci final : public hardware::IPciBus, public hardware::driver::IRegisterSpaceSource {
 public:
  FakeAmdR600Pci(uint16_t device_id, uint8_t subclass = 0x00, hardware::PciAddress address = {1, 0, 0}) : address_(address) {
    config_[0] = 0x1002u | (uint32_t{device_id} << 16);
    config_[2] = 0x03000000u | (uint32_t{subclass} << 16);
    config_[0x2C >> 2] = 0x0B001043u;   // subsystem vendor 0x1043, device 0x0B00
    info_ = {address, 0x1002, device_id, 0x03, subclass, 0x00};
  }

  void set_bar(uint8_t index, uint64_t base) { if (index < 6) bars_[index] = base; }
  // BAR `index` as a sized memory BAR in configuration space (64-bit: it takes index + 1 too): the base dword(s) read back, an all-ones
  // write reads back the size mask until the base is written again (PCI 3.0 6.2.5.1). Without it the BAR registers read 0.
  void set_bar_size(uint8_t index, uint64_t bytes, bool is64 = true) {
    std::lock_guard<std::mutex> g(lock_);
    if (index >= 6 || (is64 && index >= 5)) return;
    sized_[index] = {bytes, is64, false};
    config_[(0x10 >> 2) + index] = static_cast<uint32_t>(bars_[index]) | (is64 ? 0x4u : 0u) | 0x8u;
    if (is64) config_[(0x10 >> 2) + index + 1] = static_cast<uint32_t>(bars_[index] >> 32);
  }
  void set_command(uint16_t command) {
    std::lock_guard<std::mutex> g(lock_);
    config_[1] = (config_[1] & 0xFFFF0000u) | command;
  }
  // A configuration dword set directly (no write counted): capability fields such as the MSI message control.
  void poke(uint16_t offset, uint32_t value) {
    std::lock_guard<std::mutex> g(lock_);
    if (offset <= 0xFC && (offset & 3) == 0) config_[offset >> 2] = value;
  }
  uint16_t command() const { std::lock_guard<std::mutex> g(lock_); return static_cast<uint16_t>(config_[1]); }
  // Memory decoding was off at some point (the BAR probe).
  bool decode_was_off() const { std::lock_guard<std::mutex> g(lock_); return decode_off_; }
  // A capability (id) at `offset` (0x40..0xF8), chained after the previous one.
  void add_capability(uint8_t id, uint16_t offset) {
    config_[1] |= 1u << 20;
    if (last_cap_ == 0) {
      config_[0x34 >> 2] = offset;
    } else {
      config_[last_cap_ >> 2] = (config_[last_cap_ >> 2] & ~0xFF00u) | (uint32_t{offset} << 8);
    }
    config_[offset >> 2] = (config_[offset >> 2] & ~0xFFFFu) | id;
    last_cap_ = offset;
  }
  // The window lent for [base, base + bytes) of BAR 2 (null: none, the unit must map it itself and, with no mapper, fails).
  void lend(uint64_t base, hardware::driver::IRegisterSpace* space) {
    lent_base_ = base;
    lent_ = space;
  }
  const hardware::PciDeviceInfo& info() const { return info_; }
  uint32_t config_writes() const { std::lock_guard<std::mutex> g(lock_); return writes_; }
  uint32_t foreign_accesses() const { std::lock_guard<std::mutex> g(lock_); return foreign_; }
  uint32_t opens() const { std::lock_guard<std::mutex> g(lock_); return opens_; }

  // --- IPciBus
  const char* name() const override { return "fake-amd-r600-pci"; }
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
    if (!mine(address) || (offset & 3u) != 0 || offset > 0xFC) {
      ++foreign_;
      return 0xFFFFFFFFu;
    }
    return config_[offset >> 2];
  }
  void write32(hardware::PciAddress address, uint16_t offset, uint32_t value) const override {
    std::lock_guard<std::mutex> g(lock_);
    if (!mine(address)) {
      ++foreign_;
      ++writes_;
      return;
    }
    ++writes_;
    if (offset == 0x04) {
      config_[1] = (config_[1] & 0xFFFF0000u) | (value & 0xFFFFu);
      if ((value & 0x2u) == 0) decode_off_ = true;
      return;
    }
    if (offset >= 0x40 && offset <= 0xFC && (offset & 3) == 0) {
      config_[offset >> 2] = value;
      return;
    }
    if (offset < 0x10 || offset >= 0x28 || (offset & 3) != 0) return;
    const uint32_t reg = (offset - 0x10) / 4;
    for (uint32_t i = 0; i < 6; ++i) {
      const Sized& b = sized_[i];
      if (b.bytes == 0) continue;
      const uint64_t mask = ~(b.bytes - 1);
      if (reg == i) {
        config_[(0x10 >> 2) + i] = value == 0xFFFFFFFFu ? (static_cast<uint32_t>(mask) & ~0xFu) | (b.is64 ? 0x4u : 0u) | 0x8u : value;
      } else if (b.is64 && reg == i + 1) {
        config_[(0x10 >> 2) + i + 1] = value == 0xFFFFFFFFu ? static_cast<uint32_t>(mask >> 32) : value;
      }
    }
  }
  uint64_t memory_bar(hardware::PciAddress address, uint8_t index) const override {
    return mine(address) && index < 6 ? bars_[index] : 0;
  }
  uint16_t find_capability(hardware::PciAddress address, uint8_t id) const override {
    if (!mine(address) || (config_[1] & (1u << 20)) == 0) return 0;
    uint16_t at = static_cast<uint16_t>(config_[0x34 >> 2] & 0xFCu);
    for (uint32_t hops = 0; at != 0 && hops < 48; ++hops) {
      const uint32_t header = config_[at >> 2];
      if ((header & 0xFFu) == id) return at;
      at = static_cast<uint16_t>((header >> 8) & 0xFCu);
    }
    return 0;
  }

  // --- IRegisterSpaceSource
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    std::lock_guard<std::mutex> g(lock_);
    ++opens_;
    if (!lent_ || physical != lent_base_ || bytes > lent_->length()) return nullptr;
    return lent_;
  }

 private:
  bool mine(hardware::PciAddress a) const { return a.bus == address_.bus && a.device == address_.device && a.function == address_.function; }

  hardware::PciAddress address_;
  hardware::PciDeviceInfo info_{};
  mutable uint32_t config_[64] = {};
  uint64_t bars_[6] = {};
  struct Sized {
    uint64_t bytes = 0;
    bool is64 = false;
    bool unused = false;
  };
  Sized sized_[6];
  mutable bool decode_off_ = false;
  uint16_t last_cap_ = 0;
  uint64_t lent_base_ = 0;
  hardware::driver::IRegisterSpace* lent_ = nullptr;
  mutable std::mutex lock_;
  mutable uint32_t writes_ = 0, foreign_ = 0;
  uint32_t opens_ = 0;
};

}  // namespace drivertest
