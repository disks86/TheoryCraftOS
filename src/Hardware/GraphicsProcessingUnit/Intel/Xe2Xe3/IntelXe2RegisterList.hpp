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

// Saved register lists and engine whitelists (docs/Hardware/Intel/Xe2Xe3.md 6.4).
//
// Workarounds and tunings are collected at start-up into lists of (register, bits to clear, bits to set, read-back mask): a GT list
// and an engine list applied by MMIO, and a context list that goes into the default context image (10.4). The MMIO lists are applied
// again after every GT reset and after a resume that lost register contents. A masked register (upper 16 bits enable the lower 16) is
// applied with one write of (mask << 16) | value; any other register by read-modify-write, through the steering protocol (6.3) when
// it is replicated.
//
// The whitelist of an engine fills its twelve RING_FORCE_TO_NONPRIV slots: the register offset with the access mode in bits 29:28 and
// the range in bits 1:0; slots without an entry get the offset of the engine's RING_NOPID.
//
// The lists have a fixed capacity and allocate nothing. They are built once (single-threaded, at start-up) and then only read; the
// apply calls take the steering lock per access. The caller holds the forcewake wells the registers need.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

enum : uint8_t {
  kSaveMasked = 1u << 0,   // the upper 16 bits enable the lower 16 (clear and set use bits 15:0 only)
  kSaveMcr = 1u << 1,      // replicated: steered read, multicast write (also used for any offset the GT's table of 6.3 lists)
};

struct Xe2SavedRegister {
  uint32_t offset = 0;      // GT-relative; an engine register includes the engine's base (3.1)
  uint32_t clear = 0;       // bits to clear (for a masked register: the bits the write changes)
  uint32_t set = 0;         // bits to set (a subset of clear for a masked register is not required: set bits are enabled too)
  uint32_t read_mask = 0;   // bits that must read back as `set`; 0: not checked (write-only or self-changing bits)
  uint8_t flags = 0;
};

enum class ListStatus : uint8_t {
  Ok,
  Full,           // the list has no room
  Conflict,       // the offset is already in the list with other flags, or a set bit another entry clears without setting
  BadEntry,       // a masked entry with bits above 15, or an offset that is not 4-byte aligned
};
const char* list_status_name(ListStatus status);

class Xe2RegisterList {
 public:
  static constexpr uint32_t kCapacity = 128;

  // Adds an entry. An entry for an offset already in the list is merged (clear and set bits are combined, the read-back masks
  // joined) when the two agree on the flags and do not contradict each other: a bit one entry sets that the other clears without
  // setting is a Conflict, which leaves the list unchanged.
  [[nodiscard]] ListStatus add(const Xe2SavedRegister& entry);
  void clear() { count_ = 0; }
  uint32_t size() const { return count_; }
  ArrayView<const Xe2SavedRegister> entries() const { return ArrayView<const Xe2SavedRegister>(entries_, count_); }
  const Xe2SavedRegister* find(uint32_t offset) const;

  // The value a masked entry is written as: (clear | set) << 16 | set.
  static constexpr uint32_t masked_value(const Xe2SavedRegister& entry) { return ((entry.clear | entry.set) << 16) | entry.set; }

  // Applies every entry to `gt` in list order (6.4).
  void apply(IntelXe2Mmio& mmio, IntelXe2Steering& steering, Gt gt) const;
  // Reads every entry with a read-back mask back and counts those whose masked bits differ from `set`. `first_bad` gets the offset of
  // the first one (when not null).
  uint32_t verify(IntelXe2Mmio& mmio, IntelXe2Steering& steering, Gt gt, uint32_t* first_bad = nullptr) const;

 private:
  Xe2SavedRegister entries_[kCapacity] = {};
  uint32_t count_ = 0;
};

// --- whitelist (RING_FORCE_TO_NONPRIV)

enum class WhitelistAccess : uint8_t { ReadWrite = 0, ReadOnly = 1, WriteOnly = 2 };
enum class WhitelistRange : uint8_t { One = 0, Four = 1, Sixteen = 2, SixtyFour = 3 };   // registers covered from the offset

struct Xe2WhitelistEntry {
  uint32_t offset = 0;      // BAR offset of the register as the engine's command streamer sees it
  WhitelistAccess access = WhitelistAccess::ReadWrite;
  WhitelistRange range = WhitelistRange::One;
  bool deny = false;        // bit 30: deny instead of allow
};

class Xe2Whitelist {
 public:
  static constexpr uint32_t kSlots = 12;   // RING_MAX_NONPRIV_SLOTS

  // Adds a register; an offset already listed is not added twice (the wider access and range win). Full when all slots are used,
  // BadEntry for an offset that is not 4-byte aligned or does not fit bits 25:2.
  [[nodiscard]] ListStatus add(const Xe2WhitelistEntry& entry);
  void clear() { count_ = 0; }
  uint32_t size() const { return count_; }
  ArrayView<const Xe2WhitelistEntry> entries() const { return ArrayView<const Xe2WhitelistEntry>(entries_, count_); }

  // The value of slot `slot` for an engine at `engine_base` (as accessed: media engines include + 0x380000).
  uint32_t slot_value(uint32_t slot, uint32_t engine_base) const;
  // Writes all twelve slots of the engine (6.4).
  void program(IntelXe2Mmio& mmio, uint32_t engine_base) const;

 private:
  Xe2WhitelistEntry entries_[kSlots] = {};
  uint32_t count_ = 0;
};

// The slot value of one entry (6.4).
uint32_t whitelist_value(const Xe2WhitelistEntry& entry);

}  // namespace hardware::intel_xe2
