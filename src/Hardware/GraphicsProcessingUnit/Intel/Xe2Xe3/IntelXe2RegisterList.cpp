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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RegisterList.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

const char* list_status_name(ListStatus status) {
  switch (status) {
    case ListStatus::Ok: return "ok";
    case ListStatus::Full: return "list full";
    case ListStatus::Conflict: return "conflicting entries";
    case ListStatus::BadEntry: return "bad entry";
  }
  return "?";
}

const Xe2SavedRegister* Xe2RegisterList::find(uint32_t offset) const {
  for (const Xe2SavedRegister& entry : entries()) {
    if (entry.offset == offset) return &entry;
  }
  return nullptr;
}

ListStatus Xe2RegisterList::add(const Xe2SavedRegister& entry) {
  if ((entry.offset & 3u) != 0) [[unlikely]] return ListStatus::BadEntry;
  if ((entry.flags & kSaveMasked) != 0 && ((entry.clear | entry.set | entry.read_mask) >> 16) != 0) [[unlikely]] {
    return ListStatus::BadEntry;
  }
  for (uint32_t i = 0; i < count_; ++i) {
    Xe2SavedRegister& old = entries_[i];
    if (old.offset != entry.offset) continue;
    const bool contradicts = ((entry.set & old.clear & ~old.set) | (old.set & entry.clear & ~entry.set)) != 0;
    if (old.flags != entry.flags || contradicts) [[unlikely]] return ListStatus::Conflict;
    old.clear |= entry.clear;
    old.set |= entry.set;
    old.read_mask |= entry.read_mask;
    return ListStatus::Ok;
  }
  if (count_ >= kCapacity) [[unlikely]] return ListStatus::Full;
  entries_[count_++] = entry;
  return ListStatus::Ok;
}

void Xe2RegisterList::apply(IntelXe2Mmio& mmio, IntelXe2Steering& steering, Gt gt) const {
  for (const Xe2SavedRegister& entry : entries()) {
    const bool mcr = (entry.flags & kSaveMcr) != 0 || steering.replicated(gt, entry.offset);
    if ((entry.flags & kSaveMasked) != 0) {
      const uint32_t value = masked_value(entry);
      if (mcr) {
        steering.write_multicast(gt, entry.offset, value);
      } else {
        mmio.write_gt(gt, entry.offset, value);
      }
      continue;
    }
    if (entry.clear == ~uint32_t{0}) {
      // Every bit is replaced: the read of the read-modify-write cannot change the result, so the value is written directly.
      if (mcr) {
        steering.write_multicast(gt, entry.offset, entry.set);
      } else {
        mmio.write_gt(gt, entry.offset, entry.set);
      }
      continue;
    }
    if (mcr) {
      (void)steering.update_multicast(gt, entry.offset, entry.clear, entry.set);
    } else {
      const uint32_t old = mmio.read_gt(gt, entry.offset);
      mmio.write_gt(gt, entry.offset, (old & ~entry.clear) | entry.set);
    }
  }
}

uint32_t Xe2RegisterList::verify(IntelXe2Mmio& mmio, IntelXe2Steering& steering, Gt gt, uint32_t* first_bad) const {
  uint32_t bad = 0;
  for (const Xe2SavedRegister& entry : entries()) {
    if (entry.read_mask == 0) continue;
    const bool mcr = (entry.flags & kSaveMcr) != 0 || steering.replicated(gt, entry.offset);
    const uint32_t value = mcr ? steering.read_steered(gt, entry.offset) : mmio.read_gt(gt, entry.offset);
    if (((value ^ entry.set) & entry.read_mask) != 0) [[unlikely]] {
      if (bad == 0 && first_bad) *first_bad = entry.offset;
      ++bad;
    }
  }
  return bad;
}

// --- whitelist

uint32_t whitelist_value(const Xe2WhitelistEntry& entry) {
  uint32_t value = entry.offset | (static_cast<uint32_t>(entry.access) << reg::kRingForceToNonprivAccessMask.shift) |
                   static_cast<uint32_t>(entry.range);
  if (entry.deny) value |= reg::kRingForceToNonprivDeny;
  return value;
}

ListStatus Xe2Whitelist::add(const Xe2WhitelistEntry& entry) {
  if ((entry.offset & ~reg::kRingForceToNonprivAddressMask.mask()) != 0) [[unlikely]] return ListStatus::BadEntry;
  for (uint32_t i = 0; i < count_; ++i) {
    Xe2WhitelistEntry& old = entries_[i];
    if (old.offset != entry.offset) continue;
    if (old.deny != entry.deny) [[unlikely]] return ListStatus::Conflict;
    if (old.access != entry.access) old.access = WhitelistAccess::ReadWrite;
    if (entry.range > old.range) old.range = entry.range;
    return ListStatus::Ok;
  }
  if (count_ >= kSlots) [[unlikely]] return ListStatus::Full;
  entries_[count_++] = entry;
  return ListStatus::Ok;
}

uint32_t Xe2Whitelist::slot_value(uint32_t slot, uint32_t engine_base) const {
  if (slot < count_) return whitelist_value(entries_[slot]);
  return engine_base + reg::engine::kRingNopid;
}

void Xe2Whitelist::program(IntelXe2Mmio& mmio, uint32_t engine_base) const {
  for (uint32_t slot = 0; slot < kSlots; ++slot) {
    mmio.write32(engine_base + reg::engine::kRingForceToNonpriv + slot * reg::engine::kRingForceToNonprivStride,
                 slot_value(slot, engine_base));
  }
}

}  // namespace hardware::intel_xe2
