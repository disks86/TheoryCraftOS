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

// The render ring of Gen2/Gen3 (docs/Hardware/Intel/Gen3.md 10.2, 10.3, 16): the status page, ring start, stop and the idle test, the
// request (flush with the delaying stores, the i830/845G TLB workaround, batch start, breadcrumb, user interrupt), completion by sequence
// number, and waiting for ring space.
//
// The software bookkeeping of the ring (free space, the wrap with MI_NOOP, even dword counts, the i830 128-byte rule) is
// intel_mem::IntelMemRing, which implements the same rules of 10.2. Not synchronized: the submission path owns the engine (one writer);
// completed() and passed() only read the status page and may be called from anywhere.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

inline constexpr uint32_t kStatusScratchOffset = 0x200;   // 10.3: the scratch slot, dword index 0x80
inline constexpr uint32_t kStatusSeqnoOffset = 0x100;     // 10.3: the sequence number, dword index 0x40
inline constexpr uint32_t kTlbScratchBytes = 256 * 1024;  // 16: the i830/845G scratch area

enum class BatchPrivilege : uint8_t { User, Kernel };

struct BatchSubmit {
  uint64_t address = 0;        // GGTT address of the batch
  uint32_t bytes = 0;          // its length (ends in MI_BATCH_BUFFER_END, even dword count)
  BatchPrivilege privilege = BatchPrivilege::User;
  bool invalidate = true;      // MI_FLUSH bit 0 before the batch (10.3 step 1.1)
  bool pinned = true;          // i830/845G: the batch stays at its address; otherwise it is copied into the scratch area (16)
};

// The dword counts of 10.3, for ring-space checks.
inline constexpr uint32_t kFlushDwords = 1 + 12 * 4 + 1;
inline constexpr uint32_t kBatchStartDwords = 2;
inline constexpr uint32_t kBreadcrumbDwords = 1 + 16 * 3 + 8 * 3 + 1;
inline constexpr uint32_t kTlbEvictDwords = 6;
inline constexpr uint32_t kTlbCopyDwords = 8;

class IntelGen3Engine {
 public:
  static constexpr uint64_t kStopHeadTimeoutUs = 20'000;   // 10.2 start step 1
  static constexpr uint64_t kHeadTimeoutUs = 50'000;       // step 5
  static constexpr uint64_t kValidTimeoutUs = 5'000;       // step 6
  static constexpr uint64_t kIdleBusyUs = 1'000;           // stop step 2: the busy-wait part
  static constexpr uint64_t kStopTimeoutUs = 100'000;      // stop step 2: the rest
  static constexpr uint64_t kPollUs = 10;                  // the poll interval (the document gives none)

  IntelGen3Engine(const Chip& chip, driver::IRegisterSpace& mmio, driver::ITimeSource& time) : chip_(chip), mmio_(mmio), time_(time) {}

  // `ring`: the CPU view of the ring (4 KiB to 2 MiB, whole pages), `ring_ggtt` where it is bound. `status`: the CPU view of the zeroed
  // status page and `status_address` its physical address (Gen2, 915, 945: below 4 GiB) or GGTT offset (G33, Pineview). On i830/845G
  // `tlb_scratch_ggtt` is the GGTT address of the permanently bound 256 KiB scratch area (16). BadArgument for a misplaced buffer.
  [[nodiscard]] Status init(ArrayView<uint32_t> ring, uint64_t ring_ggtt, ByteView status, uint64_t status_address, uint64_t tlb_scratch_ggtt = 0);

  // 10.2 start (also after reset and resume); the software ring restarts empty at offset 0 unless `keep_requests` (step 8: the queued
  // requests are handed to the hardware again from the software head). Timeout when HEAD does not clear, does not take the value or VALID
  // does not set; Dead for an all-ones device; Invalid when HEAD and TAIL differ after step 5.
  [[nodiscard]] Status start(bool keep_requests = false);
  // 10.2 stop (Gen3; Gen2 has no stop bit and returns Ok). Timeout if the ring neither went idle nor has HEAD equal to TAIL.
  [[nodiscard]] Status stop();
  // 10.2 idle test.
  bool idle();

  // The chipset flush (9.2) run before every TAIL write, so that the CPU's writes to the batch and the ring have left the GMCH's write
  // buffer when the streamer reads them. Null (the default): no flush (tests of the ring alone).
  void set_chipset_flush(IntelGen3ChipsetFlush* flush) { flush_ = flush; }

  // 10.3: emits one request for `batch` and hands it to the hardware. `*seqno` gets its sequence number. `written`: the CPU view of what
  // the caller wrote for the batch (cleaned to memory with the chipset flush). NoSpace when the ring is full (wait_for_space() first),
  // BadArgument for a batch the chip cannot run (unaligned, beyond 4 GiB, crossing a page on 865G, an unpinned batch larger than the
  // scratch area on i830/845G). A failed chipset flush returns its status and the request is not handed over; the engine then refuses
  // every later request (Dead) until start() runs again.
  [[nodiscard]] Status submit(const BatchSubmit& batch, uint32_t* seqno, ConstByteView written = {});
  // The dwords submit() needs for `batch` on this chip.
  uint32_t request_dwords(const BatchSubmit& batch) const;
  // Samples RING_HEAD until `dwords` fit, for up to `timeout_us`. Timeout if they never do, Dead for an all-ones device.
  [[nodiscard]] Status wait_for_space(uint32_t dwords, uint64_t timeout_us);

  // The sequence number the GPU last wrote (status page byte 0x100).
  uint32_t completed() const;
  // Whether request `seqno` is complete (wrap-safe signed difference).
  bool passed(uint32_t seqno) const { return static_cast<int32_t>(completed() - seqno) >= 0; }
  uint32_t last_submitted() const { return seqno_; }

  // Recovery after a reset (15.2: "restart the ring with HEAD = TAIL at the request after the guilty one"): the software head moves past
  // the first request that has not completed, so start(true) resumes with the next one. False when that request is no longer known (more
  // than kTracked requests outstanding): the ring is then emptied and every outstanding request is lost.
  [[nodiscard]] bool skip_guilty();
  static constexpr uint32_t kTracked = 64;

  // The HWS_PGA value (10.2 step 2): the page address in bits 31:12.
  uint32_t status_page_value() const { return static_cast<uint32_t>(status_address_ & 0xFFFFF000u); }
  const intel_mem::IntelMemRing& ring() const { return ring_; }

 private:
  [[nodiscard]] Status stop_ring_registers();
  [[nodiscard]] bool emit_request(intel_mem::IntelMemCommandWriter& w, const BatchSubmit& batch, uint32_t seqno);

  Chip chip_;
  driver::IRegisterSpace& mmio_;
  driver::ITimeSource& time_;
  intel_mem::IntelMemRing ring_;
  ByteView status_;
  uint64_t status_address_ = 0;
  uint64_t tlb_scratch_ = 0;
  IntelGen3ChipsetFlush* flush_ = nullptr;
  uint32_t seqno_ = 0;
  bool ready_ = false;
  bool broken_ = false;   // a chipset flush failed with a request committed but not handed over
  struct Span {
    uint32_t seqno = 0;
    uint32_t end = 0;   // the ring offset after the request
  };
  Span spans_[kTracked];
};

}  // namespace hardware::intel_gen3
