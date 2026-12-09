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

#include "Proofing/UserDictionary.hpp"
#include <new>
#include "ObjectContainer/List.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/AllocatedView.hpp"

namespace proofing {

namespace {

// The word as the dictionary keeps it. InvalidArgument for what is not a word.
Status normalize(StringView word, Word* out) {
  switch (fold_word(word, out)) {
    case Fold::Ok: break;
    case Fold::TooLong: return Status::TooLong;
    case Fold::NotLatin: return Status::InvalidArgument;
  }
  if (out->size == 0) return Status::InvalidArgument;
  for (char c : out->view()) {
    // (blanks, controls and DEL: a "word" with one would never match a token of a text)
    if (static_cast<uint8_t>(c - 0x21) > 0x7E - 0x21) return Status::InvalidArgument;
  }
  return Status::Ok;
}

}  // namespace

void UserDictionary::FreeBlock::operator()(Block* block) const {
  allocators::IAllocator* allocator = block->allocator;
  release_view(*allocator, block->ends);
  release_view(*allocator, block->text);
  block->~Block();
  allocator->deallocate(block);
}

uint32_t UserDictionary::Block::lower_bound(StringView word) const {
  uint32_t low = 0, high = count();
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const bool before = this->word(middle) < word;
    low = before ? middle + 1 : low;
    high = before ? high : middle;
  }
  return low;
}

// Holds the writers' turn for a scope. Not a SpinLock: a writer allocates and copies while it holds it, with interrupts on.
class UserDictionary::Writer {
 public:
  explicit Writer(UserDictionary& owner) : owner_(owner) {
    while (__atomic_exchange_n(&owner_.writing_, 1, __ATOMIC_ACQUIRE)) {
      while (__atomic_load_n(&owner_.writing_, __ATOMIC_RELAXED)) kernel::cpu_relax();
    }
  }
  ~Writer() { __atomic_store_n(&owner_.writing_, 0, __ATOMIC_RELEASE); }
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

 private:
  UserDictionary& owner_;
};

UserDictionary::~UserDictionary() {
  if (Block* block = block_) {
    kernel::rcu_assign_pointer(&block_, static_cast<Block*>(nullptr));
    block->retire(FreeBlock{}, domain_);
  }
  domain_.barrier();   // (every retired block is freed before the allocator its deleter uses can go away)
}

UserDictionary::Block* UserDictionary::make_block(uint32_t words, uint64_t bytes) const {
  void* memory = allocator_.allocate(sizeof(Block));
  if (!memory) [[unlikely]] return nullptr;
  Block* block = new (memory) Block();
  block->allocator = &allocator_;
  block->ends = allocate_view<uint32_t>(allocator_, words);
  block->text = allocate_view<char>(allocator_, bytes);
  if ((words != 0 && block->ends.empty()) || (bytes != 0 && block->text.empty())) [[unlikely]] {
    FreeBlock{}(block);
    return nullptr;
  }
  return block;
}

void UserDictionary::publish(Block* block) {
  Block* old = block_;
  kernel::rcu_assign_pointer(&block_, block);
  if (old) old->retire(FreeBlock{}, domain_);
  (void)domain_.poll();   // (frees what no reader can still see; never waits)
}

bool UserDictionary::contains(StringView word) const {
  kernel::RcuReader reader(domain_);
  const Block* block = kernel::rcu_dereference(&block_);
  if (!block) return false;
  const uint32_t at = block->lower_bound(word);
  return at < block->count() && block->word(at) == word;
}

uint32_t UserDictionary::count() const {
  kernel::RcuReader reader(domain_);
  const Block* block = kernel::rcu_dereference(&block_);
  return block ? block->count() : 0;
}

bool UserDictionary::save(String* out) const {
  out->clear();
  kernel::RcuReader reader(domain_);
  const Block* block = kernel::rcu_dereference(&block_);
  if (!block) return true;
  if (!out->reserve(block->text.size() + block->count())) [[unlikely]] return false;
  for (uint32_t i = 0; i < block->count(); ++i) {
    if (!out->append(block->word(i)) || !out->push_back('\n')) [[unlikely]] return false;
  }
  return true;
}

