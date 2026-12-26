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

// What the Bible program keeps under /AppStore/Bible (docs/Bible.md): the modules that were added to it, the study notes, and its settings.
#pragma once
#include "Bible/Module.hpp"

namespace bible {

// --- The modules

struct LibraryEntry {
  explicit LibraryEntry(allocators::IAllocator& allocator) : file(allocator), title(allocator), abbreviation(allocator) {}
  String file;             // the name in the modules folder
  String title, abbreviation;
  ModuleKind kind = ModuleKind::None;
  ModuleStatus status = ModuleStatus::Ok;
  bool right_to_left = false;
};

enum class ImportStatus : uint8_t { Ok, Unreadable, Stopped, NoSpace, ReadFailed, WriteFailed, OutOfMemory };

// Told how far a copy is; returns false to stop it.
class IImportObserver {
 public:
  virtual bool on_copied(uint64_t done, uint64_t all) = 0;

 protected:
  constexpr IImportObserver() = default;
  ~IImportObserver() = default;
};

class Library {
 public:
  static constexpr uint32_t kMaxModules = 500;

  Library(allocators::IAllocator& allocator, database::sqlite::FileRegistry& registry, filesystem::IFileSystem& files)
      : allocator_(allocator), registry_(registry), files_(files), entries_(allocator) {}

  // Reads the folder again: every module in it, sorted by kind and title. False if memory ran out. (No folder yet is an empty library.)
  [[nodiscard]] bool refresh();
  uint32_t count() const { return static_cast<uint32_t>(entries_.count()); }
  const LibraryEntry& entry(uint32_t index) const { return entries_[index]; }
  // The entry with this file name, or nullptr.
  const LibraryEntry* find(StringView file) const;

  [[nodiscard]] UniquePointer<Module> open(StringView file, ModuleStatus* status) const;
  [[nodiscard]] bool path_of(StringView file, String* path) const;

  // Adding a module takes two steps, so that the copy can run on another thread while the window lives. First import(): checks that `source`
  // is a module that can be read (else Unreadable, and `*module` says why) and copies it beside its final place. It touches nothing of this
  // object but what its constructor was given. Then, on the thread that owns the library, finish_import() gives the copy its name, in place of
  // a module that had it (which must be closed); abandon_import() drops the copy instead.
  [[nodiscard]] ImportStatus import(StringView source, IImportObserver* observer, ModuleStatus* module) const;
  [[nodiscard]] bool finish_import(StringView file);
  void abandon_import(StringView file);
  // The path of a download that is still being received: the module's name in the modules folder with ".adding" after it. False for a name that is
  // not a plain module name or when memory ran out.
  [[nodiscard]] bool staging_path(StringView file, String* path) const;
  // Checks the staged copy of a download as a module (else Unreadable, and the copy is dropped) and gives it its place, in place of a module
  // that had the name (which must be closed). WriteFailed if it could not be moved there.
  [[nodiscard]] ImportStatus finish_download(StringView file, ModuleStatus* module);
  // Deletes a module's file. It must be closed.
  [[nodiscard]] bool remove(StringView file);

 private:
  allocators::IAllocator& allocator_;
  database::sqlite::FileRegistry& registry_;
  filesystem::IFileSystem& files_;
  List<LibraryEntry> entries_;
};

// --- The study notes: an e-Sword commentary the user writes, with the tables and RTF text of a .cmtx module.

class StudyNotes {
 public:
  static constexpr uint64_t kMaxNoteBytes = 8ull << 20;

  StudyNotes(allocators::IAllocator& allocator, database::sqlite::FileRegistry& registry, filesystem::IFileSystem& files)
      : files_(files), connection_(allocator, registry, &files, kMaxNoteBytes * 2) {}

  // Opens the file, or makes it. False if that failed; last_error() says why.
  [[nodiscard]] bool open();
  bool is_open() const { return connection_.is_open(); }
  // The note on a verse (or, with verse 0, on a chapter), as RTF; empty if there is none.
  [[nodiscard]] bool read(const Reference& at, String* rtf);
  // Replaces the note; an empty one is deleted.
  [[nodiscard]] bool write(const Reference& at, StringView rtf);
  // The verses of a chapter that have a note (0 stands for the chapter itself), in order.
  [[nodiscard]] bool noted_verses(uint32_t book, uint32_t chapter, List<uint16_t>* out);
  const database::DbError& last_error() const { return connection_.last_error(); }

 private:
  filesystem::IFileSystem& files_;
  database::sqlite::SqliteConnection connection_;
};

// --- The settings: a text file of "name<TAB>value" lines. A line that is damaged is left out; a file that is not one of these is ignored.

struct Settings {
  static constexpr uint64_t kMaxFileBytes = 16384;
  static constexpr uint32_t kMinZoom = 50, kMaxZoom = 300;

  explicit Settings(allocators::IAllocator& allocator) : bible(allocator), compare(allocator), commentary(allocator), dictionary(allocator), topics(allocator), devotions(allocator) {}
  // The files of the modules shown last.
  String bible, compare, commentary, dictionary, topics, devotions;
  Reference place = Reference::to(1, 1, 1);
  uint32_t zoom = 100;       // percent
  bool strongs = true, notes = true, red_letters = true;

  [[nodiscard]] bool encode(String* out) const;
  // False if it is not a settings file; everything is then as it was.
  [[nodiscard]] bool decode(StringView text);
  void load(allocators::IAllocator& allocator, filesystem::IFileSystem& files);
  [[nodiscard]] bool save(allocators::IAllocator& allocator, filesystem::IFileSystem& files) const;
};

// Makes the folders of the program. False if one could not be made.
[[nodiscard]] bool make_folders(filesystem::IFileSystem& files);

}  // namespace bible
