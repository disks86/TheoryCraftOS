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

// Kernel rings of an amdgpu-generation device (docs/Hardware/AMD/AmdgpuCore.md 10.1, 10.2, 10.6): the write-back page set and its slot
// allocator, the per-type ring defaults (size, padding, jobs in flight, IBs per job), the ring itself (reservation, padding with the
// engine's NOP, commit through the write-pointer shadow and the doorbell or the write-pointer registers, the read pointer the engine
// writes back), and the fence sequence of a ring with its 2 * hw_submissions slots, wrap-around and the job timeouts.
//
// Locking: a ring is written by one submitter at a time; begin()/commit() are serialized by the ring's owner (the scheduler thread of the
// ring, or the KIQ's mutex). The write-back allocator is lock-free (an atomic bitmap) and may be used from any thread. The fence state is
// updated by process() from the ring's completion path and read with atomics anywhere.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// 10.1 "Commit: write memory barrier, then publish the write pointer": the ring words (ordinary, cached GART memory) must be visible to
// the device before the doorbell or register write (device memory) that tells it to read them.
inline void ring_write_barrier() {
#if defined(__x86_64__)
  __builtin_ia32_sfence();
#elif defined(__aarch64__)
  __asm__ volatile("dsb st" ::: "memory");
#elif defined(__riscv)
  __asm__ volatile("fence w, o" ::: "memory");
#elif defined(__loongarch__)
  __asm__ volatile("dbar 0" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// No register (an optional register that the part does not have).
inline constexpr uint32_t kNoRegister = 0xFFFFFFFFu;


// 10.2: 1024 slots of 8 dwords in one GART page set. A slot is named by its dword offset (slot index << 3).
class AmdCoreWriteback {
 public:
  static constexpr uint32_t kSlots = 1024;
  static constexpr uint32_t kSlotWords = 8;
  static constexpr uint32_t kWords = kSlots * kSlotWords;   // 32 KiB

  // `memory` is the CPU view of the page set (at least kWords words), `gpu_address` its GPU (GART) address.
  AmdCoreWriteback(ArrayView<uint32_t> memory, uint64_t gpu_address);
  AmdCoreWriteback(const AmdCoreWriteback&) = delete;
  AmdCoreWriteback& operator=(const AmdCoreWriteback&) = delete;

  bool valid() const { return valid_; }
  // A free slot's dword offset, or absent when all 1024 are taken (lowest free slot first).
  [[nodiscard]] Optional<uint32_t> allocate();
  // Gives a slot back (its offset as allocate() returned it); an offset that is not an allocated slot is ignored.
  void free(uint32_t offset);
  uint32_t used() const;

  uint64_t gpu_address(uint32_t offset) const { return gpu_ + 4ull * offset; }
  // The engine writes these words; the CPU reads them with acquire ordering. Out-of-range offsets read 0 and are not written.
  uint32_t read(uint32_t offset) const;
  uint64_t read64(uint32_t offset) const;   // low word at offset, high at offset + 1
  void write(uint32_t offset, uint32_t value);
  void write64(uint32_t offset, uint64_t value);

 private:
  ArrayView<uint32_t> memory_;
  uint64_t gpu_ = 0;
  bool valid_ = false;
  uint64_t bitmap_[kSlots / 64] = {};
};

enum class RingType : uint8_t { kGfx, kCompute, kKiq, kSdma, kSdmaPage, kMes, kVideo, kJpeg };
enum class RingPadding : uint8_t {
  kPm4,    // one-word type-3 NOPs with count 0x3FFF
  kSdma,   // one SDMA NOP packet whose count is the words that follow
  kZero,   // MES: NOP is 0
};
// 10.1 per ring type. align_words 0: the document gives no padding granule for the type (video and JPEG rings: the engine's document).
struct RingDefaults {
  uint32_t align_words;
  uint32_t hw_submissions;
  uint32_t max_ibs;
  RingPadding padding;
  bool pointers_in_bytes;   // SDMA
};
RingDefaults ring_defaults(RingType type);
// 10.1: roundup_pow2(max_dw_per_submission * 4 * hw_submissions) bytes, in words. Absent on zero or overflow (above 2^31 bytes).
[[nodiscard]] Optional<uint32_t> ring_size_words(uint32_t max_dw_per_submission, uint32_t hw_submissions);

struct RingConfig {
  RingType type = RingType::kGfx;
  uint32_t align_words = 0;          // 0: the type's default
  bool wptr_64 = false;              // 64-bit write pointer (GC 10 and later GFX/compute, SDMA 4 and later)
  bool use_doorbell = false;
  uint32_t doorbell_slot = 0;        // 32-bit slot index in the doorbell BAR (4.4)
  bool doorbell_64 = false;          // the doorbell takes a 64-bit write
  uint32_t wptr_reg = 0xFFFFFFFFu;   // without a doorbell: the write-pointer register (dword index), and its high half (0xFFFFFFFF: none)
  uint32_t wptr_hi_reg = 0xFFFFFFFFu;
};

enum class RingError : uint8_t { kNone, kBadConfig, kNoWriteback, kNoRoom, kNotReady };

class AmdCoreRing {
 public:
  // `words` is the CPU view of the ring (a power of two of words, page aligned in GART at `gpu_address`). `doorbells` is the doorbell BAR
  // (null when the ring uses registers).
  AmdCoreRing(const RingConfig& config, ArrayView<uint32_t> words, uint64_t gpu_address, AmdCoreWriteback& writeback, AmdCoreMmio& mmio,
              driver::IRegisterSpace* doorbells);
  ~AmdCoreRing();
  AmdCoreRing(const AmdCoreRing&) = delete;
  AmdCoreRing& operator=(const AmdCoreRing&) = delete;

  // Takes the write-back slots (read pointer, write-pointer shadow, fence, trailing fence, conditional execute = 1), zeroes the pointers.
  [[nodiscard]] RingError init();
  bool ready() const { return ready_; }
  void set_ready(bool ready) { ready_ = ready; }   // a failed ring test marks the ring not ready (10.10)

  RingType type() const { return config_.type; }
  const RingConfig& config() const { return config_; }
  uint32_t size_words() const { return mask_ + 1; }
  uint32_t align_words() const { return align_; }
  ArrayView<uint32_t> words() const { return words_; }
  uint64_t gpu_address() const { return gpu_; }

  // The monotonic write pointer in words (published or not), and its position in the ring.
  uint64_t write_pointer() const { return wptr_; }
  uint32_t position() const { return static_cast<uint32_t>(wptr_) & mask_; }
  // The read pointer the engine wrote back, as a ring position in words.
  uint32_t read_position() const;
  // Words free between the write and read positions (one word stays empty so that full and empty differ).
  uint32_t free_words() const;

  // Reserves room for `words` plus the padding that commit() adds; `start` gets the ring position to write from.
  [[nodiscard]] RingError begin(uint32_t words, uint32_t* start);
  // `written` words were written from the start of the reservation: pads to the alignment with the engine's NOP, then publishes.
  void commit(uint32_t written);
  // Drops the reservation; nothing is published.
  void undo() { reserved_ = 0; }
  // Publishes the current write pointer again (after a reset or resume).
  void publish();

  // The write-back slots (dword offsets) and their GPU addresses.
  uint32_t rptr_slot() const { return rptr_; }
  uint32_t wptr_slot() const { return wptr_slot_; }
  uint32_t fence_slot() const { return fence_; }
  uint32_t trail_slot() const { return trail_; }
  uint32_t cond_exec_slot() const { return cond_exec_; }
  uint64_t slot_address(uint32_t slot) const { return writeback_.gpu_address(slot); }
  AmdCoreWriteback& writeback() const { return writeback_; }

 private:
  void pad(uint32_t at, uint32_t words);
  void release_slots();

  RingConfig config_;
  ArrayView<uint32_t> words_;
  uint64_t gpu_ = 0;
  AmdCoreWriteback& writeback_;
  AmdCoreMmio& mmio_;
  driver::IRegisterSpace* doorbells_;
  RingDefaults defaults_;
  uint32_t mask_ = 0, align_ = 0;
  uint64_t wptr_ = 0;
  uint32_t reserved_ = 0;
  uint32_t rptr_ = kNoSlot, wptr_slot_ = kNoSlot, fence_ = kNoSlot, trail_ = kNoSlot, cond_exec_ = kNoSlot;
  bool valid_ = false, ready_ = false;
  static constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
};

// 10.6 job time-outs per engine type in milliseconds: 0 keeps the default (2000 ms), a negative value disables it (result absent).
struct JobTimeouts {
  int32_t gfx_ms = 0, compute_ms = 0, sdma_ms = 0, video_ms = 0;
};
inline constexpr uint32_t kDefaultJobTimeoutMs = 2000;
inline constexpr uint32_t kFenceFallbackPollMs = 500;
[[nodiscard]] Optional<uint32_t> job_timeout_ms(const JobTimeouts& timeouts, RingType type);

// 10.6: the fence sequence of one ring. Sequence numbers are 64-bit here; the engine writes their low 32 bits to the ring's fence slot.
// At most 2 * hw_submissions jobs are in flight (the slot of `seq & (2 * hw_submissions - 1)` must be free again).
class AmdCoreFences {
 public:
  // `hw_submissions` must be a power of two (the defaults are).
  AmdCoreFences(AmdCoreWriteback& writeback, uint32_t fence_slot, uint32_t hw_submissions, driver::ITimeSource& time);
  bool valid() const { return slots_ != 0; }

  // The next sequence number for a job, or absent when its slot is still held by an unfinished job (the caller waits and retries).
  [[nodiscard]] Optional<uint64_t> next();
  // Reads the fence slot and signals every job up to the value found (the end-of-pipe interrupt's thread half, or the 500 ms timer).
  // Returns the last signalled sequence number.
  uint64_t process();
  bool signalled(uint64_t sequence) const { return timeline_.finished(sequence); }
  uint64_t last_emitted() const { return timeline_.last_created(); }
  uint64_t last_signalled() const { return timeline_.last_signalled(); }
  // Marks every emitted job as finished and failed (recovery, 15.2).
  void force_completion();
  // Waits for a sequence number, reading the fence slot every `poll_us` through the time source (so it works without interrupts).
  [[nodiscard]] driver::FenceStatus wait(uint64_t sequence, uint64_t timeout_us, uint64_t poll_us = 10);
  uint32_t slots() const { return slots_; }

 private:
  AmdCoreWriteback& writeback_;
  uint32_t slot_ = 0;
  uint32_t slots_ = 0;
  driver::ITimeSource& time_;
  driver::FenceTimeline timeline_;   // created by the submitter, signalled by the completion path (on separate lines)
};

}  // namespace hardware::amd_core
