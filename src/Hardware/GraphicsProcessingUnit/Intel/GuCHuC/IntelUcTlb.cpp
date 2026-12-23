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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

namespace {

constexpr uint32_t fast(uint16_t action) { return hxg_request(HxgType::FastRequest, action); }
constexpr uint64_t align_down(uint64_t v, uint64_t a) { return v & ~(a - 1); }
// Rounds up to a multiple of a power of two; false when that leaves 64 bits.
bool align_up(uint64_t v, uint64_t a, uint64_t* out) {
  if (v > ~uint64_t{0} - (a - 1)) [[unlikely]] return false;
  *out = (v + a - 1) & ~(a - 1);
  return true;
}
uint64_t pow2_ceil(uint64_t v) { return v <= 1 ? 1 : uint64_t{1} << (64 - __builtin_clzll(v - 1)); }
// Seqnos are 20-bit and wrap: `a` was sent no later than `b` when it is less than half the space behind it.
bool seqno_not_after(uint32_t a, uint32_t b) { return ((b - a) & (kUcTlbSeqnoInvalid - 1)) < kUcTlbSeqnoInvalid / 2; }

}  // namespace

UcTlbMmio uc_guc_tlb_invalidate_mmio(driver::IRegisterSpace& gt, const UcPlatform& p) {
  if (uc_is_xe2_or_pvc(p)) {
    gt.write32(reg::kPvcGucTlbInvDesc1, reg::kPvcGucTlbInvDesc1_Invalidate.mask());
    gt.write32(reg::kPvcGucTlbInvDesc0, reg::kPvcGucTlbInvDesc0_Valid.mask());
    return UcTlbMmio::Done;
  }
  if (p.graphics_ip < 1200) return UcTlbMmio::NotAvailable;
  gt.write32(reg::kGucTlbInvCr, reg::kGucTlbInvCr_Invalidate.mask());
  return UcTlbMmio::Done;
}

bool uc_tlb_normalize(uint64_t start, uint64_t end, UcTlbRange* out) {
  if (end <= start || end - start > kUcTlbMaxRange) [[unlikely]] return false;
  const uint64_t original_start = start;
  // 1. At least one page, rounded up to a power of two.
  uint64_t length = end - start < kUcTlbMinRange ? kUcTlbMinRange : end - start;
  const uint64_t align = pow2_ceil(length);
  if (align > kUcTlbMaxRange) [[unlikely]] return false;
  // 2. Aligned start and end.
  start = align_down(start, align);
  if (!align_up(end, align, &end)) [[unlikely]] return false;
  length = align;
  // 3. Grow until one aligned block covers [start, end).
  while (length < end - start) {
    if (length >= kUcTlbMaxRange) [[unlikely]] return false;
    length <<= 1;
    start = align_down(original_start, length);
  }
  // 4. Between 2 MiB and 16 MiB the hardware takes only 16 MiB.
  if (length >= (uint64_t{2} << 20)) {
    if (length < (uint64_t{16} << 20)) length = uint64_t{16} << 20;
    start = align_down(original_start, length);
  }
  out->start = start;
  out->length = length;
  return true;
}

UcTlbInvalidator::UcTlbInvalidator(UcCtChannel& ct, driver::ITimeSource& time, const UcVersion& submission, const UcTlbFeatures& features)
    : ct_(ct), time_(time), range_(features.range), reclaim_(features.page_reclaim_assist && uc_version_at_least(submission, 1, 14)) {}

uint32_t UcTlbInvalidator::next_seqno_locked() {
  seqno_ = (seqno_ + 1) % kUcTlbSeqnoInvalid;
  if (seqno_ == 0) seqno_ = 1;
  return seqno_;
}

