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

#include "FileSystem/Ext/ExtXattr.hpp"
#include "FileSystem/Ext/ExtChecksum.hpp"
#include "FileSystem/Ext/ExtFileSystem.hpp"
#include "FileSystem/Ext/ExtFormat.hpp"
#include "FileSystem/FileSystemTypes.hpp"

namespace filesystem {
namespace ext {

namespace {
constexpr uint32_t kNameHashShift = 5, kValueHashShift = 16, kBlockHashShift = 16;

uint32_t rotate_mix(uint32_t hash, uint32_t shift, uint32_t value) { return (hash << shift) ^ (hash >> (32 - shift)) ^ value; }

uint32_t entry_bytes(uint32_t name_length) { return align4(kXattrEntryHeader + name_length); }

// Block order (ext4_xattr_find_entry on a sorted list): name index, then name length, then the name's bytes.
int compare_entries(const XattrSet& set, const XattrEntry& a, const XattrEntry& b) {
  if (a.index != b.index) return a.index < b.index ? -1 : 1;
  if (a.name_length != b.name_length) return a.name_length < b.name_length ? -1 : 1;
  const ConstByteView x = set.name(a), y = set.name(b);
  for (uint64_t i = 0; i < x.size(); ++i)
    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}
}  // namespace

uint32_t xattr_entry_hash(ConstByteView name, ConstByteView value) {
  uint32_t hash = 0;
  for (uint8_t c : name) hash = rotate_mix(hash, kNameHashShift, c);
  const uint64_t words = (value.size() + 3) / 4;
  for (uint64_t w = 0; w < words; ++w) {      // little-endian words, the last one padded with zeros
    uint32_t word = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      const uint64_t at = 4 * w + b;
      word |= at < value.size() ? uint32_t{value[at]} << (8 * b) : 0;
    }
    hash = rotate_mix(hash, kValueHashShift, word);
  }
  return hash;
}

int64_t XattrSet::find(uint8_t index, ConstByteView wanted) const {
  for (uint64_t i = 0; i < entries.count(); ++i)
    if (entries[i].index == index && name(entries[i]).equals(wanted)) return static_cast<int64_t>(i);
  return -1;
}

bool XattrSet::add(uint8_t index, ConstByteView name_bytes, ConstByteView value_bytes) {
  if (name_bytes.empty() || name_bytes.size() > 255) [[unlikely]] return false;
  if (pool.size() > UINT32_MAX - name_bytes.size() - value_bytes.size()) [[unlikely]] return false;
  XattrEntry e;
  e.index = index;
  e.name_length = static_cast<uint8_t>(name_bytes.size());
  e.name_at = static_cast<uint32_t>(pool.size());
  if (!pool.append(name_bytes)) [[unlikely]] return false;
  e.value_at = static_cast<uint32_t>(pool.size());
  e.value_size = static_cast<uint32_t>(value_bytes.size());
  if (!pool.append(value_bytes)) [[unlikely]] return false;
  e.hash = xattr_entry_hash(name_bytes, value_bytes);
  return entries.push_back(e);
}

bool xattr_parse(ConstByteView region, uint32_t first_entry, XattrSet* set) {
  set->entries.clear();
  set->pool.clear();
  if (region.size() > UINT32_MAX || first_entry > region.size()) [[unlikely]] return false;
  const uint32_t size = static_cast<uint32_t>(region.size());
  uint32_t at = first_entry;
  uint32_t lowest_value = size;
  for (;;) {
    if (size - at < 4) [[unlikely]] return false;              // (no room for the end marker)
    if (rd32(region, at) == 0) break;                          // the end of the list
    if (size - at < kXattrEntryHeader) [[unlikely]] return false;
    const uint8_t name_length = region[at];
    if (name_length == 0) [[unlikely]] return false;
    const uint32_t length = entry_bytes(name_length);
    if (length > size - at) [[unlikely]] return false;
    XattrEntry e;
    e.index = region[at + 1];
    e.name_length = name_length;
    const uint32_t value_offset = rd16(region, at + 2);
    e.value_inode = rd32(region, at + 4);
    e.value_size = rd32(region, at + 8);
    e.hash = rd32(region, at + 12);
    e.name_at = static_cast<uint32_t>(set->pool.size());
    if (!set->pool.append(region.subview(at + kXattrEntryHeader, name_length))) [[unlikely]] return false;
    e.value_at = static_cast<uint32_t>(set->pool.size());
    if (e.value_inode == 0) {
      if (value_offset > size || e.value_size > size - value_offset) [[unlikely]] return false;
      if (e.value_size != 0 && value_offset < lowest_value) lowest_value = value_offset;
      if (!set->pool.append(region.subview(value_offset, e.value_size))) [[unlikely]] return false;
    }
    if (!set->entries.push_back(e)) [[unlikely]] return false;
    at += length;
  }
  return lowest_value >= at + 4;                               // (values never lie over the entries or their end marker)
}

bool xattr_build(const XattrSet& set, ByteView region, uint32_t first_entry, bool sorted, uint32_t* block_hash) {
  *block_hash = 0;
  if (region.size() > 0xFFFF + 1u || first_entry > region.size()) [[unlikely]] return false;   // (value offsets are 16 bits)
  const uint32_t size = static_cast<uint32_t>(region.size());
  // The order to write them in: as they are, or a block's (a few entries: an insertion sort of their indices).
  const uint64_t count = set.entries.count();
  List<uint32_t> order(set.pool.allocator());
  if (!order.reserve(count)) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t place = order.count();
    while (sorted && place > 0 && compare_entries(set, set.entries[order[place - 1]], set.entries[i]) > 0) --place;
    static_cast<void>(order.insert(place, i));     // (cannot fail: reserved)
  }
  uint64_t entries_end = first_entry;
  uint64_t values = 0;
  for (const XattrEntry& e : set.entries.view()) {
    entries_end += entry_bytes(e.name_length);
    values += e.value_inode ? 0 : align4(e.value_size);
  }
  if (entries_end + 4 > size || values > size - (entries_end + 4)) return false;   // (does not fit: not an error of the data)
  region.subview(first_entry).fill(0);
  uint32_t at = first_entry, value_end = size, hash = 0;
  bool hashed = true;
  for (uint32_t i : order.view()) {
    const XattrEntry& e = set.entries[i];
    uint32_t value_offset = 0, entry_hash = e.hash;
    if (e.value_inode == 0) {
      value_end -= align4(e.value_size);
      value_offset = e.value_size ? value_end : 0;
      if (e.value_size) region.subview(value_end, e.value_size).copy_from(set.value(e));
      entry_hash = xattr_entry_hash(set.name(e), set.value(e));
    }
    region[at] = e.name_length;
    region[at + 1] = e.index;
    wr16(region, at + 2, value_offset);
    wr32(region, at + 4, e.value_inode);
    wr32(region, at + 8, e.value_size);
    wr32(region, at + 12, entry_hash);
    region.subview(at + kXattrEntryHeader, e.name_length).copy_from(set.name(e));
    at += entry_bytes(e.name_length);
    hashed &= entry_hash != 0;
    hash = rotate_mix(hash, kBlockHashShift, entry_hash);
  }
  *block_hash = hashed ? hash : 0;      // (ext4_xattr_rehash: an entry without a hash makes the block one that is never shared)
  return true;
}

