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

#include "Document/Pdf/Reader/PdfObject.hpp"

namespace document::pdf {

Object Object::boolean(bool v) {
  Object o;
  o.kind_ = Kind::Boolean;
  o.integer_ = v;
  return o;
}
Object Object::integer(int64_t v) {
  Object o;
  o.kind_ = Kind::Integer;
  o.integer_ = v;
  return o;
}
Object Object::real(double v) {
  Object o;
  o.kind_ = Kind::Real;
  o.real_ = v;
  return o;
}
Object Object::reference(Reference r) {
  Object o;
  o.kind_ = Kind::Reference;
  o.integer_ = r.number;
  o.generation_ = r.generation;
  return o;
}
Object Object::text(allocators::IAllocator& allocator, Kind kind, ConstByteView bytes) {
  Object o;
  o.text_ = SharedPointer<ByteBuffer>::make(allocator, allocator);
  if (!o.text_ || !o.text_->append(bytes)) [[unlikely]] return Object();
  o.kind_ = kind;
  return o;
}
Object Object::array(SharedPointer<Array> items) {
  Object o;
  if (!items) return o;
  o.kind_ = Kind::Array;
  o.array_ = util::move(items);
  return o;
}
Object Object::dictionary(SharedPointer<Dictionary> entries) {
  Object o;
  if (!entries) return o;
  o.kind_ = Kind::Dictionary;
  o.dictionary_ = util::move(entries);
  return o;
}
Object Object::stream(SharedPointer<Dictionary> entries, const StreamData& data) {
  Object o = dictionary(util::move(entries));
  if (o.kind_ != Kind::Dictionary) return o;
  o.kind_ = Kind::Stream;
  o.dictionary_->stream_ = data;
  return o;
}

int64_t Object::as_int(int64_t otherwise) const {
  if (kind_ == Kind::Integer) return integer_;
  if (kind_ != Kind::Real) return otherwise;
  if (!(real_ > -9.0e18 && real_ < 9.0e18)) return otherwise;   // (also what is not a number)
  return static_cast<int64_t>(real_);
}
double Object::as_number(double otherwise) const {
  return kind_ == Kind::Integer ? static_cast<double>(integer_) : kind_ == Kind::Real ? real_ : otherwise;
}
const void* Object::identity() const {
  if (dictionary_) return dictionary_.get();
  if (array_) return array_.get();
  return text_.get();
}

const Object& Dictionary::get(StringView key) const {
  for (const Entry& e : entries_.view())
    if (e.key.text_view().equals(key)) return e.value;
  return null_;
}
bool Dictionary::set(const Object& key, const Object& value) {
  for (Entry& e : entries_.view())
    if (e.key.text_view().equals(key.text_view())) {
      e.value = value;
      return true;
    }
  return entries_.push_back(Entry{key, value});
}

void Parser::skip_space() {
  while (position_ < data_.size()) {
    const uint8_t c = data_[position_];
    if (c == '%') {
      while (position_ < data_.size() && data_[position_] != '\n' && data_[position_] != '\r') ++position_;
    } else if (is_space(c)) {
      ++position_;
    } else {
      return;
    }
  }
}

bool Parser::next(Object* out, bool references) { return parse(out, references, 0); }

bool Parser::parse(Object* out, bool references, uint32_t depth) {
  *out = Object();
  skip_space();
  const int32_t c = peek();
  if (c < 0) return false;
  if ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.') {
    const uint64_t start = position_;
    if (number(out)) {
      // "12 0 R": looked at only where a reference may be, and only for a whole number that could be an object's
      if (!references || !out->is_integer() || out->as_int() < 0 || out->as_int() > INT32_MAX || c == '+' || c == '-') return true;
      uint64_t at = position_;
      uint32_t generation = 0;
      if (!unsigned_at(&at, &generation)) return true;
      while (at < data_.size() && is_space(data_[at])) ++at;
      if (at < data_.size() && data_[at] == 'R' && (at + 1 == data_.size() || !is_regular(data_[at + 1]))) {
        position_ = at + 1;
        *out = Object::reference({static_cast<uint32_t>(out->as_int()), generation});
      }
      return true;
    }
    position_ = start;   // (not a number after all: a keyword that starts like one)
  }
  switch (c) {
    case '(': return literal_string(out);
    case '/': return name(out);
    case '[': return array(out, references, depth);
    case '<': return peek(1) == '<' ? dictionary(out, references, depth) : hex_string(out);
    default: break;
  }
  const uint64_t start = position_;
  if (is_delimiter(static_cast<uint8_t>(c))) position_ += c == '>' && peek(1) == '>' ? 2 : 1;
  else
    while (position_ < data_.size() && is_regular(data_[position_])) ++position_;
  const ConstByteView word = data_.subview(start, position_ - start);
  const StringView text(word);
  if (text.equals("true") || text.equals("false")) {
    *out = Object::boolean(text.equals("true"));
    return true;
  }
  if (text.equals("null")) return true;
  *out = Object::text(allocator_, Object::Kind::Keyword, word);
  return !out->is_null() || out_of_memory();
}

