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

// Host tests only: a process's user memory for the uAPI handlers of the Intel memory-and-submission unit. Mapped ranges are plain
// byte vectors at chosen addresses, each readable and optionally writable; an access that is not wholly inside one mapping fails (as
// copy_from_user / copy_to_user fail on an unmapped or read-only page). `fail_after` makes the n-th access from now fail, to walk every
// EFAULT path. Thread-safe.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"

namespace drivertest {

class FakeIntelMemUser final : public hardware::intel_mem::IIntelMemUserMemory {
 public:
  // Maps `size` zero bytes at `address` (replacing a mapping at the same address).
  void map(uint64_t address, uint64_t size, bool writable = true) {
    std::lock_guard<std::mutex> g(m_);
    maps_[address] = Mapping{std::vector<uint8_t>(size, 0), writable};
  }
  void unmap(uint64_t address) {
    std::lock_guard<std::mutex> g(m_);
    maps_.erase(address);
  }
  void set_writable(uint64_t address, bool writable) {
    std::lock_guard<std::mutex> g(m_);
    maps_.at(address).writable = writable;
  }
  // The next `n` accesses succeed (if mapped), the one after fails; -1 turns it off.
  void fail_after(int64_t n) {
    std::lock_guard<std::mutex> g(m_);
    fail_after_ = n;
  }
  uint64_t accesses() {
    std::lock_guard<std::mutex> g(m_);
    return accesses_;
  }

  // Test-side access (never fails, never counted): false when the range is not mapped.
  bool poke(uint64_t address, const void* data, uint64_t size) {
    std::lock_guard<std::mutex> g(m_);
    uint8_t* p = find(address, size, nullptr);
    if (!p) return false;
    memcpy(p, data, size);
    return true;
  }
  bool peek(uint64_t address, void* data, uint64_t size) {
    std::lock_guard<std::mutex> g(m_);
    uint8_t* p = find(address, size, nullptr);
    if (!p) return false;
    memcpy(data, p, size);
    return true;
  }
  template <class T>
  bool put(uint64_t address, const T& value) { return poke(address, &value, sizeof(T)); }
  template <class T>
  T get(uint64_t address) {
    T value{};
    peek(address, &value, sizeof(T));
    return value;
  }

  bool read(uint64_t address, ByteView out) override {
    std::lock_guard<std::mutex> g(m_);
    if (!count()) return false;
    uint8_t* p = find(address, out.size(), nullptr);
    if (!p) return false;
    if (out.size()) memcpy(out.data(), p, out.size());
    return true;
  }
  bool write(uint64_t address, ConstByteView in) override {
    std::lock_guard<std::mutex> g(m_);
    if (!count()) return false;
    bool writable = false;
    uint8_t* p = find(address, in.size(), &writable);
    if (!p || !writable) return false;
    if (in.size()) memcpy(p, in.data(), in.size());
    return true;
  }

 private:
  struct Mapping {
    std::vector<uint8_t> bytes;
    bool writable = true;
  };
  bool count() {
    ++accesses_;
    if (fail_after_ < 0) return true;
    if (fail_after_ == 0) {
      fail_after_ = -1;
      return false;
    }
    --fail_after_;
    return true;
  }
  uint8_t* find(uint64_t address, uint64_t size, bool* writable) {
    auto it = maps_.upper_bound(address);
    if (it == maps_.begin()) return nullptr;
    --it;
    const uint64_t offset = address - it->first;
    if (offset > it->second.bytes.size() || size > it->second.bytes.size() - offset) return nullptr;
    if (writable) *writable = it->second.writable;
    return it->second.bytes.data() + offset;
  }

  std::mutex m_;
  std::map<uint64_t, Mapping> maps_;
  int64_t fail_after_ = -1;
  uint64_t accesses_ = 0;
};

}  // namespace drivertest
