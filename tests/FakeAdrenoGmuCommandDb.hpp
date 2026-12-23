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

// An RPMh command database for the Adreno GMU unit's tests: named resources with an address and auxiliary data in the layouts of
// docs/Hardware/Qualcomm/AdrenoGmu.md sections 15.1 (ARC: 16-bit LE corners, zero padded) and 15.2 (BCM: unit LE32, width LE16, VCD, reserved).
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"

namespace drivertest {

class FakeAdrenoGmuCommandDb final : public hardware::adreno_gmu::IAdrenoGmuCommandDb {
 public:
  struct Resource {
    uint32_t address = 0;
    std::vector<uint8_t> aux;
  };

  // An ARC rail: `levels` padded with zeros to `padded_to` entries.
  void add_rail(const std::string& name, uint32_t address, std::vector<uint16_t> levels, uint32_t padded_to = 16) {
    Resource r{address, {}};
    while (levels.size() < padded_to) levels.push_back(0);
    for (uint16_t level : levels) r.aux.push_back(level & 0xff), r.aux.push_back(level >> 8);
    resources[name] = r;
  }
  void add_bcm(const std::string& name, uint32_t address, uint32_t unit, uint16_t width, uint8_t vcd) {
    Resource r{address, {}};
    for (int i = 0; i < 4; ++i) r.aux.push_back(static_cast<uint8_t>(unit >> (8 * i)));
    r.aux.push_back(width & 0xff), r.aux.push_back(width >> 8);
    r.aux.push_back(vcd), r.aux.push_back(0);
    resources[name] = r;
  }
  void add_raw(const std::string& name, uint32_t address, std::vector<uint8_t> aux) { resources[name] = Resource{address, std::move(aux)}; }

  bool aux_data(StringView resource, ConstByteView* out) override {
    const auto found = resources.find(std::string(resource.data(), resource.size()));
    ++lookups;
    if (found == resources.end()) return false;
    *out = ConstByteView(found->second.aux.data(), found->second.aux.size());
    return true;
  }
  uint32_t address(StringView resource) override {
    const auto found = resources.find(std::string(resource.data(), resource.size()));
    ++lookups;
    return found == resources.end() ? 0 : found->second.address;
  }

  std::map<std::string, Resource> resources;
  uint32_t lookups = 0;
};

}  // namespace drivertest
