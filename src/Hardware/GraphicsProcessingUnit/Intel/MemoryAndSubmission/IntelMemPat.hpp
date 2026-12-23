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

// The private PAT of gen 8 and later (docs/Hardware/Intel/MemoryAndSubmission.md 9.5): the table of every platform, its registers, the
// programming at start, reset and resume, and which index a driver uses for each cache level. The Xe2/Xe3 table is generated from the
// document (IntelMemPatTables.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgttEntry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;
class IntelMemMcr;

// Gen 8 to 12 entry fields (bits 1:0 memory type, 3:2 target cache, 5:4 age, 6 snoop).
enum class PatMemType : uint8_t { Uncached = 0, WriteCombining = 1, WriteThrough = 2, WriteBack = 3 };
constexpr uint32_t gen8_pat(PatMemType type, uint32_t target, uint32_t age, bool snoop = false) {
  return static_cast<uint32_t>(type) | ((target & 3u) << 2) | ((age & 3u) << 4) | (snoop ? 1u << 6 : 0u);
}
// Xe2 and later entry fields.
constexpr uint32_t xe2_pat(uint32_t no_promote, uint32_t compression, uint32_t l3_class, uint32_t l3_policy, uint32_t l4_policy, uint32_t coherency) {
  return ((no_promote & 1u) << 10) | ((compression & 1u) << 9) | ((l3_class & 3u) << 6) | ((l3_policy & 3u) << 4) | ((l4_policy & 3u) << 2) |
         (coherency & 3u);
}

struct PatWrite {
  uint32_t offset;
  uint32_t value;
};

class IntelMemPat {
 public:
  static constexpr uint32_t kGen8PatLow = 0x40e0, kGen8PatHigh = 0x40e4;
  static constexpr uint32_t kGen11PatIndex = 0x40e0;   // + 4i
  static constexpr uint32_t kGen12PatIndex = 0x4800;   // + 4i, i < 8
  static constexpr uint32_t kXe2PatIndexHigh = 0x4848; // + 4(i - 8)
  static constexpr uint32_t kPatAts = 0x47fc, kPatPta = 0x4820;
  static constexpr uint32_t kMaxWrites = 40;

  // The register writes that program the PAT of a GT (the media GT of Meteor Lake and later included). False for gen 2 to 7 (no private
  // PAT), and for gen 10 and Xe_HP SDV-class parts the document has no table for. `*count` writes in `out`.
  [[nodiscard]] static bool table(const IntelMemDevice& device, bool media_gt, PatWrite (&out)[kMaxWrites], uint32_t* count);
  // Programs it (7 step 6; again after every reset and resume). Multicast writes go through `mcr` on 12.50 and later's primary GT.
  [[nodiscard]] static MemStatus program(IntelMemUncore& uncore, IntelMemMcr* mcr);

  // The index for a cache level in a per-process table leaf (9.5): gen 8 to 11 3, 4, 2; gen 12 and DG2 3, 0, 2; Ponte Vecchio 0, 3, 2;
  // Meteor Lake 2, 3, 1; Xe2 and later 3, 2, 15.
  static uint32_t index_for(const IntelMemDevice& device, CacheLevel cache);
  // The index directory entries carry (0: write-back on every table above, except Ponte Vecchio where 3 is write-back).
  static uint32_t directory_index(const IntelMemDevice& device);
};

}  // namespace hardware::intel_mem
