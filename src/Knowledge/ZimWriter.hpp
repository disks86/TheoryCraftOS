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

// Writes a ZIM archive (ZimArchive.hpp) front to back: contents as they are given, the directory at the end. Only the directory is in memory: about 100 bytes and
// the path and title for each entry. What has to be known at the start of the file is in header(), to be put there once finish() is done.
#pragma once
#include <stdint.h>
#include "FileSystem/FileSystemTypes.hpp"
#include "Media/ByteSource.hpp"
#include "Media/Zstd.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace knowledge {

// Where a file's bytes go, one after the other.
class IByteOutput {
 public:
  [[nodiscard]] virtual filesystem::Status append(ConstByteView bytes) = 0;

 protected:
  constexpr IByteOutput() = default;
  ~IByteOutput() = default;
};

class ZimWriter {
 public:
  static constexpr uint32_t kHeaderBytes = 80;
  static constexpr uint64_t kClusterBytes = 2u << 20;      // of contents that are compressed together
  enum class Listed : uint8_t { No, Yes };                  // among the pages one looks for by title

  ZimWriter(allocators::IAllocator& allocator, IByteOutput& out)
      : allocator_(allocator), out_(out), types_(allocator), texts_(allocator), entries_(allocator), clusters_(allocator), cluster_(allocator), blobs_(allocator), packed_(allocator), compressor_(allocator) {}

  // `types`: the kinds of contents ("text/html"): add() takes their places in this list.
  [[nodiscard]] filesystem::Status begin(ArrayView<const StringView> types);
  // An entry of a namespace ('C' for what is read, 'M' for the archive's description, 'X' for indexes). Of two with the same path the first counts.
  [[nodiscard]] filesystem::Status add(char space, StringView path, StringView title, uint16_t type, ConstByteView content, Listed listed = Listed::No);
  [[nodiscard]] filesystem::Status add_redirect(char space, StringView path, StringView title, char target_space, StringView target);
  // One that stays as it is and can be read in place: a search index. Its first bytes are `start`, the rest comes from `content`.
  [[nodiscard]] filesystem::Status add_whole(char space, StringView path, uint16_t type, ConstByteView start, media::IByteSource& content);
  // `listing_type`: the kind of the list of titles; `uuid`: 16 bytes that say which archive it is. Nothing can be added any more.
  [[nodiscard]] filesystem::Status finish(StringView main_path, uint16_t listing_type, ConstByteView uuid);
  // The first bytes of the file. Behind its end belongs the MD5 of all of it.
  ConstByteView header() const { return ConstByteView(header_); }
  uint64_t size() const { return at_; }
  uint64_t entry_count() const { return entries_.count(); }

 private:
  static constexpr uint16_t kRedirect = 0xFFFF;
  struct Entry {
    uint64_t text = 0;             // in texts_: the path, the title, and for a redirection the path it leads to
    uint32_t cluster = 0, blob = 0;
    uint16_t path = 0, title = 0, target = 0, type = 0;      // lengths, and the kind
    char space = 0, target_space = 0;
    bool listed = false;
  };
  static_assert(sizeof(Entry) == 32);

  StringView path_of(const Entry& e) const { return StringView(texts_.view().subview(e.text, e.path)); }
  StringView title_of(const Entry& e) const { return e.title ? StringView(texts_.view().subview(e.text + e.path, e.title)) : path_of(e); }
  StringView target_of(const Entry& e) const { return StringView(texts_.view().subview(e.text + e.path + e.title, e.target)); }
  static int order(char a_space, StringView a, char b_space, StringView b);
  [[nodiscard]] filesystem::Status enter(Entry entry, StringView path, StringView title, StringView target);
  [[nodiscard]] filesystem::Status put(ConstByteView bytes);
  [[nodiscard]] filesystem::Status close_cluster();
  // False if there is none.
  bool index_of(char space, StringView path, uint32_t* index) const;

  allocators::IAllocator& allocator_;
  IByteOutput& out_;
  ByteBuffer types_;
  ByteBuffer texts_;
  List<Entry> entries_;
  List<uint64_t> clusters_;        // where they are
  ByteBuffer cluster_;             // the contents of the one that is being filled
  List<uint32_t> blobs_;           // where each ends in it
  ByteBuffer packed_;
  media::ZstdCompressor compressor_;
  uint64_t at_ = 0;
  uint8_t header_[kHeaderBytes] = {};
};

}  // namespace knowledge
