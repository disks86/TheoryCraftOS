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

// Building the job chains of a render pass (docs/Hardware/Arm/MaliMidgard.md 10.3, "Rules for a render pass chain on Midgard"):
//
//   1. indices 1, 2, 3, ... in the order jobs are added, links in the same order;
//   2. the first tiler job reserves the next index for the write-value job before taking its own;
//   3. every tiler job depends (dependency 2) on the previous tiler job, the first on the reserved write-value index;
//   4. a draw is a vertex job followed by a tiler job whose dependency 1 is the vertex job;
//   5. finish() prepends the write-value job (type 2, the reserved index, Next = the old first job, target the polygon list, type 3 zero);
//   6. compute jobs carry the barrier bit;
//   7. the fragment job is a chain of its own (index 1, no dependencies), submitted to slot 0 after the vertex/tiler chain completed.
//
// The builder places jobs in an arena: CPU-visible job memory (`arena`, little-endian words) at GPU address `arena_va`, both 64-byte aligned.
// Every job takes a whole number of 64-byte blocks. add_*() reserve a job and return the view of its words, into which the caller encodes the
// payload (draw::encode_*_payload, which leave the header alone); finish() writes every header once the links are known. Nothing is written to
// the headers before finish(), and a refused add changes nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobs.hpp"

namespace hardware::mali_midgard::chain {

inline constexpr uint32_t kBlockWords = jobs::kJobAlignment / 4;   // 16
inline constexpr uint32_t kMaxJobs = 512;                         // per chain (indices are 16-bit; this bounds the builder's record)

struct Job {
  Words words;          // the job's words (header at 0..7, payload from 8)
  uint64_t va = 0;      // its GPU address
  uint16_t index = 0;
};

class ChainBuilder {
 public:
  ChainBuilder(Words arena, uint64_t arena_va);
  // An unusable builder until reset() gives it an arena (for builders that live in a larger object and are reused).
  ChainBuilder() : ChainBuilder(Words(), 0) {}
  ChainBuilder(const ChainBuilder&) = delete;
  ChainBuilder& operator=(const ChainBuilder&) = delete;
  // Starts a new chain in `arena` at `arena_va`, as the constructor does.
  void reset(Words arena, uint64_t arena_va);

  // A vertex job (type 5, `vertex_words` long) and its tiler job (type 7). False: the arena or the index space is full, or the arena is
  // misaligned.
  [[nodiscard]] bool add_draw(uint32_t vertex_words, uint32_t tiler_words, Job* vertex, Job* tiler);
  // A compute job (type 4, barrier).
  [[nodiscard]] bool add_compute(uint32_t words, Job* out);
  // Links the chain, prepends the write-value job when there is a tiler job (its target `polygon_list`, which must then be non-zero and
  // 8-byte aligned), writes every header, and returns the GPU address of the first job. False for an empty chain or a full arena; the
  // builder can then not be finished again.
  [[nodiscard]] bool finish(uint64_t polygon_list, uint64_t* head_va);

  uint32_t job_count() const { return count_; }
  bool has_tiler() const { return reserved_write_value_ != 0; }
  uint16_t write_value_index() const { return reserved_write_value_; }
  uint64_t used_bytes() const { return used_words_ * 4; }

 private:
  struct Record {
    uint32_t offset_words = 0;   // into the arena
    uint32_t words = 0;
    uint16_t index = 0;
    uint16_t dependency1 = 0, dependency2 = 0;
    uint8_t type = 0;
    bool barrier = false;
  };
  [[nodiscard]] bool reserve(uint32_t words, uint32_t* offset) const;
  [[nodiscard]] bool take_index(uint16_t* index);
  Job view(const Record& record) const;

  Words arena_;
  uint64_t arena_va_;
  bool usable_;
  bool finished_ = false;
  uint32_t used_words_ = 0;
  uint32_t tail_words_ = 0;   // kept free at the end of the arena for the write-value job
  uint32_t count_ = 0;
  uint32_t next_index_ = 1;
  uint16_t reserved_write_value_ = 0;
  uint16_t last_tiler_ = 0;
  Record records_[kMaxJobs];
};

// The fragment chain of a pass (rule 7): one fragment job with index 1 and no dependencies, encoded into `job`.
[[nodiscard]] bool encode_fragment_chain(Words job, uint8_t architecture, jobs::FragmentJob fragment);

}  // namespace hardware::mali_midgard::chain
