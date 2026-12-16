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

// Makes a search index of the kind XapianIndex reads (and the programs of the Xapian and Kiwix projects too): documents go in one after the other, each with the
// terms it is found by, and finish() writes the database. What was gathered goes to a scratch file whenever a share of the memory is used up, and is merged in
// the end, so the size of the collection does not matter.
#pragma once
#include <stdint.h>
#include "FileSystem/FileSystemTypes.hpp"
#include "Knowledge/KnowledgeSearch.hpp"
#include "Knowledge/ZimWriter.hpp"
#include "Media/ByteSource.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace knowledge {

class XapianWriter {
 public:
  static constexpr uint32_t kBlockBytes = 8192, kMaxTermBytes = 200;
  static constexpr uint32_t kRunPostings = 4u << 20;      // gathered before they go to the scratch file (16 bytes each)

  // `scratch` is written while documents are added, and may hold something already (`scratch_at` bytes).
  XapianWriter(allocators::IAllocator& allocator, IByteOutput& scratch, uint64_t scratch_at = 0, uint32_t run_postings = kRunPostings);

  // A word the current document is found by, `count` times. Longer ones than kMaxTermBytes are left out.
  [[nodiscard]] bool add_term(StringView term, uint32_t count);
  // Ends the current document. `data` is what a search gives back for it: its path.
  [[nodiscard]] filesystem::Status end_document(StringView data);
  uint32_t documents() const { return static_cast<uint32_t>(lengths_.count()); }
  // What XapianIndex::note() gives. The names in the order of their bytes.
  [[nodiscard]] bool add_note(StringView name, StringView value);

  // The rest of the scratch file's part, to be done (and the file flushed) before finish() reads it.
  [[nodiscard]] filesystem::Status flush_run();
  // Writes the database to `out`, which has to be empty; its first block is header(), known only afterwards (zeros are in its place). `progress` is told how many bytes of the
  // scratch file are done. `uuid`: 16 bytes.
  struct Progress {
    void (*function)(void* context, uint64_t done) = nullptr;
    void* context = nullptr;
  };
  [[nodiscard]] filesystem::Status finish(media::IByteSource& scratch, IByteOutput& out, ConstByteView uuid, Stop stop, Progress progress);
  ConstByteView header() const { return header_.view(); }
  // How much was written to the scratch file.
  uint64_t scratch_end() const { return scratch_at_; }

 private:
  struct Posting {
    uint32_t term = 0, document = 0, count = 0;
  };
  struct Term {
    uint64_t hash = 0;
    uint32_t text = 0, length = 0;        // in the run's texts
    uint32_t last = 0xFFFFFFFFu;          // its latest posting
    uint32_t postings = 0;
  };
  struct Note {
    explicit Note(allocators::IAllocator& a) : name(a), value(a) {}
    String name, value;
  };
  struct Run {
    explicit Run(allocators::IAllocator& a) : postings(a), terms(a), buckets(a), texts(a) {}
    StringView text_of(const Term& t) const { return StringView(texts.view().subview(t.text, t.length)); }
    [[nodiscard]] bool grow();
    List<Posting> postings;
    List<Term> terms;
    List<uint32_t> buckets;      // places in terms plus one; a power of two, at most half full
    ByteBuffer texts;
  };
  struct Extent {
    uint64_t start = 0, end = 0;
  };
  class Table;
  class RunReader;
  class ListWriter;
  friend class ListWriter;

  [[nodiscard]] filesystem::Status write_documents(Table* table);

  allocators::IAllocator& allocator_;
  IByteOutput& scratch_;
  uint64_t scratch_at_;
  const uint32_t run_postings_;
  UniquePointer<Run> run_;      // the one that is being gathered, if any
  List<Extent> runs_;
  // Of all documents.
  List<uint32_t> lengths_;
  ByteBuffer data_;
  List<uint64_t> data_ends_;
  uint32_t length_ = 0, most_ = 0;      // of the current one; the highest count of a term
  List<Note> notes_;
  ByteBuffer header_;
};

}  // namespace knowledge
