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

// A model of the GMU's private address space for the Adreno GMU unit's tests (docs/Hardware/Qualcomm/AdrenoGmu.md section 9.1): every
// mapping is host memory at a GMU address. The model checks what an IOMMU would refuse (unaligned or wrapping ranges, a range mapped twice,
// unmapping something never mapped) and records each violation; it can fail the n-th map() to test the unit's undo paths, and reads GMU
// addresses back so a test can see what the firmware would see.
//
// Assumptions of this model: 32-bit GMU addresses; 4 KiB pages; memory is zeroed when mapped (as IAdrenoGmuMemory promises).
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMemory.hpp"

namespace drivertest {

class FakeAdrenoGmuMemory final : public hardware::adreno_gmu::IAdrenoGmuMemory {
 public:
  struct Region {
    uint32_t bytes = 0;
    Access access = Access::WriteCombined;
    std::vector<uint8_t> memory;
  };

  bool map(uint32_t gmu_address, uint32_t bytes, Access access, Mapping* out) override {
    ++map_calls;
    if (fail_at >= 0 && map_calls - 1 == static_cast<uint32_t>(fail_at)) return false;
    if (bytes == 0 || (gmu_address & 0xfff) || (bytes & 0xfff) || uint64_t{gmu_address} + bytes > (uint64_t{1} << 32)) {
      violations.push_back("bad range " + std::to_string(gmu_address) + "+" + std::to_string(bytes));
      return false;
    }
    for (const auto& [start, region] : regions) {
      if (uint64_t{gmu_address} < uint64_t{start} + region.bytes && uint64_t{start} < uint64_t{gmu_address} + bytes) {
        violations.push_back("overlapping map at " + std::to_string(gmu_address));
        return false;
      }
    }
    Region region;
    region.bytes = bytes;
    region.access = access;
    region.memory.assign(bytes, 0);
    out->host = ByteView(region.memory.data(), bytes);
    out->gmu_address = gmu_address;
    out->bytes = bytes;
    regions[gmu_address] = std::move(region);
    order.push_back(gmu_address);
    return true;
  }

  void unmap(const Mapping& mapping) override {
    const auto found = regions.find(mapping.gmu_address);
    if (found == regions.end() || found->second.bytes != mapping.bytes || found->second.memory.data() != mapping.host.data()) {
      violations.push_back("unmap of something not mapped at " + std::to_string(mapping.gmu_address));
      return;
    }
    regions.erase(found);
    ++unmaps;
  }

  // The byte at a GMU address, or -1 when nothing is mapped there.
  int byte_at(uint32_t gmu_address) const {
    for (const auto& [start, region] : regions) {
      if (gmu_address >= start && gmu_address - start < region.bytes) return region.memory[gmu_address - start];
    }
    return -1;
  }
  uint32_t word_at(uint32_t gmu_address) const {
    uint32_t value = 0;
    for (int i = 3; i >= 0; --i) value = (value << 8) | static_cast<uint32_t>(byte_at(gmu_address + i) & 0xff);
    return value;
  }
  const Region* region(uint32_t gmu_address) const {
    const auto found = regions.find(gmu_address);
    return found == regions.end() ? nullptr : &found->second;
  }

  std::map<uint32_t, Region> regions;
  std::vector<uint32_t> order;   // GMU addresses in the order they were mapped
  std::vector<std::string> violations;
  uint32_t map_calls = 0, unmaps = 0;
  int fail_at = -1;              // the 0-based map() call that fails
};

}  // namespace drivertest
