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

// One ring of a Gen4/G4X/Ironlake device as the submission path uses it (docs/Hardware/Intel/Gen4Gen5.md 10.3, 10.4, 10.6, 14.3):
//
//  - space and wrap through the library's IntelMemRing (MI_NOOP fill at the end, TAIL qword aligned, one cache line kept between TAIL
//    and HEAD, no command across the wrap, 4 KiB to 2 MiB); free space from the driver's own record of HEAD (the end of the last retired
//    request), the HEAD register read only when that is not enough;
//  - a request (10.4, through emit_request) gets the next sequence number; its end in the ring is recorded so that retiring it moves
//    the software HEAD;
//  - completion: status page dword 0x40 compared wrap-safe with the request's number (10.4); waiting (14.3): compare, unmask the
//    ring's user interrupt, compare again, then sleep in steps through the ITimeSource, polling the device's interrupt routine through
//    the pump when no line is attached;
//  - hang check (10.6): a ring with outstanding requests whose ACTHD did not change and whose sequence did not advance between two
//    checks is hung; a ring stuck in MI_WAIT_FOR_EVENT (CTL bit 11) is released instead;
//  - recovery after the device reset (10.6, 15.1): HEAD set past the guilty request (the oldest outstanding one), its number written to
//    the status page so that its waiters finish, the number remembered as failed, the ring brought up again with the reset-path clear,
//    the requests behind it left to run. The caller marks the guilty context's image invalid (it gets the context tag back).
//
// Threads: submit(), retire(), check_hang() and recover() are the submission path's (one owner, serialized by the device). completed(),
// passed(), failed() and wait() may run in any thread at the same time: they read the status page and the failed list with atomics only.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen4 {

// Runs the device's interrupt routine (and its deferred half) while a waiter polls: needed when no interrupt line is attached or no
// thread can be started.
class IIntelGen4Pump {
 public:
  virtual void pump() = 0;

 protected:
  ~IIntelGen4Pump() = default;
};

enum class HangVerdict : uint8_t {
  Idle,               // nothing outstanding
  Progress,           // ACTHD or the sequence moved since the last check (or this is the first check)
  RingWaitReleased,   // the ring was stuck in MI_WAIT_FOR_EVENT and was released (no reset needed)
  Hung,               // reset the device, then recover()
};

struct RecoveryResult {
  bool had_guilty = false;
  uint32_t guilty_sequence = 0;
  uint32_t guilty_context = 0;   // the tag submit() was given: mark that context's image invalid (10.5)
  uint32_t requeued = 0;         // requests behind the guilty one that the restarted ring will run
};

class IntelGen4Submission {
 public:
  static constexpr uint32_t kMaxPending = 64;
  static constexpr uint32_t kStatusDwords = 1024;
  static constexpr uint32_t kSequenceDword = kStatusSequenceOffset / 4;   // 0x40
  static constexpr uint64_t kWaitStepUs = 100;
  static constexpr uint32_t kRememberedFailures = 8;

  IntelGen4Submission(IntelGen4Mmio& mmio, IntelGen4Engine& engine, GenIndex gen);
  IntelGen4Submission(const IntelGen4Submission&) = delete;
  IntelGen4Submission& operator=(const IntelGen4Submission&) = delete;

  // `ring`: the CPU view of the ring memory (4 KiB to 2 MiB, power of two pages), `ring_ggtt` its GGTT address; `status`: the CPU view
  // of the status page (4 KiB) and `status_address` what the engine is given (965: physical, G4X/ILK: GGTT, see EngineStart). Sequence
  // numbers start after `first_sequence - 1` (the status page is set to it). BadArgument for buffers against the document.
  [[nodiscard]] MemStatus init(ArrayView<uint32_t> ring, uint64_t ring_ggtt, ArrayView<uint32_t> status, uint64_t status_address,
                               const intel_mem::IntelMemDevice& device, uint32_t first_sequence = 1);
  // 7.3 with the ring's current HEAD and TAIL (an empty ring at start-up, the requests left after a recovery or resume).
  [[nodiscard]] MemStatus start(bool reset_path);

