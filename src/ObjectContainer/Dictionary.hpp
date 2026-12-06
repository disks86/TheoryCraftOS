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
#include <new>
#include "ObjectContainer/ContainerSupport.hpp"
#include "Utility/ArrayView.hpp"
#include "ObjectContainer/Hashing.hpp"
#include "ObjectContainer/IObjectContainer.hpp"

// What a Dictionary holds and iterates over. The key cannot be changed in place.
template <class K, class V>
struct KeyValue {
  const K key;
  V value;
  KeyValue(const K& k, const V& v) : key(k), value(v) {}
};

// A hash map from K to V with open addressing: the entries sit in one flat array, next to one control byte per slot that holds 7 bits
// of the key's hash (or marks the slot empty or deleted). A lookup compares 8 control bytes at once and touches an entry only when
// those bits match, so a miss rarely reads more than one line of control bytes, and a hit reads one entry. Probing is linear within
// a group of 8 slots and triangular across groups, which visits every slot once in a table whose size is a power of two.
//
// Entries MOVE when the table grows, which happens only in put() of a key that is not there yet (or reserve()). So a pointer from
// find(), and a reference or cursor from iteration, stays valid until the next put() of a new key, reserve(), remove() of that entry,
// clear() or destruction. put() of a key already present assigns the value in place; remove() of another entry moves nothing, and
// removing the entry a walk is on is safe (the walk goes on from the next slot). Do not put() new keys while iterating.
//
// The table is at most 7/8 full counting deleted slots; when that is reached it doubles, or is rebuilt at the same size when most of
// the used slots are deleted ones. If the table cannot grow for lack of memory, put() still uses any free slot, and fails only when
// none is left. Iteration visits every entry once, in no particular order. K must be copy-constructible, V copy-constructible and
// copy-assignable. Every allocation goes through the IAllocator given: one for the whole table.
template <class K, class V, class Hash = DefaultHash<K>, class Equal = DefaultEqual<K>>
class Dictionary final : public IObjectContainer<KeyValue<K, V>> {
  using Entry = KeyValue<K, V>;

 public:
  explicit Dictionary(allocators::IAllocator& allocator, Hash hash = Hash(), Equal equal = Equal())
      : allocator_(allocator), hash_(hash), equal_(equal) {}
  ~Dictionary() {
    destroy_entries();
    allocator_.deallocate(slots_.data());
  }

  uint64_t count() const override { return size_; }
  // Slots in the table (a power of two, or 0 before the first put()).
  uint64_t capacity() const { return slots_.size(); }

  void clear() override {
    destroy_entries();
    control_.fill(kEmpty);
    size_ = 0;
    deleted_ = 0;
  }

  // Makes room for `entries` entries without growing again. False if out of memory.
  [[nodiscard]] bool reserve(uint64_t entries) {
    uint64_t slots = kInitialSlots;
    while (max_load(slots) < entries) {
      if (slots > UINT64_MAX / 4) [[unlikely]] return false;
      slots *= 2;
    }
    return slots <= capacity() || rebuild(slots);
  }

  bool put(const K& key, const V& value) {
    const uint64_t h = hash_(key);
    if (const uint64_t existing = locate(key, h); existing != kNotFound) {
      entry_at(existing)->value = value;
      return true;
    }
    if (size_ + deleted_ >= max_load(capacity())) make_room();  // best effort: a full table still has free slots until it has none
    uint64_t slot;
    if (!find_free(h, &slot)) [[unlikely]] return false;
    new (entry_at(slot)) Entry(key, value);
    deleted_ -= control_[slot] == kDeleted;
    set_control(slot, tag_of(h));
    ++size_;
    return true;
  }

  V* find(const K& key) {
    const uint64_t slot = locate(key, hash_(key));
    return slot != kNotFound ? &entry_at(slot)->value : nullptr;
  }
  const V* find(const K& key) const {
    const uint64_t slot = locate(key, hash_(key));
    return slot != kNotFound ? &entry_at(slot)->value : nullptr;
  }
  bool contains(const K& key) const { return locate(key, hash_(key)) != kNotFound; }

