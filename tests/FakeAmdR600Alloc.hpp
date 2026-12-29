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

#pragma once

// A host allocator for the R600/R700 unit's tests: the C library's heap with a count of live blocks (leaks) and an injected failure
// after a chosen number of allocations, so every out-of-memory path of a test can be taken in turn.
#include <stdint.h>
#include <stdlib.h>
#include "Allocators/IAllocator.hpp"

namespace amd_r600_test {

class FakeAmdR600Alloc final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (size == 0) return nullptr;
    if (fail_after_ >= 0) {
      if (fail_after_ == 0) {
        ++failures_;
        return nullptr;
      }
      --fail_after_;
    }
    if (alignment < sizeof(void*)) alignment = sizeof(void*);
    const uint64_t rounded = (size + alignment - 1) & ~(alignment - 1);
    void* p = aligned_alloc(alignment, rounded);
    if (p) ++live_;
    return p;
  }
  void deallocate(void* p) override {
    if (!p) return;
    --live_;
    free(p);
  }
  // The next `n` allocations succeed, all later ones fail (-1: never fail).
  void fail_after(int64_t n) {
    fail_after_ = n;
    failures_ = 0;
  }
  int64_t live() const { return live_; }
  uint64_t failures() const { return failures_; }

 private:
  int64_t fail_after_ = -1;
  int64_t live_ = 0;
  uint64_t failures_ = 0;
};

}  // namespace amd_r600_test
