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

// Extended attributes of ext2/3/4 (what the kernel's fs/ext4/xattr.c reads and writes), and the one this system keeps in them: Samba's
// "user.DOSATTRIB", which holds a file's Windows attributes (hidden, system, archive) the way a Samba server stores them on a Linux volume.
//
// The attributes live in one of two places, both a list of entries followed by their values:
//   - in the inode, after its extra fields (from 128 + i_extra_isize): the magic 0xEA020000, then the entries; a value's offset counts from
//     the first entry;
//   - in a block that i_file_acl names: a 32-byte header (magic, reference count, 1, hash, checksum), then the entries, sorted by name
//     index, name length and name; a value's offset counts from the start of the block. Several inodes may share a block (the count says).
// An entry is: name length (1), name index (1: "user.", 2: POSIX ACL, 6: "security.", ...), value offset (2), value inode (4: 0 unless
// the ea_inode feature keeps the value in an inode of its own), value size (4), hash (4), the name; padded to 4 bytes. Four zero bytes end
// the list. Values are padded to 4 bytes too.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace filesystem {
namespace ext {

constexpr uint32_t kXattrBlockHeader = 32, kXattrEntryHeader = 16;
constexpr uint8_t kXattrIndexUser = 1;

// One entry: its name and value are in the set's pool.
struct XattrEntry {
  uint8_t index = 0;
  uint8_t name_length = 0;
  uint32_t name_at = 0;
  uint32_t value_at = 0, value_size = 0;
  uint32_t value_inode = 0;   // the ea_inode feature: the value is in that inode, not here (kept as it was: its hash too)
  uint32_t hash = 0;
};

// The entries of one place (the inode or the block).
struct XattrSet {
  explicit XattrSet(allocators::IAllocator& allocator) : entries(allocator), pool(allocator) {}
  List<XattrEntry> entries;
  ByteBuffer pool;

  ConstByteView name(const XattrEntry& e) const { return pool.view().subview(e.name_at, e.name_length); }
  ConstByteView value(const XattrEntry& e) const { return pool.view().subview(e.value_at, e.value_inode ? 0 : e.value_size); }
  // The entry with this name, or -1.
  int64_t find(uint8_t index, ConstByteView name) const;
  [[nodiscard]] bool add(uint8_t index, ConstByteView name, ConstByteView value);
  void remove(uint64_t at) { static_cast<void>(entries.remove_at(at)); }   // (its bytes stay in the pool until the set goes)
};

// Reads the entries of `region` (the inode's space after the magic, or a whole block) from `first_entry` on; a value's offset counts from
// the start of `region`. False when the list is damaged: an entry or value outside the region, a value over the entries, an empty name,
// no end marker.
[[nodiscard]] bool xattr_parse(ConstByteView region, uint32_t first_entry, XattrSet* set);
// Writes the entries into `region` from `first_entry` (the rest of the region is cleared): entries first, the end marker, the values at the
// end of the region. `sorted` puts them in a block's order. *block_hash gets what a block header holds (0 when an entry's hash is 0). False
// when they do not fit.
[[nodiscard]] bool xattr_build(const XattrSet& set, ByteView region, uint32_t first_entry, bool sorted, uint32_t* block_hash);
// ext4_xattr_hash_entry: the name's bytes, then the value's 32-bit words (padded with zeros).
uint32_t xattr_entry_hash(ConstByteView name, ConstByteView value);

// Samba's user.DOSATTRIB. The legacy form is a string, "0x" and the attributes in hex, ended by a NUL ("0x22"); Samba 4 writes that string
// (possibly empty) followed, after a NUL, by an NDR xattr_DosAttrib: version (2), the union's level (2, the same), padding to 4, then for
// version 1 the attributes (2 bytes), for version 2 flags (4) and attributes (4), for versions 3 to 5 the valid flags (4: bit 0 says the
// attributes are valid) and the attributes (4), and more fields this does not need (times, sizes).
// The attributes, all FILE_ATTRIBUTE_* bits as stored. False for a value of neither form, or one cut short (the caller then knows nothing).
[[nodiscard]] bool parse_dos_attrib(ConstByteView value, uint32_t* attributes);
// The value to store for `attributes` (windows_attribute::kStorable; the other bits an existing value has are kept): `existing` with its
// attributes changed in place when it is in Samba 4's form (keeping its times), otherwise the legacy string "0x<hex>" and its NUL.
[[nodiscard]] bool build_dos_attrib(ConstByteView existing, uint32_t attributes, ByteBuffer* out);

}  // namespace ext
}  // namespace filesystem