UcTlbStatus UcTlbInvalidator::send_tracked(uint64_t cookie, ArrayView<uint32_t> messages, ArrayView<const uint8_t> lengths, uint32_t credit) {
  if (lengths.empty()) [[unlikely]] return UcTlbStatus::BadArgument;
  uint64_t index = 0, offset = 0;
  uint64_t deadline = time_.now_us() + kCtSpaceTimeoutUs;
  for (;;) {
    UcCtStatus status = UcCtStatus::Ok;
    bool full = false;
    {
      kernel::ScopedMutex guard(mutex_);
      if (!ct_.enabled() || ct_.broken()) [[unlikely]] {
        status = UcCtStatus::NotEnabled;   // no done event will ever come
      } else if (count_ == kMaxPending) [[unlikely]] {
        full = true;
        status = UcCtStatus::NoSpace;
      } else {
        while (index < lengths.size()) {
          const ArrayView<uint32_t> message = messages.subview(offset, lengths[index]);
          const bool last = index + 1 == lengths.size();
          // Seqno in dword 1. The earlier messages of a group carry the invalid seqno; the last a new one.
          const uint32_t saved = seqno_;
          message[1] = last ? next_seqno_locked() : kUcTlbSeqnoInvalid;
          status = ct_.send_fast(message, last ? credit : kUcTlbDoneCredit, UcCtWait::No);
          if (status != UcCtStatus::Ok) {
            seqno_ = saved;   // not sent: the seqno is taken again
            break;
          }
          offset += lengths[index];
          ++index;
          if (last) {
            pending_[(head_ + count_) % kMaxPending] = Pending{message[1], cookie};
            ++count_;
            return UcTlbStatus::Ok;
          }
        }
      }
    }
    if (status != UcCtStatus::NoSpace) [[unlikely]] return UcTlbStatus::Transport;
    // No room (ring, credit, or the pending ring): let completions come in, bounded like any CT wait.
    if (time_.now_us() >= deadline) [[unlikely]] return full ? UcTlbStatus::TooManyPending : UcTlbStatus::Transport;
    (void)ct_.try_receive();
    time_.delay_us(kCtWaitPollUs);
  }
}

UcTlbStatus UcTlbInvalidator::invalidate_all(uint64_t cookie) {
  uint32_t message[3] = {fast(abi::kActionTlbInvalidationAll), 0, uc_tlb_op(UcTlbType::Full)};
  const uint8_t lengths[1] = {3};
  return send_tracked(cookie, ArrayView<uint32_t>(message, 3), ArrayView<const uint8_t>(lengths, 1), kUcTlbDoneCredit);
}

UcTlbStatus UcTlbInvalidator::invalidate_ggtt(uint64_t cookie, bool guc_only) {
  uint32_t message[3] = {fast(abi::kActionTlbInvalidation), 0, uc_tlb_op(guc_only ? UcTlbType::Guc : UcTlbType::Full)};
  const uint8_t lengths[1] = {3};
  return send_tracked(cookie, ArrayView<uint32_t>(message, 3), ArrayView<const uint8_t>(lengths, 1), kUcTlbDoneCredit);
}

UcTlbStatus UcTlbInvalidator::invalidate_range(uint64_t cookie, uint32_t asid, uint64_t start, uint64_t end) {
  UcTlbRange range;
  if (!range_ || !uc_tlb_normalize(start, end, &range)) return invalidate_ggtt(cookie, false);   // the full form
  uint32_t message[7] = {fast(abi::kActionTlbInvalidation), 0, uc_tlb_op(UcTlbType::PageSelective), asid,
                         static_cast<uint32_t>(range.start), static_cast<uint32_t>(range.start >> 32), range.size_code()};
  const uint8_t lengths[1] = {7};
  return send_tracked(cookie, ArrayView<uint32_t>(message, 7), ArrayView<const uint8_t>(lengths, 1), kUcTlbDoneCredit);
}

