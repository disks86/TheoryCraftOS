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

// A library in one file: a ZIM archive (https://wiki.openzim.org/wiki/ZIM_file_format), what Kiwix reads - Wikipedia, medical references, repair guides, questions
// and answers, all as the pages of a web site with their pictures. It holds entries (a page, a picture, a script, or a redirection to another entry), sorted by
// their paths, and clusters: groups of entries' contents that are compressed together. The file is never in memory as a whole: an entry is found with a handful
// of small reads, and the clusters used last are kept uncompressed.
//
// Everything in the file is checked as it is read: a damaged one gives Damaged or Missing for the entries concerned, nothing worse.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Kernel/Sync.hpp"
#include "Media/ByteSource.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace knowledge {

constexpr uint32_t kZimHeaderBytes = 80;
constexpr uint32_t kNoEntry = 0xFFFFFFFFu;

struct ZimHeader {
  uint16_t major = 0, minor = 0;
  uint8_t uuid[16] = {};
  uint32_t entries = 0, clusters = 0;
  uint64_t paths = 0, titles = 0, cluster_pointers = 0, mime_types = 0, checksum = 0;      // where they are in the file
  uint32_t main_page = kNoEntry, layout_page = kNoEntry;
  // Since version 6.1 all content is in the namespace C; before that articles were in A, pictures in I and so on.
  bool one_namespace() const { return major > 6 || (major == 6 && minor >= 1); }
};
// False if it is not the start of a ZIM archive of version 5 or 6.
[[nodiscard]] bool parse_zim_header(ConstByteView bytes, ZimHeader* out);

enum class ZimResult : uint8_t {
  Ok,
  Missing,        // there is no such entry
  Damaged,
  ReadError,      // the disk failed, or a part of the archive is not there
  OutOfMemory,
  NotAnArchive,   // open(): not a ZIM archive
  Unsupported,    // a version or a compression that no archive has used for years
  TooLarge,       // more than the caller wanted, or than a cluster may hold
};

struct ZimEntry {
  explicit ZimEntry(allocators::IAllocator& a) : path(a), title(a) {}
  uint32_t index = kNoEntry;
  char space = 0;                  // its namespace
  bool redirect = false;
  uint16_t mime = 0;               // the number of its type (mime_type())
  uint32_t target = kNoEntry;      // redirect: the entry it leads to
  uint32_t cluster = 0, blob = 0;
  String path, title;              // `title` is the path when the archive gives none

  [[nodiscard]] bool copy_from(const ZimEntry& other);
};

// A part of the file.
struct ZimRange {
  uint64_t offset = 0, length = 0;
};

class ZimArchive {
 public:
  static constexpr uint64_t kMaxClusterBytes = 256u << 20;      // uncompressed; the programs that write archives aim at 2 MiB
  static constexpr uint64_t kMaxPathBytes = 65536;

  explicit ZimArchive(allocators::IAllocator& allocator) : allocator_(allocator), mime_(allocator), mime_starts_(allocator), clusters_(allocator), known_(allocator) {}
  ZimArchive(const ZimArchive&) = delete;
  ZimArchive& operator=(const ZimArchive&) = delete;

  // `source` must allow reads from several threads at once (FileByteSource, PartedByteSource and MemoryByteSource do). Once open, so does everything here.
  [[nodiscard]] ZimResult open(UniquePointer<media::IByteSource> source);

  const ZimHeader& header() const { return header_; }
  allocators::IAllocator& allocator() const { return allocator_; }
  uint64_t size() const { return source_ ? source_->size() : 0; }
  // The namespace its pages are in.
  char content_space() const { return header_.one_namespace() ? 'C' : 'A'; }

  // The entry with this number (in the order of their paths).
  [[nodiscard]] ZimResult entry(uint32_t index, ZimEntry* out);
  // The entry at `path` in a namespace.
  [[nodiscard]] ZimResult find(char space, StringView path, ZimEntry* out);
  // Follows redirections until *entry is none. Damaged if they go round in circles.
  [[nodiscard]] ZimResult resolve(ZimEntry* entry);
  // The page to begin with, resolved.
  [[nodiscard]] ZimResult main_page(ZimEntry* out);
  // The type of an entry that is no redirection ("text/html"), empty if the archive names none.
  StringView mime_type(const ZimEntry& entry) const;

