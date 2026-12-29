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

// Host tests only: the configuration space of one Xe-HPG / Xe-LPG PCI function, written from docs/Hardware/Intel/XeHPG.md 4.1 and the PCI
// specification (not from the driver).
//
// What it models: vendor/device ID, the command register (memory decoding, bus mastering), two 64-bit memory BARs (BAR 0 at 0x10, BAR 2 at
// 0x18, prefetchable) that answer a write of all-ones with their size mask, a power-management capability at 0x40 whose state field moves
// to D0 when written (or never, with `stuck_in_d3`), an MSI capability at 0x50 when `has_msi` is set (plain storage), and a log of every
// configuration write.
//
// Assumptions of this model: BAR sizes are powers of two; a write to the BAR while memory decoding is on is recorded as a violation (the
// PCI specification requires decoding off while sizing).
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace xehpgtest {

class FakeXeHpgPci final : public hardware::IPciBus {
 public:
  FakeXeHpgPci(uint16_t device_id, uint64_t bar0, uint64_t bar0_bytes, uint64_t bar2, uint64_t bar2_bytes) {
    config_[0x00] = 0x8086u | (uint32_t{device_id} << 16);
    config_[0x04] = 0x00100000u;   // status: capability list
    config_[0x08] = 0x03000000u;
    config_[0x34] = 0x40;
    config_[0x40] = 0x00030001u;   // PM capability, no next, version 3
    config_[0x44] = 0x00000003u;   // PMCSR: D3hot
    config_[0x50] = 0x00800005u;   // MSI capability (reported only with `has_msi`): 64-bit addresses, one vector
    bars_[0x10] = {bar0, bar0_bytes, false};
    bars_[0x18] = {bar2, bar2_bytes, true};
  }

  bool dead = false;
  bool stuck_in_d3 = false;
  bool bar2_32bit = false;
  bool bar2_not_prefetchable = false;
  bool has_msi = false;             // an MSI capability at 0x50 (4.2: whether the parts have one is open, 19)
  uint32_t violations = 0;
  std::vector<std::pair<uint16_t, uint32_t>> writes;

  uint32_t command() const { return config(0x04) & 0xFFFF; }
  uint32_t power_state() const { return config(0x44) & 3; }
  void set_power_state(uint32_t state) { config_[0x44] = (config_[0x44] & ~3u) | state; }

  // IHardware / IBus
  const char* name() const override { return "fake xehpg pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = {{0, 2, 0}, 0x8086, static_cast<uint16_t>(config(0) >> 16), 0x03, 0x00, 0x00};
    return true;
  }

  uint32_t read32(hardware::PciAddress, uint16_t offset) const override {
    if (dead) return 0xFFFFFFFFu;
    for (const auto& [base, bar] : bars_) {
      if (offset == base) return bar_low(base, bar);
      if (offset == base + 4) return bar_high(bar);
    }
    return config(offset);
  }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    auto* self = const_cast<FakeXeHpgPci*>(this);   // test model: the interface is const, the model has state
    self->writes.push_back({offset, value});
    if (dead) return;
    for (auto& [base, bar] : self->bars_) {
      if (offset == base || offset == base + 4) {
        if ((self->config_[0x04] & 2) != 0) ++self->violations;
        if (value == 0xFFFFFFFFu) {
          (offset == base ? bar.sizing_low : bar.sizing_high) = true;
        } else {
          (offset == base ? bar.sizing_low : bar.sizing_high) = false;
          if (offset == base) bar.base = (bar.base & ~0xFFFFFFFFull) | (value & ~0xFu);
          else bar.base = (bar.base & 0xFFFFFFFFull) | (uint64_t{value} << 32);
        }
        return;
      }
    }
    if (offset == 0x04) {
      self->config_[0x04] = (self->config_[0x04] & 0xFFFF0000u) | (value & 0xFFFFu);
      return;
    }
    if (offset == 0x44) {
      uint32_t state = value & 3;
      if (stuck_in_d3) state = self->config_[0x44] & 3;
      self->config_[0x44] = (value & ~3u & ~(1u << 15)) | state;
      return;
    }
    self->config_[offset] = value;
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t index) const override {
    auto it = bars_.find(static_cast<uint16_t>(0x10 + 4 * index));
    return it == bars_.end() ? 0 : it->second.base;
  }
  uint16_t find_capability(hardware::PciAddress, uint8_t id) const override {
    if (dead) return 0;
    if (id == 1) return 0x40;
    return id == 5 && has_msi ? 0x50 : 0;
  }
  bool msi_enabled() const { return (config(0x50) >> 16) & 1u; }
  uint32_t msi_address_low() const { return config(0x54); }
  uint32_t msi_data() const { return config(0x5c); }

 private:
  struct Bar {
    uint64_t base, bytes;
    bool prefetchable;
    bool sizing_low = false, sizing_high = false;
  };
  uint32_t config(uint16_t offset) const {
    auto it = config_.find(offset);
    return it == config_.end() ? 0 : it->second;
  }
  uint32_t bar_low(uint16_t base, const Bar& bar) const {
    const bool is64 = !(base == 0x18 && bar2_32bit);
    const bool prefetch = bar.prefetchable && !(base == 0x18 && bar2_not_prefetchable);
    const uint32_t flags = (is64 ? 4u : 0u) | (prefetch ? 8u : 0u);
    if (bar.sizing_low) return (static_cast<uint32_t>(~(bar.bytes - 1)) & ~0xFu) | flags;
    return static_cast<uint32_t>(bar.base) | flags;
  }
  uint32_t bar_high(const Bar& bar) const {
    if (bar.sizing_high) return static_cast<uint32_t>(~(bar.bytes - 1) >> 32);
    return static_cast<uint32_t>(bar.base >> 32);
  }
  std::map<uint16_t, uint32_t> config_;
  std::map<uint16_t, Bar> bars_;
};

}  // namespace xehpgtest
