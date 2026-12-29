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

// The Gen7 memory formats of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 9 that the unit needs beyond the three cache levels of
// the MemoryAndSubmission unit's encoder:
//
//  - page-table entries (GGTT and aliasing / per-process PPGTT) by what the memory is used for: Ivy Bridge's three levels (uncached, LLC,
//    L3 and LLC: the logical context image), Bay Trail's writable and snooped bits, Haswell's 4-bit cache control with the eDRAM values,
//    and the PPGTT rule that Haswell entries keep cache values below 8 (the bit-11 collision of section 9);
//  - the 40-bit (Haswell 39-bit) address encoding and decoding, the page-directory entry, the PP_DIR_BASE value, the scratch entries;
//  - the memory object control (MOCS) values of the state the unit emits.
//
// Entries built here go into the GGTT through intel_mem::IntelMemGgtt::bind_raw (which keeps them in its shadow for resume).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgttEntry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen7 {

// What a mapping is for (section 9, "Which level to choose").
enum class Gen7Usage : uint8_t {
  Uncached,       // uncached objects and the scratch page
  Shared,         // objects the CPU and the GPU share: LLC on Ivy Bridge and Haswell (eDRAM write-back on eDRAM parts), snooped on Bay Trail
  Scanout,        // display buffers: uncached on Ivy Bridge and Bay Trail, eDRAM write-through on Haswell eDRAM parts, uncached otherwise
  ContextImage,   // the logical context image: L3 and LLC on Ivy Bridge, as Shared elsewhere
  Count,
};

// The cache control field of an entry (section 9): Ivy Bridge bits 2:1 (1, 2, 3), Haswell the 4-bit value (0x0, 0x2, 0x7, 0x8),
// Bay Trail 1 for snooped, 0 otherwise. `ppgtt`: the entry is for the aliasing or a per-process PPGTT (Haswell: below 8).
uint32_t cache_value(const Gen7Variant& variant, Gen7Usage usage, bool ppgtt);

// The MemoryAndSubmission level of a scan-out mapping (sections 9 and 12): write-through in eDRAM and LLC on Haswell eDRAM parts,
// uncached everywhere else (the display engine does not snoop the CPU caches).
intel_mem::CacheLevel scanout_cache_level(const Gen7Variant& variant);

// The Haswell cache control values of section 9.
inline constexpr uint32_t kHswUncached = 0x0, kHswLlcAge3 = 0x2, kHswLlcAge0 = 0x3, kHswEdramWtAge0 = 0x6, kHswEdramWtAge3 = 0x7,
                          kHswEdramWbAge3 = 0x8, kHswEdramWbAge0 = 0xb;
// Ivy Bridge levels.
inline constexpr uint32_t kIvbUncached = 1, kIvbLlc = 2, kIvbL3Llc = 3;

// The address bits an entry holds: 40, Haswell 39.
inline uint32_t pte_address_bits(const Gen7Variant& variant) { return variant.hsw() ? 39 : 40; }

// One entry. BadArgument: `address` not 4 KiB aligned or wider than pte_address_bits, `read_only` on Ivy Bridge or Haswell (only Bay
// Trail's entries have a writable bit), `usage` out of range.
[[nodiscard]] intel_mem::MemStatus encode_pte(const Gen7Variant& variant, uint64_t address, Gen7Usage usage, bool read_only, bool ppgtt,
                                              uint32_t* entry);

struct Gen7Pte {
  bool valid = false;
  uint64_t address = 0;
  uint32_t cache = 0;      // the chip's field, as cache_value() gives it
  bool writable = true;    // Bay Trail bit 1
};
Gen7Pte decode_pte(const Gen7Variant& variant, uint32_t entry);

// The address form of the entries (section 9): (addr & 0xfffff000) | ((addr >> 28) & 0xff0), Haswell & 0x7f0.
inline uint32_t address_field(const Gen7Variant& variant, uint64_t address) {
  return static_cast<uint32_t>((address & 0xFFFFF000u) | ((address >> 28) & (variant.hsw() ? 0x7F0u : 0xFF0u)));
}
// A page-directory entry: the 40-bit form with only the valid bit, on all three chips (Haswell too). BadArgument for an unaligned or
// too-wide table address.
[[nodiscard]] intel_mem::MemStatus encode_pde(uint64_t table, uint32_t* entry);
// RING_PP_DIR_BASE for a directory at GGTT entry `first_slot`: (slot x 4) << 10. BadArgument unless the slot is a multiple of 16 and the
// 512 entries fit below 2^20 entries (2 MiB of entries).
inline constexpr uint32_t kPpgttDirectoryEntries = 512, kPpgttTableEntries = 1024, kPpgttSlotAlignment = 16;
[[nodiscard]] intel_mem::MemStatus pp_dir_base(uint64_t first_slot, uint32_t* value);

// The scratch entries (section 9): GGTT slots without a mapping point at the scratch page, valid and uncached; the PPGTT's scratch table
// maps it uncached, read-only on Bay Trail.
[[nodiscard]] intel_mem::MemStatus scratch_ggtt_entry(const Gen7Variant& variant, uint64_t scratch_page, uint32_t* entry);
[[nodiscard]] intel_mem::MemStatus scratch_ppgtt_entry(const Gen7Variant& variant, uint64_t scratch_page, uint32_t* entry);

// Section 9 "Memory object control": the field the state the unit emits carries.
enum class MocsUse : uint8_t { Default, Uncached };
// Mesa's values: Default 1 on every chip (L3 cacheable, LLC as the page table entry says); Uncached 0 on Ivy Bridge / Bay Trail, 2 on
// Haswell (LLC uncached, not in L3).
uint32_t mocs(const Gen7Variant& variant, MocsUse use);
// The fields: Ivy Bridge / Bay Trail bit 0 L3, bit 1 LLC (0: from the entry), bit 2 GFDT; Haswell bit 0 L3, bits 2:1 LLC/eDRAM control
// (0 from the entry, 1 uncached, 2 write-back in LLC and eDRAM, 3 write-back in eDRAM only).
constexpr uint32_t mocs_ivb(bool l3, bool llc, bool gfdt) { return uint32_t{l3} | (uint32_t{llc} << 1) | (uint32_t{gfdt} << 2); }
constexpr uint32_t mocs_hsw(bool l3, uint32_t llc_edram) { return uint32_t{l3} | ((llc_edram & 3u) << 1); }

}  // namespace hardware::intel_gen7
