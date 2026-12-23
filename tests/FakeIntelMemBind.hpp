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

// A model of the family unit's page tables and fence registers behind IntelMemI915AddressSpace: per address space and table (local,
// global) the pages written, so that a test sees exactly which entries exist; fence pins per owner with a register count; failure
// injection for the n-th bind and for fences.
//
// Assumptions: entries are per 4 KiB page; binding a page that is already present is a test failure (`overlaps` counts it), as is
// unbinding one that is not (`stray_unbinds`).
#pragma once

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Bind.hpp"

namespace drivertest {

class FakeIntelMemBindBackend final : public hardware::intel_mem::IIntelMemI915BindBackend {
 public:
  using Object = hardware::intel_mem::IntelMemI915Object;
  static constexpr uint64_t kPage = 4096;

  int32_t bind(uint64_t space, Object& object, uint64_t address, uint8_t tables) override {
    std::lock_guard<std::mutex> g(m_);
    ++binds;
    if (fail_bind_at != 0 && binds == fail_bind_at) return bind_error;
    for (uint8_t t = 1; t <= 2; t <<= 1) {
      if (!(tables & t)) continue;
      for (uint64_t a = address; a < address + object.size; a += kPage) {
        auto& slot = pages_[Key{space, t, a}];
        if (slot != 0) ++overlaps;
        slot = object.id;
      }
    }
    log_.push_back("bind " + std::to_string(space) + " " + std::to_string(address) + " t" + std::to_string(tables) + " o" +
                   std::to_string(object.id) + (object.read_only ? " ro" : ""));
    return 0;
  }
  void unbind(uint64_t space, uint64_t address, uint64_t bytes, uint8_t tables) override {
    std::lock_guard<std::mutex> g(m_);
    ++unbinds;
    for (uint8_t t = 1; t <= 2; t <<= 1) {
      if (!(tables & t)) continue;
      for (uint64_t a = address; a < address + bytes; a += kPage) pages_.erase(Key{space, t, a});
    }
    log_.push_back("unbind " + std::to_string(space) + " " + std::to_string(address) + " " + std::to_string(bytes) + " t" +
                   std::to_string(tables));
  }
  int32_t pin_fence(uint64_t owner, const hardware::intel_mem::FenceRegion& region) override {
    std::lock_guard<std::mutex> g(m_);
    if (fence_error) return fence_error;
    if (fence_pins_.count(owner) == 0 && fence_pins_.size() >= fence_registers) return -hardware::intel_mem::err::kDeadlock;
    ++fence_pins_[owner];
    fence_regions_[owner] = region;
    return 0;
  }
  void unpin_fence(uint64_t owner) override {
    std::lock_guard<std::mutex> g(m_);
    auto it = fence_pins_.find(owner);
    if (it == fence_pins_.end()) return;
    // The register stays assigned until released, as IntelMemFences keeps it; only the pin goes.
    if (it->second != 0) --it->second;
  }
  void release_fence(uint64_t owner) override {
    std::lock_guard<std::mutex> g(m_);
    fence_pins_.erase(owner);
    fence_regions_.erase(owner);
    ++fence_releases;
  }

  // Test side.
  // The object whose entry is at `address` of `table` in `space` (0: none).
  uint64_t at(uint64_t space, uint8_t table, uint64_t address) {
    std::lock_guard<std::mutex> g(m_);
    auto it = pages_.find(Key{space, table, address});
    return it == pages_.end() ? 0 : it->second;
  }
  size_t entries() {
    std::lock_guard<std::mutex> g(m_);
    return pages_.size();
  }
  uint32_t fence_pins(uint64_t owner) {
    std::lock_guard<std::mutex> g(m_);
    auto it = fence_pins_.find(owner);
    return it == fence_pins_.end() ? 0 : it->second;
  }
  bool fence_region(uint64_t owner, hardware::intel_mem::FenceRegion* out) {
    std::lock_guard<std::mutex> g(m_);
    auto it = fence_regions_.find(owner);
    if (it == fence_regions_.end()) return false;
    *out = it->second;
    return true;
  }
  std::vector<std::string> log() {
    std::lock_guard<std::mutex> g(m_);
    return log_;
  }
  void clear_log() {
    std::lock_guard<std::mutex> g(m_);
    log_.clear();
  }

  uint64_t binds = 0, unbinds = 0, overlaps = 0, fence_releases = 0;
  uint64_t fail_bind_at = 0;   // the n-th bind call (counted from 1) fails with bind_error
  int32_t bind_error = -hardware::intel_mem::err::kNoMem;
  int32_t fence_error = 0;
  size_t fence_registers = 8;

 private:
  struct Key {
    uint64_t space;
    uint8_t table;
    uint64_t address;
    bool operator<(const Key& o) const {
      if (space != o.space) return space < o.space;
      if (table != o.table) return table < o.table;
      return address < o.address;
    }
  };
  std::mutex m_;
  std::map<Key, uint64_t> pages_;
  std::map<uint64_t, uint32_t> fence_pins_;
  std::map<uint64_t, hardware::intel_mem::FenceRegion> fence_regions_;
  std::vector<std::string> log_;
};

}  // namespace drivertest
