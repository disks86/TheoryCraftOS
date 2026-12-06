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

#include "FileSystem/Mount/MountTable.hpp"
#include "FileSystem/Path.hpp"

namespace filesystem {

namespace {
// Does the path name the root itself ("/", "//", "/./")?
bool names_root(StringView path) {
  StringView rest = path, component;
  while (next_component(&rest, &component))
    if (!is_dot(component)) return false;
  return true;
}
}  // namespace

struct MountTable::Entry {
  FixedString<kMaxName + 1> name;
  uint32_t owner = 0;
  SharedPointer<IVolume> volume;
  bool gone = false;   // unmounted (set once, read from any thread)
  bool root = false;   // this volume is what "/" shows (see MountTable::set_root)

  bool usable() const { return !__atomic_load_n(&gone, __ATOMIC_ACQUIRE) && volume->present(); }
};

// An open file on a volume: keeps the mount entry (and so the volume) alive, and answers NoMedia once the volume is gone.
class MountTable::MountedFile final : public IFile {
 public:
  MountedFile(SharedPointer<Entry> entry, UniquePointer<IFile> inner) : entry_(util::move(entry)), inner_(util::move(inner)) {}
  uint64_t size() const override { return inner_->size(); }
  Status read(uint64_t offset, ByteView buffer, uint64_t* transferred) override {
    if (!entry_->usable()) { *transferred = 0; return Status::NoMedia; }
    return inner_->read(offset, buffer, transferred);
  }
  Status write(uint64_t offset, ConstByteView data, uint64_t* transferred) override {
    if (!entry_->usable()) { *transferred = 0; return Status::NoMedia; }
    return inner_->write(offset, data, transferred);
  }
  Status resize(uint64_t new_size) override { return entry_->usable() ? inner_->resize(new_size) : Status::NoMedia; }
  Status flush() override { return entry_->usable() ? inner_->flush() : Status::NoMedia; }

 private:
  SharedPointer<Entry> entry_;   // (declared first: destroyed last, after the handle that uses the volume)
  UniquePointer<IFile> inner_;
};

class MountTable::MountedDirectory final : public IDirectory {
 public:
  MountedDirectory(SharedPointer<Entry> entry, UniquePointer<IDirectory> inner) : entry_(util::move(entry)), inner_(util::move(inner)) {}
  Status next(DirectoryEntry* entry) override { return entry_->usable() ? inner_->next(entry) : Status::NoMedia; }
  void rewind() override { inner_->rewind(); }

 private:
  SharedPointer<Entry> entry_;
  UniquePointer<IDirectory> inner_;
};

// The root folder as it was when it was opened: the root volume's own entries (if there is one) and then the other volumes as folders.
class MountTable::RootDirectory final : public IDirectory {
 public:
  Status next(DirectoryEntry* entry) override {
    while (inner_) {
      const Status status = inner_->next(entry);
      if (status != Status::Ok) {
        if (status == Status::EndOfDirectory) break;
        return status;
      }
      bool hidden = false;   // a volume's folder wins over an entry of the root volume with the same name
      for (uint32_t i = 0; i < count_; ++i) hidden |= names_[i].view().equals_ignore_case(entry->name.view());
      if (!hidden) return Status::Ok;
    }
    if (index_ >= count_) return Status::EndOfDirectory;
    *entry = DirectoryEntry();
    entry->name.assign(names_[index_++].view());
    entry->type = NodeType::Directory;
    return Status::Ok;
  }
  void rewind() override {
    index_ = 0;
    if (inner_) inner_->rewind();
  }
  bool add(StringView name) { return count_ < kMaxMounts && names_[count_++].assign(name); }
  void set_inner(SharedPointer<Entry> entry, UniquePointer<IDirectory> inner) {
    entry_ = util::move(entry);
    inner_ = util::move(inner);
  }

 private:
  SharedPointer<Entry> entry_;   // (declared first: destroyed last, after the handle that uses the volume)
  UniquePointer<IDirectory> inner_;
  FixedString<kMaxName + 1> names_[kMaxMounts];
  uint32_t count_ = 0, index_ = 0;
};

MountTable::~MountTable() {
  kernel::ScopedMutex guard(mutex_);
  for (SharedPointer<Entry>& e : entries_.view()) __atomic_store_n(&e->gone, true, __ATOMIC_RELEASE);
  entries_.clear();
}

SharedPointer<MountTable::Entry> MountTable::find(StringView name) const {
  for (const SharedPointer<Entry>& e : entries_.view())
    if (e->name.view().equals_ignore_case(name)) return e;
  return SharedPointer<Entry>();
}

// The volume a path's first component names: the root volume is not one (its name is not a folder of "/").
SharedPointer<MountTable::Entry> MountTable::find_folder(StringView name) const {
  for (const SharedPointer<Entry>& e : entries_.view())
    if (!e->root && e->name.view().equals_ignore_case(name)) return e;
  return SharedPointer<Entry>();
}

SharedPointer<MountTable::Entry> MountTable::root_entry() const {
  for (const SharedPointer<Entry>& e : entries_.view())
    if (e->root) return e;
  return SharedPointer<Entry>();
}

bool MountTable::set_root(StringView name) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Entry> entry = find(name);
  if (!entry) return false;
  for (SharedPointer<Entry>& e : entries_.view()) e->root = false;
  entry->root = true;
  changed();
  return true;
}

