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

// Host tests only: an SDMA 6 kernel queue that executes what the driver commits. A doorbell write (64-bit, the write pointer in bytes)
// makes it run the ring from its read pointer to that write pointer: NOP (the count of words that follow), linear WRITE and FENCE into
// the write-back page, anything else is recorded as unknown. It reports its read pointer (bytes) to the ring's read-pointer slot.
// `stalled` makes it ignore the doorbell (a hung engine).
#pragma once
#include <stdint.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdNavi3xSdmaEngine {
 public:
  // `ring` is the ring's CPU view; `wb_words` the write-back memory at `wb_gpu`; `rptr_slot` the ring's read-pointer slot.
  FakeAmdNavi3xSdmaEngine(RegisterModel& doorbells, uint32_t doorbell_slot, ArrayView<uint32_t> ring,
                          std::vector<uint32_t>& wb_words, uint64_t wb_gpu)
      : FakeAmdNavi3xSdmaEngine(doorbells, doorbell_slot, ring, ArrayView<uint32_t>(wb_words.data(), wb_words.size()), wb_gpu) {}
  // Over a write-back page the driver allocated itself.
  FakeAmdNavi3xSdmaEngine(RegisterModel& doorbells, uint32_t doorbell_slot, ArrayView<uint32_t> ring, ArrayView<uint32_t> wb_words,
                          uint64_t wb_gpu)
      : ring_(ring), wb_(wb_words), wb_gpu_(wb_gpu) {
    doorbells.define(uint64_t{doorbell_slot} * 4).width(8).on_write([this](uint64_t value) { run(value >> 2); });
  }

  void set_rptr_slot(uint32_t slot) { rptr_slot_ = slot; }
  // The queue was started again with its pointers at 0 (a resume): the engine reads from ring word 0.
  void restart() { rptr_ = 0; }
  bool stalled = false;
  uint32_t unknown = 0, writes = 0, fences = 0, nops = 0;

 private:
  void store(uint64_t address, uint32_t value) {
    if (address < wb_gpu_ || (address - wb_gpu_) / 4 >= wb_.size() || (address & 3) != 0) {
      ++unknown;
      return;
    }
    wb_[(address - wb_gpu_) / 4] = value;
  }
  uint32_t at(uint64_t index) const { return ring_[index & (ring_.size() - 1)]; }
  void run(uint64_t wptr_words) {
    if (stalled) return;
    while (rptr_ < wptr_words) {
      const uint32_t header = at(rptr_);
      const uint32_t op = header & 0xFF;
      if (op == 0) {
        ++nops;
        rptr_ += 1 + ((header >> 16) & 0x3FFF);
      } else if (op == 2) {
        ++writes;
        const uint64_t address = at(rptr_ + 1) | (uint64_t{at(rptr_ + 2)} << 32);
        const uint32_t count = at(rptr_ + 3) + 1;
        for (uint32_t i = 0; i < count; ++i) store(address + 4ull * i, at(rptr_ + 4 + i));
        rptr_ += 4 + count;
      } else if (op == 5) {
        ++fences;
        store(at(rptr_ + 1) | (uint64_t{at(rptr_ + 2)} << 32), at(rptr_ + 3));
        rptr_ += 4;
      } else {
        ++unknown;
        rptr_ = wptr_words;
      }
    }
    if (rptr_slot_ != 0xFFFFFFFFu && rptr_slot_ + 1 < wb_.size()) {
      wb_[rptr_slot_] = static_cast<uint32_t>(rptr_ << 2);
      wb_[rptr_slot_ + 1] = static_cast<uint32_t>((rptr_ << 2) >> 32);
    }
  }

  ArrayView<uint32_t> ring_;
  ArrayView<uint32_t> wb_;
  uint64_t wb_gpu_;
  uint64_t rptr_ = 0;
  uint32_t rptr_slot_ = 0xFFFFFFFFu;
};

}  // namespace drivertest