Status UserDictionary::add(StringView word) {
  Word folded;
  const Status valid = normalize(word, &folded);
  if (valid != Status::Ok) return valid;
  const StringView added = folded.view();

  Writer writer(*this);
  const Block* old = block_;
  const uint32_t old_count = old ? old->count() : 0;
  const uint32_t at = old ? old->lower_bound(added) : 0;
  if (at < old_count && old->word(at) == added) return Status::Ok;
  if (old_count >= kMaxWords) [[unlikely]] return Status::TooLong;

  const uint32_t old_bytes = old ? static_cast<uint32_t>(old->text.size()) : 0;
  Block* fresh = make_block(old_count + 1, uint64_t{old_bytes} + added.size());
  if (!fresh) [[unlikely]] return Status::OutOfMemory;
  // The words before `at`, the new one, then the rest moved up by its length.
  const uint32_t split = at ? old->ends[at - 1] : 0;
  const uint32_t length = static_cast<uint32_t>(added.size());
  if (split) fresh->text.first(split).copy_from(ArrayView<const char>(old->text.first(split)));
  fresh->text.subview(split, length).copy_from(added.chars());
  if (old_bytes > split) fresh->text.subview(split + length).copy_from(ArrayView<const char>(old->text.subview(split)));
  for (uint32_t i = 0; i < at; ++i) fresh->ends[i] = old->ends[i];
  fresh->ends[at] = split + length;
  for (uint32_t i = at; i < old_count; ++i) fresh->ends[i + 1] = old->ends[i] + length;
  publish(fresh);
  return Status::Ok;
}

Status UserDictionary::remove(StringView word) {
  Word folded;
  if (normalize(word, &folded) != Status::Ok) return Status::NotFound;
  const StringView removed = folded.view();

  Writer writer(*this);
  const Block* old = block_;
  const uint32_t old_count = old ? old->count() : 0;
  const uint32_t at = old ? old->lower_bound(removed) : 0;
  if (at >= old_count || old->word(at) != removed) return Status::NotFound;

  const uint32_t length = static_cast<uint32_t>(removed.size());
  const uint32_t old_bytes = static_cast<uint32_t>(old->text.size());
  Block* fresh = make_block(old_count - 1, old_bytes - length);
  if (!fresh) [[unlikely]] return Status::OutOfMemory;
  const uint32_t split = at ? old->ends[at - 1] : 0;
  if (split) fresh->text.first(split).copy_from(ArrayView<const char>(old->text.first(split)));
  if (old_bytes > split + length) fresh->text.subview(split).copy_from(ArrayView<const char>(old->text.subview(split + length)));
  for (uint32_t i = 0; i < at; ++i) fresh->ends[i] = old->ends[i];
  for (uint32_t i = at + 1; i < old_count; ++i) fresh->ends[i - 1] = old->ends[i] - length;
  publish(fresh);
  return Status::Ok;
}

Status UserDictionary::clear() {
  Writer writer(*this);
  if (!block_) return Status::Ok;
  Block* old = block_;
  kernel::rcu_assign_pointer(&block_, static_cast<Block*>(nullptr));
  old->retire(FreeBlock{}, domain_);
  (void)domain_.poll();
  return Status::Ok;
}

Status UserDictionary::load(StringView text) {
  // The words of the text, in the order of the dictionary, each once.
  List<Word> words(allocator_);
  StringView rest = text, line;
  while (rest.next_token('\n', &line)) {
    Word folded;
    if (normalize(line.trimmed(), &folded) != Status::Ok) continue;
    if (words.count() >= kMaxWords) [[unlikely]] return Status::TooLong;
    if (!words.push_back(folded)) [[unlikely]] return Status::OutOfMemory;
  }
  sort_in_place(words.view(), [](const Word& a, const Word& b) { return a.view() < b.view(); });
  uint32_t kept = 0;
  uint64_t bytes = 0;
  for (uint64_t i = 0; i < words.count(); ++i) {
    if (kept != 0 && words[kept - 1].view() == words[i].view()) continue;
    if (kept != i) words[kept] = words[i];
    bytes += words[kept].size;
    ++kept;
  }

  Block* fresh = make_block(kept, bytes);
  if (!fresh) [[unlikely]] return Status::OutOfMemory;
  uint32_t end = 0;
  for (uint32_t i = 0; i < kept; ++i) {
    const StringView word = words[i].view();
    fresh->text.subview(end, word.size()).copy_from(word.chars());
    end += static_cast<uint32_t>(word.size());
    fresh->ends[i] = end;
  }
  Writer writer(*this);
  publish(fresh);
  return Status::Ok;
}

}  // namespace proofing