// --- Samba's user.DOSATTRIB

namespace {
// Where the attributes are in a value of Samba 4's binary form.
struct DosInfoPlace {
  uint32_t version = 0;
  uint32_t attributes_at = 0;
  uint32_t width = 0;          // 2 (version 1) or 4
  uint32_t flags_at = 0;       // versions 3 to 5: the valid flags (bit 0: the attributes are valid); 0 otherwise
};

constexpr uint32_t kDosInfoAttribValid = 0x1;   // XATTR_DOSINFO_ATTRIB

// The string at the front: "0x" and 1 to 8 hex digits. `text` is what precedes the NUL.
bool parse_hex(ConstByteView text, uint32_t* value) {
  if (text.size() < 3 || text.size() > 10 || text[0] != '0' || (text[1] | 0x20) != 'x') return false;
  uint32_t v = 0;
  for (uint64_t i = 2; i < text.size(); ++i) {
    const uint8_t c = text[i];
    const uint32_t digit = uint32_t(c - '0') < 10 ? uint32_t(c - '0') : uint32_t((c | 0x20) - 'a') < 6 ? uint32_t((c | 0x20) - 'a') + 10 : 16;
    if (digit > 15) return false;
    v = (v << 4) | digit;
  }
  *value = v;
  return true;
}

// The NDR xattr_DosAttrib after the string's NUL (at `start`): false if there is none or it is not one this knows.
bool locate_ndr(ConstByteView value, uint64_t start, DosInfoPlace* place) {
  uint64_t at = (start + 1) & ~uint64_t{1};                  // (the version is aligned to 2 from the start of the value)
  if (at > value.size() || value.size() - at < 4) return false;
  const uint32_t version = rd16(value, at), level = rd16(value, at + 2);
  if (version != level || version < 1 || version > 5) return false;
  at = (at + 4 + 3) & ~uint64_t{3};                          // (the union is aligned to 4)
  place->version = version;
  place->width = version == 1 ? 2 : 4;
  place->flags_at = version >= 3 ? static_cast<uint32_t>(at) : 0;
  place->attributes_at = static_cast<uint32_t>(version == 1 ? at : at + 4);
  return place->attributes_at <= value.size() && value.size() - place->attributes_at >= place->width;
}

// Splits a value into its string (before the first NUL) and where the rest starts; *terminated says there was a NUL.
ConstByteView string_part(ConstByteView value, uint64_t* rest, bool* terminated) {
  uint64_t n = 0;
  while (n < value.size() && value[n] != 0) ++n;
  *terminated = n < value.size();
  *rest = *terminated ? n + 1 : n;
  return value.first(n);
}
}  // namespace

