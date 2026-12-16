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

#include "Document/Pdf/Reader/PdfFile.hpp"

namespace document::pdf {

namespace {

constexpr uint32_t kMaxSections = 4096;   // updates of one file
constexpr uint32_t kMaxLoadDepth = 24;

bool is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

uint64_t find(ConstByteView data, StringView word, uint64_t from) {
  const ConstByteView w = word.bytes();
  if (data.size() < w.size()) return UINT64_MAX;
  const uint64_t last = data.size() - w.size();
  for (uint64_t i = from; i <= last; ++i) {
    const void* hit = __builtin_memchr(data.data() + i, w[0], last + 1 - i);
    if (!hit) return UINT64_MAX;
    i = static_cast<uint64_t>(static_cast<const uint8_t*>(hit) - data.data());
    if (data.subview(i, w.size()).equals(w)) return i;
  }
  return UINT64_MAX;
}
uint64_t find_last(ConstByteView data, StringView word) {
  const ConstByteView w = word.bytes();
  if (data.size() < w.size()) return UINT64_MAX;
  for (uint64_t i = data.size() - w.size() + 1; i-- > 0;)
    if (data[i] == w[0] && data.subview(i, w.size()).equals(w)) return i;
  return UINT64_MAX;
}

void skip_blanks(ConstByteView data, uint64_t* at) {
  while (*at < data.size() && is_space(data[*at])) ++*at;
}
// A decimal number after white space.
bool read_number(ConstByteView data, uint64_t* at, uint64_t* out) {
  skip_blanks(data, at);
  const uint64_t first = *at;
  uint64_t value = 0;
  while (*at < data.size() && is_digit(data[*at]) && *at - first < 18) value = value * 10 + (data[(*at)++] - '0');
  *out = value;
  return *at != first;
}

}  // namespace

OpenResult File::open(ConstByteView password) {
  if (!read_) {
    const ConstByteView head = data_.view().at_most(64 * 1024);
    const uint64_t header = find(head, "%PDF-", 0);
    base_ = header == UINT64_MAX ? 0 : header;
    if (!read_tables() && !rebuild()) return header == UINT64_MAX ? OpenResult::NotPdf : OpenResult::Damaged;
    read_ = true;
  }
  OpenResult result = unlock(password);
  if (result != OpenResult::Ok) return result;
  if (repaired_ && !expand_containers()) [[unlikely]] return OpenResult::OutOfMemory;
  if (find_catalog()) return OpenResult::Ok;
  if (repaired_ || !rebuild()) return OpenResult::Damaged;
  unlocked_ = false;
  result = unlock(password);
  if (result != OpenResult::Ok) return result;
  if (!expand_containers()) [[unlikely]] return OpenResult::OutOfMemory;
  return find_catalog() ? OpenResult::Ok : OpenResult::Damaged;
}

File::Entry* File::entry_for(uint32_t number) {
  if (number >= kMaxObjects) return nullptr;
  if (number >= entries_.count()) {
    // (grown by doubling: a file that says its objects one by one must not copy the list each time)
    const uint64_t want = number + 1u > 2 * entries_.capacity() ? number + 1u : 2 * entries_.capacity();
    if (number >= entries_.capacity() && !entries_.reserve(want < 64 ? 64 : want)) [[unlikely]] return nullptr;
    if (!entries_.resize(number + 1u)) [[unlikely]] return nullptr;
  }
  return &entries_[number];
}

// Every section from the last one back (7.5.8.4): the newest says where an object is. False if any is damaged.
bool File::read_tables() {
  const ConstByteView data = bytes();
  const uint64_t tail = data.size() > 2048 ? data.size() - 2048 : 0;
  const uint64_t word = find_last(data.dropped(tail), "startxref");
  if (word == UINT64_MAX) return false;
  uint64_t at = tail + word + 9, position = 0;
  if (!read_number(data, &at, &position)) return false;
  List<uint64_t> seen(allocator_);
  while (seen.count() < kMaxSections) {
    for (const uint64_t s : seen.view())
      if (s == position) return trailer_.is_dictionary();   // (a circle: what is known is known)
    Object section;
    if (!seen.push_back(position) || !read_section(position, &section)) return false;
    const Dictionary* d = section.as_dictionary();
    if (!d) return false;
    if (!trailer_.is_dictionary()) trailer_ = section;
    const Object &hybrid = d->get("XRefStm"), &previous = d->get("Prev");
    if (hybrid.is_number()) {
      Object ignored;
      (void)read_section(static_cast<uint64_t>(hybrid.as_int()), &ignored);
    }
    if (!previous.is_number()) break;
    position = static_cast<uint64_t>(previous.as_int());
  }
  return trailer_.is_dictionary() && !trailer_.as_dictionary()->get("Root").is_null();
}

bool File::read_section(uint64_t position, Object* trailer) {
  const ConstByteView data = bytes();
  if (position >= data.size()) return false;
  Parser parser(allocator_, data, position);
  Object first;
  if (!parser.next(&first, false)) return false;
  if (first.is_keyword("xref")) return read_table(&parser, trailer);
  if (!first.is_integer() || !parse_indirect(position, static_cast<uint32_t>(first.as_int()), true, trailer)) return false;
  return trailer->is_stream() && read_stream_table(*trailer);
}

bool File::read_table(Parser* parser, Object* trailer) {
  const ConstByteView data = bytes();
  uint64_t at = parser->position();
  for (;;) {
    uint64_t start = 0, count = 0;
    if (!read_number(data, &at, &start)) break;
    if (!read_number(data, &at, &count) || start >= kMaxObjects || count > kMaxObjects - start) return false;
    for (uint64_t i = 0; i < count; ++i) {
      uint64_t offset = 0, generation = 0;
      const uint64_t before = at;
      if (!read_number(data, &at, &offset) || !read_number(data, &at, &generation)) {
        at = before;   // (a section that is shorter than it says)
        break;
      }
      skip_blanks(data, &at);
      if (at >= data.size()) return false;
      const uint8_t type = data[at++];
      if (type != 'n' && type != 'f') return false;
      if (i == 0 && start == 1 && type == 'f' && generation == 65535) start = 0;   // (programs that number the first section wrongly)
      Entry* e = entry_for(static_cast<uint32_t>(start + i));
      if (!e) [[unlikely]] return false;
      if (e->kind != Entry::Kind::Unknown) continue;
      e->kind = type == 'n' && offset != 0 ? Entry::Kind::Plain : Entry::Kind::Free;
      e->position = offset;
      e->generation = static_cast<uint32_t>(generation);
    }
  }
  parser->seek(at);
  Object word;
  return parser->next(&word, false) && word.is_keyword("trailer") && parser->next(trailer, true) && trailer->is_dictionary();
}

bool File::read_stream_table(const Object& stream) {
  const Dictionary* d = stream.as_dictionary();
  ByteBuffer table(allocator_);
  if (!decode(stream, &table)) [[unlikely]] return false;
  const Array* widths = d->get("W").as_array();
  if (!widths || widths->count() < 3) return false;
  uint64_t w[3];
  for (uint32_t i = 0; i < 3; ++i) {
    const int64_t v = (*widths)[i].as_int(-1);
    if (v < 0 || v > 8) return false;
    w[i] = static_cast<uint64_t>(v);
  }
  const uint64_t row = w[0] + w[1] + w[2];
  if (row == 0) return false;
  const ConstByteView rows = table.view();
  uint64_t at = 0;
  const Array* index = d->get("Index").as_array();
  const uint64_t sections = index ? index->count() / 2 : 1;
  for (uint64_t s = 0; s < sections; ++s) {
    const int64_t start = index ? (*index)[2 * s].as_int(-1) : 0, count = index ? (*index)[2 * s + 1].as_int(-1) : d->get("Size").as_int(-1);
    if (start < 0 || count < 0 || start >= kMaxObjects) return false;
    for (int64_t i = 0; i < count && row <= rows.size() - at; ++i, at += row) {
      uint64_t field[3] = {1, 0, 0};   // (a type that is left out is 1)
      uint64_t p = at;
      for (uint32_t f = 0; f < 3; ++f) {
        uint64_t v = w[f] ? 0 : field[f];
        for (uint64_t b = 0; b < w[f]; ++b) v = v << 8 | rows[p++];
        field[f] = v;
      }
      if (start + i >= kMaxObjects) break;
      Entry* e = entry_for(static_cast<uint32_t>(start + i));
      if (!e) [[unlikely]] return false;
      if (e->kind != Entry::Kind::Unknown) continue;
      e->kind = field[0] == 1 ? Entry::Kind::Plain : field[0] == 2 ? Entry::Kind::Packed : Entry::Kind::Free;
      e->position = field[1];
      e->generation = static_cast<uint32_t>(field[2]);
    }
  }
  return true;
}

// The tables cannot be trusted: every "12 0 obj" in the file is an object, and the last one of a number is the one that counts.
bool File::rebuild() {
  repaired_ = true;
  forget_objects();
  entries_.clear();
  trailer_ = Object();
  catalog_ = Object();
  const ConstByteView data = bytes();
  bool any = false, streams = true;
  Object root;   // the last catalog seen, for a file that has lost its trailer
  SharedPointer<Dictionary> merged = SharedPointer<Dictionary>::make(allocator_, allocator_);
  if (!merged) [[unlikely]] return false;
  const auto merge = [&](const Object& from) {
    if (!from.is_dictionary() || !from.as_dictionary()->has("Root")) return true;
    constexpr StringView kKeys[] = {"Root", "Encrypt", "ID", "Info"};
    for (const StringView key : kKeys)
      for (const Dictionary::Entry& e : from.as_dictionary()->entries())
        if (e.key.is_name(key) && !merged->set(e.key, e.value)) [[unlikely]] return false;
    return true;
  };
  for (uint64_t i = 1; i + 3 <= data.size(); ++i) {
    if (data[i] == 't' && data.size() - i >= 7 && StringView(data.subview(i, 7)).equals("trailer")) {
      Parser parser(allocator_, data, i + 7);
      Object d;
      if (parser.next(&d, true) && !merge(d)) [[unlikely]] return false;
      continue;
    }
    if (data[i] != 'o' || data[i + 1] != 'b' || data[i + 2] != 'j' || (i + 3 < data.size() && is_regular(data[i + 3]) && !is_digit(data[i + 3]))) continue;
    // backwards: the generation, then the number
    uint64_t p = i;
    uint64_t numbers[2] = {0, 0};
    bool good = true;
    for (uint32_t n = 0; n < 2 && good; ++n) {
      const uint64_t space = p;
      while (p > 0 && is_space(data[p - 1])) --p;
      if (n == 1 && p == space) good = false;
      const uint64_t end = p;
      while (p > 0 && is_digit(data[p - 1]) && end - p < 10) --p;
      if (p == end) good = false;
      for (uint64_t k = p; k < end; ++k) numbers[n] = numbers[n] * 10 + (data[k] - '0');
    }
    if (!good || numbers[1] >= kMaxObjects) continue;
    Entry* e = entry_for(static_cast<uint32_t>(numbers[1]));
    if (!e) [[unlikely]] return false;
    *e = Entry{Entry::Kind::Plain, false, static_cast<uint32_t>(numbers[0]), p};
    any = true;
    Parser parser(allocator_, data, i + 3);
    Object body, word;
    if (!parser.next(&body, true)) {
      if (parser.failed()) [[unlikely]] return false;
      continue;
    }
    i = parser.position() > i + 3 ? parser.position() - 1 : i + 2;
    const Dictionary* d = body.as_dictionary();
    if (!d) continue;
    if (d->get("Type").is_name("Catalog")) root = Object::reference({static_cast<uint32_t>(numbers[1]), static_cast<uint32_t>(numbers[0])});
    if (d->get("Type").is_name("XRef") && !merge(body)) [[unlikely]] return false;
    // what a stream holds is not looked at: it may have text like an object's in it
    if (streams && parser.next(&word, false) && word.is_keyword("stream")) {
      const uint64_t end = find(data, "endstream", parser.position());
      if (end == UINT64_MAX) streams = false;
      else i = end + 8;
    }
  }
  if (!any) return false;
  if (!merged->has("Root") && !root.is_null()) {
    const Object key = Object::text(allocator_, Object::Kind::Name, StringView("Root").bytes());
    if (key.is_null() || !merged->set(key, root)) [[unlikely]] return false;
  }
  trailer_ = Object::dictionary(util::move(merged));
  return true;
}

// The second half of rebuild(), once streams can be decrypted: the objects that are in object streams.
bool File::expand_containers() {
  const uint64_t count = entries_.count();
  List<Reference> streams(allocator_);
  Object root;
  for (uint64_t i = 0; i < count; ++i) {
    if (entries_[i].kind != Entry::Kind::Plain) continue;
    Object o;
    if (!parse_indirect(entries_[i].position, static_cast<uint32_t>(i), false, &o) || !o.is_stream()) continue;
    if (o.as_dictionary()->get("Type").is_name("ObjStm") && !streams.push_back({static_cast<uint32_t>(i), 0})) [[unlikely]] return false;
  }
  for (const Reference& r : streams.view()) {
    const Container* c = container(r.number);
    if (!c) continue;
    const uint64_t position = entries_[r.number].position, first = c->first, objects = c->count;
    const SharedPointer<ByteBuffer> data = c->data;
    uint64_t at = 0;
    for (uint64_t i = 0; i < objects; ++i) {
      uint64_t number = 0, offset = 0;
      if (!read_number(data->view(), &at, &number) || !read_number(data->view(), &at, &offset) || at > first) break;
      if (number >= kMaxObjects) continue;
      Entry* e = entry_for(static_cast<uint32_t>(number));
      if (!e) [[unlikely]] return false;
      const uint64_t there = e->kind == Entry::Kind::Plain ? e->position : e->kind == Entry::Kind::Packed && e->position < entries_.count() ? entries_[e->position].position : 0;
      if (e->kind != Entry::Kind::Unknown && there > position) continue;   // (what is further on in the file is newer)
      *e = Entry{Entry::Kind::Packed, false, static_cast<uint32_t>(i), r.number};
    }
  }
  objects_.clear();
  // Without a trailer the catalog may have been in one of them.
  if (!trailer_.as_dictionary() || trailer_.as_dictionary()->has("Root")) return true;
  for (uint64_t i = 0; i < entries_.count(); ++i) {
    const Object o = load(static_cast<uint32_t>(i));
    if (o.is_dictionary() && o.as_dictionary()->get("Type").is_name("Catalog")) catalog_ = o;
  }
  return true;
}

// "12 0 obj ... " at `position`. With `lengths` a stream's length is worked out, which may load another object.
bool File::parse_indirect(uint64_t position, uint32_t number, bool lengths, Object* out) {
  const ConstByteView data = bytes();
  if (position >= data.size()) return false;
  uint64_t at = position, n = 0, generation = 0;
  if (!read_number(data, &at, &n) || n != number || !read_number(data, &at, &generation)) return false;
  skip_blanks(data, &at);
  if (data.size() - at < 3 || !StringView(data.subview(at, 3)).equals("obj")) return false;
  Parser parser(allocator_, data, at + 3);
  const Reference owner{number, static_cast<uint32_t>(generation)};
  if (encrypted_ && unlocked_ && number != encrypt_object_) parser.set_decrypter(&decryption_, owner);
  if (!parser.next(out, true)) return false;
  if (out->is_keyword()) *out = Object();   // ("obj endobj")
  if (!out->is_dictionary()) return true;
  parser.skip_space();
  uint64_t start = parser.position();
  if (data.size() - start < 6 || !StringView(data.subview(start, 6)).equals("stream")) return true;
  start += 6;
  while (start < data.size() && data[start] == ' ') ++start;
  if (start < data.size() && data[start] == '\r') ++start;
  if (start < data.size() && data[start] == '\n') ++start;
  StreamData stream{start, 0, owner};
  if (lengths) stream.length = stream_length(start, out->as_dictionary()->get("Length"));
  *out = Object::stream(out->shared_dictionary(), stream);
  return true;
}

// The length a stream says it has, if "endstream" is there; else up to where that is.
uint64_t File::stream_length(uint64_t start, const Object& length) {
  const ConstByteView data = bytes();
  const int64_t said = resolve(length).as_int(-1);
  if (said >= 0 && static_cast<uint64_t>(said) <= data.size() - start) {
    uint64_t at = start + static_cast<uint64_t>(said);
    skip_blanks(data, &at);
    if (data.size() - at >= 9 && StringView(data.subview(at, 9)).equals("endstream")) return static_cast<uint64_t>(said);
  }
  uint64_t end = find(data, "endstream", start);
  if (end == UINT64_MAX) end = find(data, "endobj", start);
  if (end == UINT64_MAX) return data.size() - start;
  if (end > start && data[end - 1] == '\n') --end;
  if (end > start && data[end - 1] == '\r') --end;
  return end - start;
}

Object File::resolve(const Object& object) {
  if (!object.is_reference()) return object;
  Object o = object;
  for (uint32_t i = 0; i < 16 && o.is_reference(); ++i) o = load(o.as_reference().number);
  return o.is_reference() ? Object() : o;
}

Object File::get(const Dictionary* dictionary, StringView key, StringView short_key) {
  Object o = get(dictionary, key);
  return o.is_null() ? get(dictionary, short_key) : o;
}

Object File::load(uint32_t number) {
  if (number >= entries_.count() || depth_ >= kMaxLoadDepth) return Object();
  if (const Object* known = objects_.find(number)) return *known;
  const Entry entry = entries_[number];
  if (entry.loading || entry.kind == Entry::Kind::Unknown || entry.kind == Entry::Kind::Free) return Object();
  entries_[number].loading = true;
  ++depth_;
  const Object o = entry.kind == Entry::Kind::Plain ? load_plain(number, entry) : load_packed(number, entry);
  --depth_;
  if (number < entries_.count()) entries_[number].loading = false;
  (void)objects_.put(number, o);   // (without memory it is read again the next time)
  return o;
}

Object File::load_plain(uint32_t number, const Entry& entry) {
  Object o;
  if (parse_indirect(entry.position, number, true, &o)) return o;
  if (repaired_ || !read_) return Object();
  // The table is wrong here, so it is not to be trusted anywhere. What was read from it is still good.
  const Object trailer = trailer_, catalog = catalog_;
  if (!rebuild() || !expand_containers()) return Object();
  trailer_ = trailer;
  catalog_ = catalog;
  if (number >= entries_.count()) return Object();
  const Entry found = entries_[number];
  if (found.kind == Entry::Kind::Packed) return load_packed(number, found);
  return found.kind == Entry::Kind::Plain && parse_indirect(found.position, number, true, &o) ? o : Object();
}

const File::Container* File::container(uint32_t number) {
  for (Container& c : containers_.view())
    if (c.number == number) {
      c.used = ++container_clock_;
      return &c;
    }
  if (number >= entries_.count() || entries_[number].kind != Entry::Kind::Plain) return nullptr;   // (one in another does not exist)
  const Object stream = load(number);
  if (!stream.is_stream()) return nullptr;
  Container c;
  c.number = number;
  c.data = SharedPointer<ByteBuffer>::make(allocator_, allocator_);
  if (!c.data || !decode(stream, c.data.get())) [[unlikely]] return nullptr;
  const int64_t first = get(stream.as_dictionary(), "First").as_int(-1), count = get(stream.as_dictionary(), "N").as_int(-1);
  if (first < 0 || count < 0 || static_cast<uint64_t>(first) > c.data->size()) return nullptr;
  c.first = static_cast<uint64_t>(first);
  c.count = static_cast<uint64_t>(count);
  c.used = ++container_clock_;
  if (containers_.count() < kContainers) return containers_.push_back(c) ? &containers_[containers_.count() - 1] : nullptr;
  uint64_t oldest = 0;
  for (uint64_t i = 1; i < containers_.count(); ++i)
    if (containers_[i].used < containers_[oldest].used) oldest = i;
  containers_[oldest] = util::move(c);
  return &containers_[oldest];
}

Object File::load_packed(uint32_t number, const Entry& entry) {
  if (entry.position >= kMaxObjects) return Object();
  const Container* c = container(static_cast<uint32_t>(entry.position));
  if (!c) return Object();
  const SharedPointer<ByteBuffer> data = c->data;   // (kept while this parses)
  const uint64_t first = c->first, count = c->count;
  // Where the index says it is, but only if the number is right; else the one with the number.
  uint64_t at = 0, found = UINT64_MAX;
  for (uint64_t i = 0; i < count; ++i) {
    uint64_t n = 0, offset = 0;
    if (!read_number(data->view(), &at, &n) || !read_number(data->view(), &at, &offset) || at > first) break;
    if (n == number) {
      found = offset;
      if (i >= entry.generation) break;
    }
  }
  if (found == UINT64_MAX || found >= data->size() - first) return Object();
  Parser parser(allocator_, data->view(), first + found);
  Object o;
  return parser.next(&o, true) && !o.is_keyword() ? o : Object();
}

bool File::find_catalog() {
  const Dictionary* t = trailer();
  Object root = t ? get(t, "Root") : Object();
  if (!root.is_dictionary()) root = catalog_;
  if (!root.is_dictionary() || !get(root.as_dictionary(), "Pages").is_dictionary()) return false;
  catalog_ = root;
  return true;
}

Object File::deep_resolve(const Object& object, uint32_t depth) {
  const Object o = resolve(object);
  if (depth == 0 || !o.is_dictionary()) return o;
  SharedPointer<Dictionary> copy = SharedPointer<Dictionary>::make(allocator_, allocator_);
  if (!copy) [[unlikely]] return Object();
  for (const Dictionary::Entry& e : o.as_dictionary()->entries())
    if (!copy->set(e.key, deep_resolve(e.value, depth - 1))) [[unlikely]] return Object();
  return Object::dictionary(util::move(copy));
}

OpenResult File::unlock(ConstByteView password) {
  const Dictionary* t = trailer();
  const Object said = t ? t->get("Encrypt") : Object();
  if (said.is_null()) {
    encrypted_ = false;
    return OpenResult::Ok;
  }
  if (unlocked_) return OpenResult::Ok;
  encrypted_ = true;
  encrypt_object_ = said.as_reference().number;
  const Object encrypt = deep_resolve(said, 3);
  if (!encrypt.is_dictionary()) return OpenResult::Damaged;
  const Object ids = get(t, "ID");
  const Object id = get(ids.as_array(), 0);
  switch (decryption_.open(*encrypt.as_dictionary(), id.bytes(), password)) {
    case Decryption::Result::WrongPassword: return OpenResult::NeedsPassword;
    case Decryption::Result::Unsupported: return OpenResult::UnsupportedSecurity;
    case Decryption::Result::Ok: break;
  }
  unlocked_ = true;
  forget_objects();   // what was read so far still has its strings encrypted
  return OpenResult::Ok;
}

bool File::decode(const Object& stream, ByteBuffer* out, ImageCodec* codec, Object* parameters) {
  out->clear();
  if (codec) *codec = ImageCodec::None;
  if (!stream.is_stream()) return true;
  const StreamData where = stream.stream_data();
  ConstByteView raw;
  if (!bytes().try_subview(where.offset, where.length, &raw)) return true;
  const Dictionary* d = stream.as_dictionary();
  const Object type = get(d, "Type");
  if (!encrypted_ || !unlocked_ || type.is_name("XRef")) return decode(d, raw, out, codec, parameters);
  // A /Crypt filter of its own (only ever the first one) says what to decrypt with; the identity is the only one files use.
  const Object filter = get(d, "Filter");
  const Object first = filter.is_array() ? get(filter.as_array(), 0) : filter;
  if (first.is_name("Crypt")) {
    const Object parms = get(d, "DecodeParms");
    const Object own = parms.is_array() ? get(parms.as_array(), 0) : parms;
    const Object name = get(own.as_dictionary(), "Name");
    if (name.is_null() || name.is_name("Identity")) return decode(d, raw, out, codec, parameters);
  }
  ByteBuffer plain(allocator_);
  if (!plain.append(raw) || !decryption_.decrypt_stream(where.owner, type.is_name("Metadata"), &plain)) [[unlikely]] return false;
  return decode(d, plain.view(), out, codec, parameters);
}

bool File::decode(const Dictionary* d, ConstByteView raw, ByteBuffer* out, ImageCodec* codec, Object* parameters) {
  out->clear();
  if (codec) *codec = ImageCodec::None;
  const Object filter = get(d, "Filter", "F"), parms = get(d, "DecodeParms", "DP");
  const uint64_t count = filter.is_array() ? filter.as_array()->count() : filter.is_name() ? 1 : 0;
  if (count == 0) return out->append(raw);
  if (count > 16) return true;
  ByteBuffer a(allocator_), b(allocator_);
  ConstByteView in = raw;
  bool in_a = false;
  for (uint64_t i = 0; i < count; ++i) {
    const Object name = filter.is_array() ? get(filter.as_array(), i) : filter;
    const Object own = parms.is_array() ? get(parms.as_array(), i) : i == 0 ? parms : Object();
    const Dictionary* p = own.as_dictionary();
    const bool last = i + 1 == count;
    ByteBuffer* to = last ? out : in_a ? &b : &a;
    to->clear();
    const StringView f = name.text_view();
    ImageCodec picture = ImageCodec::None;
    bool ok = true, predicted = false;
    if (f.equals("FlateDecode") || f.equals("Fl")) {
      ok = decode_flate(in, to);
      predicted = true;
    } else if (f.equals("LZWDecode") || f.equals("LZW")) {
      ok = decode_lzw(in, get(p, "EarlyChange").as_int(1) != 0, to);
      predicted = true;
    } else if (f.equals("ASCII85Decode") || f.equals("A85")) {
      ok = decode_ascii85(in, to);
    } else if (f.equals("ASCIIHexDecode") || f.equals("AHx")) {
      ok = decode_ascii_hex(in, to);
    } else if (f.equals("RunLengthDecode") || f.equals("RL")) {
      ok = decode_run_length(in, to);
    } else if (f.equals("Crypt")) {
      ok = to->append(in);
    } else if (f.equals("DCTDecode") || f.equals("DCT")) {
      picture = ImageCodec::Jpeg;
    } else if (f.equals("JPXDecode")) {
      picture = ImageCodec::Jpeg2000;
    } else if (f.equals("CCITTFaxDecode") || f.equals("CCF")) {
      picture = ImageCodec::CcittFax;
    } else if (f.equals("JBIG2Decode")) {
      picture = ImageCodec::Jbig2;
    } else {
      out->clear();   // a filter that does not exist: nothing can be read
      return true;
    }
    if (!ok) [[unlikely]] return false;
    if (picture != ImageCodec::None) {
      out->clear();
      if (!codec || !last) return true;
      *codec = picture;
      if (parameters) *parameters = own;
      return out->append(in);
    }
    if (predicted && p)
      undo_predictor({get(p, "Predictor").as_int(1), get(p, "Colors").as_int(1), get(p, "BitsPerComponent").as_int(8), get(p, "Columns").as_int(1)}, to);
    in = to->view();
    in_a = to == &a;
  }
  return true;
}

}  // namespace document::pdf
