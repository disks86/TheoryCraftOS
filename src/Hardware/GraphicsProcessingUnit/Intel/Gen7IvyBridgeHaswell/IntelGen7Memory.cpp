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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Memory.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kUsages = static_cast<uint32_t>(Gen7Usage::Count);

// Section 9, by usage (Uncached, Shared, Scanout, ContextImage).
constexpr uint8_t kIvb[kUsages] = {kIvbUncached, kIvbLlc, kIvbUncached, kIvbL3Llc};
constexpr uint8_t kByt[kUsages] = {0, 1, 0, 1};   // snooped: every mapping the CPU reaches through its caches
constexpr uint8_t kHsw[kUsages] = {kHswUncached, kHswLlcAge3, kHswUncached, kHswLlcAge3};
constexpr uint8_t kHswEdram[kUsages] = {kHswUncached, kHswEdramWbAge3, kHswEdramWtAge3, kHswEdramWbAge3};
// PPGTT entries on Haswell eDRAM parts: values below 8 only (section 9, the bit-11 rule); write-back in LLC instead of eDRAM.
constexpr uint8_t kHswEdramPpgtt[kUsages] = {kHswUncached, kHswLlcAge3, kHswEdramWtAge3, kHswLlcAge3};

constexpr uint64_t kPageMask = 0xFFF;

}  // namespace

uint32_t cache_value(const Gen7Variant& variant, Gen7Usage usage, bool ppgtt) {
  const uint32_t i = static_cast<uint32_t>(usage);
  if (i >= kUsages) [[unlikely]] return 0;
  if (variant.ivb()) return kIvb[i];
  if (variant.byt()) return kByt[i];
  if (!variant.edram) return kHsw[i];
  return ppgtt ? kHswEdramPpgtt[i] : kHswEdram[i];
}

intel_mem::CacheLevel scanout_cache_level(const Gen7Variant& variant) {
  return variant.hsw() && variant.edram ? intel_mem::CacheLevel::DisplayWriteThrough : intel_mem::CacheLevel::Uncached;
}

MemStatus encode_pte(const Gen7Variant& variant, uint64_t address, Gen7Usage usage, bool read_only, bool ppgtt, uint32_t* entry) {
  if ((address & kPageMask) != 0 || (address >> pte_address_bits(variant)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (static_cast<uint32_t>(usage) >= kUsages || (read_only && !variant.byt())) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t c = cache_value(variant, usage, ppgtt);
  uint32_t control = 0;
  if (variant.ivb()) {
    control = c << 1;
  } else if (variant.byt()) {
    control = (read_only ? 0u : 2u) | (c << 2);
  } else {
    control = ((c & 7u) << 1) | ((c & 8u) << 8);
  }
  *entry = address_field(variant, address) | control | 1u;
  return MemStatus::Ok;
}

Gen7Pte decode_pte(const Gen7Variant& variant, uint32_t entry) {
  Gen7Pte out;
  out.valid = (entry & 1u) != 0;
  const uint32_t high_mask = variant.hsw() ? 0x7F0u : 0xFF0u;
  out.address = (uint64_t{entry & high_mask} << 28) | (entry & 0xFFFFF000u);
  if (variant.ivb()) {
    out.cache = (entry >> 1) & 3u;
  } else if (variant.byt()) {
    out.cache = (entry >> 2) & 1u;
    out.writable = (entry & 2u) != 0;
  } else {
    out.cache = ((entry >> 1) & 7u) | ((entry >> 8) & 8u);
  }
  return out;
}

MemStatus encode_pde(uint64_t table, uint32_t* entry) {
  if ((table & kPageMask) != 0 || (table >> 40) != 0) [[unlikely]] return MemStatus::BadArgument;
  *entry = static_cast<uint32_t>((table & 0xFFFFF000u) | ((table >> 28) & 0xFF0u) | 1u);
  return MemStatus::Ok;
}

MemStatus pp_dir_base(uint64_t first_slot, uint32_t* value) {
  constexpr uint64_t kMaxEntries = 2ull << 20 >> 2;   // 2 MiB of 4-byte entries
  if ((first_slot % kPpgttSlotAlignment) != 0 || first_slot > kMaxEntries - kPpgttDirectoryEntries) [[unlikely]] return MemStatus::BadArgument;
  *value = static_cast<uint32_t>((first_slot * 4) << 10);
  return MemStatus::Ok;
}

MemStatus scratch_ggtt_entry(const Gen7Variant& variant, uint64_t scratch_page, uint32_t* entry) {
  return encode_pte(variant, scratch_page, Gen7Usage::Uncached, false, false, entry);
}

MemStatus scratch_ppgtt_entry(const Gen7Variant& variant, uint64_t scratch_page, uint32_t* entry) {
  return encode_pte(variant, scratch_page, Gen7Usage::Uncached, variant.byt(), true, entry);
}

uint32_t mocs(const Gen7Variant& variant, MocsUse use) {
  if (use == MocsUse::Default) return variant.hsw() ? mocs_hsw(true, 0) : mocs_ivb(true, false, false);
  return variant.hsw() ? mocs_hsw(false, 1) : mocs_ivb(false, false, false);
}

}  // namespace hardware::intel_gen7