bool parse_dos_attrib(ConstByteView value, uint32_t* attributes) {
  uint64_t rest = 0;
  bool terminated = false;
  const ConstByteView text = string_part(value, &rest, &terminated);
  uint32_t from_text = 0;
  const bool text_valid = parse_hex(text, &from_text);
  DosInfoPlace place;
  if (terminated && rest < value.size() && locate_ndr(value, rest, &place)) {
    const uint32_t stored = place.width == 2 ? rd16(value, place.attributes_at) : rd32(value, place.attributes_at);
    const bool valid = place.flags_at == 0 || (rd32(value, place.flags_at) & kDosInfoAttribValid) != 0;
    *attributes = valid ? stored : text_valid ? from_text : 0;
    return true;
  }
  // The legacy form (as Samba falls back to when the binary form does not parse): the string, and nothing after its NUL.
  if (!text_valid || (terminated && rest != value.size())) [[unlikely]] return false;
  *attributes = from_text;
  return true;
}

bool build_dos_attrib(ConstByteView existing, uint32_t attributes, ByteBuffer* out) {
  out->clear();
  attributes &= windows_attribute::kStorable;
  uint64_t rest = 0;
  bool terminated = false;
  const ConstByteView text = string_part(existing, &rest, &terminated);
  DosInfoPlace place;
  if (terminated && rest < existing.size() && locate_ndr(existing, rest, &place)) {      // patch Samba 4's form in place: its times stay
    if (!out->append(existing)) [[unlikely]] return false;
    ByteView v = out->writable_view();
    const uint32_t old = place.width == 2 ? rd16(v, place.attributes_at) : rd32(v, place.attributes_at);
    const uint32_t valid = place.flags_at == 0 || (rd32(v, place.flags_at) & kDosInfoAttribValid) != 0;
    const uint32_t updated = ((valid ? old : 0) & ~windows_attribute::kStorable) | attributes;
    if (place.width == 2) wr16(v, place.attributes_at, updated);
    else wr32(v, place.attributes_at, updated);
    if (place.flags_at) wr32(v, place.flags_at, rd32(v, place.flags_at) | kDosInfoAttribValid);
    return true;
  }
  uint32_t old = 0;
  if (!parse_hex(text, &old)) old = 0;
  const uint32_t updated = (old & ~windows_attribute::kStorable) | attributes;
  constexpr uint8_t kDigits[16] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  uint8_t hex[12];
  uint32_t n = 0;
  hex[n++] = '0';
  hex[n++] = 'x';
  uint32_t shift = 28;
  while (shift > 0 && ((updated >> shift) & 0xF) == 0) shift -= 4;      // (no leading zeros: "0x22", "0x0")
  for (;;) {
    hex[n++] = kDigits[(updated >> shift) & 0xF];
    if (shift == 0) break;
    shift -= 4;
  }
  hex[n++] = 0;
  return out->append(ConstByteView(hex, n));
}

}  // namespace ext

