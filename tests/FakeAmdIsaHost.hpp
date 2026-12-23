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

// What the AmdIsa host tests share: the CHECK macro, an allocator that counts live blocks and can fail from the n-th allocation on, and
// the twelve GFX levels as targets.
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "Utility/Optional.hpp"

// Optional has no comparison of its own: two are equal when both are empty or both hold equal values.
template <typename T>
bool operator==(const Optional<T>& a, const Optional<T>& b) {
  if (a.has_value() != b.has_value()) return false;
  return !a.has_value() || *a == *b;
}

namespace amdisatest {

inline int g_failed = 0;
#define CHECK(...)                                                                     \
  do {                                                                                 \
    if (!(__VA_ARGS__)) {                                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);                          \
      ++amdisatest::g_failed;                                                          \
    }                                                                                  \
  } while (0)

struct TestAllocator final : allocators::IAllocator {
  uint64_t live = 0;
  int64_t fail_after = -1;   // the allocation with this number (from 0) and all later ones fail; -1: none
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    ++live;
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override {
    if (!p) return;
    --live;
    free(p);
  }
};

inline hardware::amd_isa::IsaTarget level(hardware::amd_isa::GfxLevel l) {
  hardware::amd_isa::IsaTarget t;
  t.level = l;
  return t;
}

inline constexpr hardware::amd_isa::GfxLevel kAllLevels[] = {
    hardware::amd_isa::GfxLevel::Gfx6,    hardware::amd_isa::GfxLevel::Gfx7,    hardware::amd_isa::GfxLevel::Gfx8,
    hardware::amd_isa::GfxLevel::Gfx9,    hardware::amd_isa::GfxLevel::Gfx10,   hardware::amd_isa::GfxLevel::Gfx10_3,
    hardware::amd_isa::GfxLevel::Gfx11,   hardware::amd_isa::GfxLevel::Gfx11_5, hardware::amd_isa::GfxLevel::Gfx11_7,
    hardware::amd_isa::GfxLevel::Gfx12,   hardware::amd_isa::GfxLevel::Gfx12_5, hardware::amd_isa::GfxLevel::Gfx13,
};

}  // namespace amdisatest
