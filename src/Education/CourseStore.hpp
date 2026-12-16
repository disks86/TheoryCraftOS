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

// Where courses are kept (filesystem::layout::kEducationFolder), in the layout of Kolibri, and the fetching of what is missing. A file has its MD5 as its name, and
// is put in its place only when it was found to have it; which files are here is written down in a list, so that the thousands of folders need not be looked
// through at every start. May be used from several threads, but only one at a time may download or import.
#pragma once
#include <stdint.h>
#include "Ai/ModelStore.hpp"
#include "Education/Channel.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Kernel/Sync.hpp"
#include "Knowledge/KnowledgeDownload.hpp"
#include "Maps/MapNetwork.hpp"
#include "Maps/MapStore.hpp"
#include "Media/ByteSource.hpp"
#include "ObjectContainer/Dictionary.hpp"

namespace education {

// Downloads are told about in the same way as those of the Knowledge Base.
using knowledge::Clock;
using knowledge::INetwork;
using knowledge::Phase;
using knowledge::Progress;
using knowledge::Reporter;
using knowledge::Result;

inline constexpr StringView kStudio = "https://studio.learningequality.org";

// {"key": value, ...}, written beside the file first and then put in its place, so that a power cut leaves one of the two whole. `path` + ".new" is the other name.
[[nodiscard]] bool save_text(filesystem::IFileSystem& files, allocators::IAllocator& allocator, StringView path, StringView text);
[[nodiscard]] bool load_text(filesystem::IFileSystem& files, allocators::IAllocator& allocator, StringView path, uint64_t limit, String* text);

class CourseStore {
 public:
  CourseStore(allocators::IAllocator& allocator, filesystem::IFileSystem& files, const Clock& clock = {}) : allocator_(allocator), files_(files), clock_(clock), here_(allocator) {}
  allocators::IAllocator& allocator() const { return allocator_; }
  filesystem::IFileSystem& files() const { return files_; }
  const Clock& clock() const { return clock_; }

  // Reads the list of the files that are here; looks through the folders if there is none. To be called once, before anything else.
  [[nodiscard]] bool start();
  // Looks through the folders whatever the list says.
  [[nodiscard]] bool look_again();
  // The channels whose index is here.
  [[nodiscard]] bool channels(List<Id>* out) const;

  [[nodiscard]] static bool index_path(const Id& channel, String* out);
  [[nodiscard]] static bool file_path(const Id& md5, FileType type, String* out);
  bool has(const Id& md5) const;
  // Opens a file that is here. Forgets it if it turns out to be gone.
  [[nodiscard]] bool open(const Id& md5, FileType type, UniquePointer<filesystem::IFile>* out);

  // Whether there is room for `bytes` more.
  [[nodiscard]] Result room_for(uint64_t bytes) const;
  // A file was put in its place.
  [[nodiscard]] bool add(const Id& md5, FileType type);
  // Deletes files; the list is written once.
  struct Named {
    Id md5;
    FileType type = FileType::Mp4;
  };
  [[nodiscard]] bool remove(ArrayView<const Named> gone);
  [[nodiscard]] bool remove_index(const Id& channel);

 private:
  bool write_list();      // (with the lock)
  bool look_through();
  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  Clock clock_;
  mutable kernel::Mutex lock_;
  Dictionary<Id, FileType, IdHash> here_;
};

// Takes as long as it takes: on a thread of its own. What has not arrived whole stays in the Downloads folder, and the next call goes on from there.
class CourseDownload {
 public:
  CourseDownload(CourseStore& store, INetwork& network, uint32_t retries = 5) : store_(store), network_(network), retries_(retries), detail_(store.allocator()) {}

  // A small answer, with a few tries.
  [[nodiscard]] Result fetch(StringView url, uint64_t limit, Reporter& report, String* body);
  // The index of a channel into a file at `path`, checked to be one.
  [[nodiscard]] Result fetch_index(const Id& channel, database::sqlite::FileRegistry& registry, StringView path, Reporter& report);
  // One file into its place. `before` is how much was done of the whole job, for the report.
  [[nodiscard]] Result fetch_file(const ContentFile& file, uint64_t before, Reporter& report);
  // After a failure: the technical reason, or "".
  StringView detail() const { return detail_; }

 private:
  bool pause(uint32_t attempt, Reporter& report);
  CourseStore& store_;
  INetwork& network_;
  uint32_t retries_;
  String detail_;
};

// Copies a file that is at `from` into its place, if it is what its name says.
[[nodiscard]] Result copy_file(CourseStore& store, StringView from, const ContentFile& file, uint64_t before, Reporter& report);

}  // namespace education