// --- the file system's side: where an inode's attributes are, and storing user.DOSATTRIB

using namespace ext;

namespace {
constexpr uint8_t kDosAttribName[] = {'D', 'O', 'S', 'A', 'T', 'T', 'R', 'I', 'B'};
ConstByteView dos_attrib_name() { return ConstByteView(kDosAttribName, sizeof(kDosAttribName)); }
}  // namespace

bool ExtFileSystem::inode_xattr_area(Inode& inode, ByteView* area) const {
  if (inode_size_ <= kGoodOldInodeSize) return false;
  const uint32_t extra = rd16(inode.bytes(), kInExtraIsize);
  if ((extra & 3) != 0 || extra > inode_size_ - kGoodOldInodeSize || inode_size_ - kGoodOldInodeSize - extra < 8) return false;
  *area = inode.bytes().subview(kGoodOldInodeSize + extra);
  return true;
}

uint64_t ExtFileSystem::xattr_block_of(const Inode& inode) const {
  return rd32(inode.bytes(), kInFileAcl) | (uint64_t{rd16(inode.bytes(), kInFileAclHi)} << 32);
}

Status ExtFileSystem::load_xattr_block(uint64_t block, ByteBuffer* data, XattrSet* set) {
  if (check_pointer(block) != Status::Ok || block == 0) [[unlikely]] return Status::Corrupt;
  if (!data->put_zeros(block_size_)) [[unlikely]] return Status::OutOfMemory;
  const Status s = read_block(block, data->writable_view());
  if (s != Status::Ok) [[unlikely]] return s;
  if (rd32(data->view(), 0) != kXattrMagic || rd32(data->view(), 8) != 1) [[unlikely]] return Status::Corrupt;   // (h_blocks is always 1)
  return xattr_parse(data->view(), kXattrBlockHeader, set) ? Status::Ok : Status::Corrupt;
}

