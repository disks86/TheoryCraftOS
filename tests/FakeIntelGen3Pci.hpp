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

// A PCI bus for the Gen3 unit's tests, written from PCI configuration-space rules (docs/Hardware/Intel/Gen3.md section 4): functions
// with a 256-byte configuration space each, memory BARs that answer the all-ones sizing write with their size mask, and a log of the
// 32-bit writes. A function that is not present reads all-ones.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace drivertest {

class FakeIntelGen3Pci final : public hardware::IPciBus {
 public:
  struct Function {
    hardware::PciDeviceInfo info{};
    uint8_t config[256] = {};
    uint64_t bar_size[6] = {};   // 0: unimplemented; a 64-bit BAR keeps its size at the low index
    bool present = true;
  };
  struct Write32 {
    hardware::PciAddress address;
    uint16_t offset;
    uint32_t value;
  };

  mutable std::vector<Function> functions;
  mutable std::vector<Write32> log;
  // Called after a 32-bit configuration write was stored (a register with side effects: GDRST).
  std::function<void(Function&, uint16_t offset, uint32_t value)> after_write;

  Function& add(uint8_t device, uint8_t function, uint16_t vendor, uint16_t device_id, uint8_t class_code = 0x03) {
    Function f;
    f.info = {{0, device, function}, vendor, device_id, class_code, 0, 0};
    set32(f, 0, uint32_t{vendor} | (uint32_t{device_id} << 16));
    set32(f, 8, uint32_t{class_code} << 24);
    functions.push_back(f);
    return functions.back();
  }
  // A memory BAR: `wide` makes it 64 bits (index and index + 1).
  static void memory_bar(Function& f, uint8_t index, uint64_t base, uint64_t size, bool wide = false) {
    f.bar_size[index] = size;
    set32(f, static_cast<uint16_t>(0x10 + 4 * index), static_cast<uint32_t>(base) | (wide ? 4u : 0u));
    if (wide) set32(f, static_cast<uint16_t>(0x14 + 4 * index), static_cast<uint32_t>(base >> 32));
  }
  static void io_bar(Function& f, uint8_t index, uint32_t port) { set32(f, static_cast<uint16_t>(0x10 + 4 * index), port | 1u); }
  static void set32(Function& f, uint16_t offset, uint32_t value) { memcpy(f.config + offset, &value, 4); }
  static uint32_t get32(const Function& f, uint16_t offset) {
    uint32_t value = 0;
    memcpy(&value, f.config + offset, 4);
    return value;
  }
  Function* find(hardware::PciAddress a) const {
    for (Function& f : functions)
      if (f.info.address.bus == a.bus && f.info.address.device == a.device && f.info.address.function == a.function) return &f;
    return nullptr;
  }

  // --- IBus / IPciBus
  const char* name() const override { return "fake-gen3-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(functions.size()); }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index >= functions.size()) return false;
    *out = functions[index].info;
    return true;
  }
  uint32_t read32(hardware::PciAddress a, uint16_t offset) const override {
    const Function* f = find(a);
    if (!f || !f->present || offset > 252 || (offset & 3)) return 0xFFFFFFFFu;
    return get32(*f, offset);
  }
  void write32(hardware::PciAddress a, uint16_t offset, uint32_t value) const override {
    log.push_back({a, offset, value});
    Function* f = find(a);
    if (!f || !f->present || offset > 252 || (offset & 3)) return;
    if (offset >= 0x10 && offset < 0x28) {
      const uint32_t index = (offset - 0x10) / 4;
      // The high half of a 64-bit BAR: its size mask lives with the low index.
      const bool high = index > 0 && f->bar_size[index - 1] != 0 && (get32(*f, static_cast<uint16_t>(offset - 4)) & 6u) == 4u;
      if (high) {
        const uint64_t mask = ~(f->bar_size[index - 1] - 1);
        set32(*f, offset, value & static_cast<uint32_t>(mask >> 32));
        return;
      }
      const uint32_t old = get32(*f, offset);
      if (old & 1u) return;   // I/O BARs: not modelled beyond their type bit
      const uint64_t size = f->bar_size[index];
      const uint32_t mask = size == 0 ? 0 : static_cast<uint32_t>(~(size - 1));
      set32(*f, offset, (value & mask & ~0xFu) | (old & 0xFu & (size ? 0xFu : 0u)));
      return;
    }
    set32(*f, offset, value);
    if (after_write) after_write(*f, offset, value);
  }
  uint64_t memory_bar(hardware::PciAddress a, uint8_t index) const override {
    const Function* f = find(a);
    if (!f || index > 5) return 0;
    const uint32_t low = get32(*f, static_cast<uint16_t>(0x10 + 4 * index));
    if (low & 1u) return 0;
    uint64_t base = low & ~uint32_t{0xF};
    if ((low & 6u) == 4u && index < 5) base |= uint64_t{get32(*f, static_cast<uint16_t>(0x14 + 4 * index))} << 32;
    return base;
  }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }
};

}  // namespace drivertest
