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

// TLB invalidation of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 9.4) through the GuC of each GT.
//
// The request words, the operation word, the range normalisation (power of two, aligned, the 16 MiB rule), the "no sequence number"
// value, the per-context form and page reclamation are built by the wave 1 GuC library (IntelUc's UcTlbInvalidator, GuCHuC.md 9.1),
// which this unit's host test checks against 9.4 word by word. This class ties one invalidator to the CT channel of each GT and adds
// what 9.4 asks of the driver around it:
//   - a ticket per request (its place in the GT's order) and a wait for its "done" message, draining the G2H ring itself so that it
//     also completes when the device has no interrupt line;
//   - the GuC-TLB request after GGTT changes (IXe2GucTlb for IntelXe2Ggtt), which falls back to the MMIO path of 9.2 while the GuC
//     transport is not running;
//   - 15.4 step 1: before a GT reset every outstanding invalidation is marked done (the reset empties the TLBs), and no request is
//     accepted until the GuC runs again.
//
// Threading: requests and waits may come from any thread (never the CT receive path, which delivers the done messages: a wait there
// could never end). One mutex per GT keeps tickets in the order the sequence numbers reach the GuC; the completion path only touches
// atomics, so it never waits for a sender.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Ggtt.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

// The wait for a done message. 9.4 derives the time-out from the transport's queue depth without giving a value; the unit waits one
// second by default (see the status file) and lets the caller choose.
inline constexpr uint64_t kTlbDoneTimeoutUs = 1'000'000;
inline constexpr uint64_t kTlbWaitFirstStepUs = 10;
inline constexpr uint64_t kTlbWaitMaxStepUs = 1'000;

enum class TlbStatus : uint8_t {
  Ok,
  NotRunning,      // the GT's GuC transport is not running (before the first load, during a reset or suspend)
  Transport,       // the CT channel refused the request or broke
  TooManyPending,  // the GuC did not complete older requests in time to make room
  BadArgument,
  TimedOut,        // wait(): no done message within the time-out
};
const char* tlb_status_name(TlbStatus status);

struct TlbTicket {
  TlbStatus status = TlbStatus::NotRunning;
  uint64_t ticket = 0;   // 1, 2, ... per GT, in the order the GuC received them; 0 when status is not Ok
};

class IntelXe2Tlb final : public IXe2GucTlb {
 public:
  explicit IntelXe2Tlb(driver::ITimeSource& time) : time_(time) {}
  IntelXe2Tlb(const IntelXe2Tlb&) = delete;
  IntelXe2Tlb& operator=(const IntelXe2Tlb&) = delete;

  // The GT's GuC is running with this CT channel (after every load that reached Running). The invalidator is made at the first call
  // and kept: the channel object lives as long as the GT. `features.range` is false on a part without range invalidation.
  void start(Gt gt, intel_uc::UcCtChannel& ct, const intel_uc::UcVersion& submission, const intel_uc::UcTlbFeatures& features);
  // 15.4 step 1 (and suspend): no new requests; every outstanding one is complete (its waiters see Ok).
  void stop(Gt gt);
  bool running(Gt gt) const { return __atomic_load_n(&slots_[index(gt)].running, __ATOMIC_ACQUIRE); }

  // The requests of 9.4. Each returns the ticket to wait for.
  [[nodiscard]] TlbTicket invalidate_guc(Gt gt);    // the GuC's own TLB (after GGTT changes)
  [[nodiscard]] TlbTicket invalidate_full(Gt gt);   // type 0 with action 0x7000
  [[nodiscard]] TlbTicket invalidate_all(Gt gt);    // action 0x7002: everything on every engine
  // One address space's range (type 1), or a full invalidation where 9.4 says so.
  [[nodiscard]] TlbTicket invalidate_range(Gt gt, uint32_t asid, uint64_t start, uint64_t end);
  // The range with the page-reclaim list of 9.4.1 at `prl_ggtt` (Nova Lake P with hardware assist; a plain range request elsewhere).
  [[nodiscard]] TlbTicket invalidate_range_reclaim(Gt gt, uint32_t asid, uint64_t start, uint64_t end, uint64_t prl_ggtt);
  // The per-context form (type 2) for the exec queues of an address space on this GT, by their GuC context IDs.
  [[nodiscard]] TlbTicket invalidate_range_contexts(Gt gt, ArrayView<const uint32_t> guc_ids, uint64_t start, uint64_t end);

  // Waits until the ticket's done message (or a later one) has arrived, or the GT was stopped. Drains the G2H ring while it waits.
  [[nodiscard]] TlbStatus wait(Gt gt, uint64_t ticket, uint64_t timeout_us = kTlbDoneTimeoutUs);
  bool done(Gt gt, uint64_t ticket) const { return ticket <= __atomic_load_n(&slots_[index(gt)].completed, __ATOMIC_ACQUIRE); }

  // TLB_INVALIDATION_DONE and PAGE_RECLAMATION_DONE from the GT's CT receive path; false for any other action.
  bool handle_event(Gt gt, uint16_t action, ArrayView<const uint32_t> payload);

  // IXe2GucTlb (9.2): the GuC-TLB request and its wait. False when the transport is not running or the request failed, so that the
  // GGTT uses the MMIO path.
  [[nodiscard]] bool invalidate_guc_tlb(Gt gt) override;

  uint64_t issued(Gt gt) const { return __atomic_load_n(&slots_[index(gt)].issued, __ATOMIC_ACQUIRE); }
  uint64_t timeouts() const { return __atomic_load_n(&timeouts_, __ATOMIC_RELAXED); }
  // The invalidator of a GT (for tests and statistics); null before start().
  const intel_uc::UcTlbInvalidator* invalidator(Gt gt) const;

 private:
  enum class Kind : uint8_t { Guc, Full, All, Range, Reclaim, Contexts };
  struct Request {
    Kind kind = Kind::Full;
    uint32_t asid = 0;
    uint64_t start = 0, end = 0, prl = 0;
    ArrayView<const uint32_t> ids;
  };
  // Completion of one GT: tickets complete in order, so the highest completed ticket says it all.
  struct Listener final : intel_uc::IUcTlbListener {
    uint64_t* completed = nullptr;
    void on_tlb_done(uint64_t cookie, bool cancelled) override;
  };
  struct Slot {
    kernel::Mutex mutex;   // ticket order = seqno order; also guards making the invalidator
    Optional<intel_uc::UcTlbInvalidator> invalidator;
    intel_uc::UcCtChannel* ct = nullptr;
    Listener listener;
    bool made = false;     // the invalidator exists (set once, after it is made)
    bool running = false;
    uint64_t issued = 0;
    uint64_t completed = 0;
  };

  static uint32_t index(Gt gt) { return gt == Gt::Media ? 1u : 0u; }
  [[nodiscard]] TlbTicket send(Gt gt, const Request& request);

  driver::ITimeSource& time_;
  Slot slots_[2];
  uint64_t timeouts_ = 0;
};

}  // namespace hardware::intel_xe2
