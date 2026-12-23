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

// Models behind the GEM layer of the amdgpu core (AmdCoreGem.hpp) for host tests: a VRAM of host bytes that the "SDMA" clears and
// copies to and from system memory (the arena's device memory, identity-mapped), a process whose user memory is a host array for
// copy_from/to_user and a set of pinnable pages, and a sync-object table. Every model counts what it was asked to do and can be made
// to fail.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreGem.hpp"

namespace fakeamdgem {

using namespace hardware::amd_core;

// The VRAM and the copy engine.
struct DevicePlatform final : IAmdGemDevicePlatform {
  explicit DevicePlatform(uint64_t vram_bytes) : vram(vram_bytes, 0xA5) {}
  std::mutex m;
  std::vector<uint8_t> vram;   // offset 0 is VRAM offset 0; starts filled with garbage
  int clears = 0, copies = 0, unmaps = 0;
  int fail_clear = 0, fail_copy = 0;   // the next call returns this error (once)
  uint64_t last_unmap_offset = 0;

  uint8_t* at(const GemSegment& s, uint64_t i) {
    if (s.place == GemPlace::kVram) return s.address + i < vram.size() ? &vram[s.address + i] : nullptr;
    return hardware::driver::dma_pointer(s.address + i);
  }
  int clear(ArrayView<const GemSegment> segments) override {
    std::lock_guard<std::mutex> g(m);
    ++clears;
    if (fail_clear != 0) {
      const int r = fail_clear;
      fail_clear = 0;
      return r;
    }
    for (const GemSegment& s : segments) {
      for (uint64_t i = 0; i < s.bytes; ++i) {
        uint8_t* p = at(s, i);
        if (p == nullptr) return -14;
        *p = 0;
      }
    }
    return 0;
  }
  int copy(ArrayView<const GemSegment> from, ArrayView<const GemSegment> to, uint64_t bytes) override {
    std::lock_guard<std::mutex> g(m);
    ++copies;
    if (fail_copy != 0) {
      const int r = fail_copy;
      fail_copy = 0;
      return r;
    }
    uint64_t fi = 0, fo = 0, ti = 0, to_off = 0;
    for (uint64_t n = 0; n < bytes; ++n) {
      while (fi < from.size() && fo >= from[fi].bytes) ++fi, fo = 0;
      while (ti < to.size() && to_off >= to[ti].bytes) ++ti, to_off = 0;
      if (fi >= from.size() || ti >= to.size()) return -22;
      uint8_t* src = at(from[fi], fo++);
      uint8_t* dst = at(to[ti], to_off++);
      if (src == nullptr || dst == nullptr) return -14;
      *dst = *src;
    }
    return 0;
  }
  void unmap_cpu(uint64_t offset, uint64_t) override {
    std::lock_guard<std::mutex> g(m);
    ++unmaps;
    last_unmap_offset = offset;
  }
};

struct SyncObjects final : IAmdSyncObjects {
  std::mutex m;
  std::map<uint32_t, AmdFenceRef> fences;   // a handle without a fence maps to null
  std::vector<std::pair<uint32_t, uint64_t>> signalled;
  int find_fence(uint32_t handle, uint64_t, AmdFenceRef* out) override {
    std::lock_guard<std::mutex> g(m);
    auto it = fences.find(handle);
    if (it == fences.end()) return -2;
    if (!it->second) return -22;
    *out = it->second;
    return 0;
  }
  // No submission ever comes later in this model: a handle without a fence times out at once.
  int find_fence_for_submit(uint32_t handle, uint64_t point, AmdFenceRef* out) override {
    const int r = find_fence(handle, point, out);
    return r == -22 ? -62 : r;
  }
  bool exists(uint32_t handle) override {
    std::lock_guard<std::mutex> g(m);
    return fences.count(handle) != 0;
  }
  int signal(uint32_t handle, uint64_t point, const AmdFenceRef& fence) override {
    std::lock_guard<std::mutex> g(m);
    if (!fence->signaled()) return -22;
    signalled.emplace_back(handle, point);
    return 0;
  }
};

// The calling process: user memory for copies at kUserBase, pinnable pages (each a page of the arena's device memory) by address.
struct FilePlatform final : IAmdGemFilePlatform {
  static constexpr uint64_t kUserBase = 0x10000000;
  static constexpr uint64_t kUserLimit = uint64_t{1} << 47;
  explicit FilePlatform(drivertest::DmaArena& arena) : arena(arena) {}
  ~FilePlatform() {
    for (auto& [va, page] : pages) arena.deallocate(page.memory);
  }
  struct Page {
    void* memory = nullptr;
    bool writable = true, anonymous = true;
    int pins = 0;
  };
  drivertest::DmaArena& arena;
  std::mutex m;
  std::vector<uint8_t> user = std::vector<uint8_t>(64 * 1024, 0);
  std::map<uint64_t, Page> pages;
  int flushes = 0, pin_calls = 0, unpin_calls = 0, dirty_unpins = 0;
  int fail_pin = 0;
  bool resolve = true;
  Mtype resolved = Mtype::kRw;
  SyncObjects* sync = nullptr;
  std::function<void()> before_pin;

