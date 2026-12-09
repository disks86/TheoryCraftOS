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

// The words a user (or an application) taught the spelling checker: names, jargon, the words to ignore in one document. One instance is
// shared by every application through the proofing service, so it is built for many readers and few writers: the words are one sorted,
// immutable block that readers search inside an RCU read section without taking a lock, and a change publishes a new block and retires
// the old one (Kernel/Rcu.hpp).
//
// Words are kept as the dictionaries see them (fold_word: ASCII, straight apostrophes). They are compared exactly; the spelling checker
// tries the capitalizations a word may be written in, as it does for the built-in word list.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Kernel/Rcu.hpp"
#include "Proofing/ProofingTypes.hpp"
#include "Proofing/TextScanner.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace proofing {

class UserDictionary {
 public:
  static constexpr uint32_t kMaxWords = 65536;

  explicit UserDictionary(allocators::IAllocator& allocator, kernel::RcuDomain& domain = kernel::rcu_default_domain())
      : allocator_(allocator), domain_(domain) {}
  ~UserDictionary();
  UserDictionary(const UserDictionary&) = delete;
  UserDictionary& operator=(const UserDictionary&) = delete;

  // --- readers: any thread or interrupt handler, at any time, without blocking.
  bool contains(StringView word) const;
  uint32_t count() const;
  // The words, one a line, in order (what load() reads back). False if memory ran out.
  [[nodiscard]] bool save(String* out) const;

  // --- writers: threads only (they allocate). Writers wait for each other; readers never wait.
  // Adds a word. Ok if it is there already; InvalidArgument if it is not a word (empty, a blank in it, not Latin script); TooLong
  // past kMaxWordBytes or kMaxWords.
  [[nodiscard]] Status add(StringView word);
  // NotFound if it is not there.
  [[nodiscard]] Status remove(StringView word);
  [[nodiscard]] Status clear();
  // Replaces the words with those of `text`, one a line (blank lines and lines that are not words are skipped; a word listed twice
  // counts once). On failure the dictionary is as it was.
  [[nodiscard]] Status load(StringView text);

 private:
  struct Block;
  struct FreeBlock {
    void operator()(Block* block) const;
  };
  // An immutable sorted set of words: ends[i] is where word i ends in `text` (it starts where word i-1 ends).
  struct Block : kernel::RcuObjectBase<Block, FreeBlock> {
    allocators::IAllocator* allocator = nullptr;
    ArrayView<uint32_t> ends;
    ArrayView<char> text;

    uint32_t count() const { return static_cast<uint32_t>(ends.size()); }
    StringView word(uint32_t index) const {
      const uint32_t start = index ? ends[index - 1] : 0;
      return StringView(text.subview(start, ends[index] - start).data(), ends[index] - start);
    }
    // The index of the first word that is not before `word`.
    uint32_t lower_bound(StringView word) const;
  };
  class Writer;

  // A block with room for `words` words of `bytes` bytes together, nothing filled in; nullptr if memory ran out. (0 words: a block
  // with empty arrays.)
  Block* make_block(uint32_t words, uint64_t bytes) const;
  // Makes `block` the current one and retires the one it replaces.
  void publish(Block* block);

  allocators::IAllocator& allocator_;
  kernel::RcuDomain& domain_;
  Block* block_ = nullptr;   // (read with rcu_dereference; written by the writer that holds writing_)
  uint32_t writing_ = 0;
};

}  // namespace proofing
