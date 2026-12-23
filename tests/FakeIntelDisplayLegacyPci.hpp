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

// A PCI bus for the Intel legacy display tests: a list of functions with a configuration space each (dword-addressed, unset dwords
// read as 0, a missing function reads all-ones as on real hardware), and a log of configuration writes.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace intel_display_legacy_test {

class FakePci final : public hardware::IPciBus {
 public:
  struct Function {
    hardware::PciDeviceInfo info;
    std::map<uint16_t, uint32_t> config;
  };

  // Adds a function and returns its index.
  size_t add(uint8_t bus, uint8_t device, uint8_t function, uint16_t vendor, uint16_t device_id, uint8_t class_code, uint8_t subclass) {
    Function f{};
    f.info = {{bus, device, function}, vendor, device_id, class_code, subclass, 0};
    f.config[0x00] = uint32_t{device_id} << 16 | vendor;
    f.config[0x08] = uint32_t{class_code} << 24 | uint32_t{subclass} << 16;
    functions.push_back(f);
    return functions.size() - 1;
  }
  void set_config(uint8_t bus, uint8_t device, uint8_t function, uint16_t offset, uint32_t value) {
    Function* f = find({bus, device, function});
    if (f) f->config[offset & 0xFFFC] = value;
  }

  // --- IHardware / IBus
  const char* name() const override { return "fake-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(functions.size()); }

  // --- IPciBus
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index >= functions.size()) return false;
    *out = functions[index].info;
    return true;
  }
  uint32_t read32(hardware::PciAddress address, uint16_t offset) const override {
    ++reads;
    const Function* f = find(address);
    if (!f) return 0xFFFFFFFFu;
    const auto found = f->config.find(offset & 0xFFFC);
    return found == f->config.end() ? 0 : found->second;
  }
  void write32(hardware::PciAddress address, uint16_t offset, uint32_t value) const override {
    writes.push_back({address, offset, value});
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }

  struct ConfigWrite {
    hardware::PciAddress address;
    uint16_t offset;
    uint32_t value;
  };
  std::vector<Function> functions;
  mutable std::vector<ConfigWrite> writes;
  mutable uint64_t reads = 0;

 private:
  static bool same(hardware::PciAddress a, hardware::PciAddress b) { return a.bus == b.bus && a.device == b.device && a.function == b.function; }
  Function* find(hardware::PciAddress a) {
    for (Function& f : functions)
      if (same(f.info.address, a)) return &f;
    return nullptr;
  }
  const Function* find(hardware::PciAddress a) const {
    for (const Function& f : functions)
      if (same(f.info.address, a)) return &f;
    return nullptr;
  }
};

}  // namespace intel_display_legacy_test
