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
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace process::objpath {

// The names of the object namespace of the Windows ABI ("\BaseNamedObjects\Dir\Name", "\??\C:", ...) and how a name is walked: directories, symbolic links that are followed
// (as the parse of the object manager of Windows does), the directories that are always there, and the syntax errors an NtCreate/NtOpen call reports.
//
// The object manager of this OS (Objects.hpp) keeps its named objects in one table by a *flat name*: the path below \BaseNamedObjects without the folder ("Name", "Dir\Name"),
// "\x01" and the path below \Sessions\1\BaseNamedObjects for the session directory, and the whole path with its leading backslash for every other place ("\??\x", "\Device\y").
// Walking a path ends in the flat name of the object it names, so that every NtCreate* and NtOpen* finds the same object whichever way (a link, a relative name below a
// directory handle) the program named it.
//
// Names are as long as an UNICODE_STRING allows (32766 characters, the limit the object manager of Windows has): the text lives in allocator-backed Strings, and a name that
// grows past that limit while links are followed is STATUS_NAME_TOO_LONG, as on Windows.

constexpr uint32_t kMaxNameUnits = 0xFFFE / 2 - 1;      // the UTF-16 units of the longest name (an UNICODE_STRING with room for its terminator: 65532 bytes)
constexpr char kSessionMark = 1;         // the first character of the flat name of a name in \Sessions\1\BaseNamedObjects

// NTSTATUS values a walk reports.
constexpr uint32_t kStatusTypeMismatch = 0xC0000024u, kStatusNameInvalid = 0xC0000033u, kStatusNameNotFound = 0xC0000034u, kStatusNameCollision = 0xC0000035u,
                   kStatusPathNotFound = 0xC000003Au, kStatusPathSyntaxBad = 0xC000003Bu, kStatusNameTooLong = 0xC0000106u, kStatusNoResources = 0xC000009Au;

// The UTF-16 units UTF-8 text takes (a four-byte sequence is a surrogate pair).
uint64_t utf16_units(StringView text);

enum class EntryKind : uint8_t { None, Directory, Link, Object };
constexpr uint8_t kDeviceKind = 0xFF;      // Entry::object_kind of a device that is always there (\Device\Null, \Device\NamedPipe, ...): an object of no kind the manager makes

// What is at a name.
struct Entry {
  explicit Entry(allocators::IAllocator& allocator) : text(allocator), flat(allocator) {}
  EntryKind kind = EntryKind::None;
  bool builtin = false;                // a directory or link that is always there (no object behind it)
  uint8_t object_kind = 0;             // Object: the ObjectKind of the object manager
  String text;                         // Link: the target; Directory: its absolute path
  String flat;                         // the flat name of the object found (its own spelling, if it was found in any case)
  void reset();
  [[nodiscard]] bool assign(const Entry& other);      // false if memory ran out
};

// What a lookup found.
enum class Found : uint8_t { No, Yes, NoMemory /* there is an object, but its names could not be copied */ };

// Finds the object with a flat name (the object manager).
class ILookup {
 public:
  virtual Found find(StringView flat, bool case_insensitive, Entry* out) = 0;

 protected:
  ILookup() = default;
  ~ILookup() = default;
};

// An absolute path ("\a\b"; the root has no folders). The text is kept as it is printed, so format() costs nothing.
class Path {
 public:
  explicit Path(allocators::IAllocator& allocator) : text_(allocator) {}
  [[nodiscard]] bool assign(const Path& other) { return text_.assign(other.text_.view()); }
  uint32_t count() const;
  StringView part(uint32_t index) const;
  [[nodiscard]] bool push(StringView part);                    // false for an empty folder or if memory ran out
  [[nodiscard]] bool replace_last(StringView part);
  // "\a\b" -> a, b. "\" -> none. False for an empty folder ("\\", a trailing backslash), a path that does not start with a backslash, or if memory ran out.
  [[nodiscard]] bool parse(StringView text);
  // "\a\b" (just "\" with no folder).
  StringView format() const { return text_.empty() ? StringView("\\") : text_.view(); }
  // The flat name (see above). False if memory ran out.
  [[nodiscard]] bool to_flat(String* out) const;
  // \BaseNamedObjects\Session\<n>\x is \Sessions\<n>\BaseNamedObjects\x. False if memory ran out.
  [[nodiscard]] bool apply_alias();

 private:
  String text_;
};

// The path a flat name stands for. False if it is no path or memory ran out.
[[nodiscard]] bool flat_to_path(StringView flat, Path* out);
// The directory a flat name is in ("" is \BaseNamedObjects, "\x01" the session's, "\" the root) and the name in it.
void split_flat(StringView flat, StringView* directory, StringView* leaf);

struct ResolveRequest {
  bool has_root = false;               // a RootDirectory handle was given: the name is below it
  StringView root_path;                // the absolute path of that directory
  bool name_given = false;             // the OBJECT_ATTRIBUTES had a name (it may be empty)
  StringView name;
  bool case_insensitive = false;       // OBJ_CASE_INSENSITIVE: the folders that are always there are found in any case
  bool open_link = false;              // OBJ_OPENLINK: a link at the end of the path is the answer, not followed
};

struct Resolved {
  explicit Resolved(allocators::IAllocator& allocator) : entry(allocator), path(allocator), flat(allocator) {}
  uint32_t status = 0;                 // 0, or the NTSTATUS the call fails with
  Entry entry;                         // what is there (kind None: the name is free, and the directory it would be in exists)
  bool is_root = false;                // the name was empty: the root directory itself
  String path;                         // the absolute path of the name, links followed
  String flat;
};

// Walks the name. The temporary text comes from the allocator of `out`.
void resolve(ILookup& lookup, const ResolveRequest& request, Resolved* out);

}  // namespace process::objpath
