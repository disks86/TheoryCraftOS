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

// A value as JSON and chat templates know it: nothing, true/false, a number, text, an array or an object. The assistant's one dynamic type: tool
// definitions and calls, the model registries' answers, the settings file and the variables of the template language (Template.hpp) are all made of it.
//
// Arrays and objects are shared, as in Python and JavaScript: a copy of a Value refers to the same items (copy() makes separate ones). An object keeps its
// members in the order they were added, which is the order they are written in. Not for use from several threads at once.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace ai {

class Value {
 public:
  // Undefined is the template language's "no such thing"; JSON never reads it and writes it as null.
  enum class Kind : uint8_t { Undefined, Null, Bool, Int, Float, Text, Array, Object };

  Value() = default;
  static Value null() { return of_kind(Kind::Null); }
  static Value boolean(bool b);
  static Value integer(int64_t i);
  static Value number(double d);
  // Text, arrays and objects take memory: Undefined when there was none.
  static Value text(allocators::IAllocator& allocator, StringView text);
  static Value array(allocators::IAllocator& allocator);
  static Value object(allocators::IAllocator& allocator);

  Kind kind() const { return kind_; }
  bool defined() const { return kind_ != Kind::Undefined; }
  bool is_null() const { return kind_ == Kind::Null; }
  bool is_bool() const { return kind_ == Kind::Bool; }
  bool is_int() const { return kind_ == Kind::Int; }
  bool is_number() const { return kind_ == Kind::Int || kind_ == Kind::Float; }
  bool is_text() const { return kind_ == Kind::Text; }
  bool is_array() const { return kind_ == Kind::Array; }
  bool is_object() const { return kind_ == Kind::Object; }

  // The value as a type; what another kind gives is the fallback.
  bool as_bool(bool fallback = false) const { return is_bool() ? integer_ != 0 : fallback; }
  int64_t as_int(int64_t fallback = 0) const;
  double as_number(double fallback = 0) const;
  StringView as_text() const { return is_text() ? node_->text.view() : StringView(); }
  // What a condition makes of it (Python's rules: zero and everything empty is false).
  bool truthy() const;

  // Arrays and objects: how many items. Text: bytes. 0 for the others.
  uint64_t size() const;
  // Item `index` of an array, or the value of the index-th member of an object; Undefined past the end.
  const Value& at(uint64_t index) const;
  StringView key_at(uint64_t index) const;      // the name of an object's index-th member
  // The member called `key`; Undefined if there is none (or this is no object).
  const Value& get(StringView key) const;
  bool has(StringView key) const { return find(key) != ~uint64_t{0}; }

  // Adding. False if memory ran out or this is the wrong kind.
  [[nodiscard]] bool push(const Value& item);
  [[nodiscard]] bool set(StringView key, const Value& value);      // replaces a member of that name
  [[nodiscard]] bool set_text(StringView key, StringView text);
  bool remove(StringView key);      // whether there was one

  // The same structure with arrays and objects of its own.
  Value copy(allocators::IAllocator& allocator) const;
  bool equals(const Value& other) const;

 private:
  struct Node {
    explicit Node(allocators::IAllocator& a) : allocator(a), text(a), items(a), keys(a) {}
    allocators::IAllocator& allocator;
    String text;
    List<Value> items;
    List<String> keys;      // (an object's: as many as items)
  };
  static Value of_kind(Kind kind) {
    Value v;
    v.kind_ = kind;
    return v;
  }
  static Value with_node(Kind kind, allocators::IAllocator& allocator);
  uint64_t find(StringView key) const;

  Kind kind_ = Kind::Undefined;
  union {
    int64_t integer_ = 0;
    double number_;
  };
  SharedPointer<Node> node_;
};

// Reads one JSON document (RFC 8259). Undefined if it is not one: what is wrong is not said, since the text always comes from a machine. Nesting is limited
// to 64 levels and numbers outside an int64 become doubles.
Value parse_json(allocators::IAllocator& allocator, StringView text);
// Reads the JSON value at the start of `text` (blanks before it are skipped) and says how many bytes it took: for values inside other text. 0 and Undefined if
// there is none.
Value parse_json_prefix(allocators::IAllocator& allocator, StringView text, uint64_t* used);

struct JsonStyle {
  uint32_t indent = 0;            // spaces per level; 0: all on one line
  bool spaces = false;            // ", " and ": " as Python's json.dumps writes them (which is what models were trained on), not "," and ":"
};
// Appends `value` as JSON. False if memory ran out.
[[nodiscard]] bool write_json(const Value& value, const JsonStyle& style, String* out);
[[nodiscard]] bool write_json_text(StringView text, String* out);      // a quoted string

}  // namespace ai
