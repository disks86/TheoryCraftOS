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

// Identification of the Gen2 and Gen3 Intel graphics devices (docs/Hardware/Intel/Gen3.md sections 1, 4.1, 5.3, 9, 16): the device ID
// table, the chip class of each ID, and every per-chip fact the rest of the unit selects on (fence count, Y tile width, status page
// addressing, DMA width, reset, the "945 class", FBC, the quirks of section 16, the unused rings, the BAR layout).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

// The "class used below" column of section 1.
enum class ChipClass : uint8_t { I830, I845, I85x, I865, I915, I945, G33, Pineview };

struct ChipId {
  uint16_t device_id;
  const char* name;
  ChipClass chip_class;
  bool mobile;
  uint16_t bridge_id;   // the host bridge 0:0.0 the GTT code names for this device; 0 where section 1 lists none
};

// Section 1, in the document's order (16 devices).
ArrayView<const ChipId> chip_ids();
// The entry for a PCI device ID; null for an ID that is not in section 1.
const ChipId* find_chip(uint16_t device_id);

// The BAR layout of 4.1.
struct BarLayout {
  uint8_t registers;          // MMADR
  uint8_t aperture;           // GMADR
  int8_t gtt;                 // GTTADR (Gen3); -1: the GTT is inside MMADR at gtt_offset (Gen2)
  uint64_t gtt_offset;        // Gen2: 0x10000 in MMADR
  uint64_t register_bytes;    // what the driver maps of MMADR: 64 KiB + the GTT on Gen2 (see map_bytes), 512 KiB on Gen3
};

// Which unused rings a chip has (5.3), idled in 7 step 12.
inline constexpr uint32_t kMaxUnusedRings = 5;

struct Chip {
  ChipId id{};
  uint8_t gen = 0;                       // 2 or 3

  // The device for the MemoryAndSubmission unit (its Platform enumeration has one entry per chip family of section 1).
  intel_mem::IntelMemDevice mem_device() const;

  bool is(ChipClass c) const { return id.chip_class == c; }
  bool gen2() const { return gen == 2; }
  bool gen3() const { return gen == 3; }
  bool i830_class() const { return is(ChipClass::I830) || is(ChipClass::I845); }   // i830 and 845G
  bool i915_class() const { return is(ChipClass::I915); }                         // 915G, E7221, 915GM
  bool g33_class() const { return is(ChipClass::G33) || is(ChipClass::Pineview); } // GGTT status page, 36-bit entries
  bool class945() const { return gen3() && !i915_class(); }                       // section 11: every Gen3 chip but 915G/GM

  uint32_t fence_count() const { return (gen2() || i915_class()) ? 8 : 16; }       // 5.1 / feature summary
  uint32_t y_tile_width() const { return i915_class() ? 512 : 128; }               // 9.3
  bool physical_status_page() const { return !g33_class(); }                       // 9.6
  uint32_t dma_address_bits() const { return g33_class() ? 36 : 32; }              // 7 step 2
  bool has_gdrst() const { return gen3(); }                                        // 15.2
  bool gdrst_self_clearing() const { return g33_class(); }                         // 15.2: G33/Pineview form
  bool has_fragment_programs() const { return gen3(); }
  bool has_mpeg_mc() const { return class945(); }                                  // 13
  bool pgtbl_enable_bit() const { return !g33_class(); }                           // 7 step 6.3
  // 14.1, 16: FBC on 85x, 865G, 915GM and 945GM (945GME "as 945GM") raises spurious page table errors.
  bool fbc_spurious_page_table_errors() const;
  // 9.2: CPU writes through the aperture are not coherent with GPU reads on all Gen2 and the 915G (E7221 is treated as 915G).
  bool ggtt_not_coherent() const;
  bool tlb_workaround() const { return i830_class(); }                             // 16
  bool ring_tail_short() const { return i830_class(); }                            // 10.2: the last 128 bytes unused
  bool batch_single_page() const { return is(ChipClass::I865); }                   // 16
  bool cannot_render_y() const { return is(ChipClass::I85x); }                     // 16: 852GM/855GM and 854
  bool mchbar_through_deven() const { return i915_class(); }                       // 4.4 step 1
  bool unfenced_tiled_needs_alignment() const { return !g33_class(); }             // 9.3: Gen2, 915, 945
  uint32_t tile_bytes() const { return gen2() ? 2048 : 4096; }                     // 9.3
  uint64_t min_fence_bytes() const { return gen2() ? 512 * 1024 : 1024 * 1024; }   // 9.3
  uint64_t max_fence_bytes() const { return gen2() ? 64 * 1024 * 1024 : 128 * 1024 * 1024; }   // 9.3 rule 5 (the largest fenced object)

  BarLayout bars() const;
  // The bases of the unused rings of 5.3 this chip has, in the order of the table; returns how many.
  uint32_t unused_rings(uint32_t (&bases)[kMaxUnusedRings]) const;
};

// The chip for a device ID; false for an ID section 1 does not list.
[[nodiscard]] bool identify(uint16_t device_id, Chip* out);
// Whether a host bridge ID confirms the pairing (section 1: "the bridge ID only confirms"): true when section 1 lists no bridge for the
// chip or the IDs match.
bool bridge_matches(const Chip& chip, uint16_t bridge_device_id);

const char* chip_class_name(ChipClass c);

}  // namespace hardware::intel_gen3