bool MountTable::has_root() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<bool>(root_entry());
}

bool MountTable::mount(StringView name, SharedPointer<IVolume> volume, uint32_t owner, FixedString<kMaxName + 1>* assigned) {
  if (!volume) return false;
  // A name that is one path component: no slashes or control characters, no blanks around it, room left for a number.
  FixedString<kMaxName + 1> base;
  for (char c : name) {
    if (base.size() >= kMaxName - 8) break;
    base.push_back((c == '/' || c == '\\' || static_cast<unsigned char>(c) < 32 || c == 127) ? '_' : c);
  }
  const StringView trimmed = base.view().trimmed();
  FixedString<kMaxName + 1> clean;
  clean.assign(trimmed.empty() || trimmed.equals(".") || trimmed.equals("..") ? StringView("Volume") : trimmed);

  SharedPointer<Entry> entry = SharedPointer<Entry>::make(allocator_);
  if (!entry) [[unlikely]] return false;
  {
    kernel::ScopedMutex guard(mutex_);
    if (entries_.count() >= kMaxMounts) [[unlikely]] return false;
    FixedString<kMaxName + 1> unique = clean;
    for (uint32_t n = 2; find(unique.view()); ++n) {
      unique = clean;
      unique.push_back(' ');
      unique.append_uint(n);
    }
    entry->name = unique;
    entry->owner = owner;
    entry->volume = util::move(volume);
    if (!entries_.push_back(entry)) [[unlikely]] return false;
    if (assigned) *assigned = unique;
  }
  changed();
  return true;
}

bool MountTable::unmount(StringView name) {
  SharedPointer<Entry> removed;
  {
    kernel::ScopedMutex guard(mutex_);
    for (uint64_t i = 0; i < entries_.count(); ++i)
      if (entries_[i]->name.view().equals_ignore_case(name)) {
        removed = entries_[i];
        entries_.remove_at(i);
        break;
      }
  }
  if (!removed) return false;
  __atomic_store_n(&removed->gone, true, __ATOMIC_RELEASE);
  changed();
  return true;
}

uint32_t MountTable::unmount_owner(uint32_t owner) {
  uint32_t n = 0;
  for (;;) {
    SharedPointer<Entry> removed;
    {
      kernel::ScopedMutex guard(mutex_);
      for (uint64_t i = 0; i < entries_.count(); ++i)
        if (entries_[i]->owner == owner) {
          removed = entries_[i];
          entries_.remove_at(i);
          break;
        }
    }
    if (!removed) return n;
    __atomic_store_n(&removed->gone, true, __ATOMIC_RELEASE);
    changed();
    ++n;
  }
}

bool MountTable::in_use(uint32_t owner) const {
  kernel::ScopedMutex guard(mutex_);
  for (const SharedPointer<Entry>& e : entries_.view())
    if (e->owner == owner && e.use_count() > 1) return true;   // (the table's own reference is the one)
  return false;
}

bool MountTable::owner_of(StringView name, uint32_t* owner) const {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Entry> entry = find(name);
  if (!entry) return false;
  *owner = entry->owner;
  return true;
}

uint32_t MountTable::count() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(entries_.count());
}

bool MountTable::name_at(uint32_t index, FixedString<kMaxName + 1>* name) const {
  kernel::ScopedMutex guard(mutex_);
  if (index >= entries_.count()) return false;
  *name = entries_[index]->name;
  return true;
}

Status MountTable::resolve(StringView path, SharedPointer<Entry>* entry, StringView* rest, bool* is_root) const {
  StringView remaining = path, component;
  bool found = false;
  while (next_component(&remaining, &component)) {
    if (is_dot(component)) continue;
    found = true;
    break;
  }
  *is_root = false;
  if (found && component.equals("..")) [[unlikely]] return Status::InvalidPath;
  {
    kernel::ScopedMutex guard(mutex_);
    if (found) *entry = find_folder(component);
    if (!*entry) *entry = root_entry();   // not a volume's folder: it is in the root volume, if there is one
    else {
      *rest = remaining.empty() ? StringView("/") : remaining;
      return Status::Ok;
    }
  }
  if (!*entry) {
    *is_root = !found;
    return found ? Status::NotFound : Status::Ok;
  }
  *rest = found ? path : StringView("/");
  return Status::Ok;
}

