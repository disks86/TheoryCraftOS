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

// Radeon rings and fences (docs/Hardware/AMD/RadeonKmsCore.md 7.4, 10.1 and 10.3): the write-back page layout, the ring buffer arithmetic
// (free space, allocate, emit, pad, commit, undo, lockup test) and the fence sequence numbers with their 32-to-64-bit extension and the
// waits with the half-second check. The read and write pointer registers, the no-op word, the HDP flush and the fence packet are the
// family's (IAmdRadeonRingHardware).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

enum class RingIndex : uint8_t { Gfx = 0, Cp1, Cp2, Dma0, Dma1, Uvd, Vce1, Vce2 };
inline constexpr uint32_t kRingCount = 8;
// 10.1: whether the chip has the ring.
bool ring_present(const AmdRadeonChip& chip, RingIndex ring);

// 7.4: byte offsets in the 4096-byte write-back page.
namespace writeback {
inline constexpr uint32_t kPageBytes = 4096;
inline constexpr uint32_t kScratch = 0;
inline constexpr uint32_t next_rptr(uint32_t ring) { return 256 + 4 * ring; }
inline constexpr uint32_t kCpRptr = 1024;
inline constexpr uint32_t kCp1Rptr = 1280;
inline constexpr uint32_t kCp2Rptr = 1536;
inline constexpr uint32_t kDma0Rptr = 1792;
inline constexpr uint32_t kIhWptr = 2048;
inline constexpr uint32_t kDma1Rptr = 2304;
inline constexpr uint32_t fence(uint32_t ring) { return 3072 + 4 * ring; }
inline constexpr uint32_t kCikCompute1Wptr = 3328;
inline constexpr uint32_t kCikCompute2Wptr = 3584;
inline constexpr uint32_t kDma0Test = 3588;
inline constexpr uint32_t kDma1Test = 3592;
// The read-pointer slot of a ring, or false for rings without one (UVD, VCE).
bool rptr_offset(RingIndex ring, uint32_t* offset);
// A dword of the page (little-endian, as the chip writes it). False outside the page.
[[nodiscard]] bool read(ConstByteView page, uint32_t offset, uint32_t* value);
}  // namespace writeback

// The family part of a ring.
class IAmdRadeonRingHardware {
 public:
  virtual uint32_t read_rptr() = 0;                 // from the write-back mirror where there is one, else the register
  virtual void write_wptr(uint32_t wptr) = 0;       // the register or doorbell (and the read-back where the family needs it)
  // HDP flush, by packet (emitted into the ring before the padding) or by register (after the barrier). Neither: the family has none.
  virtual bool hdp_flush_by_packet() const { return false; }
  virtual void emit_hdp_flush(class AmdRadeonRing&) {}
  virtual void hdp_flush_register() {}

 protected:
  IAmdRadeonRingHardware() = default;
  ~IAmdRadeonRingHardware() = default;
};

enum class RingStatus : uint8_t { Ok, NoRoom, TooBig, NotReady, Overrun };

class AmdRadeonRing {
 public:
  explicit AmdRadeonRing(IAmdRadeonRingHardware& hardware) : hardware_(hardware) {}

  // `words`: the ring buffer as the CPU sees it (power-of-two word count, at least 16); `nop` the family no-op word; `align_words` the
  // family alignment of a submission (a power of two, at most the ring size).
  [[nodiscard]] bool init(ArrayView<uint32_t> words, uint32_t nop, uint32_t align_words);
  bool ready() const { return !buffer_.empty(); }
  uint32_t size_words() const { return static_cast<uint32_t>(buffer_.size()); }
  uint32_t mask() const { return size_words() - 1; }
  uint32_t wptr() const { return wptr_; }
  // The word at ring position `index` (taken modulo the ring size), for the ring backup of a GPU reset (7.5). 0 before init().
  uint32_t word_at(uint32_t index) const { return ready() ? buffer_[index & mask()] : 0; }

