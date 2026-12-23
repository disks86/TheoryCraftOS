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

// A PCI bus for the Nv30 host tests: a host bridge and the GPU, configuration dwords per function, BARs that answer the sizing protocol.
#pragma once
#include <stdint.h>
#include <map>
#include <utility>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace nv30test {

using hardware::IPciBus;
using hardware::PciAddress;
using hardware::PciDeviceInfo;

// A PCI bus of a host bridge and the GPU. Configuration dwords are kept per function; BARs answer the sizing protocol with their size
// mask; the AGP capability (id 2) is at 0x44 when asked for. Assumptions: writes to the status half of 0x04 are ignored; BAR low bits
// (type, prefetch) are read-only.
class FakePci final : public IPciBus {
 public:
  struct Function {
    PciDeviceInfo info{};
    mutable std::map<uint16_t, uint32_t> config;
    uint64_t bar_size[6] = {};
    uint32_t bar_flags[6] = {};
    bool agp = false;
    bool pcie = false;   // a PCI Express capability (id 0x10) at 0x60
    mutable std::vector<std::pair<uint16_t, uint32_t>> writes;
  };
  std::vector<Function> functions;

  Function& add(uint8_t bus, uint16_t vendor, uint16_t device, uint8_t cls, uint8_t sub) {
    Function f;
    f.info = {{bus, 0, 0}, vendor, device, cls, sub, 0};
    functions.push_back(f);
    return functions.back();
  }
  void set_bar(Function& f, uint8_t index, uint64_t base, uint64_t size, uint32_t flags) {
    f.bar_size[index] = size;
    f.bar_flags[index] = flags;
    f.config[0x10 + 4 * index] = static_cast<uint32_t>(base) | flags;
    if ((flags & 6u) == 4u) {
      f.bar_size[index + 1] = size;
      f.bar_flags[index + 1] = 0xffffffffu;   // upper half
      f.config[0x10 + 4 * (index + 1)] = static_cast<uint32_t>(base >> 32);
    }
  }
  const char* name() const override { return "fake-nv30-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(functions.size()); }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index >= functions.size()) return false;
    *out = functions[index].info;
    return true;
  }
  const Function* find(PciAddress a) const {
    for (const Function& f : functions)
      if (f.info.address.bus == a.bus && f.info.address.device == a.device) return &f;
    return nullptr;
  }
  uint32_t read32(PciAddress a, uint16_t offset) const override {
    const Function* f = find(a);
    if (!f) return 0xffffffffu;
    const auto it = f->config.find(offset);
    return it == f->config.end() ? 0 : it->second;
  }
  void write32(PciAddress a, uint16_t offset, uint32_t value) const override {
    const Function* f = find(a);
    if (!f) return;
    f->writes.push_back({offset, value});
    if (offset >= 0x10 && offset < 0x28) {
      const uint32_t index = (offset - 0x10) / 4;
      if (f->bar_flags[index] == 0xffffffffu) {   // upper half of a 64-bit BAR
        const uint64_t mask = ~(f->bar_size[index] - 1);
        f->config[offset] = value == 0xffffffffu ? static_cast<uint32_t>(mask >> 32) : value;
        return;
      }
      if (f->bar_size[index] == 0) {
        f->config[offset] = 0;
        return;
      }
      const uint32_t mask = static_cast<uint32_t>(~(f->bar_size[index] - 1));
      f->config[offset] = (value == 0xffffffffu ? mask : (value & mask)) | f->bar_flags[index];
      return;
    }
    if (offset == 0x04) value &= 0xffff;
    f->config[offset] = value;
  }
  uint64_t memory_bar(PciAddress a, uint8_t index) const override { return read32(a, 0x10 + 4 * index) & ~0xfu; }
  uint16_t find_capability(PciAddress a, uint8_t id) const override {
    const Function* f = find(a);
    if (!f) return 0;
    if (id == 2 && f->agp) return 0x44;
    return id == 0x10 && f->pcie ? 0x60 : 0;
  }
};

}  // namespace nv30test
