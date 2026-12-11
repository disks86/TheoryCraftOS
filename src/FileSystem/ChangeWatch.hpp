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

// Change watches of the file system layer (IFileSystem::add_watch): whoever wants to know when a folder changes (the Remote Desktop drive's
// change notifications, a file manager) registers a listener on it and is told, as the change happens, which name was added, removed,
// modified or renamed. A file system that offers watches keeps a ChangeWatchList and reports into it from every call that changes something.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "FileSystem/FileSystemTypes.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace filesystem {

// What happened to a name. The values are Windows' FILE_ACTION_* (FILE_NOTIFY_INFORMATION::Action).
enum class ChangeAction : uint8_t {
  Added = 1,            // a file or folder was created (or moved in from outside the watched folder)
  Removed = 2,          // removed (or moved out)
  Modified = 3,         // the contents (written, truncated, extended) or the metadata (times, attributes) changed
  RenamedOldName = 4,   // a rename within the watched folder: the old name, followed at once by
  RenamedNewName = 5,   // the new one
};

// Told of the changes under a watched folder.
class IChangeListener {
 public:
  // `path` is the changed node's path from the root of the file system the watch was added to ("/Desktop/a.txt"). Called on the thread
  // that made the change, with the watch list's lock held: record what is needed and return; never call into the file system from here.
  virtual void file_changed(ChangeAction action, StringView path, bool is_directory) = 0;

 protected:
  ~IChangeListener() = default;
};

// The watches of one file system. Safe from any thread. A rename within one folder is reported as RenamedOldName then RenamedNewName to the
// watches that see both names, as Removed to those that see only the old one and Added to those that see only the new one.
// Paths are compared component by component ("//" and "." do not count) and ASCII letters without regard to case, as FAT and NTFS volumes
// (and the MountTable's volume folders) name them: on a case-sensitive volume a watch on "/A" is then also told of changes in "/a", an extra
// notification but never a missed one. The listener gets the path as the caller that made the change spelled it.
class ChangeWatchList {
 public:
  static constexpr uint32_t kMaxWatches = 256;

  explicit ChangeWatchList(allocators::IAllocator& allocator) : allocator_(allocator), watches_(allocator) {}
  ChangeWatchList(const ChangeWatchList&) = delete;
  ChangeWatchList& operator=(const ChangeWatchList&) = delete;

  // Watches `directory` (an absolute path; "/" for everything): with `subtree` every node below it, otherwise only its own entries. *id is
  // what remove() takes. OutOfMemory, or NoSpace with kMaxWatches watches already.
  [[nodiscard]] Status add(StringView directory, bool subtree, IChangeListener& listener, uint64_t* id);
  // Once this returns the listener is never called again (it may be destroyed).
  void remove(uint64_t id);
  // Tells every watch that sees `path`.
  void notify(ChangeAction action, StringView path, bool is_directory);
  // A rename from `from` to `to` (see the class comment).
  void notify_rename(StringView from, StringView to, bool is_directory);
  // True when nobody watches: a caller may skip working out what to report.
  bool empty() const { return __atomic_load_n(&count_, __ATOMIC_ACQUIRE) == 0; }

 private:
  struct Watch {
    explicit Watch(allocators::IAllocator& allocator) : directory(allocator) {}
    uint64_t id = 0;
    String directory;   // without a trailing '/', empty for the root
    bool subtree = false;
    IChangeListener* listener = nullptr;
  };
  bool sees(const Watch& watch, StringView path) const;

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  List<Watch> watches_;
  uint64_t next_id_ = 1;
  uint32_t count_ = 0;
};

// `path` as a watch list reports it: "/" then the components joined by one '/', without "." components or a trailing '/' ("/" for the root).
// False when memory ran out. A file system that offers watches reports every path this way, whatever the caller spelled.
[[nodiscard]] bool watch_path(StringView path, String* out);

}  // namespace filesystem
