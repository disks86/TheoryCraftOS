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

// A row (or the key of an index) as SQLite stores it: a header that says the type of every field, and the fields.
#pragma once
#include "Database/Sqlite/Value.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database::sqlite {

// How many bytes a field of this type takes. (10 and 11 are never in a file; they count as nothing.)
constexpr uint64_t serial_bytes(uint64_t type) {
  constexpr uint8_t kSizes[12] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0, 0, 0};
  return type < 12 ? kSizes[type] : (type - 12) / 2;
}

// Makes the value of a field. `bytes` is serial_bytes(type) long. Text and blobs are borrowed from it where they can be (not in a UTF-16 database), unless `copy`.
[[nodiscard]] bool decode_field(allocators::IAllocator& allocator, uint64_t type, ConstByteView bytes, TextEncoding encoding, bool copy, Value* out);

// How the columns of an index are ordered.
struct KeyColumn {
  Collation collation = Collation::Binary;
  bool descending = false;
};
struct KeyInfo {
  ArrayView<const KeyColumn> columns;
  TextEncoding encoding = TextEncoding::Utf8;
  uint64_t own = 0;              // how many of them tell an entry from all others (the primary key in the tree of a table WITHOUT ROWID); 0: all
};

// <0: the record comes before the probe, 0: it begins with it, >0: it comes after it. Only as many fields are looked at as the probe has.
// *valid becomes false when the record makes no sense.
int compare_record(allocators::IAllocator& allocator, ConstByteView record, ArrayView<const Value> probe, const KeyInfo& key, bool* valid);

// Writes the record of `values`. `format4`: the file may use the short types for 0 and 1 (schema format 4). A real number that is a whole one is stored as it where
// `reals` (if given) says that the column has REAL affinity, which turns it back when it is read.
[[nodiscard]] bool encode_record(ArrayView<const Value> values, TextEncoding encoding, bool format4, ArrayView<const bool> reals, ByteBuffer* out);

// Takes a record apart field by field, each when it is asked for. The bytes may be only the beginning of the record: when a field lies behind them the owner is asked
// for all of them.
class RecordReader {
 public:
  class ISource {
   public:
    virtual bool whole_record(ConstByteView* out) = 0;

   protected:
    ~ISource() = default;
  };

  explicit RecordReader(allocators::IAllocator& allocator) : allocator_(allocator), fields_(allocator), converted_(allocator) {}
  // `total`: the length of the record, of which `bytes` is the beginning. False if it makes no sense.
  [[nodiscard]] bool open(ConstByteView bytes, uint64_t total, TextEncoding encoding, ISource* source);
  void close() { fields_.clear(); converted_.clear(); header_at_ = header_size_ = 0; }
  // The number of fields. False for a record that makes no sense.
  [[nodiscard]] bool count(uint32_t* out);
  // A field; *present is false (and *out NULL) when the record has fewer. `copy`: the value has to outlive the record.
  [[nodiscard]] bool field(uint32_t index, bool copy, Value* out, bool* present);

 private:
  struct Field {
    uint64_t type;
    uint64_t offset;
  };
  // A long text that had to be converted from UTF-16: kept, since the row of an outer loop is asked for it again and again.
  struct Converted {
    uint32_t index;
    Value text;
  };
  static constexpr uint64_t kLongBytes = 128;
  bool parse_until(uint32_t index);
  bool need(uint64_t end);

  allocators::IAllocator& allocator_;
  ConstByteView bytes_;
  uint64_t total_ = 0;
  TextEncoding encoding_ = TextEncoding::Utf8;
  ISource* source_ = nullptr;
  List<Field> fields_;
  List<Converted> converted_;
  uint64_t header_size_ = 0, header_at_ = 0, next_offset_ = 0;
};

}  // namespace database::sqlite
