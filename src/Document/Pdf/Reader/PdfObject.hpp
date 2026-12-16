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

// The objects of a PDF file (ISO 32000-1, 7.3) as values, and the parser that makes them out of bytes. An Object is small and cheap to copy: strings, names,
// arrays, dictionaries and streams are shared, and are not changed once they were parsed, so a copy is the same object.
//
// Files are untrusted: the parser takes any bytes, never reads outside the view it was given, limits how deep arrays and dictionaries nest, and gives what it
// could make out of damaged syntax (as every PDF program does) rather than refusing the file.
#pragma once
#include <stdint.h>

#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/StringView.hpp"

namespace document::pdf {

class Object;
class Array;
class Dictionary;

struct Reference {
  uint32_t number = 0, generation = 0;
  bool operator==(const Reference& o) const { return number == o.number && generation == o.generation; }
};

// The bytes of a stream as they are in the file; they are decoded by File::decode().
struct StreamData {
  uint64_t offset = 0, length = 0;   // in the file
  Reference owner;                   // the object it is (the key of an encrypted file depends on it)
};

class Object {
 public:
  enum class Kind : uint8_t { Null, Boolean, Integer, Real, String, Name, Array, Dictionary, Stream, Reference, Keyword };

  Object() = default;
  static Object boolean(bool v);
  static Object integer(int64_t v);
  static Object real(double v);
  static Object reference(Reference r);
  // Null if memory ran out.
  static Object text(allocators::IAllocator& allocator, Kind kind, ConstByteView bytes);   // String, Name or Keyword
  static Object array(SharedPointer<Array> items);
  static Object dictionary(SharedPointer<Dictionary> entries);
  static Object stream(SharedPointer<Dictionary> entries, const StreamData& data);

  Kind kind() const { return kind_; }
  bool is_null() const { return kind_ == Kind::Null; }
  bool is_number() const { return kind_ == Kind::Integer || kind_ == Kind::Real; }
  bool is_integer() const { return kind_ == Kind::Integer; }
  bool is_string() const { return kind_ == Kind::String; }
  bool is_name() const { return kind_ == Kind::Name; }
  bool is_name(StringView name) const { return kind_ == Kind::Name && text_view().equals(name); }
  bool is_keyword() const { return kind_ == Kind::Keyword; }
  bool is_keyword(StringView word) const { return kind_ == Kind::Keyword && text_view().equals(word); }
  bool is_array() const { return kind_ == Kind::Array; }
  bool is_stream() const { return kind_ == Kind::Stream; }
  // A stream is a dictionary too: its own.
  bool is_dictionary() const { return kind_ == Kind::Dictionary || kind_ == Kind::Stream; }
  bool is_reference() const { return kind_ == Kind::Reference; }

  bool as_bool(bool otherwise = false) const { return kind_ == Kind::Boolean ? integer_ != 0 : otherwise; }
  int64_t as_int(int64_t otherwise = 0) const;
  double as_number(double otherwise = 0) const;
  // The bytes of a string, a name (without the slash, its #xx undone) or a keyword; empty for any other kind.
  ConstByteView bytes() const { return text_ ? text_->view() : ConstByteView(); }
  StringView text_view() const { return StringView(bytes()); }
  Reference as_reference() const { return kind_ == Kind::Reference ? Reference{static_cast<uint32_t>(integer_), generation_} : Reference{}; }
  const Array* as_array() const { return kind_ == Kind::Array ? array_.get() : nullptr; }
  const Dictionary* as_dictionary() const { return is_dictionary() ? dictionary_.get() : nullptr; }
  inline StreamData stream_data() const;   // of a stream
  const SharedPointer<Dictionary>& shared_dictionary() const { return dictionary_; }
  // Which shared value this is (caches key on it).
  const void* identity() const;

