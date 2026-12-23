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

// Memory the GuC reaches through the GGTT (docs/Hardware/Intel/GuCHuC.md 7.2, 8.4 to 8.10): the CT buffers, the ADS, the log, the firmware
// copies, the hwconfig table. The GGTT belongs to the GT's memory code (the MemoryAndSubmission unit), so this unit takes such memory through
// IUcGgtt, which that unit (or a test) implements. Every block must be
//   - pinned and mapped for as long as it is allocated (the GuC holds the address),
//   - at or above the WOPCM size (UcWopcmLayout::ggtt_floor()) and wholly below kGucGgttTop: the GuC cannot reach other addresses,
//   - zeroed and 4 KiB aligned.
// allocate() checks the address it is given against those limits and refuses a block outside them (UcGgttAllocation::allocate).
//
// UcSharedDwords is the one way this unit reads and writes such memory while the GuC may use it at the same time: every access is a single
// aligned 32-bit atomic, so the compiler neither tears nor caches it.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// Where a block lives. Device-local memory exists only on discrete parts; elsewhere the GGTT owner gives system memory for both. Stolen is
// the graphics stolen memory the BIOS set aside (the GSC firmware's 4 MiB load buffer, GuCHuC.md 7.6 step 2).
enum class UcMemoryPlace : uint8_t { System, DeviceLocal, Stolen };

struct UcGgttBlock {
  ByteView cpu;          // the CPU's mapping of the whole block
  uint64_t ggtt = 0;     // GGTT address of cpu[0]
  uint64_t cookie = 0;   // the GGTT owner's own handle, returned to release()
};

class IUcGgtt {
 public:
  // A zeroed, pinned block of at least `bytes` bytes, 4 KiB aligned in the GGTT. False when there is no memory or no GGTT space left.
  [[nodiscard]] virtual bool allocate(uint64_t bytes, UcMemoryPlace place, UcGgttBlock* out) = 0;
  virtual void release(const UcGgttBlock& block) = 0;
  // The CPU wrote `range` (a part of a block) and the GuC will read it: write it back from the CPU's caches where the GuC does not snoop them.
  virtual void cpu_wrote(ConstByteView range) = 0;
  // The GuC may have written `range`: drop stale CPU cache lines before reading it.
  virtual void device_wrote(ConstByteView range) = 0;

 protected:
  ~IUcGgtt() = default;
};

inline constexpr uint64_t kUcGgttAlignment = 4096;

// One block owned by its holder: released when the holder goes away or allocates again. Movable, not copyable.
class UcGgttAllocation {
 public:
  UcGgttAllocation() = default;
  ~UcGgttAllocation() { release(); }
  UcGgttAllocation(const UcGgttAllocation&) = delete;
  UcGgttAllocation& operator=(const UcGgttAllocation&) = delete;
  UcGgttAllocation(UcGgttAllocation&& other) : ggtt_(other.ggtt_), block_(other.block_) {
    other.ggtt_ = nullptr;
    other.block_ = UcGgttBlock();
  }
  UcGgttAllocation& operator=(UcGgttAllocation&& other) {
    if (this != &other) {
      release();
      ggtt_ = other.ggtt_;
      block_ = other.block_;
      other.ggtt_ = nullptr;
      other.block_ = UcGgttBlock();
    }
    return *this;
  }

  // Allocates `bytes` and checks the block against the GuC's reach: [floor, top) in the GGTT, 4 KiB aligned, at least `bytes` long. A block
  // outside is given back and the call fails.
  [[nodiscard]] bool allocate(IUcGgtt& ggtt, uint64_t bytes, UcMemoryPlace place, uint64_t floor, uint64_t top) {
    release();
    if (bytes == 0 || floor > top) [[unlikely]] return false;
    UcGgttBlock block;
    if (!ggtt.allocate(bytes, place, &block)) [[unlikely]] return false;
    const bool fits = block.cpu.size() >= bytes && (block.ggtt & (kUcGgttAlignment - 1)) == 0 && block.ggtt >= floor && block.ggtt < top &&
                      bytes <= top - block.ggtt;
    if (!fits) [[unlikely]] {
      ggtt.release(block);
      return false;
    }
    ggtt_ = &ggtt;
    block_ = block;
    return true;
  }
  void release() {
    if (ggtt_) ggtt_->release(block_);
    ggtt_ = nullptr;
    block_ = UcGgttBlock();
  }

  bool valid() const { return ggtt_ != nullptr; }
  ByteView cpu() const { return block_.cpu; }
  uint64_t ggtt() const { return block_.ggtt; }
  uint64_t size() const { return block_.cpu.size(); }
  void cpu_wrote(ConstByteView range) const {
    if (ggtt_) ggtt_->cpu_wrote(range);
  }
  void device_wrote(ConstByteView range) const {
    if (ggtt_) ggtt_->device_wrote(range);
  }

 private:
  IUcGgtt* ggtt_ = nullptr;
  UcGgttBlock block_;
};

// Dwords in shared memory. Loads and stores are relaxed atomics; the fences order them against the other side.
class UcSharedDwords {
 public:
  UcSharedDwords() = default;
  // An empty object when `bytes` is not a whole number of aligned dwords.
  explicit UcSharedDwords(ByteView bytes) { (void)bytes.try_cast<uint32_t>(&words_); }

  bool valid() const { return !words_.empty(); }
  uint64_t count() const { return words_.size(); }
  uint32_t load(uint64_t index) const { return __atomic_load_n(&words_[index], __ATOMIC_RELAXED); }
  void store(uint64_t index, uint32_t value) const { __atomic_store_n(&words_[index], value, __ATOMIC_RELAXED); }
  // Clears `bits` in one atomic read-modify-write, for a word both sides change (the GuC may set other bits of it at the same time).
  void clear_bits(uint64_t index, uint32_t bits) const { (void)__atomic_fetch_and(&words_[index], ~bits, __ATOMIC_RELAXED); }
  // clear_bits() that also returns the word as it was: reading and clearing a flag in one step, so two readers never both take it.
  [[nodiscard]] uint32_t fetch_clear_bits(uint64_t index, uint32_t bits) const { return __atomic_fetch_and(&words_[index], ~bits, __ATOMIC_RELAXED); }
  void fill(uint64_t first, uint64_t count, uint32_t value) const {
    for (uint32_t& word : words_.subview(first, count)) __atomic_store_n(&word, value, __ATOMIC_RELAXED);
  }
  UcSharedDwords subview(uint64_t first, uint64_t count) const {
    UcSharedDwords out;
    out.words_ = words_.subview(first, count);
    return out;
  }
  ConstByteView bytes() const { return words_.cast<const uint8_t>(); }

  // Everything stored before is visible to the device before anything stored after (the "write memory barrier" of 6.3). A full fence: on
  // x86 it also orders write-combined stores to device-local memory.
  static void publish_fence() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
  // Loads after this see at least what the device had written when the load before it was made.
  static void consume_fence() { __atomic_thread_fence(__ATOMIC_ACQUIRE); }

 private:
  ArrayView<uint32_t> words_;
};

}  // namespace hardware::intel_uc
