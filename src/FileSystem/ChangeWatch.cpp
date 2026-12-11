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

#include "FileSystem/ChangeWatch.hpp"
#include "FileSystem/Path.hpp"
#include "Utility/Move.hpp"

namespace filesystem {

// How paths are compared: component by component ("//" and "." components do not count, so "/a//./b" is "/a/b"), and ASCII letters
// without regard to case. The file systems behind one watch list differ (FAT and NTFS ignore case, ext and the RAM file system do not, and
// a MountTable has both), and a caller spells a folder of a case-insensitive volume however it likes, so a watch on "/Desktop" must see a
// change made through "/desktop/a.txt". The price on a case-sensitive volume is that a watch on "/A" is also told of changes in a sibling
// folder "/a": an extra notification, which a listener treats like any other (it looks again), never a missed one. Other letters
// (UTF-8 beyond ASCII) are compared byte for byte.

namespace {
bool next_real_component(StringView* rest, StringView* component) {
  while (next_component(rest, component))
    if (!is_dot(*component)) return true;
  return false;
}
}  // namespace

bool watch_path(StringView path, String* out) {
  out->clear();
  StringView rest = path, component;
  while (next_real_component(&rest, &component))
    if (!out->push_back('/') || !out->append(component)) [[unlikely]] return false;
  return out->empty() ? out->push_back('/') : true;
}

Status ChangeWatchList::add(StringView directory, bool subtree, IChangeListener& listener, uint64_t* id) {
  *id = 0;
  Watch watch(allocator_);
  StringView rest = directory, component;
  while (next_real_component(&rest, &component)) {   // kept as "/a/b": no trailing '/', empty for the root
    if (!watch.directory.push_back('/') || !watch.directory.append(component)) [[unlikely]] return Status::OutOfMemory;
  }
  watch.subtree = subtree;
  watch.listener = &listener;
  kernel::ScopedMutex guard(mutex_);
  if (count_ >= kMaxWatches) [[unlikely]] return Status::NoSpace;
  watch.id = next_id_;
  if (!watches_.push_back(util::move(watch))) [[unlikely]] return Status::OutOfMemory;
  *id = next_id_++;
  __atomic_store_n(&count_, count_ + 1, __ATOMIC_RELEASE);
  return Status::Ok;
}

void ChangeWatchList::remove(uint64_t id) {
  if (id == 0) return;
  // Taking the lock waits for a notification in progress on another thread, so once it is taken (and the watch gone) its listener is done.
  kernel::ScopedMutex guard(mutex_);
  for (uint64_t i = 0; i < watches_.count(); ++i) {
    if (watches_[i].id != id) continue;
    watches_.remove_at(i);
    __atomic_store_n(&count_, count_ - 1, __ATOMIC_RELEASE);
    return;
  }
}

bool ChangeWatchList::sees(const Watch& watch, StringView path) const {
  StringView dir = watch.directory.view(), dir_component, path_component;
  while (next_real_component(&dir, &dir_component)) {
    if (!next_real_component(&path, &path_component)) return false;   // the path is the folder itself or above it
    if (!dir_component.equals_ignore_case(path_component)) return false;
  }
  if (!next_real_component(&path, &path_component)) return false;     // the watched folder itself is not one of its entries
  return watch.subtree || !next_real_component(&path, &path_component);
}

void ChangeWatchList::notify(ChangeAction action, StringView path, bool is_directory) {
  if (empty()) return;
  kernel::ScopedMutex guard(mutex_);
  for (const Watch& watch : watches_.view())
    if (sees(watch, path)) watch.listener->file_changed(action, path, is_directory);
}

void ChangeWatchList::notify_rename(StringView from, StringView to, bool is_directory) {
  if (empty()) return;
  kernel::ScopedMutex guard(mutex_);
  for (const Watch& watch : watches_.view()) {
    const bool old_seen = sees(watch, from), new_seen = sees(watch, to);
    if (old_seen && new_seen) {
      watch.listener->file_changed(ChangeAction::RenamedOldName, from, is_directory);
      watch.listener->file_changed(ChangeAction::RenamedNewName, to, is_directory);
    } else if (old_seen) {
      watch.listener->file_changed(ChangeAction::Removed, from, is_directory);
    } else if (new_seen) {
      watch.listener->file_changed(ChangeAction::Added, to, is_directory);
    }
  }
}

}  // namespace filesystem
