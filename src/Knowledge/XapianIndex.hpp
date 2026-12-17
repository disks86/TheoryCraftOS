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

// Reads the search indexes inside ZIM archives: Xapian databases of the "glass" kind (https://xapian.org/docs/admin_notes.html) in one file. There are five
// tables, each a B-tree of blocks; a term's list of documents is in pieces under keys that begin with the term, so a search reads only the pieces it needs.
//
// A block is checked when it is read, and an item when it is used: a damaged index ends a search early, nothing worse.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Kernel/Sync.hpp"
#include "Media/ByteSource.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace knowledge {

class XapianIndex {
 public:
  explicit XapianIndex(allocators::IAllocator& allocator) : allocator_(allocator), blocks_(allocator) {}
  XapianIndex(const XapianIndex&) = delete;
  XapianIndex& operator=(const XapianIndex&) = delete;

  // False if it is not a database this reads. `source` must allow reads from several threads at once; once open, so does everything here.
  [[nodiscard]] bool open(UniquePointer<media::IByteSource> source);

  uint32_t documents() const { return documents_; }
  double average_length() const { return documents_ ? static_cast<double>(total_length_) / documents_ : 0; }
  // What the writer noted about the index ("language", "stopwords", ...). False if there is no such note.
  [[nodiscard]] bool note(StringView name, String* out);
  // What was stored with a document: in a ZIM archive, its path with the namespace ("C/Aspirin"). False if there is none.
  [[nodiscard]] bool document(uint32_t number, String* out);
  // How many documents have the term; 0 if none has.
  [[nodiscard]] uint32_t frequency(StringView term);

 private:
  static constexpr uint32_t kMaxLevels = 10, kKeptBlocks = 128;
  static constexpr uint64_t kMaxTagBytes = 64u << 20;

  struct Table {
    uint32_t root = 0, level = 0, block_bytes = 0;
    bool empty = true;
  };
  struct Block {
    explicit Block(allocators::IAllocator& a) : bytes(a) {}
    uint64_t offset = 0;
    ByteBuffer bytes;
    uint32_t items = 0;
    uint8_t level = 0;
  };
  struct Kept {
    SharedPointer<Block> block;
    uint64_t used = 0;
  };
  // A place in a table: an item in a leaf, and the way there from the root (the last level).
  struct Place {
    struct Step {
      SharedPointer<Block> block;
      uint32_t item = 0;
    };
    const Table* table = nullptr;
    Step steps[kMaxLevels];
  };
  struct Leaf {
    ConstByteView key, tag;
    uint32_t component = 1;
    bool compressed = false, last = false;
  };

  [[nodiscard]] bool block(const Table& table, uint32_t number, uint32_t level, SharedPointer<Block>* out);
  static bool leaf_item(const Block& block, uint32_t item, Leaf* out);
  static bool branch_item(const Block& block, uint32_t item, ConstByteView* key, uint32_t* component, uint32_t* child);
  // Goes to the last item whose key is not behind `key` (the first piece of it). False if the table is empty or damaged.
  [[nodiscard]] bool seek(const Table& table, ConstByteView key, Place* place);
  [[nodiscard]] bool descend(const Table& table, ConstByteView key, Place* place);
  [[nodiscard]] bool next(Place* place);
  // The key at the place, and the tag: its pieces put together and uncompressed. Leaves the place at the last piece.
  static bool key_at(const Place& place, ConstByteView* key);
  [[nodiscard]] bool tag_at(Place* place, ByteBuffer* tag);
  [[nodiscard]] bool get(const Table& table, ConstByteView key, ByteBuffer* tag);

  allocators::IAllocator& allocator_;
  UniquePointer<media::IByteSource> source_;
  Table postings_, records_;
  uint32_t documents_ = 0, last_document_ = 0;
  uint64_t total_length_ = 0;

  kernel::Mutex mutex_;
  List<Kept> blocks_;
  uint64_t uses_ = 0;

 public:
  // The documents that have a term, in the order of their numbers, with how often it is in each; or, without a term, all documents with their lengths.
  class Postings {
   public:
    explicit Postings(allocators::IAllocator& allocator) : term_(allocator), chunk_(allocator) {}
    Postings(const Postings&) = delete;
    Postings& operator=(const Postings&) = delete;

    // At the first document. False if there is none. The index must outlive this.
    [[nodiscard]] bool open(XapianIndex& index, StringView term);
    [[nodiscard]] bool open_lengths(XapianIndex& index);

    uint32_t frequency() const { return frequency_; }
    bool at_end() const { return at_end_; }
    uint32_t document() const { return document_; }
    uint32_t count() const { return count_; }      // of the term in this document, or the document's length
    void advance();
    // To the first document that is not before `document`.
    void skip_to(uint32_t document);

   private:
    bool start(ConstByteView key);
    bool load(uint32_t first, uint64_t skip);      // the piece whose tag is in chunk_
    bool is_mine(ConstByteView key, uint32_t* first) const;
    void next_chunk();

    XapianIndex* index_ = nullptr;
    ByteBuffer term_;       // its key
    Place place_;
    ByteBuffer chunk_;
    ByteReader in_;
    uint32_t frequency_ = 0, document_ = 0, count_ = 0, chunk_end_ = 0;
    bool last_chunk_ = false, at_end_ = true;
  };

  // Walks the terms from the first that is not before `from`, in byte order. visit(term, frequency) returns false to stop. False if the index is damaged.
  template <class Visit>
  [[nodiscard]] bool each_term(StringView from, Visit&& visit) {
    TermWalk walk(allocator_);
    if (!walk.start(*this, from)) return !walk.damaged;
    do {
      if (!visit(walk.term.view(), walk.frequency)) return true;
    } while (walk.next(*this));
    return !walk.damaged;
  }

 private:
  struct TermWalk {
    explicit TermWalk(allocators::IAllocator& a) : term(a), last_key(a) {}
    bool start(XapianIndex& index, StringView from);
    bool next(XapianIndex& index);
    bool settle(XapianIndex& index);      // at the next first piece of a term, beginning with the item the place is at
    String term;
    uint32_t frequency = 0;
    bool damaged = false;
    Place place;
    ByteBuffer last_key;                  // of the item looked at last, and which piece of it that was: they only ever grow, or the tree runs in circles
    uint32_t last_component = 0;
  };
};

}  // namespace knowledge