 private:
  Kind kind_ = Kind::Null;
  uint32_t generation_ = 0;
  union {
    int64_t integer_ = 0;
    double real_;
  };
  SharedPointer<ByteBuffer> text_;
  SharedPointer<Array> array_;
  SharedPointer<Dictionary> dictionary_;
};

class Array {
 public:
  explicit Array(allocators::IAllocator& allocator) : items_(allocator) {}
  uint64_t count() const { return items_.count(); }
  // Null past the end.
  const Object& operator[](uint64_t i) const { return i < items_.count() ? items_[i] : null_; }
  [[nodiscard]] bool add(const Object& item) { return items_.push_back(item); }

 private:
  const Object null_;
  List<Object> items_;
};

class Dictionary {
 public:
  struct Entry {
    Object key, value;
  };
  explicit Dictionary(allocators::IAllocator& allocator) : entries_(allocator) {}
  // As it is in the file: a reference is not followed (File::get() does). Null if it is not there.
  const Object& get(StringView key) const;
  bool has(StringView key) const { return !get(key).is_null(); }
  // Replaces an entry of that key.
  [[nodiscard]] bool set(const Object& key, const Object& value);
  ArrayView<const Entry> entries() const { return entries_.view(); }

 private:
  friend class Object;
  const Object null_;
  List<Entry> entries_;
  StreamData stream_;   // where the bytes are, for the dictionary of a stream
};
StreamData Object::stream_data() const { return kind_ == Kind::Stream && dictionary_ ? dictionary_->stream_ : StreamData{}; }

// White space and delimiters of PDF syntax (7.2.2).
constexpr bool is_space(uint8_t c) { return c == ' ' || (c >= 9 && c <= 13 && c != 11) || c == 0; }
constexpr bool is_delimiter(uint8_t c) { return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%'; }
constexpr bool is_regular(uint8_t c) { return !is_space(c) && !is_delimiter(c); }
// -1 for what is no hexadecimal digit.
constexpr int32_t hex_digit(uint8_t c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

class Parser {
 public:
  static constexpr uint32_t kMaxDepth = 64;
  static constexpr uint64_t kMaxItems = 1u << 22;   // of one array or dictionary

  // Takes the strings of an encrypted file back to what they were, in place.
  class IStringDecrypter {
   public:
    virtual bool decrypt_string(Reference owner, ByteBuffer* text) const = 0;   // false: memory ran out

   protected:
    ~IStringDecrypter() = default;
  };

  Parser(allocators::IAllocator& allocator, ConstByteView data, uint64_t position = 0) : allocator_(allocator), data_(data), position_(position < data.size() ? position : data.size()) {}

  // Every string from here on belongs to the object `owner` and is encrypted.
  void set_decrypter(const IStringDecrypter* decrypter, Reference owner) {
    decrypter_ = decrypter;
    owner_ = owner;
  }
  uint64_t position() const { return position_; }
  void seek(uint64_t position) { position_ = position < data_.size() ? position : data_.size(); }
  bool at_end() const { return position_ >= data_.size(); }
  ConstByteView data() const { return data_; }
  void skip_space();   // and comments

  // The next object: a number, string, name, array, dictionary, or a keyword (everything else: obj, R, an operator). With `references`, "12 0 R" is a reference;
  // a content stream has none. False at the end of the data, or if memory ran out (failed()). A closing bracket with nothing open is a keyword.
  [[nodiscard]] bool next(Object* out, bool references);
  bool failed() const { return failed_; }

 private:
  bool parse(Object* out, bool references, uint32_t depth);
  bool number(Object* out);
  bool literal_string(Object* out);
  bool hex_string(Object* out);
  bool finish_string(ByteBuffer* text, Object* out);
  bool name(Object* out);
  bool array(Object* out, bool references, uint32_t depth);
  bool dictionary(Object* out, bool references, uint32_t depth);
  bool unsigned_at(uint64_t* at, uint32_t* out) const;
  bool out_of_memory() {
    failed_ = true;
    return false;
  }
  int32_t peek(uint64_t ahead = 0) const { return position_ + ahead < data_.size() ? data_[position_ + ahead] : -1; }

  allocators::IAllocator& allocator_;
  ConstByteView data_;
  uint64_t position_;
  const IStringDecrypter* decrypter_ = nullptr;
  Reference owner_;
  bool failed_ = false;
};

}  // namespace document::pdf