// An unsigned number after white space at *at, followed by white space; moves *at behind it.
bool Parser::unsigned_at(uint64_t* at, uint32_t* out) const {
  uint64_t p = *at;
  while (p < data_.size() && is_space(data_[p])) ++p;
  const uint64_t first = p;
  uint64_t value = 0;
  while (p < data_.size() && data_[p] >= '0' && data_[p] <= '9' && p - first < 10) value = value * 10 + (data_[p++] - '0');
  if (p == first || p == *at || p >= data_.size() || !is_space(data_[p]) || value > UINT32_MAX) return false;
  *at = p;
  *out = static_cast<uint32_t>(value);
  return true;
}

// Numbers as files have them: "12", "-.5", "+7.", "--5" (read as -5, as other programs do) and "12-34" (the rest is dropped).
bool Parser::number(Object* out) {
  bool negative = false, digits = false, real = false, overflow = false;
  while (peek() == '+' || peek() == '-') {
    negative |= peek() == '-';
    ++position_;
  }
  int64_t whole = 0;
  double value = 0, scale = 1;
  for (int32_t c = peek(); (c >= '0' && c <= '9') || c == '.'; c = peek()) {
    ++position_;
    if (c == '.') {
      if (real) break;
      real = true;
      continue;
    }
    digits = true;
    const int32_t d = c - '0';
    if (real) {
      if (scale < 1e17) {   // (digits past what a double holds say nothing)
        scale *= 10;
        value = value * 10 + d;
      }
    } else {
      if (value < 1e300) value = value * 10 + d;
      overflow |= whole > (INT64_MAX - d) / 10;
      if (!overflow) whole = whole * 10 + d;
    }
  }
  const int32_t after = peek();
  if (!digits && after >= 0 && is_regular(static_cast<uint8_t>(after))) return false;
  if (digits && after == '-')
    while (position_ < data_.size() && ((data_[position_] >= '0' && data_[position_] <= '9') || data_[position_] == '-' || data_[position_] == '.')) ++position_;
  *out = real || overflow ? Object::real(negative ? -value / scale : value / scale) : Object::integer(negative ? -whole : whole);
  return true;
}

bool Parser::finish_string(ByteBuffer* text, Object* out) {
  if (decrypter_ && !decrypter_->decrypt_string(owner_, text)) [[unlikely]] return out_of_memory();
  *out = Object::text(allocator_, Object::Kind::String, text->view());
  return !out->is_null() || out_of_memory();
}

bool Parser::literal_string(Object* out) {
  ByteBuffer text(allocator_);
  ++position_;
  uint32_t open = 1;
  while (position_ < data_.size()) {
    uint8_t c = data_[position_++];
    if (c == '(') ++open;
    else if (c == ')') {
      if (--open == 0) break;
    } else if (c == '\r') {   // an end of line in a string is one line feed (7.3.4.2)
      position_ += peek() == '\n';
      c = '\n';
    } else if (c == '\\') {
      const int32_t e = peek();
      if (e < 0) break;
      ++position_;
      switch (e) {
        case 'n': c = '\n'; break;
        case 'r': c = '\r'; break;
        case 't': c = '\t'; break;
        case 'b': c = '\b'; break;
        case 'f': c = '\f'; break;
        case '\r': position_ += peek() == '\n'; continue;
        case '\n': continue;
        default:
          c = static_cast<uint8_t>(e);
          if (e >= '0' && e <= '7') {
            uint32_t v = static_cast<uint32_t>(e - '0');
            for (uint32_t n = 0; n < 2 && peek() >= '0' && peek() <= '7'; ++n) v = v * 8 + (data_[position_++] - '0');
            c = static_cast<uint8_t>(v);
          }
      }
    }
    if (!text.put8(c)) [[unlikely]] return out_of_memory();
  }
  return finish_string(&text, out);
}