  bool remove(const K& key) {
    const uint64_t slot = locate(key, hash_(key));
    if (slot == kNotFound) return false;
    entry_at(slot)->~Entry();
    set_control(slot, kDeleted);
    --size_;
    ++deleted_;
    return true;
  }

  bool first(ObjectCursor* cursor) const override { return scan(0, cursor); }
  bool next(ObjectCursor* cursor) const override { return scan(cursor->index + 1, cursor); }
  Entry* element(const ObjectCursor& cursor) const override { return entry_at(cursor.index); }

 private:
  // Raw room for one entry; constructed only while its control byte says the slot is full.
  struct alignas(Entry) Slot {
    unsigned char bytes[sizeof(Entry)];
  };

  static constexpr uint64_t kNotFound = UINT64_MAX;
  static constexpr uint64_t kInitialSlots = 16;  // always a power of two, and at least kGroup
  static constexpr uint64_t kGroup = 8;          // control bytes compared at once (one uint64_t)
  static constexpr uint8_t kEmpty = 0x00;
  static constexpr uint8_t kDeleted = 0x7F;      // full slots have the top bit set, these two do not
  static constexpr uint64_t kLowBits = 0x0101010101010101ull;
  static constexpr uint64_t kHighBits = 0x8080808080808080ull;

  static constexpr uint64_t max_load(uint64_t slots) { return slots - slots / 8; }
  static constexpr uint8_t tag_of(uint64_t h) { return static_cast<uint8_t>(0x80 | (h >> 57)); }

  // A slot's storage as the entry living in it. A Slot has the entry's size and alignment, and callers only ask for full slots (or
  // for one they are about to construct in), so the pointer is valid; launder because entries are created and destroyed in place.
  static Entry* entry_in(ArrayView<Slot> slots, uint64_t slot) { return std::launder(reinterpret_cast<Entry*>(slots[slot].bytes)); }
  Entry* entry_at(uint64_t slot) const { return entry_in(slots_, slot); }

  // The 8 control bytes from `position`, the first in the low byte. The control array has kGroup bytes past the table that mirror
  // its first ones, so a group starting at any slot is in bounds and wraps around the table's end. (Written out byte by byte, which
  // GCC and Clang merge into one unaligned 8-byte load, with a byte swap on big-endian targets; a loop is not merged by GCC.)
  uint64_t load_group(uint64_t position) const {
    const uint8_t* b = control_.subview(position, kGroup).data();
    return uint64_t{b[0]} | uint64_t{b[1]} << 8 | uint64_t{b[2]} << 16 | uint64_t{b[3]} << 24 | uint64_t{b[4]} << 32 |
           uint64_t{b[5]} << 40 | uint64_t{b[6]} << 48 | uint64_t{b[7]} << 56;
  }
  // Bytes of `group` equal to `tag` have their top bit set in the result. Bytes above a real match can be flagged by mistake, so a
  // caller checks the control byte itself; a real match is never missed.
  static uint64_t match(uint64_t group, uint8_t tag) {
    const uint64_t x = group ^ (kLowBits * tag);
    return (x - kLowBits) & ~x & kHighBits;
  }
  // Whether the group holds an empty slot (exact as a yes/no: a false flag only appears above a real empty byte).
  static bool has_empty(uint64_t group) { return ((group - kLowBits) & ~group & kHighBits) != 0; }
  // Empty or deleted slots: exactly the bytes whose top bit is clear.
  static uint64_t free_slots(uint64_t group) { return ~group & kHighBits; }

  void set_control(uint64_t slot, uint8_t value) {
    control_[slot] = value;
    control_[slot < kGroup ? capacity() + slot : slot] = value;  // the mirror of the first slots (or the byte itself again)
  }

