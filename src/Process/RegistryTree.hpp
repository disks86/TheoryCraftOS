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
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

// The registry of Windows programs: a tree of keys, each with named values. It is kept in memory and shared by every program; RegistryStore.hpp writes it to disk. The names are UTF-8
// here and compared without regard to case; the NT services (WindowsRegistry.cpp) convert from and to UTF-16. A key that is deleted while handles to it are open stays
// until the last one is closed, and then answers STATUS_KEY_DELETED.
namespace process::windowsabi {

constexpr uint32_t kRegSuccess = 0, kRegNameNotFound = 0xC0000034u, kRegNameCollision = 0xC0000035u, kRegInvalidParameter = 0xC000000Du, kRegKeyDeleted = 0xC000017Cu,
                   kRegCannotDelete = 0xC0000121u, kRegNoMemory = 0xC0000017u, kRegInvalidHandle = 0xC0000008u, kRegNoMoreEntries = 0x8000001Au, kRegPathSyntax = 0xC000003Bu,
                   kRegNameTooLong = 0xC0000106u;
constexpr uint32_t kRegLinkType = 6;      // REG_LINK: the target of a symbolic link key, in its value "SymbolicLinkValue"
constexpr uint32_t kRegMaxNameChars = 256, kRegMaxValueNameChars = 16383, kRegMaxDepth = 512;
constexpr uint32_t kRegMaxValueBytes = 1u << 20;
// The key of the one user programs run as (HKEY_CURRENT_USER).
inline constexpr StringView kRegistryUserKey = "\\REGISTRY\\USER\\S-1-5-21-0-0-0-1000";

struct RegValue {
  explicit RegValue(allocators::IAllocator& allocator) : name(allocator), data(allocator) {}
  String name;
  uint32_t type = 0;
  ByteBuffer data;
};

struct RegKey {
  explicit RegKey(allocators::IAllocator& allocator) : name(allocator), hive_file(allocator), subkeys(allocator), values(allocator) {}
  String name;
  String hive_file;                          // a hive loaded with NtLoadKey: the cleaned virtual path of its file (written back by NtFlushKey and NtUnloadKey)
  uint32_t parent = 0;
  List<uint32_t> subkeys;                    // ids, in alphabetical order without regard to case
  List<UniquePointer<RegValue>> values;      // in the order they were made
  uint64_t write_time = 0;                   // FILETIME
  uint32_t open_handles = 0;
  bool deleted = false;
  bool volatile_key = false;
  bool loaded_hive = false;
  bool link = false;                         // made with REG_OPTION_CREATE_LINK: a symbolic link, its target in the REG_LINK value "SymbolicLinkValue"
};

class RegistryTree {
 public:
  static constexpr uint32_t kRoot = 0;
  // Makes the root "REGISTRY" with the usual hives (MACHINE with HARDWARE, SAM, SECURITY, SOFTWARE and SYSTEM; USER with .DEFAULT and the user of the session).
  RegistryTree(allocators::IAllocator& allocator, uint64_t now);
  // The keys and values the system defines (what the constructor makes): made again after a saved image was merged in (RegistryStore.hpp), so that
  // they are this system's and not those of the one that saved the image (its version, its folders). Nothing else is touched.
  void make_defaults(uint64_t now);
  allocators::IAllocator& allocator() { return allocator_; }

