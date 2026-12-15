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
#include "Database/Oracle/OracleJson.hpp"
#include "Database/Oracle/OracleProtocol.hpp"
#include "Database/SqlServer/TdsText.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteStream.hpp"

namespace database::oracle {

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Vectors

Decoded append_vector(String* out, ConstByteView image) {
  constexpr uint32_t kNorm = 0x2, kNormSpace = 0x10, kSparse = 0x20;
  enum : uint8_t { kFloat32 = 2, kFloat64 = 3, kInt8 = 4, kBinary = 5 };
  ByteReader in(image);
  if (in.u8() != 0xDB || in.u8() > 2) [[unlikely]] return Decoded::Malformed;
  const uint32_t flags = in.be16();
  const uint8_t format = in.u8();
  const uint32_t dimensions = in.be32();
  if (flags & (kNorm | kNormSpace)) in.skip(8);
  if (format < kFloat32 || format > kBinary) [[unlikely]] return Decoded::Malformed;
  uint64_t count = format == kBinary ? dimensions / 8 : dimensions;
  bool fits = out->push_back('[');
  if (flags & kSparse) {
    count = in.be16();
    if (in.remaining() < count * 4) [[unlikely]] return Decoded::Malformed;
    fits = fits && out->append_uint(dimensions) && out->append(",[");
    for (uint64_t i = 0; i < count && fits; ++i) fits = (i == 0 || out->push_back(',')) && out->append_uint(in.be32());
    fits = fits && out->append("],[");
  }
  const uint32_t width = format == kFloat32 ? 4 : format == kFloat64 ? 8 : 1;
  if (!in.ok() || in.remaining() / width < count) [[unlikely]] return Decoded::Malformed;
  for (uint64_t i = 0; i < count && fits; ++i) {
    fits = i == 0 || out->push_back(',');
    const ConstByteView raw = in.take(width);
    if (format == kInt8) fits = fits && out->append_int(static_cast<int8_t>(raw[0]));
    else if (format == kBinary) fits = fits && out->append_uint(raw[0]);
    else fits = fits && append_binary_float(out, raw) == Decoded::Ok;   // (the length is right, so only memory can fail)
  }
  return decoded(fits && out->append(flags & kSparse ? "]]" : "]"));
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// OSON: a table of the field names, then a tree of nodes that point at each other by their offsets in it.

namespace {

constexpr uint32_t kMaxDepth = 1024;   // (what Oracle allows)

class OsonReader {
 public:
  OsonReader(allocators::IAllocator& allocator, String* out, uint64_t limit) : out_(*out), stack_(allocator), most_(limit > ~uint64_t{0} - out->size() ? ~uint64_t{0} : out->size() + limit) {}

  Decoded read(ConstByteView image) {
    enum : uint32_t { kRelative = 0x1, kCount32 = 0x8, kScalar = 0x10, kCount16 = 0x400, kNames32 = 0x800, kTree32 = 0x1000 };
    ByteReader in(image);
    const ConstByteView magic = in.take(3);
    if (!in.ok() || magic[0] != 0xFF || magic[1] != 0x4A || magic[2] != 0x5A) [[unlikely]] return Decoded::Malformed;
    const uint8_t version = in.u8();
    if (version != 1 && version != 3) [[unlikely]] return Decoded::Malformed;
    const uint32_t flags = in.be16();
    relative_ = flags & kRelative;
    const auto sized = [&](uint32_t bytes) { return bytes == 4 ? in.be32() : bytes == 2 ? uint32_t{in.be16()} : uint32_t{in.u8()}; };
    if (flags & kScalar) {
      (void)sized(flags & kTree32 ? 4 : 2);
      tree_ = in.rest();
      return in.ok() ? node(0) : Decoded::Malformed;
    }
    id_size_ = flags & kCount32 ? 4 : flags & kCount16 ? 2 : 1;
    const uint32_t short_count = sized(id_size_);
    const uint32_t offset_size = flags & kNames32 ? 4 : 2, names_size = sized(offset_size);
    uint32_t long_count = 0, long_size = 0, long_offset_size = 4;
    if (version == 3) {
      long_offset_size = in.be16() & 0x100 ? 2 : 4;
      long_count = in.be32();
      long_size = in.be32();
    }
    const uint32_t tree_size = sized(flags & kTree32 ? 4 : 2);
    (void)in.be16();   // (how many nodes are very small)
    const auto table = [&](NameTable& t, uint32_t count, uint32_t hash_size, uint32_t offset_bytes, uint32_t size, uint32_t length_size) {
      t.count = count;
      t.offset_size = offset_bytes;
      t.length_size = length_size;
      in.skip(uint64_t{count} * hash_size);   // (to find a name quickly)
      t.offsets = in.take(uint64_t{count} * offset_bytes);
      t.names = in.take(size);
    };
    table(short_names_, short_count, 1, offset_size, names_size, 1);
    table(long_names_, long_count, 2, long_offset_size, long_size, 2);
    tree_ = in.take(tree_size);
    if (!in.ok()) [[unlikely]] return Decoded::Malformed;

    Decoded status = node(0);
    while (status == Decoded::Ok && stack_.count()) {
      Container& c = stack_[stack_.count() - 1];
      if (c.next == c.count) {
        status = put(c.object ? "}" : "]");
        (void)stack_.resize(stack_.count() - 1);   // (getting smaller cannot fail)
        continue;
      }
      const uint32_t index = c.next++;
      status = index ? put(",") : Decoded::Ok;
      if (status == Decoded::Ok && c.object) {
        uint32_t id = 0;
        StringView name;
        if (!number_at(c.ids + uint64_t{index} * id_size_, id_size_, &id) || !field_name(id, &name)) [[unlikely]] return Decoded::Malformed;
        status = put_string(name);
        if (status == Decoded::Ok) status = put(":");
      }
      uint32_t offset = 0;
      if (!number_at(c.offsets + uint64_t{index} * c.offset_size, c.offset_size, &offset)) [[unlikely]] return Decoded::Malformed;
      if (status == Decoded::Ok) status = node(relative_ ? uint64_t{c.start} + offset : offset);   // (`c` may have moved after this)
    }
    return status;
  }

  bool too_large() const { return too_large_; }

 private:
  struct NameTable {
    uint32_t count = 0, offset_size = 2, length_size = 1;
    ConstByteView offsets, names;
  };
  // An object or an array that is being written.
  struct Container {
    uint64_t start = 0, ids = 0, offsets = 0;   // where in the tree it and its two tables are
    uint32_t count = 0, next = 0, offset_size = 2;
    bool object = false;
  };
  Decoded put(StringView text) {
    if (out_.size() + text.size() > most_) {
      too_large_ = true;
      return Decoded::Malformed;
    }
    return decoded(out_.append(text));
  }

  Decoded put_string(StringView text) {
    Decoded status = put("\"");
    uint64_t done = 0;
    for (uint64_t i = 0; i < text.size() && status == Decoded::Ok; ++i) {
      const uint8_t c = static_cast<uint8_t>(text[i]);
      if (c >= 0x20 && c != '"' && c != '\\') continue;
      status = put(text.substr(done, i - done));
      done = i + 1;
      if (status != Decoded::Ok) [[unlikely]] break;
      constexpr char kHex[] = "0123456789abcdef";
      const char letter = c == '\n' ? 'n' : c == '\r' ? 'r' : c == '\t' ? 't' : c == '\b' ? 'b' : c == '\f' ? 'f' : c >= 0x20 ? static_cast<char>(c) : 'u';
      const char escape[6] = {'\\', letter, '0', '0', kHex[c >> 4], kHex[c & 15]};
      status = put(StringView(escape, letter == 'u' ? 6 : 2));
    }
    if (status == Decoded::Ok) status = put(text.substr(done));
    return status == Decoded::Ok ? put("\"") : status;
  }

  // A value that is made by `append`, with or without quotes around it.
  template <class Append>
  Decoded put_made(bool quoted, Append&& append) {
    if (quoted && !out_.push_back('"')) [[unlikely]] return Decoded::OutOfMemory;
    const Decoded status = append();
    if (status != Decoded::Ok) [[unlikely]] return status;
    return put(quoted ? "\"" : "");
  }

  bool number_at(uint64_t at, uint32_t size, uint32_t* out) const {
    ConstByteView raw;
    if (!tree_.try_subview(at, size, &raw)) [[unlikely]] return false;
    uint32_t v = 0;
    for (const uint8_t b : raw) v = v << 8 | b;
    *out = v;
    return true;
  }

  bool field_name(uint32_t id, StringView* out) const {
    if (id == 0) [[unlikely]] return false;
    const NameTable& t = id <= short_names_.count ? short_names_ : long_names_;
    const uint32_t index = id <= short_names_.count ? id - 1 : id - short_names_.count - 1;
    if (index >= t.count) [[unlikely]] return false;
    ByteReader offsets(t.offsets), names(t.names);
    offsets.skip(uint64_t{index} * t.offset_size);
    const uint32_t at = t.offset_size == 4 ? offsets.be32() : offsets.be16();
    if (!offsets.ok() || !names.seek(at)) [[unlikely]] return false;
    const uint32_t length = t.length_size == 2 ? names.be16() : names.u8();
    *out = StringView(names.take(length));
    return names.ok() && sqlserver::valid_utf8(*out);
  }

  // Writes the node at `at`: all of it when it is a plain value, else its first bracket, and puts it on the stack.
  Decoded node(uint64_t at) {
    ByteReader in(tree_);
    in.seek(at);
    const uint8_t t = in.u8();
    if (!in.ok()) [[unlikely]] return Decoded::Malformed;
    if (t & 0x80) return container(at, t, in);
    const auto text = [&](uint64_t length) {
      const StringView s(in.take(length));
      return in.ok() && sqlserver::valid_utf8(s) ? put_string(s) : Decoded::Malformed;
    };
    const auto number = [&](uint64_t length) {
      const ConstByteView raw = in.take(length);
      const bool infinite = raw.size() == 1 ? raw[0] == 0 : raw.size() == 2 && raw[0] == 0xFF && raw[1] == 101;
      return put_made(infinite, [&] { return append_number(&out_, raw); });
    };
    const auto real = [&](uint64_t length) {
      const ConstByteView raw = in.take(length);
      uint64_t bits = 0;
      if (!read_binary_float(raw, &bits)) [[unlikely]] return Decoded::Malformed;
      const bool special = length == 4 ? (bits >> 23 & 0xFF) == 0xFF : (bits >> 52 & 0x7FF) == 0x7FF;
      return put_made(special, [&] { return append_binary_float(&out_, raw); });
    };
    const auto date = [&](uint64_t length) {
      const ConstByteView raw = in.take(length);
      const uint64_t before = out_.size();
      return put_made(true, [&] {
        const Decoded status = append_date(&out_, raw, true, kAsNeeded, false);
        for (uint64_t i = before, blanks = 0; status == Decoded::Ok && i < out_.size() && blanks < 2; ++i) {   // 2024-02-29T23:59:59+02:00
          if (out_.view()[i] != ' ') continue;
          if (blanks++ == 0) out_.set(i, 'T');
          else (void)out_.erase(i, 1);
        }
        return status;
      });
    };
    const auto binary = [&](uint64_t length) {
      const ConstByteView raw = in.take(length);
      if (!in.ok()) [[unlikely]] return Decoded::Malformed;
      if (raw.size() > (most_ - (out_.size() < most_ ? out_.size() : most_)) / 2) {
        too_large_ = true;
        return Decoded::Malformed;
      }
      return put_made(true, [&] { return decoded(append_hex(&out_, raw)); });
    };
    switch (t) {
      case 0x30: return put("null");
      case 0x31: return put("true");
      case 0x32: return put("false");
      case 0x33: return text(in.u8());
      case 0x37: return text(in.be16());
      case 0x38: return text(in.be32());
      case 0x34: return number(in.u8());
      case 0x36: return real(8);
      case 0x7F: return real(4);
      case 0x39: return date(11);
      case 0x3C: case 0x7D: return date(7);
      case 0x7C: return date(13);
      case 0x3A: return binary(in.be16());
      case 0x3B: return binary(in.be32());
      case 0x7E: return binary(in.u8());
      case 0x3D: {
        const ConstByteView raw = in.take(5);
        return put_made(true, [&] { return append_interval_years(&out_, raw); });
      }
      case 0x3E: {
        const ConstByteView raw = in.take(11);
        return put_made(true, [&] { return append_interval_days(&out_, raw, kAsNeeded); });
      }
      case 0x7B: {
        if (in.u8() != 1) [[unlikely]] return Decoded::Malformed;
        const ConstByteView raw = in.take(in.be32());
        if (!in.ok()) [[unlikely]] return Decoded::Malformed;
        const Decoded status = append_vector(&out_, raw);
        return status == Decoded::Ok ? put("") : status;
      }
      default: break;
    }
    const uint32_t high = t & 0xF0, low = t & 0x0F;
    if ((t & 0xE0) == 0) return text(t);
    if (high == 0x20 || high == 0x60) return number(low + 1);
    if (high == 0x40 || high == 0x50) return number(low);
    return Decoded::Malformed;
  }

  Decoded container(uint64_t at, uint8_t t, ByteReader in) {
    Container c;
    c.object = (t & 0x40) == 0;
    c.offset_size = t & 0x20 ? 4 : 2;
    c.start = at;
    const auto count_of = [](uint8_t kind, ByteReader& r) { return (kind & 0x18) == 0 ? uint32_t{r.u8()} : (kind & 0x18) == 0x08 ? uint32_t{r.be16()} : r.be32(); };
    if ((t & 0x18) == 0x18) {   // the same fields as another object, which has the list of them
      if (!c.object) [[unlikely]] return Decoded::Malformed;
      const uint32_t shared = c.offset_size == 4 ? in.be32() : in.be16();
      c.offsets = in.position();
      ByteReader other(tree_);
      other.seek(shared);
      const uint8_t kind = other.u8();
      if (!in.ok() || !other.ok() || (kind & 0x18) == 0x18 || (kind & 0xC0) != 0x80) [[unlikely]] return Decoded::Malformed;
      c.count = count_of(kind, other);
      c.ids = other.position();
      if (!other.ok()) [[unlikely]] return Decoded::Malformed;
    } else {
      c.count = count_of(t, in);
      c.ids = in.position();
      c.offsets = c.ids + (c.object ? uint64_t{c.count} * id_size_ : 0);
      if (!in.ok()) [[unlikely]] return Decoded::Malformed;
    }
    if (stack_.count() >= kMaxDepth) [[unlikely]] return Decoded::Malformed;
    if (!stack_.push_back(c)) [[unlikely]] return Decoded::OutOfMemory;
    return put(c.object ? "{" : "[");
  }

  String& out_;
  List<Container> stack_;
  uint64_t most_;            // how long `out_` may become
  ConstByteView tree_;
  NameTable short_names_, long_names_;
  uint32_t id_size_ = 1;
  bool relative_ = false, too_large_ = false;
};

}  // namespace

Decoded append_oson(allocators::IAllocator& allocator, String* out, ConstByteView image, uint64_t limit, bool* too_large) {
  const uint64_t before = out->size();
  OsonReader reader(allocator, out, limit);
  const Decoded status = reader.read(image);
  *too_large = reader.too_large();
  if (status != Decoded::Ok) [[unlikely]] out->truncate(before);
  return *too_large ? Decoded::Ok : status;
}

}  // namespace database::oracle
