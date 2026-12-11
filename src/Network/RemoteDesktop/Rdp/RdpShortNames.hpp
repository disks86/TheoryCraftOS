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

// The short (8.3) names of the redirected drive (FileBothDirectoryInformation's ShortName, FileAlternateNameInformation, and a path that
// names a file by its short name), made the way Windows makes them (RtlGenerate8dot3Name, which NTFS and FAT call):
//
//   * a name that is a valid 8.3 name already (one to eight characters, at most one dot and three after it, none of " * + , / : ; < = > ?
//     [ \ ] | or a space, and each part in one case - what FAT keeps without a long name) has none;
//   * otherwise spaces and every dot but the last are dropped, characters an 8.3 name cannot hold become '_' (as do the ones outside
//     ASCII: the server's OEM code page, which decides which of them it could keep, is not known here), and the rest is upper case; the
//     first six characters before the last dot, "~1" and the first three after it make the first try ("Long File Name.html" is
//     LONGFI~1.HTM), then ~2, ~3 and ~4; from the fifth on the name keeps two characters, adds four hexadecimal digits of the checksum
//     of the whole name (RtlGenerate8dot3Name's) and counts again from ~1 (LO1D2A~1.HTM); the number grows a digit at a time, the
//     characters before it giving way.
//   * A try is taken when no other name of the same folder is that name, as a long name or as a short name already given out.
//
// The file systems here keep no short names (FAT's are not read as such, NTFS's DOS names are not kept by the write code, the others have
// none), so the names given out are kept for the session: a name keeps its short name for as long as the drive is shared, and a short name
// is never given to a second file of the same folder, even after the first is gone.
#pragma once
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::remote::rdp {

// A valid 8.3 name as it is (see above).
bool is_short_name(StringView name);
// RtlGenerate8dot3Name's checksum of a name (its UTF-16 units).
uint16_t short_name_checksum(StringView name);
// The `attempt`th (from 1) short name for `name` (see above), into *out. False if the name leaves nothing to make one of or the
// attempts are used up.
bool short_name_candidate(StringView name, uint32_t attempt, FixedString<16>* out);

// Says whether a folder has a name (without regard to case).
class IShortNameFolder {
 public:
  virtual bool has_name(StringView name) = 0;

 protected:
  ~IShortNameFolder() = default;
};

class ShortNameTable {
 public:
  static constexpr uint32_t kMaxNames = 65536;      // short names kept for one session
  static constexpr uint32_t kMaxAttempts = 999999;  // ~1 to ~999999

  explicit ShortNameTable(allocators::IAllocator& allocator) : allocator_(allocator), names_(allocator), by_long_(allocator), by_short_(allocator) {}
  ShortNameTable(const ShortNameTable&) = delete;
  ShortNameTable& operator=(const ShortNameTable&) = delete;

  enum class Result : uint8_t { Ok, None, OutOfMemory, Full };
  // The short name of `name` in the folder `directory` (the file system's path), into *out: made now if it has none yet, a try taken only
  // when `folder` has no such name. None for a name that is 8.3 already; Full once kMaxNames are kept (the name then has none).
  Result short_name(StringView directory, StringView name, IShortNameFolder& folder, FixedString<16>* out);
  // The long name of the file `short_name` stands for in `directory`, if one was given out: false otherwise.
  bool long_name(StringView directory, StringView short_name, String* out) const;
  uint32_t count() const { return static_cast<uint32_t>(names_.count()); }

 private:
  struct Name {
    explicit Name(allocators::IAllocator& allocator) : directory(allocator), long_name(allocator) {}
    String directory;     // as the file system spells it
    String long_name;
    FixedString<16> short_name;
    uint32_t next_long = kNone, next_short = kNone;   // the next name whose key is the same (a chain per key)
  };
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  static uint64_t key(StringView directory, StringView name);   // the folder and the name without regard to ASCII case
  const Name* find_long(StringView directory, StringView name) const;
  const Name* find_short(StringView directory, StringView name) const;

  allocators::IAllocator& allocator_;
  List<UniquePointer<Name>> names_;
  Dictionary<uint64_t, uint32_t> by_long_, by_short_;   // key() -> the first index in names_ of the chain of names with that key
};

}  // namespace network::remote::rdp
