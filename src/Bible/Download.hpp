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

// e-Sword's module repository: its category lists, the offers in them, and the download of the free modules that this program can read (docs/Bible.md).
// Locked (premium) modules are left out: the program does not open them, and this does not try to get around that.
#pragma once
#include <stdint.h>

#include "Bible/Module.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Maps/MapNetwork.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace bible {

inline constexpr const char* kRepositoryBase = "https://www.e-sword.net";
inline constexpr const char* kRepositoryReferer = "https://www.e-sword.net/";

struct CategoryFeed {
  ModuleKind kind;
  const char* name;   // "Bibles", "Commentaries", ...
  const char* url;    // the XML list of the category
};

// The category lists of the repository, in the order the window shows them.
ArrayView<const CategoryFeed> repository_feeds();

struct ModuleFile {
  explicit ModuleFile(allocators::IAllocator& allocator) : url(allocator), name(allocator) {}
  String url;      // where it is on the server
  String name;     // its file name, such as "kjv.bblx"
  uint64_t bytes = 0;
};

struct Offer {
  explicit Offer(allocators::IAllocator& allocator)
      : title(allocator), caption(allocator), language(allocator), comments(allocator), version(allocator), date(allocator), list(allocator), files(allocator) {}
  ModuleKind kind = ModuleKind::None;
  String title, caption, language, comments, version, date;
  String list;                    // the secondary list of files, when the offer is described by one (empty else)
  List<ModuleFile> files;         // the readable files (empty after parse_index, filled by Downloader::catalog)
  uint64_t bytes = 0;             // all the files together
};

using Offers = List<UniquePointer<Offer>>;

// Appends the free offers of one category feed (`xml`) to `out`. A secondary file list is not fetched here; its path is left in Offer::list.
// Unreadable files (.refx for topics, .exe, ...) and locked (premium) offers are left out. False if the feed is not one, or memory ran out.
[[nodiscard]] bool parse_index(allocators::IAllocator& allocator, ModuleKind kind, StringView xml, Offers* out);
// Appends the readable files of a secondary list (`<Files><Description><File>...</File><Size>...</Size>`) to `out`.
[[nodiscard]] bool parse_file_list(allocators::IAllocator& allocator, StringView xml, List<ModuleFile>* out);
// True for the endings of modules this program opens: the database modules of e-Sword 9 and later, not the packed .refx or the old Access files.
bool is_readable_module(StringView name);
// Makes an absolute URL of a repository path ("/files/bibles/kjv.xml") or keeps a full URL.
[[nodiscard]] bool repository_url(StringView path, String* out);

enum class DownloadStatus : uint8_t { Ok, Failed, Stopped, NoSpace, WriteFailed, OutOfMemory };

struct DownloadProgress {
  StringView file;          // the file being downloaded
  uint32_t index = 0;       // 0-based among the files of the offer
  uint32_t count = 0;
  uint64_t done = 0;        // bytes of this file so far
  uint64_t total = 0;       // bytes of this file expected (0: not known)
};

// Told how far a download is; returns false to stop it.
class IDownloadObserver {
 public:
  virtual bool on_downloaded(const DownloadProgress& progress) = 0;

 protected:
  constexpr IDownloadObserver() = default;
  ~IDownloadObserver() = default;
};

// Reads the repository's lists and streams a module file into a staged path. One call at a time; it blocks.
class Downloader {
 public:
  Downloader(allocators::IAllocator& allocator, maps::IMapNetwork& network, filesystem::IFileSystem& files)
      : allocator_(allocator), network_(network), files_(files) {}

  // Reads all the category lists, resolves the secondary file lists, leaves out duplicates, and sorts the offers by category and title.
  [[nodiscard]] DownloadStatus catalog(bool* cancel, Offers* out, String* error);
  // Downloads one file to `staged_path` (made with Library::staging_path). A partial or failed download is removed. `cancel` (may be null) is watched
  // while the server sends nothing; the observer's false stops it too. On Stopped the caller abandons the staged file.
  [[nodiscard]] DownloadStatus fetch(const ModuleFile& file, StringView staged_path, uint32_t index, uint32_t count, const bool* cancel,
                                     IDownloadObserver* observer, String* error);

 private:
  allocators::IAllocator& allocator_;
  maps::IMapNetwork& network_;
  filesystem::IFileSystem& files_;
};

}  // namespace bible
