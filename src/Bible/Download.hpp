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

// CrossWire's SWORD module repository: its list of .zip modules, the offers in it, and the download of the Bibles that this program can read
// (docs/Bible.md). Locked modules are left out: the program does not open them, and this does not try to get around that lock.
#pragma once
#include <stdint.h>

#include "Bible/Module.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Maps/MapNetwork.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace bible {

inline constexpr const char* kRepositoryBase = "https://www.crosswire.org";
inline constexpr const char* kRepositoryReferer = "https://www.crosswire.org/";
inline constexpr const char* kZipIndexUrl = "https://www.crosswire.org/ftpmirror/pub/sword/packages/rawzip/";
inline constexpr const char* kConfigArchiveUrl = "https://www.crosswire.org/ftpmirror/pub/sword/raw/mods.d.tar.gz";

struct ModuleFile {
  explicit ModuleFile(allocators::IAllocator& allocator) : url(allocator), name(allocator) {}
  String url;      // where it is on the server
  String name;     // its file name, such as "KJV.zip"
  uint64_t bytes = 0;
};

struct Offer {
  explicit Offer(allocators::IAllocator& allocator) : title(allocator), caption(allocator), language(allocator), comments(allocator), version(allocator), date(allocator), files(allocator) {}
  ModuleKind kind = ModuleKind::Bible;
  String title, caption, language, comments, version, date;
  List<ModuleFile> files;         // the .zip file of the module
  uint64_t bytes = 0;
};

using Offers = List<UniquePointer<Offer>>;

// Appends the Bibles in `zip_index_html` (CrossWire's rawzip folder list) whose configuration in `config_archive_gz` (CrossWire's
// mods.d.tar.gz) this program can read. The .conf of every module names its driver, compression, versification and markup; the ones that
// need another driver, compression, versification, markup or encoding, or that are locked, are left out. Sorted by title, then name.
// False if the lists are damaged or memory ran out.
[[nodiscard]] bool parse_crosswire_catalog(allocators::IAllocator& allocator, StringView zip_index_html, ConstByteView config_archive_gz, Offers* out);
// True for the ending of a SWORD module file this program opens: a .zip file, with no folder in the name.
bool is_readable_module(StringView name);
// Makes an absolute URL of a repository path ("/ftpmirror/...") or keeps a full URL.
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

// Reads CrossWire's lists and streams a module file into a staged path. One call at a time; it blocks.
class Downloader {
 public:
  Downloader(allocators::IAllocator& allocator, maps::IMapNetwork& network, filesystem::IFileSystem& files)
      : allocator_(allocator), network_(network), files_(files) {}

  // Reads the module configuration archive and the .zip list, leaves out duplicates, and sorts the offers by title.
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