FileSystemInfo MountTable::info() const {
  FileSystemInfo info;
  info.type_name.assign("mounts");
  info.read_only = !has_root();
  return info;
}

FileSystemInfo MountTable::info_at(StringView path) const {
  SharedPointer<Entry> entry;
  StringView rest;
  bool root = false;
  if (resolve(path, &entry, &rest, &root) != Status::Ok || root || !entry || !entry->usable()) return info();
  return entry->volume->file_system().info_at(rest);
}

Status MountTable::open_file(StringView path, OpenMode mode, UniquePointer<IFile>* file) {
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (root || names_root(path)) [[unlikely]] return Status::IsADirectory;
  if (!entry->usable()) return Status::NoMedia;
  UniquePointer<IFile> inner;
  const Status status = entry->volume->file_system().open_file(rest, mode, &inner);
  if (status != Status::Ok) return status;
  UniquePointer<IFile> wrapped = UniquePointer<IFile>::make_as<MountedFile>(allocator_, util::move(entry), util::move(inner));
  if (!wrapped) [[unlikely]] return Status::OutOfMemory;
  *file = util::move(wrapped);
  return Status::Ok;
}

Status MountTable::open_directory(StringView path, UniquePointer<IDirectory>* directory) {
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (root || names_root(path)) {   // the root: the root volume's entries (if any) and a folder for every other volume
    UniquePointer<RootDirectory> listing = UniquePointer<RootDirectory>::make(allocator_);
    if (!listing) [[unlikely]] return Status::OutOfMemory;
    if (entry) {
      if (!entry->usable()) return Status::NoMedia;
      UniquePointer<IDirectory> inner;
      const Status status = entry->volume->file_system().open_directory("/", &inner);
      if (status != Status::Ok) return status;
      listing->set_inner(entry, util::move(inner));
    }
    {
      kernel::ScopedMutex guard(mutex_);
      for (const SharedPointer<Entry>& e : entries_.view())
        if (!e->root) listing->add(e->name.view());
    }
    *directory = UniquePointer<IDirectory>(util::move(listing));
    return Status::Ok;
  }
  if (!entry->usable()) return Status::NoMedia;
  UniquePointer<IDirectory> inner;
  const Status status = entry->volume->file_system().open_directory(rest, &inner);
  if (status != Status::Ok) return status;
  UniquePointer<IDirectory> wrapped = UniquePointer<IDirectory>::make_as<MountedDirectory>(allocator_, util::move(entry), util::move(inner));
  if (!wrapped) [[unlikely]] return Status::OutOfMemory;
  *directory = util::move(wrapped);
  return Status::Ok;
}

Status MountTable::stat(StringView path, DirectoryEntry* out) {
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (root) {
    *out = DirectoryEntry();
    out->type = NodeType::Directory;
    return Status::Ok;
  }
  if (!entry->usable()) return Status::NoMedia;
  const Status status = entry->volume->file_system().stat(rest, out);
  if (status == Status::Ok && rest.equals("/") && !entry->root) out->name.assign(entry->name.view());   // the volume's folder is called by the name it is mounted under
  return status;
}

Status MountTable::create_directory(StringView path) {
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved == Status::NotFound ? Status::Unsupported : resolved;   // (no new volumes by creating folders)
  if (root) return Status::AlreadyExists;
  if (!entry->usable()) return Status::NoMedia;
  if (rest.equals("/")) return Status::AlreadyExists;
  return entry->volume->file_system().create_directory(rest);
}

Status MountTable::remove(StringView path) {
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (root || rest.equals("/")) [[unlikely]] return Status::Unsupported;   // volumes are not removed, they are ejected
  if (!entry->usable()) return Status::NoMedia;
  return entry->volume->file_system().remove(rest);
}

Status MountTable::set_metadata(StringView path, const MetadataChange& change) {
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (root) [[unlikely]] return Status::Unsupported;
  if (!entry->usable()) return Status::NoMedia;
  return entry->volume->file_system().set_metadata(rest, change);
}

Status MountTable::get_node_attribute(StringView path, NodeAttribute which, ByteBuffer* out) {
  out->clear();
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (root) return Status::Ok;      // (the list of volumes keeps none: it has none)
  if (!entry->usable()) return Status::NoMedia;
  return entry->volume->file_system().get_node_attribute(rest, which, out);
}

Status MountTable::set_node_attribute(StringView path, NodeAttribute which, ConstByteView data) {
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (root) [[unlikely]] return Status::Unsupported;
  if (!entry->usable()) return Status::NoMedia;
  return entry->volume->file_system().set_node_attribute(rest, which, data);
}

