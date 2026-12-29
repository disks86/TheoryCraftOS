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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Tlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"

namespace hardware::intel_xe2 {

using intel_uc::UcTlbStatus;

const char* tlb_status_name(TlbStatus status) {
  switch (status) {
    case TlbStatus::Ok: return "ok";
    case TlbStatus::NotRunning: return "GuC not running";
    case TlbStatus::Transport: return "transport error";
    case TlbStatus::TooManyPending: return "too many pending";
    case TlbStatus::BadArgument: return "bad argument";
    case TlbStatus::TimedOut: return "timed out";
  }
  return "?";
}

namespace {

TlbStatus from_uc(UcTlbStatus status) {
  switch (status) {
    case UcTlbStatus::Ok:
    case UcTlbStatus::Cancelled: return TlbStatus::Ok;   // nothing to invalidate: the listener has completed it already
    case UcTlbStatus::Transport: return TlbStatus::Transport;
    case UcTlbStatus::TooManyPending: return TlbStatus::TooManyPending;
    case UcTlbStatus::BadArgument: return TlbStatus::BadArgument;
  }
  return TlbStatus::Transport;
}

}  // namespace

void IntelXe2Tlb::Listener::on_tlb_done(uint64_t cookie, bool) {
  // In-order completion: raise the completed mark to `cookie` unless a later one is already there.
  uint64_t seen = __atomic_load_n(completed, __ATOMIC_ACQUIRE);
  while (seen < cookie && !__atomic_compare_exchange_n(completed, &seen, cookie, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
  }
}

void IntelXe2Tlb::start(Gt gt, intel_uc::UcCtChannel& ct, const intel_uc::UcVersion& submission, const intel_uc::UcTlbFeatures& features) {
  Slot& slot = slots_[index(gt)];
  kernel::ScopedMutex guard(slot.mutex);
  if (!slot.invalidator.has_value()) {
    slot.listener.completed = &slot.completed;
    slot.invalidator.emplace(ct, time_, submission, features);
    slot.invalidator->set_listener(&slot.listener);
    slot.ct = &ct;
    __atomic_store_n(&slot.made, true, __ATOMIC_RELEASE);
  }
  __atomic_store_n(&slot.running, true, __ATOMIC_RELEASE);
}

void IntelXe2Tlb::stop(Gt gt) {
  Slot& slot = slots_[index(gt)];
  kernel::ScopedMutex guard(slot.mutex);
  __atomic_store_n(&slot.running, false, __ATOMIC_RELEASE);
  if (slot.invalidator.has_value()) slot.invalidator->reset();
  // Anything issued is complete now, done message or not (the GT's TLBs are reset with it, 15.4 step 1).
  Listener& listener = slot.listener;
  if (listener.completed) listener.on_tlb_done(slot.issued, false);
}

TlbTicket IntelXe2Tlb::send(Gt gt, const Request& request) {
  Slot& slot = slots_[index(gt)];
  kernel::ScopedMutex guard(slot.mutex);
  TlbTicket out;
  if (!__atomic_load_n(&slot.running, __ATOMIC_ACQUIRE) || !slot.invalidator.has_value()) [[unlikely]] return out;
  const uint64_t ticket = slot.issued + 1;
  intel_uc::UcTlbInvalidator& tlb = *slot.invalidator;
  UcTlbStatus status = UcTlbStatus::BadArgument;
  switch (request.kind) {
    case Kind::Guc: status = tlb.invalidate_ggtt(ticket, true); break;
    case Kind::Full: status = tlb.invalidate_ggtt(ticket, false); break;
    case Kind::All: status = tlb.invalidate_all(ticket); break;
    case Kind::Range: status = tlb.invalidate_range(ticket, request.asid, request.start, request.end); break;
    case Kind::Reclaim: status = tlb.invalidate_range_reclaim(ticket, request.asid, request.start, request.end, request.prl); break;
    case Kind::Contexts: status = tlb.invalidate_range_contexts(ticket, request.ids, request.start, request.end); break;
  }
  out.status = from_uc(status);
  if (out.status != TlbStatus::Ok) [[unlikely]] return out;
  __atomic_store_n(&slot.issued, ticket, __ATOMIC_RELEASE);
  out.ticket = ticket;
  return out;
}

TlbTicket IntelXe2Tlb::invalidate_guc(Gt gt) {
  Request r;
  r.kind = Kind::Guc;
  return send(gt, r);
}

TlbTicket IntelXe2Tlb::invalidate_full(Gt gt) {
  Request r;
  r.kind = Kind::Full;
  return send(gt, r);
}

TlbTicket IntelXe2Tlb::invalidate_all(Gt gt) {
  Request r;
  r.kind = Kind::All;
  return send(gt, r);
}

TlbTicket IntelXe2Tlb::invalidate_range(Gt gt, uint32_t asid, uint64_t start, uint64_t end) {
  Request r;
  r.kind = Kind::Range;
  r.asid = asid;
  r.start = start;
  r.end = end;
  return send(gt, r);
}

TlbTicket IntelXe2Tlb::invalidate_range_reclaim(Gt gt, uint32_t asid, uint64_t start, uint64_t end, uint64_t prl_ggtt) {
  Request r;
  r.kind = Kind::Reclaim;
  r.asid = asid;
  r.start = start;
  r.end = end;
  r.prl = prl_ggtt;
  return send(gt, r);
}

TlbTicket IntelXe2Tlb::invalidate_range_contexts(Gt gt, ArrayView<const uint32_t> guc_ids, uint64_t start, uint64_t end) {
  Request r;
  r.kind = Kind::Contexts;
  r.ids = guc_ids;
  r.start = start;
  r.end = end;
  return send(gt, r);
}

TlbStatus IntelXe2Tlb::wait(Gt gt, uint64_t ticket, uint64_t timeout_us) {
  Slot& slot = slots_[index(gt)];
  if (ticket == 0) [[unlikely]] return TlbStatus::BadArgument;
  if (ticket > __atomic_load_n(&slot.issued, __ATOMIC_ACQUIRE)) [[unlikely]] return TlbStatus::BadArgument;
  const uint64_t start = time_.now_us();
  uint64_t step = kTlbWaitFirstStepUs;
  for (;;) {
    if (done(gt, ticket)) return TlbStatus::Ok;
    // The channel was made by start() before the ticket existed and lives as long as the GT. Draining it here completes the wait
    // without an interrupt line; another thread already draining it makes this return at once.
    if (__atomic_load_n(&slot.running, __ATOMIC_ACQUIRE) && __atomic_load_n(&slot.made, __ATOMIC_ACQUIRE)) (void)slot.ct->try_receive();
    if (done(gt, ticket)) return TlbStatus::Ok;
    const uint64_t elapsed = time_.now_us() - start;
    if (elapsed >= timeout_us) [[unlikely]] {
      __atomic_fetch_add(&timeouts_, 1, __ATOMIC_RELAXED);
      return TlbStatus::TimedOut;
    }
    const uint64_t left = timeout_us - elapsed;
    time_.delay_us(step < left ? step : left);
    step = step * 2 < kTlbWaitMaxStepUs ? step * 2 : kTlbWaitMaxStepUs;
  }
}

bool IntelXe2Tlb::handle_event(Gt gt, uint16_t action, ArrayView<const uint32_t> payload) {
  if (action != intel_uc::abi::kActionTlbInvalidationDone && action != intel_uc::abi::kActionPageReclamationDone) return false;
  Slot& slot = slots_[index(gt)];
  // The invalidator exists once start() ran, and only then can a done message carry one of its seqnos; it is never destroyed while
  // the GT lives. A done message before start() is not ours to count.
  if (!__atomic_load_n(&slot.made, __ATOMIC_ACQUIRE)) [[unlikely]] return true;
  return slot.invalidator->handle_event(action, payload);
}

bool IntelXe2Tlb::invalidate_guc_tlb(Gt gt) {
  const TlbTicket t = invalidate_guc(gt);
  if (t.status != TlbStatus::Ok) [[unlikely]] return false;
  return wait(gt, t.ticket) == TlbStatus::Ok;
}

const intel_uc::UcTlbInvalidator* IntelXe2Tlb::invalidator(Gt gt) const {
  const Slot& slot = slots_[index(gt)];
  return __atomic_load_n(&slot.made, __ATOMIC_ACQUIRE) ? &*slot.invalidator : nullptr;
}

}  // namespace hardware::intel_xe2
