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

// The Windows attributes (hidden, system, archive) through IFileSystem::set_metadata, for any file system that keeps them. Include after the
// test's CHECK and CHECK_STATUS macros.
#pragma once
#include <stdio.h>
#include <string.h>
#include "FileSystem/IFileSystem.hpp"

namespace windows_attributes_check {

using namespace filesystem;
constexpr uint32_t kHidden = windows_attribute::kHidden, kSystem = windows_attribute::kSystem, kArchive = windows_attribute::kArchive;

inline uint32_t attributes_of(IFileSystem& fs, const char* path, bool* known = nullptr) {
  DirectoryEntry e;
  if (fs.stat(path, &e) != Status::Ok) return 0xFFFFFFFFu;
  if (known) *known = e.windows_attributes_known;
  return e.windows_attributes;
}

// What a listing of `directory` says of `name`.
inline uint32_t listed_attributes(IFileSystem& fs, const char* directory, const char* name) {
  UniquePointer<IDirectory> dir;
  if (fs.open_directory(directory, &dir) != Status::Ok) return 0xFFFFFFFFu;
  DirectoryEntry e;
  while (dir->next(&e) == Status::Ok)
    if (e.name.view().equals(name)) return e.windows_attributes_known ? e.windows_attributes : 0xEEEEEEEEu;
  return 0xFFFFFFFFu;
}

inline Status set_attributes(IFileSystem& fs, const char* path, uint32_t attributes) {
  MetadataChange change;
  change.set_windows_attributes = true;
  change.windows_attributes = attributes;
  return fs.set_metadata(path, change);
}

// Makes "/wa.txt" and "/wad" and changes their attributes. `archive_on_write`: the file system marks a file it makes or writes to for
// backing up, as Windows does (FAT, NTFS, RAM; not ext, where Samba does not either).
inline void check(IFileSystem& fs, const char* label, bool archive_on_write) {
  CHECK(fs.info().windows_attributes == windows_attribute::kStorable);
  UniquePointer<IFile> f;
  uint64_t n = 0;
  CHECK_STATUS(fs.open_file("/wa.txt", OpenMode::CreateTruncate, &f), Status::Ok);
  if (f) CHECK_STATUS(f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>("attributes"), 10), &n), Status::Ok);
  f.reset();
  bool known = false;
  const uint32_t fresh = attributes_of(fs, "/wa.txt", &known);
  CHECK(known);
  if (fresh != (archive_on_write ? kArchive : 0u)) printf("  (%s: a new file has 0x%x)\n", label, fresh);
  CHECK(fresh == (archive_on_write ? kArchive : 0u));

  CHECK_STATUS(set_attributes(fs, "/wa.txt", kHidden | kSystem), Status::Ok);
  CHECK(attributes_of(fs, "/wa.txt") == (kHidden | kSystem));
  CHECK(listed_attributes(fs, "/", "wa.txt") == (kHidden | kSystem));
  DirectoryEntry e;
  CHECK_STATUS(fs.stat("/wa.txt", &e), Status::Ok);
  CHECK(!e.read_only && e.size == 10);      // (nothing else changed)
  // The bits beyond hidden, system and archive are not kept (temporary, offline, ...); read-only goes its own way.
  CHECK_STATUS(set_attributes(fs, "/wa.txt", windows_attribute::kStorable | 0x100 | 0x1000 | windows_attribute::kReadOnly), Status::Ok);
  CHECK(attributes_of(fs, "/wa.txt") == windows_attribute::kStorable);
  CHECK_STATUS(fs.stat("/wa.txt", &e), Status::Ok);
  CHECK(!e.read_only);
  CHECK_STATUS(set_attributes(fs, "/wa.txt", 0), Status::Ok);
  CHECK(attributes_of(fs, "/wa.txt", &known) == 0 && known);
  CHECK(listed_attributes(fs, "/", "wa.txt") == 0);
  // Writing marks it for backing up again.
  CHECK_STATUS(fs.open_file("/wa.txt", OpenMode::ReadWrite, &f), Status::Ok);
  if (f) CHECK_STATUS(f->write(2, ConstByteView(reinterpret_cast<const uint8_t*>("XY"), 2), &n), Status::Ok);
  f.reset();
  CHECK(attributes_of(fs, "/wa.txt") == (archive_on_write ? kArchive : 0u));
  // A read-only file's attributes still change, and the read-only flag stays.
  MetadataChange both;
  both.set_read_only = true;
  both.read_only = true;
  both.set_windows_attributes = true;
  both.windows_attributes = kHidden;
  CHECK_STATUS(fs.set_metadata("/wa.txt", both), Status::Ok);
  CHECK_STATUS(fs.stat("/wa.txt", &e), Status::Ok);
  CHECK(e.read_only && e.windows_attributes == kHidden);
  CHECK_STATUS(set_attributes(fs, "/wa.txt", kHidden | kArchive), Status::Ok);
  CHECK_STATUS(fs.stat("/wa.txt", &e), Status::Ok);
  CHECK(e.read_only && e.windows_attributes == (kHidden | kArchive));
  MetadataChange writable;
  writable.set_read_only = true;
  CHECK_STATUS(fs.set_metadata("/wa.txt", writable), Status::Ok);
  // A folder.
  CHECK_STATUS(fs.create_directory("/wad"), Status::Ok);
  CHECK(attributes_of(fs, "/wad", &known) == 0 && known);
  CHECK_STATUS(set_attributes(fs, "/wad", kHidden | kSystem), Status::Ok);
  CHECK(attributes_of(fs, "/wad") == (kHidden | kSystem));
  CHECK(listed_attributes(fs, "/", "wad") == (kHidden | kSystem));
  // Its entries, made after, are unaffected; a rename keeps them.
  CHECK_STATUS(fs.open_file("/wad/inner", OpenMode::CreateTruncate, &f), Status::Ok);
  f.reset();
  CHECK(attributes_of(fs, "/wad/inner") == (archive_on_write ? kArchive : 0u));
  CHECK_STATUS(fs.rename("/wa.txt", "/wad/moved.txt"), Status::Ok);
  CHECK(attributes_of(fs, "/wad/moved.txt") == (kHidden | kArchive));
  CHECK(listed_attributes(fs, "/wad", "moved.txt") == (kHidden | kArchive));
  CHECK_STATUS(set_attributes(fs, "/nosuch", kHidden), Status::NotFound);
}

// After a remount: what check() left.
inline void check_kept(IFileSystem& fs) {
  CHECK(attributes_of(fs, "/wad") == (kHidden | kSystem));
  CHECK(attributes_of(fs, "/wad/moved.txt") == (kHidden | kArchive));
  CHECK(listed_attributes(fs, "/wad", "moved.txt") == (kHidden | kArchive));
}

}  // namespace windows_attributes_check