  // Backs [va, va + bytes) with pinnable pages.
  void back(uint64_t va, uint64_t bytes, bool writable = true, bool anonymous = true) {
    std::lock_guard<std::mutex> g(m);
    for (uint64_t at = va; at < va + bytes; at += 4096) {
      Page p;
      p.memory = arena.allocate_device(4096, 4096);
      p.writable = writable;
      p.anonymous = anonymous;
      pages[at] = p;
    }
  }
  uint64_t bus_of(uint64_t va) {
    std::lock_guard<std::mutex> g(m);
    auto it = pages.find(va);
    return it == pages.end() ? 0 : hardware::driver::dma_bus_address(it->second.memory);
  }
  int pinned() {
    std::lock_guard<std::mutex> g(m);
    int n = 0;
    for (auto& [va, p] : pages) n += p.pins;
    return n;
  }
  bool copy_from_user(uint64_t address, ByteView out) override {
    std::lock_guard<std::mutex> g(m);
    if (address < kUserBase || address - kUserBase > user.size() || out.size() > user.size() - (address - kUserBase)) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = user[address - kUserBase + i];
    return true;
  }
  bool copy_to_user(uint64_t address, ConstByteView in) override {
    std::lock_guard<std::mutex> g(m);
    if (address < kUserBase || address - kUserBase > user.size() || in.size() > user.size() - (address - kUserBase)) return false;
    for (uint64_t i = 0; i < in.size(); ++i) user[address - kUserBase + i] = in[i];
    return true;
  }
  bool user_range_ok(uint64_t address, uint64_t bytes) override { return address <= kUserLimit && bytes <= kUserLimit - address; }
  int pin_user_pages(uint64_t address, uint64_t bytes, bool writable, bool anon_only, List<uint64_t>& out) override {
    if (before_pin) before_pin();   // (called with the file's lock held: tests park a thread here)
    std::lock_guard<std::mutex> g(m);
    ++pin_calls;
    if (fail_pin != 0) {
      const int r = fail_pin;
      fail_pin = 0;
      return r;
    }
    for (uint64_t at = address; at < address + bytes; at += 4096) {
      auto it = pages.find(at);
      if (it == pages.end() || (writable && !it->second.writable)) return -14;
      if (anon_only && !it->second.anonymous) return -1;
    }
    for (uint64_t at = address; at < address + bytes; at += 4096) {
      if (!out.push_back(hardware::driver::dma_bus_address(pages[at].memory))) {
        return -12;
      }
    }
    for (uint64_t at = address; at < address + bytes; at += 4096) ++pages[at].pins;
    return 0;
  }
  void unpin_user_pages(ArrayView<const uint64_t> list, bool dirty) override {
    std::lock_guard<std::mutex> g(m);
    ++unpin_calls;
    dirty_unpins += dirty ? 1 : 0;
    for (uint64_t bus : list) {
      for (auto& [va, p] : pages) {
        if (hardware::driver::dma_bus_address(p.memory) == bus) --p.pins;
      }
    }
  }
  void flush_tlb() override {
    std::lock_guard<std::mutex> g(m);
    ++flushes;
  }
  Optional<Mtype> resolve_gc9_4_mtype(const AmdCoreGemObject*, Mtype) override {
    if (!resolve) return {};
    return resolved;
  }
  IAmdSyncObjects* sync_objects() override { return sync; }
  int suspend_user_queues() override {
    std::lock_guard<std::mutex> g(m);
    if (fail_suspend != 0) return fail_suspend;
    ++suspends;
    ++suspended;
    return 0;
  }
  void resume_user_queues() override {
    std::lock_guard<std::mutex> g(m);
    --suspended;
  }
  int suspends = 0, suspended = 0;   // calls, and suspensions not yet resumed
  int fail_suspend = 0;              // every suspension fails with this error while set
};

}  // namespace fakeamdgem