  // 10.4: emits `request` (its sequence field is replaced by the next number) and writes TAIL. NoSpace when the ring (or the table of
  // outstanding requests) stays full after retiring and reading HEAD: wait for a request and try again. BadArgument for a request
  // against the document. Nothing is left in the ring on failure.
  [[nodiscard]] MemStatus submit(Request request, uint32_t context_tag, uint32_t* sequence);

  // Retires the requests the status page shows completed: the software HEAD moves to the end of the last one.
  void retire();
  uint32_t outstanding() const { return count_; }

  uint32_t completed() const;                    // status page dword 0x40
  bool passed(uint32_t sequence) const { return sequence_passed(completed(), sequence); }
  // Whether `sequence` was abandoned by a recovery (one of the last kRememberedFailures guilty requests).
  bool failed(uint32_t sequence) const;
  uint32_t last_submitted() const { return __atomic_load_n(&next_sequence_, __ATOMIC_ACQUIRE) - 1; }

  // 14.3. `interrupts` may be null (pure polling); `pump` may be null (an interrupt line and a thread deliver). Ok when the request
  // completed (`*failed` says whether it was abandoned by a recovery), Timeout after `timeout_us`, BadArgument for a sequence never
  // submitted.
  [[nodiscard]] MemStatus wait(uint32_t sequence, uint64_t timeout_us, IntelGen4Interrupts* interrupts, IIntelGen4Pump* pump,
                               bool* failed);

  // 10.6: one periodic check (the caller's interval, e.g. 1.5 s).
  [[nodiscard]] MemStatus check_hang(HangVerdict* verdict);
  // After the device reset (IntelGen4Reset) and the workarounds: 10.6 "set HEAD past the guilty request" and 7.3 with the reset path.
  [[nodiscard]] MemStatus recover(RecoveryResult* result);
  // Suspend (7.6): the ring is stopped; the requests must have been waited for (BadArgument otherwise: nothing is stopped).
  [[nodiscard]] MemStatus suspend();

  // Section 6: the GMCH buffers CPU writes to graphics memory, so the ring's new commands (whose CPU cache lines the ring writes back on
  // commit) are followed by a chipset flush before TAIL is written. Null (the default): no flush (a test without the flush page).
  void set_chipset_flush(intel_mem::IntelMemChipsetFlush* flush) { flush_ = flush; }
  // The status page is cacheable CPU memory the GPU writes. `invalidate` true: the cache line holding dword 0x40 is invalidated before
  // each read (for a page whose GPU writes are not known to be snooped: the 965's physical HWS_PGA page, see the status file).
  void set_status_invalidate(bool invalidate) { status_invalidate_ = invalidate; }

  intel_mem::IntelMemRing& ring() { return ring_; }
  IntelGen4Engine& engine() { return engine_; }

 private:
  struct Pending {
    uint32_t sequence = 0;
    uint32_t end = 0;           // ring offset after the request (the software HEAD once it retired)
    uint32_t context = 0;
  };
  void write_status_sequence(uint32_t sequence);
  [[nodiscard]] MemStatus reserve(uint32_t dwords, IntelMemCommandWriter* writer);
  void remember_failure(uint32_t sequence);
  Pending& slot(uint32_t index) { return pending_[(first_ + index) % kMaxPending]; }

  IntelGen4Mmio& mmio_;
  IntelGen4Engine& engine_;
  GenIndex gen_;
  intel_mem::IntelMemRing ring_;
  ArrayView<uint32_t> status_;
  uint64_t status_address_ = 0;
  bool ready_ = false;
  bool status_invalidate_ = false;
  intel_mem::IntelMemChipsetFlush* flush_ = nullptr;
  uint32_t next_sequence_ = 1;
  Pending pending_[kMaxPending];
  uint32_t first_ = 0;
  uint32_t count_ = 0;
  uint32_t failures_[kRememberedFailures] = {};
  uint32_t failure_next_ = 0;
  // Hang check samples.
  bool sampled_ = false;
  uint32_t last_acthd_ = 0;
  uint32_t last_completed_ = 0;
};

}  // namespace hardware::intel_gen4
