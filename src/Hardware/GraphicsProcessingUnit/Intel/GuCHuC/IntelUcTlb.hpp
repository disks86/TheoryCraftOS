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

// TLB invalidation with the GuC (docs/Hardware/Intel/GuCHuC.md 9, 9.1):
//   - before CT and submission are up, the GuC's own GGTT TLB is flushed by MMIO (GUC_TLB_INV_CR on Gen12 .. Xe-HPG, the PVC_GUC_TLB_INV_DESC
//     pair on PVC and Xe2+);
//   - afterwards every invalidation is a TLB_INVALIDATION(_ALL) request carrying a host sequence number, completed by TLB_INVALIDATION_DONE
//     (and PAGE_RECLAMATION / PAGE_RECLAMATION_DONE where the hardware assists page reclaim). Done events complete in order: a done seqno
//     completes every request sent before it.
// Ranges are normalised to the power-of-two, size-aligned shape the hardware takes (9.1 steps 1-4).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// --- MMIO (9)
enum class UcTlbMmio : uint8_t { Done, NotAvailable };
// Flushes the GuC's own GGTT TLB by MMIO. NotAvailable below Gen12 (the document gives no register there).
UcTlbMmio uc_guc_tlb_invalidate_mmio(driver::IRegisterSpace& gt, const UcPlatform& p);

// --- Operation word (9.1)
enum class UcTlbType : uint8_t { Full = 0, PageSelective = 1, PageSelectiveContext = 2, Guc = 3 };
inline constexpr uint32_t kUcTlbModeHeavy = 0, kUcTlbModeLite = 1;
inline constexpr uint32_t kUcTlbFlushCache = 1u << 31;
constexpr uint32_t uc_tlb_op(UcTlbType type, bool flush_cache = true, uint32_t mode = kUcTlbModeHeavy) {
  return static_cast<uint32_t>(type) | (mode << 8) | (flush_cache ? kUcTlbFlushCache : 0u);
}

inline constexpr uint32_t kUcTlbSeqnoInvalid = 0x100000;   // also the seqno space: 1 .. 0xFFFFF
inline constexpr uint32_t kUcTlbDoneCredit = 3;
inline constexpr uint64_t kUcTlbMinRange = 4096;
inline constexpr uint64_t kUcTlbMaxRange = uint64_t{1} << 63;
inline constexpr uint32_t kUcTlbContextFullThreshold = 8;   // per-context form: 8 or more contexts -> one full invalidation

// The normalised range of 9.1: false when it cannot be expressed (zero or reversed range, longer than 2^63): use a full invalidation.
struct UcTlbRange {
  uint64_t start = 0, length = 0;
  uint32_t size_code() const { return static_cast<uint32_t>(__builtin_ctzll(length)) - 12; }   // log2(length) - 12
};
[[nodiscard]] bool uc_tlb_normalize(uint64_t start, uint64_t end, UcTlbRange* out);

class IUcTlbListener {
 public:
  // The request that returned `cookie` completed (its done event, or a later one, arrived), or was cancelled (nothing to invalidate).
  virtual void on_tlb_done(uint64_t cookie, bool cancelled) = 0;

 protected:
  ~IUcTlbListener() = default;
};

enum class UcTlbStatus : uint8_t { Ok, Cancelled, Transport, TooManyPending, BadArgument };

struct UcTlbFeatures {
  bool range = true;                 // the device takes range invalidations (else: full)
  bool page_reclaim_assist = false;  // the hardware assists page reclaim (PAGE_RECLAMATION, submission 1.14.0 and later)
};

class UcTlbInvalidator {
 public:
  static constexpr uint32_t kMaxPending = 64;

  UcTlbInvalidator(UcCtChannel& ct, driver::ITimeSource& time, const UcVersion& submission, const UcTlbFeatures& features);
  void set_listener(IUcTlbListener* listener) { listener_ = listener; }

  // Each returns Ok with the request in flight (`cookie` is reported to the listener when it completes).
  [[nodiscard]] UcTlbStatus invalidate_all(uint64_t cookie);                 // TLB_INVALIDATION_ALL: everything on every engine
  [[nodiscard]] UcTlbStatus invalidate_ggtt(uint64_t cookie, bool guc_only);   // type 3 (GuC's view) or full
  // One address space's range (type 1); a full invalidation when ranges are unavailable or the range is too long.
  [[nodiscard]] UcTlbStatus invalidate_range(uint64_t cookie, uint32_t asid, uint64_t start, uint64_t end);
  // The per-context form (type 2): one message per registered context of the address space, only the last with the real seqno. 8 or more
  // contexts: one full invalidation. None: Cancelled when nothing is in flight (the listener is told at once), else a GuC-view GGTT
  // invalidation carries the seqno so that done events stay in order.
  [[nodiscard]] UcTlbStatus invalidate_range_contexts(uint64_t cookie, ArrayView<const uint32_t> guc_ids, uint64_t start, uint64_t end);
  // A range invalidation followed by PAGE_RECLAMATION with the page-reclaim list at `prl_ggtt` (9.1); without assist (or before submission
  // 1.14.0) a plain range invalidation.
  [[nodiscard]] UcTlbStatus invalidate_range_reclaim(uint64_t cookie, uint32_t asid, uint64_t start, uint64_t end, uint64_t prl_ggtt);

  // TLB_INVALIDATION_DONE / PAGE_RECLAMATION_DONE; false for other actions, or a malformed event (counted).
  bool handle_event(uint16_t action, ArrayView<const uint32_t> payload);
  // After a GT reset: every pending request is complete (the TLBs were reset with the GT).
  void reset();

  uint32_t pending() const;
  uint64_t bad_events() const;
  bool reclaim_supported() const { return reclaim_; }

 private:
  struct Pending {
    uint32_t seqno;
    uint64_t cookie;
  };
  // Sends `count` messages (each `stride` dwords long, laid out in `messages`, the seqno in dword 1 of the last one) as one unit: the
  // earlier ones carry the invalid seqno, the last one a new seqno that completes `cookie`. `credit` is reserved for the last message.
  [[nodiscard]] UcTlbStatus send_tracked(uint64_t cookie, ArrayView<uint32_t> messages, ArrayView<const uint8_t> lengths, uint32_t credit);
  uint32_t next_seqno_locked();

  UcCtChannel& ct_;
  driver::ITimeSource& time_;
  const bool range_, reclaim_;
  IUcTlbListener* listener_ = nullptr;
  // The seqno and the pending ring. Held while a tracked request is written (UcCtWait::No), so that seqnos reach the GuC in order; never
  // while waiting for space (the waiter drains the G2H ring, which calls handle_event()).
  mutable kernel::Mutex mutex_;
  uint32_t seqno_ = 0;
  Pending pending_[kMaxPending] = {};
  uint32_t head_ = 0, count_ = 0;
  uint64_t bad_events_ = 0;
};

}  // namespace hardware::intel_uc
