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

// A GPU address space for the A5xx unit's host tests: hands out addresses from 16 MiB up (section 9 of docs/Hardware/Qualcomm/AdrenoA5xx.md),
// remembers every mapping with its flags, and lets a device model reach the memory behind a GPU address. No page tables: the tables
// themselves are adreno_cs's and tested there.
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxMemory.hpp"

namespace drivertest {

// What a device model sees of GPU memory: the CPU pointer behind [iova, iova + bytes), or nullptr when the range is not mapped in one piece. The
// fake map below answers from its list; FakeAdrenoA5xxSmmu (FakeAdrenoA5xxBoard.hpp) walks the real page tables.
class FakeAdrenoA5xxGpuMemory {
 public:
  virtual uint8_t* translate(uint64_t iova, uint64_t bytes) const = 0;

 protected:
  ~FakeAdrenoA5xxGpuMemory() = default;
};

class FakeAdrenoA5xxGpuMap final : public hardware::adreno_a5xx::IAdrenoA5xxGpuMap, public FakeAdrenoA5xxGpuMemory {
 public:
  struct Mapping {
    uint64_t iova;
    uint64_t bytes;
    uint32_t flags;
    uint8_t* memory;
  };
  static constexpr uint64_t kStart = 16ull << 20;

  bool map(const hardware::driver::DmaBuffer& buffer, uint32_t flags, uint64_t* iova) override {
    std::lock_guard<std::mutex> guard(mutex_);
    ++map_calls;
    if (fail_map_after >= 0 && map_calls > static_cast<uint32_t>(fail_map_after)) return false;
    const uint64_t bytes = (buffer.size() + 4095) & ~uint64_t{4095};
    mappings_.push_back({next_, buffer.size(), flags, buffer.view().data()});
    *iova = next_;
    next_ += bytes + 4096;   // a guard page between mappings
    return true;
  }
  bool unmap(uint64_t iova) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (fail_unmap) return false;
    for (size_t i = 0; i < mappings_.size(); ++i)
      if (mappings_[i].iova == iova) {
        mappings_.erase(mappings_.begin() + static_cast<long>(i));
        return true;
      }
    ++bad_unmaps;
    return false;
  }
  // The CPU pointer behind [iova, iova + bytes), or nullptr when the range is not inside one mapping.
  uint8_t* translate(uint64_t iova, uint64_t bytes) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    for (const Mapping& m : mappings_)
      if (iova >= m.iova && iova - m.iova <= m.bytes && m.bytes - (iova - m.iova) >= bytes) return m.memory + (iova - m.iova);
    return nullptr;
  }
  const Mapping* mapping_at(uint64_t iova) const {
    std::lock_guard<std::mutex> guard(mutex_);
    for (const Mapping& m : mappings_)
      if (m.iova == iova) return &m;
    return nullptr;
  }
  size_t live() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return mappings_.size();
  }

  int fail_map_after = -1;   // the map() calls after this many fail (-1: none)
  bool fail_unmap = false;
  uint32_t map_calls = 0;
  uint32_t bad_unmaps = 0;

 private:
  mutable std::mutex mutex_;
  std::vector<Mapping> mappings_;
  uint64_t next_ = kStart;
};

}  // namespace drivertest
