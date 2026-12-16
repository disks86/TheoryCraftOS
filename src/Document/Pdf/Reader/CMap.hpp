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

// Character maps (ISO 32000-1, 9.7.5 and 9.10.3): how the bytes of a string shown in a composite font are cut into codes, and which CID each code is; and the
// maps that say what text the codes stand for. The predefined maps of the standard are in CMapData.cpp, packed, which scripts/make_pdf_data.py makes.
#pragma once
#include "Document/Pdf/Reader/PdfObject.hpp"
#include "Utility/String.hpp"

namespace document::pdf {

struct PackedCMap {
  const char* name;
  const char* uses;       // the map this one adds to ("": none)
  uint8_t collection;     // Collection
  bool vertical;
  uint32_t unpacked;      // bytes
  ConstByteView deflated;
};
ArrayView<const PackedCMap> packed_cmaps();

enum class Collection : uint8_t { Gb1, Cns1, Japan1, Korea1, None };
// "Adobe-Japan1" and the like, by its ordering ("Japan1").
Collection collection_named(StringView ordering);

// Codes to CIDs.
class CMap {
 public:
  explicit CMap(allocators::IAllocator& allocator) : allocator_(allocator), spaces_(allocator), ranges_(allocator) {}

  // A predefined one. False if there is none of that name, or memory ran out.
  [[nodiscard]] bool load_predefined(StringView name, uint32_t depth = 0);
  // One in the file, as the PostScript it is written in. `use` is the map it says it adds to, already loaded into this one by the caller if it is a stream.
  [[nodiscard]] bool parse(ConstByteView text);

  // Takes the next code off the front of a string: how many bytes it is made of (Table 118 says what to do with bytes that fit no code space). False at the end.
  bool next(ConstByteView* text, uint32_t* code, uint32_t* bytes) const;
  // 0 for a code that is in no range.
  uint32_t cid(uint32_t code, uint32_t bytes) const;
  bool vertical() const { return vertical_; }
  void set_vertical(bool vertical) { vertical_ = vertical; }
  Collection collection() const { return collection_; }
  bool identity() const { return identity_; }
  // The codes are Unicode (UCS-2 or UTF-16) themselves.
  bool unicode_codes() const { return unicode_; }

  // The other way round, for the CID -> Unicode map of a collection: 0 if it has none.
  [[nodiscard]] bool load_unicode(Collection collection);

 private:
  struct Space {
    uint32_t bytes, low, high;
  };
  struct Range {
    uint32_t bytes, low, high, cid;
  };
  [[nodiscard]] bool unpack(const PackedCMap& map);
  [[nodiscard]] bool add(const Range& range) { return ranges_.push_back(range); }
  void sort();

  allocators::IAllocator& allocator_;
  List<Space> spaces_;
  List<Range> ranges_;   // sorted by bytes, then low; none overlap (a later one has cut the earlier ones)
  Collection collection_ = Collection::None;
  bool vertical_ = false, identity_ = false, unicode_ = false;
};

// Codes to text (/ToUnicode).
class TextMap {
 public:
  explicit TextMap(allocators::IAllocator& allocator) : allocator_(allocator), ranges_(allocator), units_(allocator) {}
  [[nodiscard]] bool parse(ConstByteView text);
  bool empty() const { return ranges_.count() == 0; }
  // False if the code is not in the map (or memory ran out: the text is then missing, which is all that can be done).
  bool append(uint32_t code, String* out) const;

 private:
  struct Range {
    uint32_t low, high, first, count;   // UTF-16 units in units_; the last one counts up with the code
  };
  allocators::IAllocator& allocator_;
  List<Range> ranges_;
  List<uint16_t> units_;
};

}  // namespace document::pdf
