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

// Rows in memory: kept, found by hash, sorted.
#include "Database/Sqlite/Run.hpp"
#include "Database/Sqlite/Sort.hpp"

namespace database::sqlite {

bool RowStore::pack(const Value& v, Packed* out) {
  *out = Packed();
  out->type = v.type();
  switch (v.type()) {
    case ValueType::Null: return true;
    case ValueType::Integer: out->integer = v.integer(); return true;
    case ValueType::Real: out->real = v.real(); return true;
    default: break;
  }
  if (arena_.bytes_used() + v.text().size() > kLimit) [[unlikely]] return false;
  StringView copy;
  if (!arena_.copy(v.text(), &copy)) [[unlikely]] return false;
  out->data = copy.data();
  out->size = static_cast<uint32_t>(copy.size());   // (no value is longer than kMaxValueBytes)
  out->json = v.is_json();
  return true;
}

bool RowStore::add(ArrayView<const Value> values, uint32_t extra, ArrayView<Packed>* out) {
  const uint64_t n = values.size() + extra;
  *out = ArrayView<Packed>();
  if (n == 0) return true;
  if (arena_.bytes_used() > kLimit) [[unlikely]] return false;
  *out = arena_.make_array<Packed>(n);
  if (out->size() != n) [[unlikely]] return false;
  for (uint64_t i = 0; i < values.size(); ++i)
    if (!pack(values[i], &(*out)[i])) [[unlikely]] return false;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

uint64_t RowSet::hash_of(ArrayView<const Value> key) const {
  uint64_t hash = 0x9E3779B97F4A7C15ull;
  for (uint32_t i = 0; i < keys_; ++i) hash = hash_value(key[i], i < collations_.count() ? collations_[i] : Collation::Binary, hash);
  return hash;
}

bool RowSet::equal(const Entry& e, ArrayView<const Value> key) const {
  for (uint32_t i = 0; i < keys_; ++i) {
    Value v;
    e.row[i].load(&v);
    if (compare_values(v, key[i], i < collations_.count() ? collations_[i] : Collation::Binary, encoding_) != 0) return false;
  }
  return true;
}

// The slot with an entry of that key, or the empty one where it belongs. There is always an empty slot.
uint64_t* RowSet::slot_of(uint64_t hash, ArrayView<const Value> key) {
  const uint64_t mask = slots_.count() - 1;
  for (uint64_t i = hash & mask;; i = (i + 1) & mask) {
    uint64_t& slot = slots_[i];
    if (slot == 0) return &slot;
    const Entry& e = entries_[slot - 1];
    if (e.hash == hash && equal(e, key)) return &slot;
  }
}

bool RowSet::grow() {
  if (entries_.count() >= 0xFFFFFFF0u) [[unlikely]] return false;
  if ((entries_.count() + 1) * 2 <= slots_.count()) return true;
  const uint64_t size = slots_.count() ? slots_.count() * 2 : 16;
  slots_.clear();
  if (!slots_.resize(size)) [[unlikely]] return false;
  for (uint64_t i = 0; i < size; ++i) slots_[i] = 0;
  for (uint64_t n = 0; n < entries_.count(); ++n) {
    if (entries_[n].chained) continue;
    uint64_t i = entries_[n].hash & (size - 1);
    while (slots_[i]) i = (i + 1) & (size - 1);
    slots_[i] = n + 1;
  }
  return true;
}

void RowSet::clear() {
  store_.clear();
  entries_.clear();
  slots_.clear();
  has_null = false;
}

RowSet::Entry* RowSet::find(ArrayView<const Value> key) {
  if (entries_.count() == 0) return nullptr;
  const uint64_t slot = *slot_of(hash_of(key), key);
  return slot ? &entries_[slot - 1] : nullptr;
}

bool RowSet::add(ArrayView<const Value> row, Entry** entry, bool* added) {
  if (!grow()) [[unlikely]] return false;
  const uint64_t hash = hash_of(row);
  uint64_t* slot = slot_of(hash, row);
  *added = *slot == 0;
  if (*added) {
    Entry e{hash, ArrayView<Packed>(), 0, false, false};
    if (!store_.add(row, 0, &e.row) || !entries_.push_back(e)) [[unlikely]] return false;
    *slot = entries_.count();
  }
  if (entry) *entry = &entries_[*slot - 1];
  return true;
}

bool RowSet::replace(Entry* entry, ArrayView<const Value> row) {
  for (uint64_t i = 0; i < row.size(); ++i) {
    Packed& kept = entry->row[i];
    const bool same = row[i].has_bytes() && kept.type == row[i].type() && StringView(kept.data, kept.size).equals(row[i].text());
    if (same) kept.json = row[i].is_json();
    else if (!store_.pack(row[i], &kept)) [[unlikely]] return false;
  }
  return true;
}

bool RowSet::add_more(ArrayView<const Value> row) {
  if (!grow()) [[unlikely]] return false;
  const uint64_t hash = hash_of(row);
  uint64_t* slot = slot_of(hash, row);
  Entry e{hash, ArrayView<Packed>(), 0, false, *slot != 0};
  if (!store_.add(row, 0, &e.row) || !entries_.push_back(e)) [[unlikely]] return false;
  const uint32_t number = static_cast<uint32_t>(entries_.count());
  if (*slot == 0) {
    *slot = number;
    entries_[number - 1].last = number;
  } else {
    Entry& first = entries_[*slot - 1];
    entries_[first.last - 1].next = number;
    first.last = number;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

int compare_packed(ArrayView<const Packed> a, ArrayView<const Packed> b, ArrayView<const OrderKey> keys, TextEncoding encoding) {
  for (uint64_t i = 0; i < keys.size(); ++i) {
    const Packed &x = a[i], &y = b[i];
    const OrderKey& key = keys[i];
    const bool null_x = x.type == ValueType::Null, null_y = y.type == ValueType::Null;
    if (null_x | null_y) {
      if (null_x && null_y) continue;
      return null_x == key.nulls_first ? -1 : 1;
    }
    int c;
    if (x.type == ValueType::Integer && y.type == ValueType::Integer) {
      c = (x.integer > y.integer) - (x.integer < y.integer);
    } else {
      Value u, v;
      x.load(&u);
      y.load(&v);
      c = compare_values(u, v, key.collation, encoding);
    }
    if (c) return key.descending ? -c : c;
  }
  return 0;
}

bool Sorter::add(ArrayView<const Value> row) {
  if (!store_ && !(store_ = UniquePointer<RowStore>::make(allocator_, allocator_))) [[unlikely]] return false;
  ArrayView<Packed> kept;
  if (!store_->add(row, 0, &kept) || !rows_.push_back(kept)) [[unlikely]] return false;
  // With a LIMIT what cannot be among the first is dropped now and then.
  return keep_ >= rows_.count() / 2 || rows_.count() < 1024 || shrink();
}

bool Sorter::sort() {
  if (rows_.count() < 2) return true;
  List<ArrayView<Packed>> spare(allocator_);
  if (!spare.resize(rows_.count())) [[unlikely]] return false;
  stable_sort(rows_.view(), spare.view(), [&](const ArrayView<Packed>& a, const ArrayView<Packed>& b) {
    return compare_packed(ArrayView<const Packed>(a.data(), a.size()), ArrayView<const Packed>(b.data(), b.size()), keys_, encoding_) < 0;
  });
  return true;
}

bool Sorter::shrink() {
  if (!sort()) [[unlikely]] return false;
  UniquePointer<RowStore> fresh = UniquePointer<RowStore>::make(allocator_, allocator_);
  if (!fresh) [[unlikely]] return false;
  List<Value> values(allocator_);
  if (rows_.count() && !values.resize(rows_[0].size())) [[unlikely]] return false;
  for (uint64_t i = 0; i < keep_; ++i) {
    for (uint64_t k = 0; k < rows_[i].size(); ++k) rows_[i][k].load(&values[k]);
    ArrayView<Packed> kept;
    if (!fresh->add(values.view(), 0, &kept)) [[unlikely]] return false;
    rows_[i] = kept;
  }
  while (rows_.count() > keep_) (void)rows_.remove_at(rows_.count() - 1);
  store_ = util::move(fresh);
  return true;
}

}  // namespace database::sqlite