  // The slot holding `key` (whose hash is `h`), or kNotFound.
  uint64_t locate(const K& key, uint64_t h) const {
    if (size_ == 0) return kNotFound;
    const uint64_t mask = capacity() - 1, groups = capacity() / kGroup;
    const uint8_t tag = tag_of(h);
    uint64_t position = h & mask;
    for (uint64_t step = 1; step <= groups; ++step) {
      const uint64_t group = load_group(position);
      for (uint64_t hits = match(group, tag); hits; hits &= hits - 1) {
        const uint64_t slot = (position + static_cast<uint64_t>(__builtin_ctzll(hits)) / 8) & mask;
        if (control_[slot] == tag && equal_(entry_at(slot)->key, key)) return slot;
      }
      if (has_empty(group)) return kNotFound;  // an insert would have stopped here, so the key is not further on
      position = (position + kGroup * step) & mask;
    }
    return kNotFound;
  }

  // The first empty or deleted slot on `h`'s probe sequence; false when the table has none (or no table).
  bool find_free(uint64_t h, uint64_t* slot) const {
    const uint64_t mask = capacity() - 1, groups = capacity() / kGroup;
    uint64_t position = h & mask;
    for (uint64_t step = 1; step <= groups; ++step) {
      const uint64_t free = free_slots(load_group(position));
      if (free) {
        *slot = (position + static_cast<uint64_t>(__builtin_ctzll(free)) / 8) & mask;
        return true;
      }
      position = (position + kGroup * step) & mask;
    }
    return false;
  }

  // Doubles the table, or rebuilds it at the same size when deleted slots take most of the load. Failure is tolerated by put().
  void make_room() {
    const uint64_t slots = capacity();
    if (slots == 0) {
      (void)rebuild(kInitialSlots);
      return;
    }
    if (size_ < max_load(slots) / 2) {
      (void)rebuild(slots);
      return;
    }
    if (slots <= UINT64_MAX / 4) (void)rebuild(slots * 2);
  }

  // Moves every entry into a fresh table of `slots` slots (a power of two, at least kGroup).
  [[nodiscard]] bool rebuild(uint64_t slots) {
    if (slots > (UINT64_MAX - kGroup) / (sizeof(Slot) + 1)) [[unlikely]] return false;
    const uint64_t table_bytes = slots * sizeof(Slot);
    void* memory = container_support::allocate_bytes(allocator_, table_bytes + slots + kGroup, alignof(Slot));
    if (!memory) [[unlikely]] return false;
    // The table and its control bytes share the allocation: the slots first (aligned for them), the control bytes after.
    const ArrayView<Slot> old_slots = slots_;
    const ArrayView<uint8_t> old_control = control_;
    slots_ = ArrayView<Slot>(static_cast<Slot*>(memory), slots);
    control_ = ArrayView<uint8_t>(static_cast<uint8_t*>(memory) + table_bytes, slots + kGroup);
    control_.fill(kEmpty);
    deleted_ = 0;
    for (uint64_t i = 0; i < old_slots.size(); ++i) {
      if (!(old_control[i] & 0x80)) continue;
      Entry* from = entry_in(old_slots, i);
      const uint64_t h = hash_(from->key);
      uint64_t slot = 0;
      (void)find_free(h, &slot);  // (the new table has room for every entry, with no deleted slots)
      new (entry_at(slot)) Entry(container_support::move(*from));
      from->~Entry();
      set_control(slot, tag_of(h));
    }
    allocator_.deallocate(old_slots.data());
    return true;
  }

  void destroy_entries() {
#if __has_builtin(__is_trivially_destructible)
    if constexpr (__is_trivially_destructible(Entry)) return;
#endif
    for (uint64_t i = 0; i < capacity(); ++i)
      if (control_[i] & 0x80) entry_at(i)->~Entry();
  }

  bool scan(uint64_t from, ObjectCursor* cursor) const {
    for (uint64_t i = from; i < capacity(); ++i) {
      if (control_[i] & 0x80) {
        cursor->index = i;
        cursor->node = nullptr;
        return true;
      }
    }
    return false;
  }

  allocators::IAllocator& allocator_;
  Hash hash_;
  Equal equal_;
  ArrayView<Slot> slots_;       // the table (a power of two of slots, or empty); owns the allocation, which control_ shares
  ArrayView<uint8_t> control_;  // one byte per slot, then kGroup mirror bytes
  uint64_t size_ = 0;           // full slots
  uint64_t deleted_ = 0;        // deleted slots (they count towards the load until the table is rebuilt)
};
