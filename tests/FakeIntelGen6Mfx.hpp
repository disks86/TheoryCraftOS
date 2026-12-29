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

// A model of the Sandy Bridge video engine as the decode sessions see it (IIntelGen6VideoEngine): buffers get graphics addresses of
// their own (with an unmapped gap behind each, so an address past a buffer's end is caught), batches are handed to `on_batch` as the
// engine would read them, and failures can be injected: allocations that fail, a batch that hangs (Timeout) or is refused, the engine
// going away, a new generation. Every address a batch names can be checked with bytes(): it must lie inside one live buffer.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoEngine.hpp"

namespace drivertest {

class FakeIntelGen6Mfx final : public hardware::intel_gen6::IIntelGen6VideoEngine {
 public:
  using MemStatus = hardware::intel_mem::MemStatus;
  using Buffer = hardware::intel_gen6::Gen6VideoBuffer;

  explicit FakeIntelGen6Mfx(allocators::IAllocator& allocator) : allocator_(allocator) {}

  MemStatus allocate(uint64_t bytes, Buffer* out) override {
    release(out);
    std::lock_guard<std::recursive_mutex> g(m_);
    if (!usable_) return MemStatus::NotReady;
    if (bytes == 0) return MemStatus::BadArgument;
    if (fail_allocations_after == 0) {
      ++failed_allocations;
      return MemStatus::OutOfMemory;
    }
    if (fail_allocations_after > 0) --fail_allocations_after;
    const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
    if (!out->memory.allocate(allocator_, rounded, 4096, hardware::driver::DmaZone::Below4G)) {
      ++failed_allocations;
      return MemStatus::OutOfMemory;
    }
    out->gpu = next_;
    out->generation = generation_;
    next_ += rounded + 0x10000;   // the gap
    regions_[out->gpu] = out->memory.view();
    ++allocations;
    return MemStatus::Ok;
  }
  void release(Buffer* buffer) override {
    std::lock_guard<std::recursive_mutex> g(m_);
    if (buffer->gpu != 0) {
      if (regions_.erase(buffer->gpu) == 0) problem("released a buffer that was not live");
      buffer->gpu = 0;
    }
    buffer->memory.release();
  }
  MemStatus run(const Buffer& batch, uint32_t dwords) override {
    std::lock_guard<std::recursive_mutex> g(m_);
    ++runs;
    if (!usable_ || batch.generation != generation_) return MemStatus::NotReady;
    if (dwords == 0 || (dwords & 1u) != 0 || uint64_t{dwords} * 4 > batch.size()) return MemStatus::BadArgument;
    std::vector<uint32_t> words(dwords);
    ArrayView<const uint32_t> view = ConstByteView(batch.view()).cast<const uint32_t>();
    for (uint32_t i = 0; i < dwords; ++i) words[i] = view[i];
    if (words[dwords - 1] != 0x05000000u && !(words[dwords - 1] == 0 && dwords >= 2 && words[dwords - 2] == 0x05000000u)) {
      problem("batch does not end with MI_BATCH_BUFFER_END");
    }
    batches.push_back(words);
    if (hang_runs > 0) {
      --hang_runs;
      return MemStatus::Timeout;
    }
    if (fail_runs > 0) {
      --fail_runs;
      return MemStatus::Invalid;
    }
    if (on_batch) on_batch(words);
    return MemStatus::Ok;
  }
  bool usable() const override { return usable_; }
  hardware::intel_mem::Swizzle y_swizzle() const override { return swizzle; }
  uint32_t generation() const override { return generation_; }

  // --- the model's side
  // The bytes at [gpu, gpu + n) of one live buffer; empty (and a problem noted) when the range is not inside one.
  ByteView bytes(uint64_t gpu, uint64_t n, const char* what) {
    std::lock_guard<std::recursive_mutex> g(m_);
    auto it = regions_.upper_bound(gpu);
    if (it != regions_.begin()) {
      --it;
      const uint64_t start = it->first;
      const ByteView region = it->second;
      if (gpu >= start && gpu - start <= region.size() && n <= region.size() - (gpu - start)) return region.subview(gpu - start, n);
    }
    problem(std::string("address outside every buffer: ") + what);
    return ByteView();
  }
  // The rest of the live buffer `gpu` is in, from `gpu` on.
  ByteView rest(uint64_t gpu) {
    std::lock_guard<std::recursive_mutex> g(m_);
    auto it = regions_.upper_bound(gpu);
    if (it == regions_.begin()) return ByteView();
    --it;
    if (gpu < it->first || gpu - it->first >= it->second.size()) return ByteView();
    return it->second.subview(gpu - it->first);
  }
  void problem(const std::string& what) {
    std::lock_guard<std::recursive_mutex> g(m_);
    problems.push_back(what);
  }
  void set_usable(bool usable) { usable_ = usable; }
  void new_generation() { ++generation_; }
  size_t live() {
    std::lock_guard<std::recursive_mutex> g(m_);
    return regions_.size();
  }

  std::function<void(const std::vector<uint32_t>&)> on_batch;
  std::vector<std::vector<uint32_t>> batches;
  std::vector<std::string> problems;
  int fail_allocations_after = -1;   // -1: never; n: the (n+1)-th allocation from now fails, and every one after it
  int hang_runs = 0, fail_runs = 0;
  uint64_t allocations = 0, failed_allocations = 0, runs = 0;
  hardware::intel_mem::Swizzle swizzle = hardware::intel_mem::Swizzle::Bit9;

 private:
  allocators::IAllocator& allocator_;
  std::recursive_mutex m_;
  std::map<uint64_t, ByteView> regions_;
  uint64_t next_ = 0x00200000;
  uint32_t generation_ = 1;
  bool usable_ = true;
};

}  // namespace drivertest
