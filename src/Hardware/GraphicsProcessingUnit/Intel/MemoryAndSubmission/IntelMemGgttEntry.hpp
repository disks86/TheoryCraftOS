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

// GGTT entries (docs/Hardware/Intel/MemoryAndSubmission.md 9.2): the encoders and decoders of every entry format, where the GTT lives per
// generation, the gen 2 to 5 enable sequence, and MI_UPDATE_GTT for updating the GGTT from a blitter's command stream.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

// The three cache levels a driver asks for (9.5: "uncached, cached, display write-through").
enum class CacheLevel : uint8_t { Uncached, Cached, DisplayWriteThrough };

struct GgttPage {
  uint64_t address = 0;                 // bus address, or an offset into local memory when `local`
  CacheLevel cache = CacheLevel::Cached;
  bool local = false;                   // i810 dedicated memory; DG1, DG2, discrete Meteor Lake-format parts: device local memory
  bool read_only = false;               // Valleyview only (bit 1 writable); refused elsewhere
  uint16_t vf = 0;                      // Meteor Lake format: SR-IOV virtual function number (bits 11:2)
  int16_t pat_index = -1;               // Meteor Lake format: -1 picks the platform's index for `cache` (ggtt_pat_index)
};

// The highest bus address bit + 1 an entry of this format holds (32, 36, 40, 39, 46, 52).
uint32_t ggtt_address_bits(GgttFormat format);
// Meteor Lake and later: the two-bit PAT index the GGTT entry carries for a cache level. Meteor Lake: 2, 3, 1. Xe2 and later: 3, 2, and 3
// for display write-through (index 15 does not fit in two bits; see the status file).
uint32_t ggtt_pat_index(const IntelMemDevice& device, CacheLevel cache);
// The entry for `page`. BadArgument: the address is not page aligned or too wide for the format, `local` or `read_only` on a format
// without them, a VF number above 1023 or a PAT index above 3.
[[nodiscard]] MemStatus ggtt_encode(const IntelMemDevice& device, const GgttPage& page, uint64_t* entry);

struct GgttDecoded {
  bool valid = false;
  uint64_t address = 0;
  bool local = false;
  bool writable = true;     // Valleyview
  uint32_t cache = 0;       // the format's own cache field (bits 2:1, Haswell's 4-bit value, Valleyview's snoop bit)
  uint32_t pat_index = 0;   // Meteor Lake format
  uint16_t vf = 0;
};
GgttDecoded ggtt_decode(const IntelMemDevice& device, uint64_t entry);
// 9.2: the address of a gen 6/7 entry, ((entry & 0xff0) << 28) | (entry & 0xfffff000).
constexpr uint64_t gen6_entry_address(uint32_t entry) { return (uint64_t{entry & 0xFF0u} << 28) | (entry & 0xFFFFF000u); }

// Where the GTT is (4.1, 9.2): a BAR and the offset in it.
struct GttLocation {
  uint8_t bar = 0;
  uint64_t offset = 0;
};
GttLocation gtt_location(const IntelMemDevice& device);

// The gen 2 to 5 enable sequence (9.2): gen 2 sets and checks bit 2 of bridge config 0x52 (`bridge` needed), gen 3+ writes 0 to
// GFX_FLSH_CNTL around the PGTBL_CTL step, i8xx/915/945/965 set PGTBL_CTL bit 0 and check it, G33/Pineview/G4x/Ironlake leave it alone.
// Filling the entries with scratch is IntelMemGgtt::initialize. Unsupported on gen 6 and later; Invalid if an enable bit does not stick.
[[nodiscard]] MemStatus gtt_enable_legacy(const IntelMemDevice& device, IntelMemUncore& uncore, driver::IRegisterSpace* bridge);

// MI_UPDATE_GTT (9.2): opcode 0x23, length 2 x n, the first entry index << 12, then n 64-bit entries; at most 511 entries per command.
inline constexpr uint32_t kMiUpdateGttOpcode = 0x23;
inline constexpr uint32_t kMiUpdateGttMaxEntries = 511;
// Dwords needed for `count` entries, split into as many commands as the limit requires.
uint64_t mi_update_gtt_dwords(uint64_t count);
// Writes the commands into `out` (which must hold mi_update_gtt_dwords(entries.size()) dwords). False (nothing written) if it does not,
// if `entries` is empty, or if the index range passes 2^20 entries (the index field is bits 31:12).
[[nodiscard]] bool emit_mi_update_gtt(ArrayView<uint32_t> out, uint32_t first_index, ArrayView<const uint64_t> entries, uint64_t* dwords_written);

}  // namespace hardware::intel_mem
