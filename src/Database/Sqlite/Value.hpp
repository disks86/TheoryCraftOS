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

// A value of SQLite: NULL, a 64-bit whole number, a real number, text or bytes; and the rules by which values are compared and turned into one another.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Database/Sqlite/Common.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace database::sqlite {

// Bytes that several values share: they are freed with the last one. Not for use by several threads at a time (values never leave their connection).
class SharedBytes {
 public:
  SharedBytes() = default;
  ~SharedBytes() { release(); }
  SharedBytes(const SharedBytes& other) : head_(other.head_) { if (head_) ++head_->references; }
  SharedBytes(SharedBytes&& other) : head_(other.head_) { other.head_ = nullptr; }
  SharedBytes& operator=(const SharedBytes& other) {
    if (other.head_) ++other.head_->references;
    release();
    head_ = other.head_;
    return *this;
  }
  SharedBytes& operator=(SharedBytes&& other) {
    if (this != &other) {
      release();
      head_ = other.head_;
      other.head_ = nullptr;
    }
    return *this;
  }
  // Makes this the only owner of `size` new bytes (not cleared). False if memory ran out.
  [[nodiscard]] bool create(allocators::IAllocator& allocator, uint64_t size);
  // The bytes, to fill in right after create().
  ByteView bytes() const { return head_ ? ByteView(reinterpret_cast<uint8_t*>(head_ + 1), head_->size) : ByteView(); }   // (they follow the head in its allocation)
  void release();

 private:
  struct alignas(16) Head {
    allocators::IAllocator* allocator;
    uint64_t size;
    uint32_t references;
  };
  Head* head_ = nullptr;
};

enum class ValueType : uint8_t { Null, Integer, Real, Text, Blob };
enum class TextEncoding : uint8_t { Utf8 = 1, Utf16Le = 2, Utf16Be = 3 };
enum class Collation : uint8_t { Binary, NoCase, RTrim };
// What a column (or an expression that is one) makes of the values put in it. None: no affinity at all (an expression); Blob: a column that takes values as they are.
enum class Affinity : uint8_t { None, Blob, Text, Numeric, Integer, Real };
constexpr bool is_numeric(Affinity a) { return a >= Affinity::Numeric; }

constexpr uint64_t kMaxValueBytes = 1000000000;   // SQLite's own limit for a text, a blob or a row

class Value {
 public:
  Value() = default;

  static Value of(int64_t v) {
    Value x;
    x.set_integer(v);
    return x;
  }
  static Value of_real(double v) {
    Value x;
    x.set_real(v);
    return x;
  }
  // Text and bytes that someone else keeps for longer than the value is used.
  static Value borrowed_text(StringView v) {
    Value x;
    x.borrow(ValueType::Text, v);
    return x;
  }

  ValueType type() const { return type_; }
  bool is_null() const { return type_ == ValueType::Null; }
  bool is_number() const { return type_ == ValueType::Integer || type_ == ValueType::Real; }
  bool is_text() const { return type_ == ValueType::Text; }
  bool is_blob() const { return type_ == ValueType::Blob; }
  bool has_bytes() const { return type_ >= ValueType::Text; }
  int64_t integer() const { return number_.integer; }   // of an Integer
  double real() const { return number_.real; }          // of a Real
  StringView text() const { return StringView(data_, size_); }   // of a Text or Blob
  ConstByteView bytes() const { return text().bytes(); }

