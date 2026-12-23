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

// A made-up family for the Radeon core's scheduling code (RadeonKmsCore/AmdRadeonSubmit): a command processor model per ring that
// executes the packets of FakeCpPackets, the 8-byte semaphores in the IB pool, the fence slots and one scratch register.
//
// Assumptions of this model (the real packets are the family documents'; the core only decides order and room):
// - Packet words: header 0xF0000000 | (tag << 8) | payload words, then the payload. NOP is 0x80000000 (one word).
// - A semaphore wait stops the ring until the word is non-zero, then decrements it; a signal increments it (MEM_SEMAPHORE style).
// - A fence packet stores the low 32 bits of its number in the ring's slot; an IB packet runs the IB's own packets (SCRATCH only).
// - A ring executes when its write pointer is written (auto mode) or when run() is called, and then reports its fence (process()).
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"

namespace drivertest {

using namespace hardware::amd_radeon;

namespace fakecp {
inline constexpr uint32_t kNop = 0x80000000;
enum Tag : uint32_t { SemSignal = 1, SemWait = 2, VmFlush = 3, Ib = 4, Fence = 5, Scratch = 6 };
inline uint32_t header(Tag tag, uint32_t words) { return 0xF0000000u | (uint32_t(tag) << 8) | words; }
}  // namespace fakecp

class FakeCpBoard;

class FakeCpRing final : public IAmdRadeonRingHardware, public AmdRadeonFenceRing::ISource {
 public:
  FakeCpRing(FakeCpBoard& board, RingIndex index, uint32_t words) : board_(board), index_(index), memory_(words, 0), ring_(*this), fences_(*this) {}
  bool init() { return ring_.init(ArrayView<uint32_t>(memory_.data(), memory_.size()), fakecp::kNop, 16); }

  uint32_t read_rptr() override { std::lock_guard<std::recursive_mutex> guard(mutex_); return rptr_; }
  void write_wptr(uint32_t wptr) override;
  uint32_t read_fence_slot() override { std::lock_guard<std::recursive_mutex> guard(mutex_); return fence_slot_; }
  bool locked_up() override { return locked_; }

  // Runs the words up to the write pointer (stops at a semaphore wait that cannot pass). Returns true if it ran anything.
  bool run();

  AmdRadeonRing& ring() { return ring_; }
  AmdRadeonFenceRing& fences() { return fences_; }
  RingIndex index() const { return index_; }
  bool auto_run = true;
  bool locked_ = false;
  bool ignore_ibs = false;   // runs IB packets without their contents (a broken IB fetch)
  bool drop_fences = false;  // fence packets do nothing (a ring that never completes)
  std::vector<std::string> log;
  uint32_t wptr_writes = 0;

 private:
  FakeCpBoard& board_;
  RingIndex index_;
  std::recursive_mutex mutex_;
  std::vector<uint32_t> memory_;
  uint32_t rptr_ = 0, wptr_ = 0, fence_slot_ = 0;
  AmdRadeonRing ring_;
  AmdRadeonFenceRing fences_;
};

class FakeCpBoard final : public IAmdRadeonCpPackets, public IAmdRadeonScratchTest {
 public:
  explicit FakeCpBoard(allocators::IAllocator& allocator) : pool(allocator), pool_memory(ib_pool::kBytes / 4, 0) {}

  bool start_pool() { return pool.init(ArrayView<uint32_t>(pool_memory.data(), pool_memory.size()), kPoolAddress); }
  uint32_t* pool_word(uint64_t gpu_address) {
    if (gpu_address < kPoolAddress || gpu_address - kPoolAddress >= ib_pool::kBytes) return nullptr;
    return &pool_memory[(gpu_address - kPoolAddress) / 4];
  }

  // IAmdRadeonCpPackets
  bool semaphores() const override { return semaphores_enabled; }
  bool emit_semaphore(AmdRadeonRing& ring, RingIndex, uint64_t address, bool wait) override {
    if (wait ? refuse_wait : refuse_signal) return false;
    ring.write(fakecp::header(wait ? fakecp::SemWait : fakecp::SemSignal, 2));
    ring.write(uint32_t(address));
    ring.write(uint32_t(address >> 32));
    return true;
  }
  void emit_vm_flush(AmdRadeonRing& ring, RingIndex, uint32_t vm_id, uint64_t directory) override {
    ring.write(fakecp::header(fakecp::VmFlush, 3));
    ring.write(vm_id);
    ring.write(uint32_t(directory));
    ring.write(uint32_t(directory >> 32));
  }
  void emit_ib(AmdRadeonRing& ring, RingIndex, const IbCall& call) override {
    ring.write(fakecp::header(fakecp::Ib, 4));
    ring.write(uint32_t(call.address));
    ring.write(uint32_t(call.address >> 32));
    ring.write(call.words);
    ring.write(call.vm_id | (call.constant ? 0x80000000u : 0));
  }
  void emit_fence(AmdRadeonRing& ring, RingIndex, uint64_t seq) override {
    ring.write(fakecp::header(fakecp::Fence, 1));
    ring.write(uint32_t(seq));
  }

