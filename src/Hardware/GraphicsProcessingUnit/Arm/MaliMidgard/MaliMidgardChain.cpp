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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardChain.hpp"

namespace hardware::mali_midgard::chain {

namespace JT = desc::enums::JobType;

namespace {

constexpr uint64_t kVaLimit = uint64_t{1} << 48;
constexpr uint32_t kMaxIndex = 0xFFFF;

constexpr uint32_t blocks_of(uint32_t words) { return (words + kBlockWords - 1) / kBlockWords * kBlockWords; }

}  // namespace

ChainBuilder::ChainBuilder(Words arena, uint64_t arena_va)
    : arena_(arena), arena_va_(arena_va),
      usable_((arena_va & (jobs::kJobAlignment - 1)) == 0 && arena_va != 0 && arena_va < kVaLimit && arena.size() <= (kVaLimit - arena_va) / 4) {}

void ChainBuilder::reset(Words arena, uint64_t arena_va) {
  arena_ = arena;
  arena_va_ = arena_va;
  usable_ = (arena_va & (jobs::kJobAlignment - 1)) == 0 && arena_va != 0 && arena_va < kVaLimit && arena.size() <= (kVaLimit - arena_va) / 4;
  finished_ = false;
  used_words_ = 0;
  tail_words_ = 0;
  count_ = 0;
  next_index_ = 1;
  reserved_write_value_ = 0;
  last_tiler_ = 0;
}

bool ChainBuilder::reserve(uint32_t words, uint32_t* offset) const {
  if (words < jobs::kHeaderWords || words > 0x10000) [[unlikely]] return false;
  const uint64_t need = blocks_of(words);
  const uint64_t available = arena_.size() - tail_words_;   // the write-value job's block stays free once a tiler job reserved it
  if (need > available || used_words_ > available - need) [[unlikely]] return false;
  *offset = used_words_;
  return true;
}

bool ChainBuilder::take_index(uint16_t* index) {
  if (next_index_ > kMaxIndex) [[unlikely]] return false;
  *index = static_cast<uint16_t>(next_index_++);
  return true;
}

Job ChainBuilder::view(const Record& r) const {
  Job job;
  job.words = arena_.subview(r.offset_words, r.words);
  job.va = arena_va_ + uint64_t{r.offset_words} * 4;
  job.index = r.index;
  return job;
}

bool ChainBuilder::add_draw(uint32_t vertex_words, uint32_t tiler_words, Job* vertex, Job* tiler) {
  if (!usable_ || finished_ || count_ + 2 > kMaxJobs) [[unlikely]] return false;
  // Rule 2: the first tiler job takes one index more (the write-value job's), and finish() needs a block for that job too.
  const bool first_tiler = reserved_write_value_ == 0;
  const uint32_t indices = first_tiler ? 3 : 2;
  if (next_index_ + indices - 1 > kMaxIndex) [[unlikely]] return false;
  if (vertex_words < jobs::kHeaderWords || vertex_words > 0x10000 || tiler_words < jobs::kHeaderWords || tiler_words > 0x10000) [[unlikely]]
    return false;
  const uint64_t vertex_blocks = blocks_of(vertex_words);
  const uint64_t tiler_need = blocks_of(tiler_words);
  const uint64_t tail = first_tiler ? blocks_of(jobs::kWriteValueJobWords) : tail_words_;
  if (arena_.size() < tail || arena_.size() - tail < used_words_ || arena_.size() - tail - used_words_ < vertex_blocks + tiler_need) [[unlikely]]
    return false;
  const uint32_t vertex_offset = used_words_;

  Record& v = records_[count_];
  Record& t = records_[count_ + 1];
  v = Record{};
  t = Record{};
  v.offset_words = vertex_offset;
  v.words = vertex_words;
  v.type = JT::kVertex;
  t.offset_words = vertex_offset + static_cast<uint32_t>(vertex_blocks);
  t.words = tiler_words;
  t.type = JT::kTiler;
  bool ok = take_index(&v.index);
  uint16_t write_value = reserved_write_value_;
  if (first_tiler) ok &= take_index(&write_value);
  ok &= take_index(&t.index);
  if (!ok) [[unlikely]] return false;   // (checked above; cannot happen)
  t.dependency1 = v.index;                                       // rule 4
  t.dependency2 = first_tiler ? write_value : last_tiler_;       // rule 3
  reserved_write_value_ = write_value;
  tail_words_ = static_cast<uint32_t>(tail);
  last_tiler_ = t.index;
  used_words_ = t.offset_words + static_cast<uint32_t>(tiler_need);
  count_ += 2;
  *vertex = view(v);
  *tiler = view(t);
  return true;
}

bool ChainBuilder::add_compute(uint32_t words, Job* out) {
  if (!usable_ || finished_ || count_ + 1 > kMaxJobs) [[unlikely]] return false;
  uint32_t offset = 0;
  if (!reserve(words, &offset)) [[unlikely]] return false;
  Record& r = records_[count_];
  r = Record{};
  if (!take_index(&r.index)) [[unlikely]] return false;
  r.offset_words = offset;
  r.words = words;
  r.type = JT::kCompute;
  r.barrier = true;   // rule 6
  used_words_ = offset + blocks_of(words);
  ++count_;
  *out = view(r);
  return true;
}

bool ChainBuilder::finish(uint64_t polygon_list, uint64_t* head_va) {
  if (!usable_ || finished_ || count_ == 0) [[unlikely]] return false;
  const bool tiler = reserved_write_value_ != 0;
  if (tiler && (polygon_list == 0 || (polygon_list & 7) != 0 || polygon_list >= kVaLimit)) [[unlikely]] return false;
  uint32_t write_value_offset = 0;
  tail_words_ = 0;   // the block kept for the write-value job is taken now
  if (tiler && !reserve(jobs::kWriteValueJobWords, &write_value_offset)) [[unlikely]] return false;
  finished_ = true;

  for (uint32_t i = 0; i < count_; ++i) {
    const Record& r = records_[i];
    jobs::JobHeader h;
    h.type = r.type;
    h.index = r.index;
    h.dependency1 = r.dependency1;
    h.dependency2 = r.dependency2;
    h.barrier = r.barrier;
    h.next = i + 1 < count_ ? view(records_[i + 1]).va : 0;
    if (!jobs::encode_header(view(r).words, h)) [[unlikely]] return false;
  }
  const uint64_t first = view(records_[0]).va;
  if (!tiler) {
    *head_va = first;
    return true;
  }
  // Rule 5: the write-value job clears the start of the polygon-list header before any tiler job writes it.
  used_words_ = write_value_offset + blocks_of(jobs::kWriteValueJobWords);
  jobs::JobHeader h;
  h.type = JT::kWriteValue;
  h.index = reserved_write_value_;
  h.next = first;
  Words wv = arena_.subview(write_value_offset, jobs::kWriteValueJobWords);
  if (!jobs::encode_write_value_job(wv, h, polygon_list, desc::enums::WriteValueType::kZero)) [[unlikely]] return false;
  *head_va = arena_va_ + uint64_t{write_value_offset} * 4;
  return true;
}

bool encode_fragment_chain(Words job, uint8_t architecture, jobs::FragmentJob fragment) {
  fragment.header = jobs::JobHeader{};
  fragment.header.type = JT::kFragment;
  fragment.header.index = 1;
  return jobs::encode_fragment_job(job, architecture, fragment);
}

}  // namespace hardware::mali_midgard::chain