UcTlbStatus UcTlbInvalidator::invalidate_range_contexts(uint64_t cookie, ArrayView<const uint32_t> guc_ids, uint64_t start, uint64_t end) {
  if (guc_ids.empty()) {
    bool idle;
    {
      kernel::ScopedMutex guard(mutex_);
      idle = count_ == 0;
    }
    if (idle) {
      if (listener_) listener_->on_tlb_done(cookie, true);
      return UcTlbStatus::Cancelled;
    }
    return invalidate_ggtt(cookie, true);
  }
  UcTlbRange range;
  if (guc_ids.size() >= kUcTlbContextFullThreshold || !range_ || !uc_tlb_normalize(start, end, &range)) return invalidate_ggtt(cookie, false);
  uint32_t messages[7 * (kUcTlbContextFullThreshold - 1)];
  uint8_t lengths[kUcTlbContextFullThreshold - 1];
  uint32_t n = 0;
  for (const uint32_t id : guc_ids) {
    const uint32_t m[7] = {fast(abi::kActionTlbInvalidation), 0, uc_tlb_op(UcTlbType::PageSelectiveContext), id,
                           static_cast<uint32_t>(range.start), static_cast<uint32_t>(range.start >> 32), range.size_code()};
    for (uint32_t i = 0; i < 7; ++i) messages[7 * n + i] = m[i];
    lengths[n++] = 7;
  }
  return send_tracked(cookie, ArrayView<uint32_t>(messages, 7 * n), ArrayView<const uint8_t>(lengths, n), kUcTlbDoneCredit);
}

UcTlbStatus UcTlbInvalidator::invalidate_range_reclaim(uint64_t cookie, uint32_t asid, uint64_t start, uint64_t end, uint64_t prl_ggtt) {
  UcTlbRange range;
  if (!reclaim_ || !range_ || !uc_tlb_normalize(start, end, &range)) return invalidate_range(cookie, asid, start, end);
  // The invalidation goes first with the invalid seqno and without the flush-cache bit; PAGE_RECLAMATION carries the seqno, completed by
  // PAGE_RECLAMATION_DONE.
  uint32_t messages[7 + 4] = {fast(abi::kActionTlbInvalidation), 0, uc_tlb_op(UcTlbType::PageSelective, false), asid,
                              static_cast<uint32_t>(range.start), static_cast<uint32_t>(range.start >> 32), range.size_code(),
                              fast(abi::kActionPageReclamation), 0, static_cast<uint32_t>(prl_ggtt), static_cast<uint32_t>(prl_ggtt >> 32)};
  const uint8_t lengths[2] = {7, 4};
  return send_tracked(cookie, ArrayView<uint32_t>(messages, 11), ArrayView<const uint8_t>(lengths, 2), kUcTlbDoneCredit);
}

bool UcTlbInvalidator::handle_event(uint16_t action, ArrayView<const uint32_t> payload) {
  if (action != abi::kActionTlbInvalidationDone && action != abi::kActionPageReclamationDone) return false;
  uint64_t done[kMaxPending];
  uint32_t n = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    if (payload.size() != 1) [[unlikely]] {
      ++bad_events_;
      return true;
    }
    const uint32_t seqno = payload[0];
    if (seqno == kUcTlbSeqnoInvalid) return true;   // the done of a message that carried no seqno of its own
    if (seqno == 0 || seqno > kUcTlbSeqnoInvalid) [[unlikely]] {
      ++bad_events_;
      return true;
    }
    // Everything sent up to this seqno is complete.
    bool known = false;
    for (uint32_t i = 0; i < count_; ++i) known = known || pending_[(head_ + i) % kMaxPending].seqno == seqno;
    if (!known) [[unlikely]] {
      ++bad_events_;
      return true;
    }
    while (count_ > 0 && seqno_not_after(pending_[head_].seqno, seqno)) {
      done[n++] = pending_[head_].cookie;
      head_ = (head_ + 1) % kMaxPending;
      --count_;
    }
  }
  if (listener_)
    for (uint32_t i = 0; i < n; ++i) listener_->on_tlb_done(done[i], false);
  return true;
}

void UcTlbInvalidator::reset() {
  uint64_t done[kMaxPending];
  uint32_t n = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    while (count_ > 0) {
      done[n++] = pending_[head_].cookie;
      head_ = (head_ + 1) % kMaxPending;
      --count_;
    }
  }
  if (listener_)
    for (uint32_t i = 0; i < n; ++i) listener_->on_tlb_done(done[i], false);
}

uint32_t UcTlbInvalidator::pending() const {
  kernel::ScopedMutex guard(mutex_);
  return count_;
}

uint64_t UcTlbInvalidator::bad_events() const {
  kernel::ScopedMutex guard(mutex_);
  return bad_events_;
}

}  // namespace hardware::intel_uc
