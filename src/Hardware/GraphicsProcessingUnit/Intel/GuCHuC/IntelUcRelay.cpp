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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRelay.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"

namespace hardware::intel_uc {

const char* uc_relay_status_name(UcRelayStatus status) {
  switch (status) {
    case UcRelayStatus::Ok: return "ok";
    case UcRelayStatus::BadRequest: return "bad request";
    case UcRelayStatus::NotReady: return "not ready";
    case UcRelayStatus::Transport: return "transport";
    case UcRelayStatus::Timeout: return "timeout";
    case UcRelayStatus::Failure: return "failure";
    case UcRelayStatus::RetryExhausted: return "retry exhausted";
    case UcRelayStatus::ResponseTooLong: return "response too long";
  }
  return "?";
}

UcRelay::UcRelay(UcCtChannel& ct, driver::ITimeSource& time, Side side) : ct_(ct), time_(time), side_(side) {}

uint32_t UcRelay::next_rid() {
  kernel::ScopedMutex hold(pending_mutex_);
  ++last_rid_;
  if (last_rid_ == 0) last_rid_ = 1;   // (0 is never used, so that a zeroed message cannot match)
  return last_rid_;
}

UcCtStatus UcRelay::send(uint32_t remote, uint32_t rid, ArrayView<const uint32_t> message) {
  uint32_t outer[kCtMaxHxgDwords] = {};
  uint32_t n = 0;
  if (side_ == Side::Pf) {
    outer[n++] = hxg_request(HxgType::Request, abi::kActionPf2gucRelayToVf);
    outer[n++] = remote;
  } else {
    outer[n++] = hxg_request(HxgType::Request, abi::kActionVf2gucRelayToPf);
  }
  outer[n++] = rid;
  for (uint32_t word : message) outer[n++] = word;   // (message.size() <= kRelayMaxDwords: fits with the three dwords before it)
  UcCtReply reply;
  return ct_.send_blocking(ArrayView<const uint32_t>(outer, n), ArrayView<uint32_t>(), &reply);
}

UcRelayStatus UcRelay::request(uint32_t target, ArrayView<const uint32_t> message, ArrayView<uint32_t> response, UcRelayReply* reply) {
  UcRelayReply result;
  auto finish = [&](UcRelayStatus status) {
    if (reply) *reply = result;
    return status;
  };
  if (message.empty() || message.size() > kRelayMaxDwords) [[unlikely]] return finish(UcRelayStatus::BadRequest);
  if (hxg_origin(message[0]) != HxgOrigin::Host || hxg_type(message[0]) != HxgType::Request) [[unlikely]] return finish(UcRelayStatus::BadRequest);
  const bool target_ok = side_ == Side::Pf ? (target >= 1 && target <= kUcMaxVfs) : target == 0;
  if (!target_ok) [[unlikely]] return finish(UcRelayStatus::BadRequest);
  if (!ct_.enabled()) [[unlikely]] return finish(UcRelayStatus::NotReady);

  const uint32_t rid = next_rid();
  // A slot for the reply, before the request goes out (the reply may arrive before send() returns).
  Pending* slot = nullptr;
  const uint64_t slot_deadline = time_.now_us() + kRelayTimeoutUs;
  for (;;) {
    const uint64_t now = time_.now_us();
    {
      kernel::ScopedMutex hold(pending_mutex_);
      for (Pending& p : pending_) {
        if (p.state != SlotState::Free) continue;
        p = Pending();
        p.state = SlotState::Waiting;
        p.remote = target;
        p.rid = rid;
        p.buffer = response;
        slot = &p;
        ++counters_.requests;
        break;
      }
    }
    if (slot) break;
    if (now >= slot_deadline) [[unlikely]] return finish(UcRelayStatus::Timeout);
    (void)ct_.try_receive();
    time_.delay_us(kRelayPollUs);
  }
  auto free_slot = [&] {
    kernel::ScopedMutex hold(pending_mutex_);
    *slot = Pending();
  };

  for (;;) {
    const UcCtStatus sent = send(target, rid, message);
    if (sent != UcCtStatus::Ok) [[unlikely]] {
      free_slot();
      result.ct = sent;
      return finish(sent == UcCtStatus::NotEnabled ? UcRelayStatus::NotReady : UcRelayStatus::Transport);
    }
    uint64_t deadline = time_.now_us() + kRelayTimeoutUs;
    uint32_t busy_seen = 0;
    Pending answer;
    for (;;) {
      const uint64_t now = time_.now_us();   // (taken before the slot is read: a reply seen late still counts)
      (void)ct_.try_receive();
      {
        kernel::ScopedMutex hold(pending_mutex_);
        answer = *slot;
        if (answer.state == SlotState::RetryAsked) slot->state = SlotState::Waiting;
      }
      if (answer.state != SlotState::Waiting) break;
      if (answer.busy_seen != busy_seen) {
        busy_seen = answer.busy_seen;
        result.busy = busy_seen;
        deadline = now + kRelayTimeoutUs;
      } else if (now >= deadline) [[unlikely]] {
        free_slot();
        return finish(UcRelayStatus::Timeout);
      }
      time_.delay_us(kRelayPollUs);
    }
    if (answer.state == SlotState::RetryAsked) {
      ++result.retries;
      if (result.retries >= kRelayMaxRetries) [[unlikely]] {
        free_slot();
        return finish(UcRelayStatus::RetryExhausted);
      }
      continue;   // send the same request again (same relay id)
    }
    free_slot();
    if (answer.state == SlotState::Aborted) [[unlikely]] return finish(UcRelayStatus::NotReady);
    result.header = answer.header;
    if (hxg_type(answer.header) == HxgType::ResponseFailure) {
      result.error = hxg_failure_error(answer.header);
      result.hint = hxg_failure_hint(answer.header);
      return finish(UcRelayStatus::Failure);
    }
    result.data0 = hxg_success_data0(answer.header);
    result.length = answer.length;
    if (answer.overflow) [[unlikely]] return finish(UcRelayStatus::ResponseTooLong);
    return finish(UcRelayStatus::Ok);
  }
}

bool UcRelay::on_event(uint16_t action, ArrayView<const uint32_t> payload) {
  const uint16_t mine = side_ == Side::Pf ? abi::kActionGuc2pfRelayFromVf : abi::kActionGuc2vfRelayFromPf;
  if (action != mine) return false;
  uint32_t retry_origin = 0, retry_rid = 0;
  const bool retry = queue_or_match(payload, &retry_origin, &retry_rid);
  if (retry) [[unlikely]] reply_now_retry(retry_origin, retry_rid);   // (outside the lock)
  return true;
}

bool UcRelay::queue_or_match(ArrayView<const uint32_t> payload, uint32_t* retry_origin, uint32_t* retry_rid) {
  const uint32_t before = side_ == Side::Pf ? 2 : 1;   // VFID and relay id, or relay id
  bool wake = false;
  {
    kernel::ScopedMutex hold(pending_mutex_);
    if (payload.size() <= before || payload.size() - before > kRelayMaxDwords) [[unlikely]] {
      ++counters_.malformed;
      return false;
    }
    const uint32_t origin = side_ == Side::Pf ? payload[0] : 0;
    const uint32_t rid = payload[before - 1];
    const ArrayView<const uint32_t> message = payload.subview(before, payload.size() - before);
    const bool origin_ok = side_ == Side::Pf ? (origin >= 1 && origin <= kUcMaxVfs) : true;
    if (!origin_ok || hxg_origin(message[0]) != HxgOrigin::Host) [[unlikely]] {
      ++counters_.malformed;
      return false;
    }
    const HxgType type = hxg_type(message[0]);
    switch (type) {
      case HxgType::Request:
      case HxgType::FastRequest:
      case HxgType::Event: {
        ++counters_.incoming;
        Incoming* free_entry = nullptr;
        for (Incoming& entry : incoming_) {
          if (!entry.used) {
            free_entry = &entry;
            break;
          }
        }
        if (!free_entry) [[unlikely]] {
          ++counters_.queue_full;
          if (type == HxgType::Request && side_ == Side::Pf) {
            *retry_origin = origin;
            *retry_rid = rid;
            return true;
          }
          ++counters_.dropped;
          return false;
        }
        free_entry->used = true;
        free_entry->origin = origin;
        free_entry->rid = rid;
        free_entry->length = static_cast<uint32_t>(message.size());
        free_entry->sequence = ++incoming_sequence_;
        (void)ArrayView<uint32_t>(free_entry->message, kRelayMaxDwords).copy_from(message);
        wake = true;
        break;
      }
      case HxgType::ResponseSuccess:
      case HxgType::ResponseFailure:
      case HxgType::NoResponseBusy:
      case HxgType::NoResponseRetry: {
        for (Pending& p : pending_) {
          if (p.state != SlotState::Waiting || p.rid != rid || p.remote != origin) continue;
          ++counters_.replies_matched;
          if (type == HxgType::NoResponseBusy) {
            ++p.busy_seen;
          } else if (type == HxgType::NoResponseRetry) {
            p.state = SlotState::RetryAsked;
          } else {
            p.header = message[0];
            p.length = static_cast<uint32_t>(message.size()) - 1;
            p.overflow = p.length > p.buffer.size();
            if (!p.overflow) (void)p.buffer.copy_from(message.subview(1, p.length));
            p.state = SlotState::Answered;
          }
          return false;
        }
        ++counters_.unmatched;   // a late reply (the wait timed out) or one for another remote
        return false;
      }
      default:
        ++counters_.malformed;   // HXG type 4: not a message type
        return false;
    }
  }
  if (wake && service_) service_->relay_work_ready();
  return false;
}

void UcRelay::reply_now_retry(uint32_t origin, uint32_t rid) {
  // PF2GUC_RELAY_TO_VF as a fast request (the ABI's own type for it, 3.1): the queue is full, the VF resends.
  const uint32_t message[] = {hxg_request(HxgType::FastRequest, abi::kActionPf2gucRelayToVf), origin, rid,
                              hxg_header(HxgOrigin::Host, HxgType::NoResponseRetry, 0)};
  if (ct_.send_fast(ArrayView<const uint32_t>(message, 4), 0, UcCtWait::No) != UcCtStatus::Ok) [[unlikely]] {
    kernel::ScopedMutex hold(pending_mutex_);
    ++counters_.dropped;
  }
}

void UcRelay::process_incoming() {
  kernel::ScopedMutex worker(worker_mutex_);
  for (;;) {
    uint32_t origin = 0, rid = 0, length = 0;
    {
      kernel::ScopedMutex hold(pending_mutex_);
      Incoming* oldest = nullptr;
      for (Incoming& entry : incoming_) {
        if (entry.used && (!oldest || entry.sequence < oldest->sequence)) oldest = &entry;
      }
      if (!oldest) return;
      origin = oldest->origin;
      rid = oldest->rid;
      length = oldest->length;
      (void)ArrayView<uint32_t>(work_message_, kRelayMaxDwords).copy_from(ArrayView<const uint32_t>(oldest->message, length));
      oldest->used = false;
    }
    const ArrayView<const uint32_t> message(work_message_, length);
    const ArrayView<uint32_t> response(work_response_, kRelayMaxDwords);
    const HxgType type = hxg_type(message[0]);
    UcRelayAnswer answer = service_ ? service_->serve(origin, message, response)
                                    : UcRelayAnswer::failure(abi::kSriovGucRelayErrorInvalidRequestCode);
    if (answer.kind == UcRelayAnswerKind::Response) {
      const bool good = answer.length >= 1 && answer.length <= kRelayMaxDwords && hxg_origin(response[0]) == HxgOrigin::Host &&
                        hxg_type(response[0]) == HxgType::ResponseSuccess;
      if (!good) [[unlikely]] answer = UcRelayAnswer::failure(abi::kSriovGucRelayErrorProtocolError);
    }
    {
      kernel::ScopedMutex hold(pending_mutex_);
      ++counters_.served;
    }
    if (type == HxgType::Event) continue;                                              // events get no reply
    if (type == HxgType::FastRequest && answer.kind != UcRelayAnswerKind::Failure) continue;   // fast requests: only a failure
    uint32_t single[1] = {};
    ArrayView<const uint32_t> out;
    switch (answer.kind) {
      case UcRelayAnswerKind::Response:
        out = ArrayView<const uint32_t>(work_response_, answer.length);
        break;
      case UcRelayAnswerKind::Failure: {
        const uint16_t error = disclose_ ? answer.error : abi::kSriovGucRelayErrorUndisclosed;
        const uint16_t hint = disclose_ ? answer.hint : 0;
        single[0] = hxg_header(HxgOrigin::Host, HxgType::ResponseFailure, (uint32_t{hint} & 0xFFF) << 16 | error);
        out = ArrayView<const uint32_t>(single, 1);
        break;
      }
      case UcRelayAnswerKind::Busy:
        single[0] = hxg_header(HxgOrigin::Host, HxgType::NoResponseBusy, 0);
        out = ArrayView<const uint32_t>(single, 1);
        break;
      case UcRelayAnswerKind::Retry:
        single[0] = hxg_header(HxgOrigin::Host, HxgType::NoResponseRetry, 0);
        out = ArrayView<const uint32_t>(single, 1);
        break;
    }
    const UcCtStatus sent = send(origin, rid, out);
    if (sent != UcCtStatus::Ok) [[unlikely]] {
      kernel::ScopedMutex hold(pending_mutex_);
      ++counters_.dropped;
    }
    if (answer.kind == UcRelayAnswerKind::Busy) {
      // Still being worked on: back into the queue (as the oldest) and ask the owner for another run, then stop this one so that the
      // worker does not spin.
      bool queued = false;
      {
        kernel::ScopedMutex hold(pending_mutex_);
        for (Incoming& entry : incoming_) {
          if (entry.used) continue;
          entry.used = true;
          entry.origin = origin;
          entry.rid = rid;
          entry.length = length;
          entry.sequence = 0;   // before everything that arrived since
          (void)ArrayView<uint32_t>(entry.message, kRelayMaxDwords).copy_from(message);
          queued = true;
          break;
        }
        if (!queued) [[unlikely]] ++counters_.dropped;
      }
      if (queued && service_) service_->relay_work_ready();
      return;
    }
  }
}

void UcRelay::reset() {
  kernel::ScopedMutex hold(pending_mutex_);
  for (Pending& p : pending_) {
    if (p.state == SlotState::Waiting || p.state == SlotState::RetryAsked) p.state = SlotState::Aborted;
  }
  for (Incoming& entry : incoming_) entry.used = false;
}

void UcRelay::forget(uint32_t vfid) {
  kernel::ScopedMutex hold(pending_mutex_);
  for (Pending& p : pending_) {
    if (p.remote == vfid && (p.state == SlotState::Waiting || p.state == SlotState::RetryAsked)) p.state = SlotState::Aborted;
  }
  for (Incoming& entry : incoming_) {
    if (entry.used && entry.origin == vfid) entry.used = false;
  }
}

UcRelayCounters UcRelay::counters() const {
  kernel::ScopedMutex hold(pending_mutex_);
  return counters_;
}

}  // namespace hardware::intel_uc
