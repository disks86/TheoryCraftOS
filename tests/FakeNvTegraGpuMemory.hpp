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

// Host tests only: the services the Tegra integrated GPU's instance memory runs on (docs/Hardware/Nvidia/Tegra.md 7.7 step 4, 9.4), modelled from the
// document's description:
// - FakeNvTegraIommu: a paging domain. map() of a page that is already mapped, of a range not aligned to the domain page, or past (1 << bits) is a
//   violation; `fail_after` makes the n-th map from now (0: the next) and every later one fail. translate() follows a GPU address the way the GPU's
//   MMU does: with bit `bits` set through the domain, without it as a physical address.
// - FakeNvTegraCpuMapper: a kernel mapping of scattered pages. map() copies the pages into a fresh buffer and unmap() copies the buffer back, so a test
//   sees in the pages exactly what the driver wrote through the mapping once the mapping is gone. At most `capacity` mappings exist at once.
// - FakeNvTegraL2: counts flushes and invalidates; `fail_flush` / `fail_invalidate` make them return -ETIMEDOUT. The event log records their order.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuMemory.hpp"

namespace drivertest {

class FakeNvTegraIommu final : public hardware::nv_tegra::INvTegraGpuIommu {
 public:
  FakeNvTegraIommu(uint8_t bits, uint32_t page) : bits_(bits), page_(page) {}

  int64_t fail_after = -1;
  uint64_t maps = 0, unmaps = 0;
  std::vector<std::string> violations;

  uint32_t page_bytes() const override { return page_; }
  bool map(uint64_t iova, uint64_t physical, uint64_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (fail_after == 0) return false;
    if (fail_after > 0) --fail_after;
    if (bytes == 0 || bytes % page_ != 0 || iova % page_ != 0 || physical % page_ != 0) {
      violations.push_back("unaligned map");
      return false;
    }
    if (iova >= (uint64_t{1} << bits_) || bytes > (uint64_t{1} << bits_) - iova) {
      violations.push_back("map past the domain");
      return false;
    }
    for (uint64_t at = 0; at < bytes; at += page_) {
      if (pages_.count(iova + at)) violations.push_back("page mapped twice");
      pages_[iova + at] = physical + at;
    }
    ++maps;
    return true;
  }
  void unmap(uint64_t iova, uint64_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    for (uint64_t at = 0; at < bytes; at += page_) {
      if (!pages_.erase(iova + at)) violations.push_back("unmap of a page not mapped");
    }
    ++unmaps;
  }

  // The physical address the GPU reaches for `gpu_address`; ~0 for a fault.
  uint64_t translate(uint64_t gpu_address) {
    std::lock_guard<std::mutex> guard(mutex_);
    const uint64_t bit = uint64_t{1} << bits_;
    if (!(gpu_address & bit)) return gpu_address;
    const uint64_t iova = gpu_address & (bit - 1);
    auto it = pages_.find(iova & ~uint64_t(page_ - 1));
    return it == pages_.end() ? ~uint64_t{0} : it->second + (iova & (page_ - 1));
  }
  uint64_t mapped_pages() {
    std::lock_guard<std::mutex> guard(mutex_);
    return pages_.size();
  }

 private:
  uint8_t bits_;
  uint32_t page_;
  std::mutex mutex_;
  std::map<uint64_t, uint64_t> pages_;
};

class FakeNvTegraCpuMapper final : public hardware::nv_tegra::INvTegraCpuMapper {
 public:
  uint32_t capacity = 1u << 30;
  uint64_t maps = 0, unmaps = 0;
  std::vector<std::string> violations;

  bool map(ArrayView<const uint64_t> pages, uint32_t page_bytes, ByteView* out) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (live_.size() >= capacity || pages.empty()) return false;
    const uint64_t bytes = pages.size() * uint64_t{page_bytes};
    uint8_t* buffer = static_cast<uint8_t*>(aligned_alloc(4096, bytes));
    if (!buffer) return false;
    Mapping mapping;
    mapping.page_bytes = page_bytes;
    for (uint64_t i = 0; i < pages.size(); ++i) {
      mapping.pages.push_back(pages[i]);
      memcpy(buffer + i * page_bytes, reinterpret_cast<const void*>(pages[i]), page_bytes);
    }
    live_[buffer] = mapping;
    ++maps;
    *out = ByteView(buffer, bytes);
    return true;
  }
  void unmap(ByteView view) override {
    std::lock_guard<std::mutex> guard(mutex_);
    auto it = live_.find(view.data());
    if (it == live_.end()) {
      violations.push_back("unmap of a view not mapped");
      return;
    }
    for (uint64_t i = 0; i < it->second.pages.size(); ++i)
      memcpy(reinterpret_cast<void*>(it->second.pages[i]), view.data() + i * it->second.page_bytes, it->second.page_bytes);
    free(view.data());
    live_.erase(it);
    ++unmaps;
  }
  uint64_t live() {
    std::lock_guard<std::mutex> guard(mutex_);
    return live_.size();
  }
  ~FakeNvTegraCpuMapper() {
    for (auto& [buffer, mapping] : live_) free(buffer);
  }

 private:
  struct Mapping {
    std::vector<uint64_t> pages;
    uint32_t page_bytes = 0;
  };
  std::mutex mutex_;
  std::map<uint8_t*, Mapping> live_;
};

class FakeNvTegraL2 final : public hardware::nv_tegra::INvTegraGpuL2 {
 public:
  bool fail_flush = false, fail_invalidate = false;
  uint64_t flushes = 0, invalidates = 0;
  std::string order;   // 'f' per flush, 'i' per invalidate

  int l2_flush() override {
    std::lock_guard<std::mutex> guard(mutex_);
    ++flushes;
    order += 'f';
    return fail_flush ? -110 : 0;
  }
  int l2_invalidate() override {
    std::lock_guard<std::mutex> guard(mutex_);
    ++invalidates;
    order += 'i';
    return fail_invalidate ? -110 : 0;
  }
  void clear() {
    std::lock_guard<std::mutex> guard(mutex_);
    order.clear();
  }

 private:
  std::mutex mutex_;
};

}  // namespace drivertest