Status ExtFileSystem::dos_attributes(const Inode& inode, uint32_t* attributes, bool* known) {
  *attributes = 0;
  *known = false;
  Inode copy = inode;      // (inode_xattr_area hands out a writable view)
  XattrSet set(allocator_);
  ByteView area;
  if (inode_xattr_area(copy, &area) && rd32(area, 0) == kXattrMagic) {
    if (!xattr_parse(area.subview(4), 0, &set)) return Status::Ok;      // (a damaged list: nothing known, the file still there)
    const int64_t at = set.find(kXattrIndexUser, dos_attrib_name());
    if (at >= 0) {
      uint32_t stored = 0;
      if (!parse_dos_attrib(set.value(set.entries[static_cast<uint64_t>(at)]), &stored)) return Status::Ok;
      *attributes = stored & windows_attribute::kStorable;
      *known = true;
      return Status::Ok;
    }
  }
  const uint64_t block = xattr_block_of(inode);
  if (block != 0) {
    ByteBuffer data(allocator_);
    const Status s = load_xattr_block(block, &data, &set);
    if (s == Status::Corrupt) return Status::Ok;
    if (s != Status::Ok) [[unlikely]] return s;
    const int64_t at = set.find(kXattrIndexUser, dos_attrib_name());
    if (at >= 0) {
      uint32_t stored = 0;
      if (!parse_dos_attrib(set.value(set.entries[static_cast<uint64_t>(at)]), &stored)) return Status::Ok;
      *attributes = stored & windows_attribute::kStorable;
    }
  }
  *known = true;      // (no user.DOSATTRIB: no attributes were ever set)
  return Status::Ok;
}

Status ExtFileSystem::store_xattr_block(uint64_t block, ByteView data, uint32_t hash) {
  wr32(data, 0, kXattrMagic);
  wr32(data, 4, 1);
  wr32(data, 8, 1);
  wr32(data, 12, hash);
  wr32(data, kXattrChecksum, 0);
  if (metadata_csum_) {      // crc32c over the block number and the block with its checksum field zeroed
    const uint8_t number[8] = {static_cast<uint8_t>(block), static_cast<uint8_t>(block >> 8), static_cast<uint8_t>(block >> 16), static_cast<uint8_t>(block >> 24),
                               static_cast<uint8_t>(block >> 32), static_cast<uint8_t>(block >> 40), static_cast<uint8_t>(block >> 48), static_cast<uint8_t>(block >> 56)};
    wr32(data, kXattrChecksum, crc32c(crc32c(csum_seed_, ConstByteView(number)), data));
  }
  return write_block(block, data);
}