  // Finds or makes the key named by `path` (components separated by '\'), starting at `base`. A path that starts with '\' is absolute: its first component must be the root's name,
  // and `base` is ignored. NTSTATUS; *created says whether `create` made the last key.
  uint32_t resolve(uint32_t base, StringView path, bool create, uint64_t now, uint32_t* id, bool* created);
  // The walk of the NT services (NtCreateKey, NtOpenKey): `path` (components separated by a backslash, empty ones passed over) below `base`. A symbolic link on the
  // way is followed to its target (and the last one too, unless `open_link`); a missing parent is STATUS_OBJECT_NAME_NOT_FOUND, a name longer than kRegMaxNameChars
  // STATUS_INVALID_PARAMETER, a chain of links that does not end STATUS_NAME_TOO_LONG. With `create` the last key is made if it is not there (*created); with
  // `create_link` it is made as a link, and STATUS_OBJECT_NAME_COLLISION answers a key that is there.
  //
  // The 32-bit view (WoW64 registry redirection, as on 64-bit Windows 8 and later). `view32`: the walk is made for a 32-bit program (its default view, or
  // KEY_WOW64_32KEY); `explicit32`: KEY_WOW64_32KEY was asked for, so the key the walk starts from is taken in the 32-bit view too. Below HKLM\SOFTWARE
  // every key is redirected to its twin below SOFTWARE\WOW6432Node except the shared ones (kSharedSoftwareKeys); below a classes root (HKLM\SOFTWARE\Classes,
  // a user's Software\Classes and <sid>_Classes) every key is shared except CLSID, DirectShow, Interface, Media Type and MediaFoundation, which are redirected
  // to the root's Wow6432Node. In the 32-bit view each component is looked up in the place its view gives it (a redirected key in the 32-bit twin of the
  // key above it, a shared one in the 64-bit original), except that a walk that starts from a redirected 64-bit key stays in the 64-bit view unless
  // `explicit32` (a handle to a 64-bit key is a 64-bit key, and so is what is below it), and a component named Wow6432Node is always taken as it is. A walk that ends on a redirected 64-bit key (HKLM\SOFTWARE) ends on its
  // twin. The parts of a path that are a symbolic link's target are taken as they are. Where a twin or original the walk needs is missing, the walk fails
  // with STATUS_OBJECT_NAME_NOT_FOUND, unless it makes its last key (`create`): then the missing keys above it are made too.
  struct OpenRequest {
    bool create = false, create_link = false, open_link = false;
    bool view32 = false, explicit32 = false;
    uint64_t now = 0;
  };
  uint32_t open_path(uint32_t base, StringView path, const OpenRequest& request, uint32_t* id, bool* created);
  // The target of a link key (its SymbolicLinkValue, as UTF-8): STATUS_OBJECT_NAME_NOT_FOUND if it has none.
  uint32_t link_target(uint32_t id, String* out) const;
  static constexpr uint32_t kMaxReparses = 64;           // links followed in one walk
  static constexpr uint64_t kMaxPathBytes = 3 * 32767;   // the longest path a walk takes (UTF-8 of the longest UNICODE_STRING)

  RegKey* key(uint32_t id) { UniquePointer<RegKey>* k = keys_.get(id); return k && *k ? k->get() : nullptr; }
  const RegKey* key(uint32_t id) const { const UniquePointer<RegKey>* k = keys_.get(id); return k && *k ? k->get() : nullptr; }
  bool alive(uint32_t id) const { const RegKey* k = key(id); return k && !k->deleted; }
  // The full name from the root, e.g. "\REGISTRY\MACHINE\SOFTWARE".
  bool full_name(uint32_t id, String* out) const;

  // Handle accounting: a deleted key is dropped when its last handle goes.
  void add_handle(uint32_t id);
  void release_handle(uint32_t id);

  // NtDeleteKey: a key with subkeys cannot be deleted (kRegCannotDelete), the root neither.
  uint32_t delete_key(uint32_t id);

  const RegValue* find_value(uint32_t id, StringView name) const;
  uint32_t set_value(uint32_t id, StringView name, uint32_t type, ConstByteView data, uint64_t now);
  uint32_t delete_value(uint32_t id, StringView name, uint64_t now);

  // Sizes for NtQueryKey (names in UTF-16 bytes).
  struct Statistics { uint32_t subkeys = 0, values = 0, max_subkey_name_bytes = 0, max_value_name_bytes = 0, max_value_data_bytes = 0; };
  Statistics statistics(uint32_t id) const;