  void set_null() {
    type_ = ValueType::Null;
    json_ = false;
    owner_.release();
  }
  void set_integer(int64_t v) {
    set_null();
    type_ = ValueType::Integer;
    number_.integer = v;
  }
  // (NaN becomes NULL, as in SQLite)
  void set_real(double v) {
    set_null();
    if (v != v) return;
    type_ = ValueType::Real;
    number_.real = v;
  }
  void set_bool(bool v) { set_integer(v ? 1 : 0); }
  void borrow(ValueType type, StringView v) {
    set_null();
    type_ = type;
    data_ = v.data() ? v.data() : "";
    size_ = v.size();
  }
  // A part of shared bytes.
  void share(ValueType type, const SharedBytes& bytes, uint64_t offset, uint64_t size) {
    SharedBytes keep = bytes;
    const ByteView part = keep.bytes().subview(offset, size);
    set_null();
    type_ = type;
    owner_ = util::move(keep);
    data_ = reinterpret_cast<const char*>(part.data());
    size_ = size;
    if (!data_) data_ = "";
  }
  [[nodiscard]] bool copy(allocators::IAllocator& allocator, ValueType type, StringView v);
  [[nodiscard]] bool copy_text(allocators::IAllocator& allocator, StringView v) { return copy(allocator, ValueType::Text, v); }
  // Takes the same bytes as another type (CAST of text to a blob and back).
  void relabel(ValueType type) {
    type_ = type;
    json_ = false;
  }
  // A shorter piece of the same bytes.
  void slice(uint64_t offset, uint64_t size) {
    const StringView part = text().substr(offset, size);
    data_ = size ? part.data() : "";
    size_ = size;
  }
  // Makes sure that the value does not depend on memory someone else owns.
  [[nodiscard]] bool own(allocators::IAllocator& allocator) {
    if (!has_bytes() || size_ == 0 || owner_.bytes().size()) return true;
    const bool json = json_;
    const bool ok = copy(allocator, type_, text());
    json_ = json;
    return ok;
  }
  // What the JSON functions made is put into other JSON as it is, and not as text.
  bool is_json() const { return json_; }
  void mark_json(bool json) { json_ = json; }

 private:
  union Number {
    int64_t integer;
    double real;
  };
  Number number_{0};
  const char* data_ = "";
  uint64_t size_ = 0;
  SharedBytes owner_;
  ValueType type_ = ValueType::Null;
  bool json_ = false;
};

// --- Conversions. The text of a number is written to `scratch` when one is needed; the views stay valid as long as it and the value do.
[[nodiscard]] bool value_text(const Value& v, String* scratch, StringView* out, TextEncoding encoding = TextEncoding::Utf8);
[[nodiscard]] bool append_value_text(String* out, const Value& v);
[[nodiscard]] bool make_text(allocators::IAllocator& allocator, Value* v);   // a number becomes its text, a blob text with the same bytes
int64_t value_integer(const Value& v);   // like sqlite3_value_int64: the number at the start of a text, 0 for none
double value_real(const Value& v);
// (bytes in a blob are text in the encoding of the database)
int64_t value_integer(const Value& v, TextEncoding encoding);
double value_real(const Value& v, TextEncoding encoding);
// The value as a number for arithmetic: text gives the number at its start (or 0), NULL stays NULL.
Value numeric_operand(const Value& v, TextEncoding encoding = TextEncoding::Utf8);
// Whether the value is true in a condition. `null_result` for NULL.
bool value_truth(const Value& v, bool null_result, TextEncoding encoding = TextEncoding::Utf8);

// Changes the value the way storing it in a column of that affinity does.
[[nodiscard]] bool apply_affinity(allocators::IAllocator& allocator, Value* v, Affinity affinity);
// Text that is a number becomes one, anything else stays (what a comparison with a number does).
void apply_comparison_numeric(Value* v);
// CAST(v AS ...)
[[nodiscard]] bool cast_value(allocators::IAllocator& allocator, Value* v, Affinity affinity, TextEncoding encoding);
// The affinity a declared type ("VARCHAR(40)") gives a column.
Affinity affinity_of_type(StringView declared);

// A text up to its first NUL, where most of SQLite's functions stop.
StringView until_nul(StringView s);

// --- Comparing: <0, 0, >0. NULL < numbers < text < blobs.
int compare_text(StringView a, StringView b, Collation collation, TextEncoding encoding);
int compare_values(const Value& a, const Value& b, Collation collation, TextEncoding encoding);
// Equal values have equal hashes (whatever the collation, which the hash does not know: pass it so that it can be allowed for).
uint64_t hash_value(const Value& v, Collation collation, uint64_t seed);
bool find_collation(StringView name, Collation* out);
const char* collation_name(Collation c);

// --- UTF-16 databases keep their text in UTF-16; the engine itself works with UTF-8.
[[nodiscard]] bool utf16_to_utf8(ConstByteView text, bool big_endian, String* out);
[[nodiscard]] bool utf8_to_utf16(StringView text, bool big_endian, ByteBuffer* out);

// The character at `*at` of `text`, reading on leniently over bad bytes like SQLite does. *at < text.size().
uint32_t read_utf8(StringView text, uint64_t* at);
[[nodiscard]] bool append_utf8(String* out, uint32_t c);

}  // namespace database::sqlite