// The inode (in memory; the caller writes it) and its attribute block (written here) with user.DOSATTRIB set for `attributes`. The value goes
// in the inode when there is room, as the kernel puts it, otherwise in the block: one of this inode's own, or a copy of a shared one.
Status ExtFileSystem::store_dos_attributes(Inode* inode, uint32_t attributes) {
  XattrSet in_inode(allocator_), in_block(allocator_);
  ByteView area;
  const bool has_area = inode_xattr_area(*inode, &area);
  if (has_area && rd32(area, 0) == kXattrMagic && !xattr_parse(area.subview(4), 0, &in_inode)) [[unlikely]] return Status::Corrupt;
  const uint64_t block = xattr_block_of(*inode);
  ByteBuffer block_data(allocator_);
  if (block != 0) {
    const Status s = load_xattr_block(block, &block_data, &in_block);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  // The value as it is now (in the inode, or else in the block), and the value to store.
  const int64_t inode_at = in_inode.find(kXattrIndexUser, dos_attrib_name());
  const int64_t block_at = inode_at >= 0 ? -1 : in_block.find(kXattrIndexUser, dos_attrib_name());
  if (inode_at < 0 && block_at < 0 && (attributes & windows_attribute::kStorable) == 0) return Status::Ok;   // (absent already says none)
  ConstByteView existing;
  if (inode_at >= 0) existing = in_inode.value(in_inode.entries[static_cast<uint64_t>(inode_at)]);
  else if (block_at >= 0) existing = in_block.value(in_block.entries[static_cast<uint64_t>(block_at)]);
  ByteBuffer value(allocator_);
  if (!build_dos_attrib(existing, attributes, &value)) [[unlikely]] return Status::OutOfMemory;

  // In the inode, if it fits there (taking it out of the block if it was in the block).
  if (has_area) {
    if (inode_at >= 0) in_inode.remove(static_cast<uint64_t>(inode_at));
    if (!in_inode.add(kXattrIndexUser, dos_attrib_name(), value.view())) [[unlikely]] return Status::OutOfMemory;
    ByteBuffer built(allocator_);
    uint32_t unused = 0;
    if (!built.put_zeros(area.size())) [[unlikely]] return Status::OutOfMemory;
    if (xattr_build(in_inode, built.writable_view().subview(4), 0, false, &unused)) {
      wr32(built.writable_view(), 0, kXattrMagic);
      if (block_at >= 0) {      // (it moves out of the block: the block keeps the others)
        in_block.remove(static_cast<uint64_t>(block_at));
        const Status s = replace_xattr_block(inode, block, block_data.view(), in_block);
        if (s != Status::Ok) [[unlikely]] return s;
      }
      area.copy_from(built.view());
      note_xattrs();
      return Status::Ok;
    }
    in_inode.remove(in_inode.entries.count() - 1);      // (no room: it goes to the block, and not in the inode as well)
    if (inode_at >= 0) {
      uint32_t unused_hash = 0;
      if (!xattr_build(in_inode, built.writable_view().subview(4), 0, false, &unused_hash)) [[unlikely]] return Status::Corrupt;
      wr32(built.writable_view(), 0, kXattrMagic);
      area.copy_from(built.view());
    }
  }
  if (block_at >= 0) in_block.remove(static_cast<uint64_t>(block_at));
  if (!in_block.add(kXattrIndexUser, dos_attrib_name(), value.view())) [[unlikely]] return Status::OutOfMemory;
  return replace_xattr_block(inode, block, block_data.view(), in_block);
}

// Makes the inode's attribute block hold `set`: rewritten where it is when only this inode uses it, otherwise (shared, or none yet) a new
// block of its own; an empty set leaves the inode without a block.
Status ExtFileSystem::replace_xattr_block(Inode* inode, uint64_t block, ConstByteView old_data, const XattrSet& set) {
  const bool shared = block != 0 && rd32(old_data, kXattrRefcount) > 1;
  if (set.entries.count() == 0) {
    if (block == 0) return Status::Ok;
    const Status s = release_xattr_block(block);      // (one reference less; freed with the last)
    if (s != Status::Ok) [[unlikely]] return s;
    wr32(inode->bytes(), kInFileAcl, 0);
    wr16(inode->bytes(), kInFileAclHi, 0);
    inode_add_blocks(inode, -1);
    return Status::Ok;
  }
  ByteBuffer data(allocator_);
  if (!data.put_zeros(block_size_)) [[unlikely]] return Status::OutOfMemory;
  uint32_t hash = 0;
  if (!xattr_build(set, data.writable_view(), kXattrBlockHeader, true, &hash)) return Status::NoSpace;
  if (block != 0 && !shared) return store_xattr_block(block, data.writable_view(), hash);
  uint64_t fresh = 0;
  Status s = alloc_one(*inode, 0, &fresh);
  if (s != Status::Ok) [[unlikely]] return s;
  s = store_xattr_block(fresh, data.writable_view(), hash);
  if (s != Status::Ok) [[unlikely]] {
    static_cast<void>(free_blocks(fresh, 1));
    return s;
  }
  if (shared) {
    s = release_xattr_block(block);      // (the others keep the old one)
    if (s != Status::Ok) [[unlikely]] return s;
  } else {
    inode_add_blocks(inode, 1);
  }
  wr32(inode->bytes(), kInFileAcl, static_cast<uint32_t>(fresh));
  wr16(inode->bytes(), kInFileAclHi, static_cast<uint32_t>(fresh >> 32));
  note_xattrs();
  return Status::Ok;
}

void ExtFileSystem::note_xattrs() {
  if (compat_ & kCompatExtAttr) return;      // (the volume says it has extended attributes once it has one; the superblock is written by flush())
  compat_ |= kCompatExtAttr;
  wr32(sb_.writable_view(), kSbFeatureCompat, compat_);
}

}  // namespace filesystem
