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
// BSON, the binary form of documents MongoDB stores and speaks: reading it (every size in it is checked), writing it, and showing it as text. A document is its
// length, then elements of a type byte, a name ended by a zero byte and a value, then a zero byte. Numbers are little endian.
#pragma once
#include "Database/DatabaseTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database::mongo {

enum class BsonType : uint8_t {
  End = 0x00,
  Double = 0x01, String = 0x02, Document = 0x03, Array = 0x04, Binary = 0x05, Undefined = 0x06, ObjectId = 0x07, Boolean = 0x08, Date = 0x09, Null = 0x0A, Regex = 0x0B,
  DbPointer = 0x0C, Code = 0x0D, Symbol = 0x0E, CodeWithScope = 0x0F, Int32 = 0x10, Timestamp = 0x11, Int64 = 0x12, Decimal128 = 0x13,
  MinKey = 0xFF, MaxKey = 0x7F,
};

// How deep documents may be inside each other, here and in the statements a person types (the server stops at 100 for what it stores, and its answers add a few).
constexpr uint32_t kMaxBsonDepth = 180;

// One value: its type and its bytes as they are in the document (a string with its length in front, a document with its own).
struct BsonValue {
  BsonType type = BsonType::End;
  ConstByteView bytes;

  bool is_document() const { return type == BsonType::Document; }
  bool is_array() const { return type == BsonType::Array; }
  bool is_container() const { return is_document() || is_array(); }
  bool is_null() const { return type == BsonType::Null || type == BsonType::Undefined || type == BsonType::End; }

  // The text of a String, Symbol or Code (and the code of a CodeWithScope); "" for anything else.
  StringView string() const;
  // A number (or a boolean, or a date) as an integer; false for other types and for a double that is no integer.
  [[nodiscard]] bool get_int(int64_t* out) const;
  [[nodiscard]] bool get_double(double* out) const;
  // True for true and for a number that is not 0.
  bool truth() const;
  // A Binary's kind and its bytes.
  uint8_t subtype() const { return type == BsonType::Binary && bytes.size() > 4 ? bytes[4] : 0; }
  ConstByteView binary() const;
};

struct BsonElement {
  StringView name;
  BsonValue value;
};

// Goes through the elements of a document or array, checking them: next() gives false at the end, and ok() is then false if the document is not well formed. What is
// inside a nested document is only checked when a reader goes through that.
class BsonReader {
 public:
  BsonReader() = default;
  explicit BsonReader(ConstByteView document);
  explicit BsonReader(const BsonValue& value) : BsonReader(value.is_container() ? value.bytes : ConstByteView()) {}
  bool next(BsonElement* element);
  bool ok() const { return ok_; }

 private:
  bool fail() {
    ok_ = false;
    return false;
  }
  ConstByteView rest_;   // what has not been read, the closing zero byte included
  bool ok_ = false;
};

// Is this one well-formed document, down to the innermost, and not nested deeper than kMaxBsonDepth? (False when memory ran out, too.)
[[nodiscard]] bool bson_is_valid(ConstByteView document, allocators::IAllocator& allocator);
// The element called `name`. False if there is none.
bool bson_find(ConstByteView document, StringView name, BsonValue* out);
inline bool bson_find(const BsonValue& document, StringView name, BsonValue* out) { return document.is_container() && bson_find(document.bytes, name, out); }
uint32_t bson_count(const BsonValue& container);

// Builds documents at the end of a ByteBuffer. A failure (memory, a name with a zero byte in it) is remembered: ok() says whether all went well.
class BsonWriter {
 public:
  explicit BsonWriter(ByteBuffer* out) : out_(*out) {}
  bool ok() const { return ok_; }

  // begin() starts a document (as a document of its own, or as an element) and gives what end() wants to finish it.
  uint64_t begin();
  uint64_t begin(StringView name, BsonType type = BsonType::Document);
  void end(uint64_t start);

  void put(StringView name, const BsonValue& value);
  void put_string(StringView name, StringView text);
  void put_int32(StringView name, int32_t value);
  void put_int64(StringView name, int64_t value);
  void put_bool(StringView name, bool value);
  void put_binary(StringView name, ConstByteView bytes);
  void put_document(StringView name, ConstByteView document) { put(name, BsonValue{BsonType::Document, document}); }
  // The elements of a document, without what is around them.
  void put_elements_of(ConstByteView document);
  // The name of the next element of an array: "0", "1", ...
  void put_indexed(uint32_t index, const BsonValue& value);

 private:
  void header(BsonType type, StringView name);
  void bytes(ConstByteView b) { ok_ = out_.append(b) && ok_; }
  ByteBuffer& out_;
  bool ok_ = true;
};

// --- Values as text

// The value as relaxed Extended JSON (version 2): what MongoDB's own tools write, with {"$oid": "..."} for what JSON does not have.
[[nodiscard]] bool append_json(String* out, const BsonValue& value);
[[nodiscard]] bool append_json(String* out, StringView text);
// The value the way a cell of a table shows it: text without quotes, a date as 2024-05-06T07:08:09.123Z, bytes as \x00ff, documents as JSON.
[[nodiscard]] bool append_plain(String* out, const BsonValue& value);
DbType db_type_of(const BsonValue& value);
// What MongoDB calls the type in {$type: "..."}: "string", "int", "objectId".
const char* bson_type_name(BsonType type);

// Milliseconds since 1970 as "2024-05-06T07:08:09.123Z" (without the fraction when it is 0). Only for the years 0 to 9999.
[[nodiscard]] bool append_iso_date(String* out, int64_t milliseconds);
// Reads "2024-05-06", "2024-05-06T07:08", "2024-05-06 07:08:09.123Z", "...+02:00". A time without a zone is taken as UTC.
[[nodiscard]] bool parse_iso_date(StringView text, int64_t* milliseconds);
// The milliseconds of a day and time of the calendar; month from 1, and anything out of its range carries over, as in JavaScript.
int64_t date_from_parts(int64_t year, int64_t month, int64_t day, int64_t hour, int64_t minute, int64_t second, int64_t millisecond);

// Decimal128 (34 digits, IEEE 754 in its binary integer form). Reading is exact or refused.
[[nodiscard]] bool append_decimal128(String* out, uint64_t low, uint64_t high);
[[nodiscard]] bool parse_decimal128(StringView text, uint64_t* low, uint64_t* high);

[[nodiscard]] bool append_base64(String* out, ConstByteView data);
[[nodiscard]] bool parse_base64(StringView text, ByteBuffer* out);
[[nodiscard]] bool append_hex(String* out, ConstByteView data);
[[nodiscard]] bool parse_hex(StringView text, ByteBuffer* out);

}  // namespace database::mongo