  // IAmdRadeonScratchTest
  uint32_t read_scratch() override { std::lock_guard<std::mutex> guard(scratch_mutex); return scratch; }
  void write_scratch(uint32_t value) override { std::lock_guard<std::mutex> guard(scratch_mutex); scratch = value; }
  uint32_t scratch_write_words() const override { return 2; }
  void emit_scratch_write(AmdRadeonRing& ring, uint32_t value) override {
    ring.write(fakecp::header(fakecp::Scratch, 1));
    ring.write(value);
  }
  uint32_t ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) override {
    if (ib.size() < 2) return 0;
    ib[0] = fakecp::header(fakecp::Scratch, 1);
    ib[1] = value;
    return 2;
  }

  // Semaphore words live in the pool memory (two dwords, the low one counts).
  bool semaphore_take(uint64_t address) {
    std::lock_guard<std::mutex> guard(semaphore_mutex);
    uint32_t* word = pool_word(address);
    if (!word || *word == 0) return false;
    --*word;
    return true;
  }
  void semaphore_give(uint64_t address) {
    std::lock_guard<std::mutex> guard(semaphore_mutex);
    if (uint32_t* word = pool_word(address)) ++*word;
  }

  static constexpr uint64_t kPoolAddress = 0x100200000ull;
  AmdRadeonIbPool pool;
  std::vector<uint32_t> pool_memory;
  bool semaphores_enabled = true, refuse_signal = false, refuse_wait = false;
  std::mutex scratch_mutex, semaphore_mutex;
  uint32_t scratch = 0;
  std::vector<FakeCpRing*> rings;   // every ring of the board, to re-run waiters after a signal
};

inline void FakeCpRing::write_wptr(uint32_t wptr) {
  {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    wptr_ = wptr;
    ++wptr_writes;
  }
  if (auto_run) run();
}

inline bool FakeCpRing::run() {
  bool ran = false;
  bool signalled = false;
  {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t mask = uint32_t(memory_.size() - 1);
    const auto word = [&](uint32_t at) { return memory_[at & mask]; };
    while (rptr_ != wptr_) {
      const uint32_t header = word(rptr_);
      if (header == fakecp::kNop) {
        rptr_ = (rptr_ + 1) & mask;
        continue;
      }
      const uint32_t tag = (header >> 8) & 0xff, count = header & 0xff;
      const uint64_t address = uint64_t(word(rptr_ + 1)) | (uint64_t(word(rptr_ + 2)) << 32);
      if (tag == fakecp::SemWait && !board_.semaphore_take(address)) break;   // blocked until a signal
      switch (tag) {
        case fakecp::SemSignal:
          board_.semaphore_give(address);
          signalled = true;
          log.push_back("signal");
          break;
        case fakecp::SemWait: log.push_back("wait"); break;
        case fakecp::VmFlush: log.push_back("flush " + std::to_string(word(rptr_ + 1))); break;
        case fakecp::Ib: {
          const uint64_t ib = uint64_t(word(rptr_ + 1)) | (uint64_t(word(rptr_ + 2)) << 32);
          const uint32_t words = word(rptr_ + 3), flags = word(rptr_ + 4);
          log.push_back(std::string((flags & 0x80000000u) ? "const-ib " : "ib ") + std::to_string(flags & 0xffff));
          uint32_t* first = (flags & 0xffff) == 0 ? board_.pool_word(ib) : board_.pool_word(ib - vm::kIbPoolAddress + FakeCpBoard::kPoolAddress);
          for (uint32_t i = 0; first && !ignore_ibs && i + 1 < words; i += 2) {
            if (first[i] == fakecp::header(fakecp::Scratch, 1)) board_.write_scratch(first[i + 1]);
          }
          break;
        }
        case fakecp::Fence:
          if (!drop_fences) fence_slot_ = word(rptr_ + 1);
          log.push_back("fence " + std::to_string(word(rptr_ + 1)));
          break;
        case fakecp::Scratch:
          board_.write_scratch(word(rptr_ + 1));
          log.push_back("scratch");
          break;
        default: log.push_back("bad"); break;
      }
      rptr_ = (rptr_ + 1 + count) & mask;
      ran = true;
    }
  }
  if (ran) (void)fences_.process();   // the fence interrupt's work
  if (signalled) {
    for (FakeCpRing* other : board_.rings) {
      if (other != this && other->auto_run) other->run();
    }
  }
  return ran;
}

}  // namespace drivertest