  // NtRenameKey: the key keeps its values and subkeys under another name. kRegNameCollision if a sibling has that name; the root and the hives directly under it cannot be renamed.
  uint32_t rename_key(uint32_t id, StringView new_name, uint64_t now);
  // Deletes the key and everything under it (a key with open handles stays until the last is closed, like delete_key). The root cannot be deleted.
  uint32_t delete_tree(uint32_t id);
  // True if the key or a key under it has a handle open (NtUnloadKey refuses such a hive).
  bool has_open_handles(uint32_t id) const;

  // Hive images (NtSaveKey, NtRestoreKey, NtLoadKey): the key with all its values and subkeys as one block of bytes, in this registry's own format ("TCRH", a version, then
  // the keys depth first: name, flags, write time, values, subkeys). `restore` reads one into key `id`: the image's top key's values are set on it, its subkeys are made under it.
  // `replace`: the key's own values and subkeys are deleted first, else the two are merged (what the image holds wins). kRegInvalidParameter for an image that does not parse;
  // nothing is changed in that case when `replace` is false or the image is checked first (it always is).
  bool save(uint32_t id, ByteBuffer* out) const;
  // The image of the whole tree as it should outlast a restart: volatile keys and hives loaded from their own files (NtLoadKey) are left out, with everything under them.
  bool save_persistent(ByteBuffer* out) const;
  static bool valid_image(ConstByteView image);
  uint32_t restore(uint32_t id, ConstByteView image, bool replace, uint64_t now);

  // NtQueryOpenSubKeys: how many keys at or under `id` have a handle open.
  uint32_t count_open_keys(uint32_t id) const;

  // Counts every change to keys and values (made, deleted, renamed, set): a writer compares it with the count it saved at.
  uint64_t changes() const { return changes_; }
  // Marks a key volatile (REG_OPTION_VOLATILE): it is not saved by save_persistent().
  void set_volatile(uint32_t id, bool value) { if (RegKey* k = key(id)) k->volatile_key = value; }

  static bool names_equal(StringView a, StringView b);
  static bool valid_key_name(StringView name);

  // How the 32-bit view treats a key (see OpenRequest): Neither (outside the redirected roots), Shared or Redirected. For tests and the services.
  enum class Wow64Kind : uint8_t { Neither, Shared, Redirected };
  Wow64Kind wow64_kind(uint32_t id) const;

 private:
  // Where a key lies for the 32-bit view: in which redirected root (`area`: 0 none, 1 HKLM\SOFTWARE, 2 a classes root), on which side (below the root's
  // Wow6432Node or not), and from which key of its chain (top down, from the root key) its path below the root starts.
  struct ViewPlace {
    uint8_t area = 0;
    bool side32 = false;
    uint32_t root64 = 0;
    uint64_t rel_begin = 0;
  };
  bool chain_down(uint32_t id, List<uint32_t>* down) const;
  ViewPlace place_of(const List<uint32_t>& down) const;
  Wow64Kind classify(const ViewPlace& place, const List<uint32_t>& down, StringView extra) const;
  uint32_t counterpart(const ViewPlace& place, const List<uint32_t>& down, bool want32, bool create, uint64_t now, uint32_t* out);
  bool starts_64bit(uint32_t id) const;
  uint32_t view_parent(uint32_t at, StringView part, bool create, uint64_t now, uint32_t* out);
  uint32_t view_final(uint32_t at, bool create, uint64_t now, uint32_t* out);

  uint32_t new_key(uint32_t parent, StringView name, uint64_t now);
  uint32_t find_child(uint32_t parent, StringView name) const;
  bool link_child(uint32_t parent, uint32_t child);
  void drop_if_unused(uint32_t id);
  bool save_node(uint32_t id, ByteBuffer* out, uint32_t depth, bool persistent_only) const;
  bool kept(uint32_t id, bool persistent_only) const;
  static bool check_node(ByteReader& in, uint32_t depth);
  uint32_t restore_node(uint32_t id, ByteReader& in, uint64_t now, uint32_t depth);

  allocators::IAllocator& allocator_;
  List<UniquePointer<RegKey>> keys_;
  uint64_t changes_ = 0;
};

// The number of UTF-16 code units of UTF-8 text.
uint32_t utf16_units(StringView text);

}  // namespace process::windowsabi
