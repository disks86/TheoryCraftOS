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

// Fence registers and tiling (docs/Hardware/Intel/MemoryAndSubmission.md 9.4): tile sizes, the placement and size a fenced object needs,
// the gen 2/3 and gen 4+ register formats, the write order, the register file with least-recently-used stealing, and bit-6 swizzle
// detection for every platform row.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

enum class Tiling : uint8_t { None, X, Y };

uint32_t tile_width(const IntelMemDevice& device, Tiling tiling);    // bytes: X 512 (128 on gen 2), Y 128 (512 on 915G/GM); 0 for None
uint32_t tile_height(Tiling tiling);                                 // rows: X 8, Y 32
uint32_t fence_register(const IntelMemDevice& device, uint32_t index);   // the register's offset (the low dword of a 64-bit fence)
uint32_t max_pitch(const IntelMemDevice& device);                    // gen 4+: the largest stride / 128 (0x400 gen 4 to 6, 0x800 gen 7+)

struct FenceRegion {
  uint64_t start = 0;      // aperture (GGTT) address
  uint64_t size = 0;       // the fenced size (fence_layout)
  uint32_t stride = 0;     // bytes
  Tiling tiling = Tiling::X;
};

// What a tiled object of `object_bytes` needs from the GGTT to be fenced (9.4): gen 2/3 a power-of-two region of at least 512 KiB / 1 MiB,
// aligned to its size; gen 4+ the object rounded up to whole tile rows (stride x tile height), 4 KiB aligned. BadArgument for a stride the
// generation cannot fence (zero, not a multiple of the tile width, gen 2/3 not a power of two or above 8192, or its pitch field too large).
[[nodiscard]] MemStatus fence_layout(const IntelMemDevice& device, uint64_t object_bytes, uint32_t stride, Tiling tiling, uint64_t* fenced_bytes,
                                     uint64_t* alignment);
// The register value. Gen 2/3: 32 bits. Gen 4+: 64 bits. BadArgument if the region breaks a rule of 9.4.
[[nodiscard]] MemStatus fence_encode(const IntelMemDevice& device, const FenceRegion& region, uint64_t* value);

// The fence registers of a device. Thread-safe.
class IntelMemFences {
 public:
  using Owner = uint64_t;   // the object's identity (non-zero)
  // Told when a fence is taken from its owner (stolen for another object): the owner removes its CPU mappings of the old range and, on
  // gen 2/3, has made sure the GPU is idle on it. Called with the fence file's lock held: it must not call back into IntelMemFences.
  class IRevoke {
   public:
    virtual void fence_revoked(Owner owner, uint32_t index) = 0;

   protected:
    constexpr IRevoke() = default;
    ~IRevoke() = default;
  };

  static constexpr uint32_t kMaxFences = 32;

  explicit IntelMemFences(IntelMemUncore& uncore);
  IntelMemFences(const IntelMemFences&) = delete;
  IntelMemFences& operator=(const IntelMemFences&) = delete;

  uint32_t count() const { return count_; }
  // A fence for `owner` covering `region`, pinned (pin count + 1). The owner's fence is reused (and rewritten if the region changed);
  // else a free one; else the least recently used unpinned one is revoked and taken. Unsupported without fences, BadArgument for a region
  // 9.4 rejects, Busy if every fence is pinned.
  [[nodiscard]] MemStatus pin(Owner owner, const FenceRegion& region, IRevoke* revoke, uint32_t* index);
  // Drops one pin; the fence stays assigned (and may be stolen once unpinned).
  void unpin(Owner owner);
  // The owner gives its fence back: the register is cleared. Busy if it is still pinned; Ok if it had none.
  [[nodiscard]] MemStatus release(Owner owner);
  // After resume or reset: writes every register again from the software state.
  [[nodiscard]] MemStatus restore();
  // The software state of a fence, for tests and diagnostics.
  [[nodiscard]] bool assigned(uint32_t index, Owner* owner, FenceRegion* region, uint32_t* pins) const;

 private:
  struct Slot {
    Owner owner = 0;
    FenceRegion region;
    uint64_t value = 0;     // the register value
    uint64_t used = 0;      // LRU stamp
    uint32_t pins = 0;
    IRevoke* revoke = nullptr;
  };
  MemStatus write_register(uint32_t index, uint64_t value);

  IntelMemUncore& uncore_;
  uint32_t count_;
  Slot slots_[kMaxFences];
  uint64_t clock_ = 0;
  mutable kernel::Mutex mutex_;
};

// Bit-6 swizzling (9.4). The values are those of the i915 interface (I915_BIT_6_SWIZZLE_*).
enum class Swizzle : uint8_t { None = 0, Bit9 = 1, Bit9_10 = 2, Bit9_11 = 3, Bit9_10_11 = 4, Unknown = 5, Bit9_17 = 6, Bit9_10_17 = 7 };
struct SwizzleModes {
  Swizzle x = Swizzle::None;
  Swizzle y = Swizzle::None;
};
inline constexpr uint32_t kDispArbCtl = 0x45000, kDispArbSwizzle = 1u << 13;
inline constexpr uint32_t kMadDimmC0 = 0x145004, kMadDimmC1 = 0x145008, kMadDimmSizes = 0xFFFF;
inline constexpr uint32_t kDcc = 0x10200, kDcc2 = 0x10204, kC0Drb3 = 0x10206, kC1Drb3 = 0x10606;
// Detects the swizzle for X and Y tiling. Gen 6/7: `keep_firmware` keeps the firmware's DISP_ARB_CTL choice; otherwise the choice is made
// from the DIMM configuration and bit 13 of DISP_ARB_CTL is set or cleared to match (the per-engine tile-swizzle bits are the family
// unit's, per its own document).
[[nodiscard]] MemStatus detect_swizzle(IntelMemUncore& uncore, bool keep_firmware, SwizzleModes* out);

}  // namespace hardware::intel_mem