  // How long an entry's content is.
  [[nodiscard]] ZimResult size_of(const ZimEntry& entry, uint64_t* size);
  // Appends an entry's content to *out. TooLarge if it is more than `limit` bytes.
  [[nodiscard]] ZimResult read(const ZimEntry& entry, uint64_t limit, ByteBuffer* out);
  // Fills `out` with the content from `offset` on (the caller has checked the range against size_of()).
  [[nodiscard]] ZimResult read_part(const ZimEntry& entry, uint64_t offset, ByteView out);
  // Where the content is in the file. Unsupported when it is compressed there.
  [[nodiscard]] ZimResult place_of(const ZimEntry& entry, ZimRange* out);
  // Bytes of the file itself.
  [[nodiscard]] bool read_file(uint64_t offset, ByteView out) { return media::read_exact(*source_, offset, out); }

  // A piece of the archive's description, such as "Title", "Description", "Language", "Date" (text). Missing if there is none.
  [[nodiscard]] ZimResult metadata(StringView name, String* out);

  // The pages in the order of their titles: how many there are, and the number of the entry at a place in that order. (Only the pages a reader would look for,
  // where the archive marks them; everything with a title otherwise.)
  uint32_t title_count() const { return title_count_; }
  [[nodiscard]] ZimResult by_title(uint32_t place, ZimEntry* out);
  // The first place whose title is not before `title`, byte by byte; title_count() if there is none.
  [[nodiscard]] ZimResult title_place(StringView title, uint32_t* place);

 private:
  struct Cluster {
    explicit Cluster(allocators::IAllocator& a) : bytes(a) {}
    uint32_t number = 0;
    uint8_t width = 4;         // of the offsets
    uint32_t blobs = 0;
    ByteBuffer bytes;          // the offsets and the blobs, uncompressed
  };
  struct Kept {
    SharedPointer<Cluster> cluster;
    uint64_t used = 0;
  };
  // Where a cluster is and how it is written.
  struct ClusterPlace {
    uint64_t offset = 0, limit = 0;      // of what follows the information byte; as many bytes as it can have at most
    uint8_t compression = 0, width = 4;
  };
  static constexpr uint32_t kKeptClusters = 8, kKnownEntries = 512;
  static constexpr uint64_t kKeptClusterBytes = 64u << 20;

  [[nodiscard]] bool read32(uint64_t offset, uint32_t* out);
  [[nodiscard]] bool read64(uint64_t offset, uint64_t* out);
  ZimResult read_mime_types();
  ZimResult find_titles();
  ZimResult read_entry(uint32_t index, ZimEntry* out);
  ZimResult cluster_place(uint32_t number, ClusterPlace* out);
  ZimResult load(uint32_t number, const ClusterPlace& place, SharedPointer<Cluster>* out);
  // The range of a blob in an uncompressed cluster's file or in the bytes of a loaded one.
  ZimResult blob_in_file(const ClusterPlace& place, uint32_t blob, ZimRange* out);
  static ZimResult blob_in_memory(const Cluster& cluster, uint32_t blob, ZimRange* out);
  ZimResult title_index(uint32_t place, uint32_t* entry);

  allocators::IAllocator& allocator_;
  UniquePointer<media::IByteSource> source_;
  ZimHeader header_;
  ByteBuffer mime_;                 // the types' names, each ended by a zero
  List<uint32_t> mime_starts_;
  uint32_t title_count_ = 0;
  uint64_t titles_at_ = 0;          // where their list is in the file, or
  ByteBuffer titles_{allocator_};   // the list itself, when the file has it compressed

  kernel::Mutex mutex_;             // the two caches
  List<Kept> clusters_;
  List<UniquePointer<ZimEntry>> known_;      // entries by number modulo kKnownEntries: the ones every search goes through
  uint64_t uses_ = 0;
};

// An archive that was split into files of a size some disks need (.zimaa, .zimab, ...), as one.
class PartedByteSource final : public media::IByteSource {
 public:
  explicit PartedByteSource(allocators::IAllocator& allocator) : parts_(allocator) {}
  // Each part must allow reads from several threads at once. False if memory ran out.
  [[nodiscard]] bool add(UniquePointer<media::IByteSource> part);
  uint64_t size() const override { return size_; }
  uint64_t read(uint64_t offset, ByteView out) override;

 private:
  struct Part {
    UniquePointer<media::IByteSource> source;
    uint64_t start = 0;
  };
  List<Part> parts_;
  uint64_t size_ = 0;
};

}  // namespace knowledge