  // Free words for a read pointer: (rptr + size - wptr) & mask, 0 meaning empty (all words free).
  uint32_t free_words(uint32_t rptr) const;
  // Reserves `words` (rounded up to the alignment) after reading the read pointer once. NoRoom: the caller waits for the next fence of the
  // ring and tries again; TooBig: the request can never fit.
  [[nodiscard]] RingStatus try_allocate(uint32_t words);
  // Emits one word inside the allocation. Writing past it is refused (counted in overruns()), so a family packet bug cannot overwrite
  // words the chip has not read yet.
  void write(uint32_t word);
  uint32_t remaining() const { return allocated_; }
  // Pads with no-ops to the alignment, barrier, HDP flush as the family does it, then the write pointer.
  void commit(bool hdp_flush);
  // Gives back an allocation that was not committed.
  void undo();
  // Moves the software write pointer to `wptr` (the value a block's start sequence read back from the chip, 13.1 step 11, or the
  // pointer kept over a suspend). False while words are allocated and not committed, or before init().
  [[nodiscard]] bool restart_at(uint32_t wptr);
  uint32_t overruns() const { return overruns_; }

  // 10.1 lockup test: feeds the read pointer seen at `now_us`; true if it has not moved for `timeout_us` while `fences_outstanding`.
  bool lockup_check(uint32_t rptr, uint64_t now_us, uint64_t timeout_us, bool fences_outstanding);
  void lockup_reset(uint32_t rptr, uint64_t now_us);

 private:
  IAmdRadeonRingHardware& hardware_;
  ArrayView<uint32_t> buffer_;
  uint32_t nop_ = 0;
  uint32_t align_mask_ = 0;
  uint32_t wptr_ = 0;
  uint32_t wptr_old_ = 0;
  uint32_t allocated_ = 0;
  uint32_t overruns_ = 0;
  uint32_t last_rptr_ = 0;
  uint64_t last_activity_us_ = 0;
};

// A fence of one ring: its sequence number (0: no fence) on that ring. Numbers of different rings are not comparable.
struct RingFence {
  uint64_t seq = 0;
  RingIndex ring = RingIndex::Gfx;
  bool valid() const { return seq != 0; }
};
// Asks whether a fence has signalled (the fence rings of the device answer it).
class IAmdRadeonFenceQuery {
 public:
  virtual bool fence_signalled(const RingFence& fence) = 0;

 protected:
  IAmdRadeonFenceQuery() = default;
  ~IAmdRadeonFenceQuery() = default;
};

// 10.3: the 64-bit number for a 32-bit fence value, given the last known complete number and the last emitted one.
uint64_t extend_fence(uint32_t value, uint64_t last_known, uint64_t last_emitted);

enum class FenceWait : uint8_t { Done, TimedOut, Deadlock };

// The sequence numbers of one ring on a FenceTimeline. The completion path calls process() with the value of the ring's fence slot
// (the write-back event slot, or a scratch register or its mirror); waiters use wait().
class AmdRadeonFenceRing {
 public:
  // A function that reads the fence slot now, and one that tells whether the ring is locked up (10.1); both run in thread context.
  class ISource {
   public:
    virtual uint32_t read_fence_slot() = 0;
    virtual bool locked_up() = 0;

   protected:
    ISource() = default;
    ~ISource() = default;
  };

  explicit AmdRadeonFenceRing(ISource& source) : source_(source) {}

  // The number the next fence packet carries (never 0).
  uint64_t next() { return timeline_.create(); }
  uint64_t last_emitted() const { return timeline_.last_created(); }
  uint64_t last_complete() const { return timeline_.last_signalled(); }
  // Reads the slot and signals everything up to its number. Returns that number.
  uint64_t process();
  // Waits for `fence`; every `check_us` (half a second, 10.3) the slot is read again in case an interrupt was lost, and the ring's lockup
  // test is asked: a locked-up ring with the fence still outstanding answers Deadlock (and needs_reset() turns true).
  [[nodiscard]] FenceWait wait(uint64_t fence, uint64_t timeout_us, uint64_t check_us = 500'000);
  bool needs_reset() const { return __atomic_load_n(&needs_reset_, __ATOMIC_ACQUIRE); }
  // After the reset of 7.5: every emitted fence is signalled as failed, so all waiters wake.
  void force_complete_failed();
  void clear_reset() { __atomic_store_n(&needs_reset_, false, __ATOMIC_RELEASE); }

 private:
  ISource& source_;
  kernel::Mutex process_lock_;
  driver::FenceTimeline timeline_;
  bool needs_reset_ = false;
};

}  // namespace hardware::amd_radeon
