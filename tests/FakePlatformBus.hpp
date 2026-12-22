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

// Host tests only: a platform bus that is a list of descriptions the test wrote, for tests that do not want a device tree.
#pragma once
#include <map>
#include <string>
#include <vector>
#include "Hardware/Driver/PlatformDevice.hpp"

namespace drivertest {

class FakePlatformBus final : public hardware::driver::IPlatformBus {
 public:
  using Device = hardware::driver::PlatformDevice;

  // Adds a device and returns its index. compatible_index is counted here as a device tree bus counts it.
  uint32_t add(const Device& device) {
    Device copy = device;
    copy.compatible_index = 0;
    for (const Device& other : devices_)
      copy.compatible_index += other.compatible_count != 0 && copy.compatible_count != 0 && other.compatible[0].equals(copy.compatible[0]);
    copy.node = static_cast<uint32_t>(devices_.size()) + 1;   // (which device a property belongs to)
    devices_.push_back(copy);
    return static_cast<uint32_t>(devices_.size() - 1);
  }
  // A raw property of device `index`, as property() returns it.
  void set_property(uint32_t index, const std::string& name, const std::vector<uint8_t>& value) { properties_[{index + 1, name}] = value; }
  Device& at(uint32_t index) { return devices_.at(index); }

  // --- Shorthands for building a description.
  static Device make(const char* name, const char* compatible) {
    Device d;
    d.name.assign(name);
    d.compatible[0].assign(compatible);
    d.compatible_count = 1;
    return d;
  }
  static void add_range(Device& d, const char* name, uint64_t base, uint64_t bytes) {
    hardware::driver::PlatformRange& r = d.ranges[d.range_count++];
    r.name.assign(name);
    r.base = base;
    r.bytes = bytes;
  }
  static void add_interrupt(Device& d, const char* name, uint32_t number, bool level = true, bool active_high = true) {
    hardware::driver::PlatformInterrupt& i = d.interrupts[d.interrupt_count++];
    i.name.assign(name);
    i.number = number;
    i.level = level;
    i.active_high = active_high;
  }
  static void add_reference(Device& d, hardware::driver::PlatformReferenceKind kind, const char* name, uint32_t provider, std::initializer_list<uint32_t> cells = {}) {
    hardware::driver::PlatformReference& r = d.references[d.reference_count++];
    r.kind = kind;
    r.name.assign(name);
    r.provider = provider;
    for (const uint32_t cell : cells)
      if (r.cell_count < 4) r.cells[r.cell_count++] = cell;
  }

  uint32_t device_count() const override { return static_cast<uint32_t>(devices_.size()); }
  const Device* device(uint32_t index) const override { return index < devices_.size() ? &devices_[index] : nullptr; }
  const Device* by_phandle(uint32_t phandle) const override {
    for (const Device& d : devices_)
      if (phandle != 0 && d.phandle == phandle) return &d;
    return nullptr;
  }
  bool property(const Device& device, StringView name, ConstByteView* out) const override {
    const auto found = properties_.find({device.node, std::string(name.data(), name.size())});
    if (found == properties_.end()) return false;
    *out = ConstByteView(found->second.data(), found->second.size());
    return true;
  }

 private:
  std::vector<Device> devices_;
  std::map<std::pair<uint32_t, std::string>, std::vector<uint8_t>> properties_;
};

}  // namespace drivertest