bool Parser::hex_string(Object* out) {
  ByteBuffer text(allocator_);
  ++position_;
  int32_t high = -1;
  while (position_ < data_.size()) {
    const uint8_t c = data_[position_++];
    if (c == '>') break;
    const int32_t d = hex_digit(c);
    if (d < 0) continue;
    if (high < 0) {
      high = d;
      continue;
    }
    if (!text.put8(static_cast<uint8_t>(high << 4 | d))) [[unlikely]] return out_of_memory();
    high = -1;
  }
  if (high >= 0 && !text.put8(static_cast<uint8_t>(high << 4))) [[unlikely]] return out_of_memory();
  return finish_string(&text, out);
}

bool Parser::name(Object* out) {
  ByteBuffer text(allocator_);
  ++position_;
  while (position_ < data_.size() && is_regular(data_[position_])) {
    uint8_t c = data_[position_++];
    if (c == '#' && peek() >= 0 && peek(1) >= 0) {
      const int32_t h = hex_digit(data_[position_]), l = hex_digit(data_[position_ + 1]);
      if (h >= 0 && l >= 0) {
        c = static_cast<uint8_t>(h << 4 | l);
        position_ += 2;
      }
    }
    if (!text.put8(c)) [[unlikely]] return out_of_memory();
  }
  *out = Object::text(allocator_, Object::Kind::Name, text.view());
  return !out->is_null() || out_of_memory();
}

bool Parser::array(Object* out, bool references, uint32_t depth) {
  ++position_;
  SharedPointer<Array> items = SharedPointer<Array>::make(allocator_, allocator_);
  if (!items) [[unlikely]] return out_of_memory();
  if (depth < kMaxDepth) {
    while (items->count() < kMaxItems) {
      skip_space();
      if (peek() == ']') {
        ++position_;
        break;
      }
      const uint64_t before = position_;
      Object item;
      if (!parse(&item, references, depth + 1)) {
        if (failed_) [[unlikely]] return false;
        break;
      }
      if (item.is_keyword("endobj") || item.is_keyword("endstream") || item.is_keyword(">>")) {   // the bracket is missing
        position_ = before;
        break;
      }
      if (!item.is_keyword() && !items->add(item)) [[unlikely]] return out_of_memory();
    }
  }
  *out = Object::array(util::move(items));
  return true;
}

bool Parser::dictionary(Object* out, bool references, uint32_t depth) {
  position_ += 2;
  SharedPointer<Dictionary> entries = SharedPointer<Dictionary>::make(allocator_, allocator_);
  if (!entries) [[unlikely]] return out_of_memory();
  if (depth < kMaxDepth) {
    while (entries->entries().size() < kMaxItems) {
      skip_space();
      uint64_t before = position_;
      Object key, value;
      if (!parse(&key, false, depth + 1)) {
        if (failed_) [[unlikely]] return false;
        break;
      }
      if (key.is_keyword(">>")) break;
      if (key.is_keyword("endobj") || key.is_keyword("stream") || key.is_keyword("endstream")) {   // the end is missing
        position_ = before;
        break;
      }
      if (!key.is_name()) continue;
      before = position_;
      if (!parse(&value, references, depth + 1)) {
        if (failed_) [[unlikely]] return false;
        break;
      }
      if (value.is_keyword()) {   // no value: what it is belongs to the dictionary
        position_ = before;
        if (!value.is_keyword(">>") && !value.is_keyword("endobj")) (void)parse(&value, false, depth + 1);
        continue;
      }
      if (!value.is_null() && !entries->set(key, value)) [[unlikely]] return out_of_memory();
    }
  }
  *out = Object::dictionary(util::move(entries));
  return true;
}

}  // namespace document::pdf
