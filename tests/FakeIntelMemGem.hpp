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

// Host tests only: the storage backend and the fence waiter of the i915 GEM object manager (IntelMemI915Gem).
//
// FakeIntelMemGemBackend keeps each object's bytes in a vector (allocated at get_pages, kept or dropped at put_pages as asked), logs
// every cache and mapping operation, and fails any call on request. FakeIntelMemWaiter is a clock that moves only when the code waits:
// a fence can be scheduled to signal after some nanoseconds of waiting, a wait can be made to end early (a sleep that woke before its
// time) or to be interrupted by a signal. Both are thread-safe.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Gem.hpp"

namespace drivertest {

class FakeIntelMemGemBackend final : public hardware::intel_mem::IIntelMemI915GemBackend {
 public:
  using Object = hardware::intel_mem::IntelMemI915Object;

  int32_t init_object(Object& o) override {
    std::lock_guard<std::mutex> g(m_);
    if (init_error) return init_error;
    o.backend_token = ++next_token_;
    ++live;
    return 0;
  }
  void release_object(Object& o) override {
    std::lock_guard<std::mutex> g(m_);
    pages_.erase(o.backend_token);
    kept_.erase(o.backend_token);
    --live;
  }
  int32_t get_pages(Object& o) override {
    std::lock_guard<std::mutex> g(m_);
    ++get_pages_calls;
    if (get_pages_error) return get_pages_error;
    auto kept = kept_.find(o.backend_token);
    if (kept != kept_.end()) {
      pages_[o.backend_token] = std::move(kept->second);
      kept_.erase(kept);
    } else {
      pages_[o.backend_token] = std::vector<uint8_t>(o.size, 0);
    }
    return 0;
  }
  void put_pages(Object& o, bool discard) override {
    std::lock_guard<std::mutex> g(m_);
    log_.push_back(discard ? "put discard" : "put keep");
    auto it = pages_.find(o.backend_token);
    if (it == pages_.end()) return;
    if (!discard) kept_[o.backend_token] = std::move(it->second);
    pages_.erase(it);
  }
  int32_t read_object(Object& o, uint64_t offset, ByteView out) override {
    std::lock_guard<std::mutex> g(m_);
    auto it = pages_.find(o.backend_token);
    if (it == pages_.end() || offset + out.size() > it->second.size()) return -hardware::intel_mem::err::kFault;
    memcpy(out.data(), it->second.data() + offset, out.size());
    return 0;
  }
  int32_t write_object(Object& o, uint64_t offset, ConstByteView in) override {
    std::lock_guard<std::mutex> g(m_);
    auto it = pages_.find(o.backend_token);
    if (it == pages_.end() || offset + in.size() > it->second.size()) return -hardware::intel_mem::err::kFault;
    memcpy(it->second.data() + offset, in.data(), in.size());
    return 0;
  }
  void clflush(Object&) override { add("clflush"); }
  void flush_ggtt_writes() override { add("ggtt flush"); }
  void aperture(uint64_t* total, uint64_t* unavailable) override {
    *total = aperture_total;
    *unavailable = aperture_used;
  }
  int32_t tiling_changed(Object&) override {
    add("tiling");
    return tiling_error;
  }
  int32_t cache_level_changed(Object&) override {
    add("caching");
    return caching_error;
  }
  int32_t map_shmem(Object&, uint64_t offset, uint64_t size, bool wc, uint64_t* address) override {
    add(std::string("map ") + std::to_string(offset) + " " + std::to_string(size) + (wc ? " wc" : " wb"));
    if (map_error) return map_error;
    *address = 0x7f0000000000ull + offset;
    return 0;
  }
  bool user_range_ok(uint64_t address, uint64_t size) override {
    return address + size >= address && address + size <= user_limit;
  }
  int32_t userptr_probe(uint64_t, uint64_t) override { return probe_error; }
  bool can_map_read_only() override { return read_only_ok; }
  bool has_mmu_notifier() override { return mmu_notifier; }

  // Test side.
  std::vector<std::string> log() {
    std::lock_guard<std::mutex> g(m_);
    return log_;
  }
  void clear_log() {
    std::lock_guard<std::mutex> g(m_);
    log_.clear();
  }
  size_t count(const std::string& what) {
    std::lock_guard<std::mutex> g(m_);
    size_t n = 0;
    for (const std::string& s : log_) n += s == what;
    return n;
  }
  bool has_pages(const Object& o) {
    std::lock_guard<std::mutex> g(m_);
    return pages_.count(o.backend_token) != 0;
  }

  int32_t init_error = 0, get_pages_error = 0, tiling_error = 0, caching_error = 0, map_error = 0, probe_error = 0;
  bool read_only_ok = true, mmu_notifier = true;
  uint64_t aperture_total = 256ull << 20, aperture_used = 0;
  uint64_t user_limit = 1ull << 47;
  int64_t live = 0;
  int64_t get_pages_calls = 0;

 private:
  void add(const std::string& s) {
    std::lock_guard<std::mutex> g(m_);
    log_.push_back(s);
  }
  std::mutex m_;
  uint64_t next_token_ = 0;
  std::map<uint64_t, std::vector<uint8_t>> pages_;
  std::map<uint64_t, std::vector<uint8_t>> kept_;
  std::vector<std::string> log_;
};

class FakeIntelMemWaiter final : public hardware::intel_mem::IIntelMemFenceWaiter {
 public:
  using Fence = hardware::intel_mem::IntelMemDmaFence;

  uint64_t now_ns() override {
    std::lock_guard<std::mutex> g(m_);
    return now_;
  }
  uint64_t tick_ns() override { return tick; }
  Result wait(const Fence& fence, uint64_t timeout_ns) override {
    std::function<void()> signal;
    {
      std::lock_guard<std::mutex> g(m_);
      ++waits;
      last_timeout = timeout_ns;
      if (fence.signaled()) return Result::Signaled;
      if (interrupt_next) {
        interrupt_next = false;
        return Result::Interrupted;
      }
      auto it = due_.find(&fence);
      const bool forever = timeout_ns == kForeverNs;
      if (it != due_.end() && (forever || it->second.after <= timeout_ns)) {
        now_ += it->second.after;
        signal = std::move(it->second.signal);
        due_.erase(it);
      } else {
        if (forever) return Result::TimedOut;   // (nothing would ever signal it: a test bug, reported as a timeout)
        const uint64_t slept = timeout_ns > wake_early ? timeout_ns - wake_early : 0;
        now_ += slept;
        if (it != due_.end()) it->second.after -= slept;
        return Result::TimedOut;
      }
    }
    signal();
    return Result::Signaled;
  }

  // `signal` runs (and must signal the fence) once `after_ns` of waiting on it have passed.
  void signal_after(const Fence& fence, uint64_t after_ns, std::function<void()> signal) {
    std::lock_guard<std::mutex> g(m_);
    due_[&fence] = Due{after_ns, std::move(signal)};
  }
  void advance(uint64_t ns) {
    std::lock_guard<std::mutex> g(m_);
    now_ += ns;
  }

  uint64_t tick = 4000000;        // 250 Hz
  uint64_t wake_early = 0;        // a timed-out sleep ends this many ns early
  bool interrupt_next = false;
  uint64_t waits = 0;
  uint64_t last_timeout = 0;

 private:
  struct Due {
    uint64_t after;
    std::function<void()> signal;
  };
  std::mutex m_;
  uint64_t now_ = 1000000000;
  std::map<const Fence*, Due> due_;
};

}  // namespace drivertest
