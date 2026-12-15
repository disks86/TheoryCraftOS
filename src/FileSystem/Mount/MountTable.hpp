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
#include "Allocators/IAllocator.hpp"
#include "FileSystem/ChangeWatch.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/SharedPointer.hpp"

namespace filesystem {

// A mounted filesystem together with whatever it stands on (a storage device, a partition window onto one). It is destroyed when the last
// user lets go of it, which is how a volume whose medium was pulled out stays valid for the handles still open on it.
class IVolume {
 public:
  virtual IFileSystem& file_system() = 0;
  // False once the medium is gone.
  virtual bool present() const { return true; }

 protected:
  constexpr IVolume() = default;
  ~IVolume() = default;
};

// The root of what the machine has mounted: a read-only folder with one subfolder per volume, each the root of that volume's filesystem
// ("/Backup/photos/a.jpg" is "/photos/a.jpg" on the volume mounted as "Backup"). Volumes come and go while the system runs (USB sticks):
//   - mount() adds one under a name made unique ("USB", "USB 2", ...);
//   - unmount() / unmount_owner() take one away. Anything already open on it keeps working as far as the data is cached by its
//     filesystem and otherwise fails with Status::NoMedia; the volume itself is freed when the last handle is closed;
//   - a volume whose present() turns false answers NoMedia before it is unmounted.
// One volume can be made the root volume (set_root): "/" then shows its contents, with a folder for each of the other volumes added
// (a volume's folder hides an entry of the same name in the root volume), and everything outside those folders lives on the root
// volume - so there files and folders can be created, removed and renamed at the top. Without a root volume the root and the volume folders
// cannot be created, removed or renamed through this filesystem. Safe from any thread.
// Changes made through the table are reported to its watches (add_watch), with paths of the table (a volume's under its folder, spelled as
// watch_path() does): create_directory, create_special and a file created by open_file are Added; remove is Removed; rename is
// notify_rename's pair (or Removed/Added); a file emptied by open_file (CreateTruncate), every write and size change through a file opened here
// (reported under the name it was opened by), set_metadata and set_node_attribute are Modified. Changes made to a volume directly, not through
// the table, are not seen.
class MountTable final : public IFileSystem {
 public:
  static constexpr uint32_t kMaxMounts = 32;
  static constexpr uint32_t kMaxName = 63;

  explicit MountTable(allocators::IAllocator& allocator)
      : allocator_(allocator), entries_(allocator), watches_(SharedPointer<ChangeWatchList>::make(allocator, allocator)) {}
  ~MountTable();

  // `owner` is whatever the caller wants to unmount by later (a storage device's id). The name actually used goes to *assigned.
  bool mount(StringView name, SharedPointer<IVolume> volume, uint32_t owner, FixedString<kMaxName + 1>* assigned = nullptr);
  bool unmount(StringView name);
  // Unmounts everything mounted with `owner`; returns how many.
  uint32_t unmount_owner(uint32_t owner);

  // Makes the volume called `name` the root volume. False if there is no such volume. It stops being the root when it is unmounted.
  bool set_root(StringView name);
  bool has_root() const;

  // True if something is open on a volume mounted with `owner` (a file or folder handle, or a call in progress): it cannot be taken away
  // politely.
  bool in_use(uint32_t owner) const;
  // The owner a volume was mounted with; false if there is no volume of that name.
  bool owner_of(StringView name, uint32_t* owner) const;
  // The owner of the root volume. False without one.
  bool root_owner(uint32_t* owner) const;

  uint32_t count() const;
  bool name_at(uint32_t index, FixedString<kMaxName + 1>* name) const;
  // Increases every time a volume is mounted or unmounted, for whoever shows the list and wants to know when to look again.
  uint32_t changes() const { return __atomic_load_n(&changes_, __ATOMIC_ACQUIRE); }

  FileSystemInfo info() const override;
  FileSystemInfo info_at(StringView path) const override;
  Status open_file(StringView path, OpenMode mode, UniquePointer<IFile>* file) override;
  Status open_directory(StringView path, UniquePointer<IDirectory>* directory) override;
  Status stat(StringView path, DirectoryEntry* entry) override;
  Status create_directory(StringView path) override;
  Status remove(StringView path) override;
  Status rename(StringView from, StringView to) override;
  Status set_metadata(StringView path, const MetadataChange& change) override;
  Status create_special(StringView path, SpecialNode kind) override;
  Status get_node_attribute(StringView path, NodeAttribute which, ByteBuffer* out) override;
  Status set_node_attribute(StringView path, NodeAttribute which, ConstByteView data) override;
  Status find_object_id(StringView within, ConstByteView object_id, String* found) override;
  bool reparse_points_used() const override;
  Status add_watch(StringView directory, bool subtree, IChangeListener& listener, uint64_t* id) override;
  void remove_watch(uint64_t id) override;
  Status flush() override;
  Status send_discards() override;
  Status trim(StringView path, uint64_t* discarded_bytes) override;
  // Every mounted volume (the root volume and the others), as trim() does for the table's own root.
  Status trim_all(uint64_t* discarded_bytes);

 private:
  struct Entry;
  class MountedFile;
  class MountedDirectory;
  class RootDirectory;

  // The volume a path starts in and the rest of the path within it ("/" when the path names the volume's folder). Without a root volume the
  // path "/" has no volume (*is_root); with one it is in the root volume.
  Status resolve(StringView path, SharedPointer<Entry>* entry, StringView* rest, bool* is_root) const;
  SharedPointer<Entry> find(StringView name) const;   // (locked)
  SharedPointer<Entry> find_folder(StringView name) const;   // (locked) a volume other than the root volume
  SharedPointer<Entry> root_entry() const;                   // (locked)
  void changed() { __atomic_add_fetch(&changes_, 1, __ATOMIC_ACQ_REL); }
  // The path of the table that `rest` within the volume of `entry` is (watch_path() form). False when memory ran out.
  static bool table_path(const Entry& entry, StringView rest, String* out);
  // Tells the watches of a change to `rest` on the volume of `entry` (nothing to do when nobody watches).
  void report(const Entry& entry, StringView rest, ChangeAction action, bool is_directory);
  // The same for a node that is still there, asking the volume whether it is a folder.
  void report_kind(const Entry& entry, StringView rest, ChangeAction action);
  bool watched() const { return watches_ && !watches_->empty(); }

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  List<SharedPointer<Entry>> entries_;
  uint32_t changes_ = 0;
  SharedPointer<ChangeWatchList> watches_;   // (shared with the files opened here, which report their writes; null if there was no memory)
};

}  // namespace filesystem