Status MountTable::find_object_id(StringView within, ConstByteView object_id, String* found) {
  found->clear();
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(within, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (root) [[unlikely]] return Status::NotFound;
  if (!entry->usable()) return Status::NoMedia;
  String inner(allocator_);
  const Status status = entry->volume->file_system().find_object_id(rest, object_id, &inner);
  if (status != Status::Ok) return status;
  // The path in the volume, as a path of the table: the root volume's are the same, another volume's are below its folder.
  if (!entry->root) {
    if (!found->push_back('/') || !found->append(entry->name.view())) [[unlikely]] return Status::OutOfMemory;
    if (inner.view().equals("/")) return Status::Ok;
  }
  return found->append(inner.view()) ? Status::Ok : Status::OutOfMemory;
}

bool MountTable::reparse_points_used() const {
  kernel::ScopedMutex guard(mutex_);
  for (const SharedPointer<Entry>& e : entries_.view())
    if (e->usable() && e->volume->file_system().reparse_points_used()) return true;
  return false;
}

Status MountTable::create_special(StringView path, SpecialNode kind) {
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (root || rest.equals("/")) return Status::AlreadyExists;      // (a volume's own root)
  if (!entry->usable()) return Status::NoMedia;
  return entry->volume->file_system().create_special(rest, kind);
}

Status MountTable::rename(StringView from, StringView to) {
  SharedPointer<Entry> a, b;
  StringView rest_a, rest_b;
  bool root_a, root_b;
  Status status = resolve(from, &a, &rest_a, &root_a);
  if (status != Status::Ok) return status;
  status = resolve(to, &b, &rest_b, &root_b);
  if (status != Status::Ok && status != Status::NotFound) return status;
  if (root_a || root_b || !b || rest_a.equals("/") || rest_b.equals("/")) [[unlikely]] return Status::Unsupported;
  if (a.get() != b.get()) [[unlikely]] return Status::Unsupported;   // between volumes is a copy, not a rename
  if (!a->usable()) return Status::NoMedia;
  return a->volume->file_system().rename(rest_a, rest_b);
}

Status MountTable::send_discards() {
  List<SharedPointer<Entry>> snapshot(allocator_);
  {
    kernel::ScopedMutex guard(mutex_);
    for (const SharedPointer<Entry>& e : entries_.view()) snapshot.push_back(e);
  }
  Status result = Status::Ok;
  for (const SharedPointer<Entry>& e : snapshot.view()) {
    if (!e->usable()) continue;
    const Status status = e->volume->file_system().send_discards();
    if (status != Status::Ok && result == Status::Ok) result = status;
  }
  return result;
}

// The volume of `path`, or for the table's own root every volume that can (Unsupported only if none could).
Status MountTable::trim(StringView path, uint64_t* discarded_bytes) {
  *discarded_bytes = 0;
  SharedPointer<Entry> entry;
  StringView rest;
  bool root;
  const Status resolved = resolve(path, &entry, &rest, &root);
  if (resolved != Status::Ok) return resolved;
  if (!root) {
    if (!entry->usable()) return Status::NoMedia;
    return entry->volume->file_system().trim("/", discarded_bytes);
  }
  return trim_all(discarded_bytes);
}

Status MountTable::trim_all(uint64_t* discarded_bytes) {
  *discarded_bytes = 0;
  List<SharedPointer<Entry>> snapshot(allocator_);
  {
    kernel::ScopedMutex guard(mutex_);
    for (const SharedPointer<Entry>& e : entries_.view()) snapshot.push_back(e);
  }
  Status result = Status::Unsupported;
  for (const SharedPointer<Entry>& e : snapshot.view()) {
    if (!e->usable()) continue;
    uint64_t bytes = 0;
    const Status status = e->volume->file_system().trim("/", &bytes);
    *discarded_bytes += bytes;
    if (status == Status::Ok && result == Status::Unsupported) result = Status::Ok;
    else if (status != Status::Ok && status != Status::Unsupported && status != Status::ReadOnly) result = status;
  }
  return result;
}

Status MountTable::flush() {
  List<SharedPointer<Entry>> snapshot(allocator_);
  {
    kernel::ScopedMutex guard(mutex_);
    for (const SharedPointer<Entry>& e : entries_.view()) snapshot.push_back(e);
  }
  Status result = Status::Ok;
  for (const SharedPointer<Entry>& e : snapshot.view()) {
    if (!e->usable()) continue;
    const Status status = e->volume->file_system().flush();
    if (status != Status::Ok && result == Status::Ok) result = status;
  }
  return result;
}

}  // namespace filesystem
