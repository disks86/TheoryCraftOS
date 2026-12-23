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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRpc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"

namespace hardware::nv_gsp {
namespace {

using S = NvGspRpcStatus;
constexpr uint32_t kFirstEventNumber = 0x1000;   // events are 0x1000 and up (14.2)

S from_queue(NvGspQueueStatus status) {
  switch (status) {
    case NvGspQueueStatus::Ok:
    case NvGspQueueStatus::Empty: return S::Ok;
    case NvGspQueueStatus::Timeout: return S::Timeout;
    case NvGspQueueStatus::Corrupt: return S::Corrupt;
    case NvGspQueueStatus::OutOfMemory: return S::OutOfMemory;
    case NvGspQueueStatus::TooLarge: return S::TooLarge;
  }
  return S::Corrupt;
}

}  // namespace

const char* nv_gsp_rpc_status_name(NvGspRpcStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Busy: return "RM busy";
    case S::RmNoMemory: return "RM out of memory";
    case S::RmInvalid: return "RM error";
    case S::Transport: return "transport error";
    case S::Timeout: return "timeout";
    case S::Corrupt: return "message queue corrupt";
    case S::OutOfMemory: return "out of memory";
    case S::TooLarge: return "too large";
    case S::BadReply: return "bad reply";
    case S::NoSlot: return "too many waiting callers";
    case S::NotInVersion: return "not in this firmware version";
    case S::InvalidArgument: return "invalid argument";
  }
  return "unknown";
}

NvGspRpcStatus nv_gsp_rm_status(uint32_t nv_status) {
  if (nv_status == kNvOk) return S::Ok;
  if (nv_status == kNvErrNotReady || nv_status == kNvErrTimeoutRetry) return S::Busy;
  if (nv_status == kNvErrNoMemory) return S::RmNoMemory;
  return S::RmInvalid;
}

NvGspRpcStatus NvGspRpc::call(Rpc rpc, ConstByteView payload, NvGspWait wait, ByteBuffer* reply, uint64_t timeout_us) {
  const uint16_t number = nv_gsp_rpc_number(version_, rpc);
  if (number == kNoNumber) [[unlikely]] return S::NotInVersion;
  return call_number(number, payload, wait, reply, timeout_us);
}

NvGspRpcStatus NvGspRpc::call_number(uint32_t function, ConstByteView payload, NvGspWait wait, ByteBuffer* reply, uint64_t timeout_us) {
  if (broken()) [[unlikely]] return S::Corrupt;
  const bool waits = wait == NvGspWait::Reply || wait == NvGspWait::PollReply;
  Waiter* slot = nullptr;
  {
    kernel::ScopedMutex sender(send_mutex_);
    uint32_t sequence = 0;
    if (wait != NvGspWait::NoSequence) {
      sequence = ++sequence_;
      if (sequence == 0) [[unlikely]] sequence = ++sequence_;   // 0 means "no sequence"
    }
    if (waits) {
      // The slot exists before the RPC is sent, so a drain on another thread can never see the reply first.
      kernel::ScopedMutex drain(drain_mutex_);
      for (Waiter& waiter : waiters_) {
        if (!waiter.used) {
          slot = &waiter;
          break;
        }
      }
      if (!slot) [[unlikely]] return S::NoSlot;
      slot->used = true;
      slot->done = false;
      slot->dropped = reply == nullptr;
      slot->function = function;
      slot->sequence = sequence;
      slot->order = ++waiter_order_;
      slot->status = S::Ok;
      slot->reply = reply;
    }
    const NvGspQueueStatus sent = queue_.send(function, sequence, payload, bar0_, time_);
    if (sent != NvGspQueueStatus::Ok) [[unlikely]] {
      if (sent == NvGspQueueStatus::Corrupt) mark_broken();
      if (slot) {
        kernel::ScopedMutex drain(drain_mutex_);
        slot->used = false;
      }
      return from_queue(sent);
    }
  }
  if (!slot) return S::Ok;

  const uint64_t start = time_.now_us();
  for (;;) {
    bool finished = false;
    NvGspRpcStatus result = S::Ok;
    {
      kernel::ScopedMutex drain(drain_mutex_);
      const NvGspRpcStatus drained = drain_locked();
      if (slot->done) {
        result = slot->status;
        finished = true;
      } else if (drained != S::Ok && drained != S::Timeout) [[unlikely]] {
        result = drained;
        finished = true;
      } else if (time_.now_us() - start >= timeout_us) [[unlikely]] {
        result = S::Timeout;   // a late reply finds no slot and is dropped as unexpected
        finished = true;
      }
      if (finished) {
        slot->used = false;
        slot->reply = nullptr;
      }
    }
    if (wait == NvGspWait::Reply) dispatch_backlog();
    if (finished) return result;
    time_.delay_us(kPollIntervalUs);
  }
}

NvGspRpcStatus NvGspRpc::drain() {
  NvGspRpcStatus status;
  {
    kernel::ScopedMutex drain(drain_mutex_);
    status = drain_locked();
  }
  dispatch_backlog();
  return status;
}

NvGspRpcStatus NvGspRpc::drain_locked() {
  if (broken()) [[unlikely]] return S::Corrupt;
  for (;;) {
    const NvGspQueueStatus received = queue_.receive(message_, time_, kElementTimeoutUs);
    if (received == NvGspQueueStatus::Empty) return S::Ok;
    if (received != NvGspQueueStatus::Ok) [[unlikely]] {
      if (received == NvGspQueueStatus::Corrupt) mark_broken();
      return from_queue(received);
    }
    NvGspRpcHeader header;
    if (!nv_gsp_read_rpc_header(message_.view(), &header)) [[unlikely]] continue;   // (the queue never returns less than a header)
    if (header.function >= kFirstEventNumber) {
      // 10.4 step 6: a message whose rpc_result is non-zero is invalid and dropped.
      if (header.result != 0 || !append_backlog_locked(message_.view())) [[unlikely]] {
        __atomic_add_fetch(&dropped_events_, 1, __ATOMIC_RELAXED);
      }
      continue;
    }
    deliver_reply_locked(header, message_.view());
  }
}

NvGspRpc::Waiter* NvGspRpc::find_waiter_locked(const NvGspRpcHeader& header) {
  Waiter* found = nullptr;
  for (Waiter& waiter : waiters_) {
    if (!waiter.used || waiter.done || waiter.function != header.function) continue;
    if (header.sequence != 0) {
      if (waiter.sequence == header.sequence) return &waiter;
      continue;
    }
    if (!found || waiter.order < found->order) found = &waiter;
  }
  return found;
}

void NvGspRpc::deliver_reply_locked(const NvGspRpcHeader& header, ConstByteView message) {
  Waiter* waiter = find_waiter_locked(header);
  if (!waiter) {
    __atomic_add_fetch(&unexpected_replies_, 1, __ATOMIC_RELAXED);
    return;
  }
  waiter->done = true;
  if (header.result != 0) [[unlikely]] {
    waiter->status = S::Transport;
    return;
  }
  waiter->status = S::Ok;
  if (waiter->dropped) return;
  waiter->reply->clear();
  if (!waiter->reply->append(message.subview(kGspRpcHeaderBytes))) [[unlikely]] waiter->status = S::OutOfMemory;
}

bool NvGspRpc::append_backlog_locked(ConstByteView message) {
  const uint64_t before = backlog_.size();
  if (!backlog_.put32(static_cast<uint32_t>(message.size())) || !backlog_.append(message)) [[unlikely]] {
    backlog_.truncate(before);
    return false;
  }
  return true;
}

void NvGspRpc::dispatch_backlog() {
  for (;;) {
    if (!dispatch_mutex_.try_lock()) return;   // another thread (or a caller further up this one) is dispatching
    for (;;) {
      bool taken = false;
      {
        kernel::ScopedMutex drain(drain_mutex_);
        if (backlog_.size() != 0) {
          dispatch_.clear();
          taken = dispatch_.append(backlog_.view());
          if (taken) backlog_.clear();
        }
      }
      if (!taken) break;   // empty, or no memory to take it over: it stays for the next attempt
      const ConstByteView records = dispatch_.view();
      uint64_t offset = 0;
      while (offset + 4 <= records.size()) {
        const uint32_t bytes = get32(records, offset);
        const ConstByteView message = records.subview(offset + 4, bytes);
        offset += 4 + uint64_t{bytes};
        NvGspRpcHeader header;
        if (!nv_gsp_read_rpc_header(message, &header)) [[unlikely]] continue;
        const ConstByteView payload = message.subview(kGspRpcHeaderBytes);
        __atomic_add_fetch(&events_dispatched_, 1, __ATOMIC_RELAXED);
        if (!sink_) continue;
        const Optional<Event> event = nv_gsp_event_from_number(version_, header.function);
        if (event.has_value()) {
          sink_->on_event(event.value(), payload);
        } else {
          sink_->on_unknown_event(header.function, payload);
        }
      }
    }
    dispatch_mutex_.unlock();
    // An event queued between the last look and the unlock found the dispatch mutex taken: look once more.
    bool more;
    {
      kernel::ScopedMutex drain(drain_mutex_);
      more = backlog_.size() != 0;
    }
    if (!more) return;
  }
}

// --- the object and control RPCs

NvGspRmResult nv_gsp_rm_alloc(NvGspRpc& rpc, uint32_t client, uint32_t parent, uint32_t object, uint32_t class_id, ConstByteView params,
                              ByteBuffer* params_out, uint64_t timeout_us) {
  namespace A = r535::rpc_gsp_rm_alloc_v03_00;   // the same layout in 570.144
  NvGspRmResult result;
  if (params.size() > UINT32_MAX - A::kBytes) [[unlikely]] {
    result.status = S::TooLarge;
    return result;
  }
  ByteBuffer request(rpc.allocator());
  if (!request.put_zeros(A::kBytes) || !request.append(params)) [[unlikely]] {
    result.status = S::OutOfMemory;
    return result;
  }
  const ByteView header = request.writable_view();
  put32(header, A::kHClient, client);
  put32(header, A::kHParent, parent);
  put32(header, A::kHObject, object);
  put32(header, A::kHClass, class_id);
  put32(header, A::kParamsSize, static_cast<uint32_t>(params.size()));
  ByteBuffer reply(rpc.allocator());
  result.status = rpc.call(Rpc::GspRmAlloc, request.view(), NvGspWait::Reply, &reply, timeout_us);
  if (result.status != S::Ok) [[unlikely]] return result;
  const ConstByteView answer = reply.view();
  if (answer.size() < A::kBytes || get32(answer, A::kHClient) != client || get32(answer, A::kHParent) != parent ||
      get32(answer, A::kHObject) != object || get32(answer, A::kHClass) != class_id) [[unlikely]] {
    result.status = S::BadReply;
    return result;
  }
  const uint32_t size = get32(answer, A::kParamsSize);
  if (size != params.size() || size > answer.size() - A::kBytes) [[unlikely]] {
    result.status = S::BadReply;
    return result;
  }
  result.rm_status = get32(answer, A::kStatus);
  result.status = nv_gsp_rm_status(result.rm_status);
  if (result.status == S::Ok && params_out) {
    params_out->clear();
    if (!params_out->append(answer.subview(A::kBytes, size))) [[unlikely]] result.status = S::OutOfMemory;
  }
  return result;
}

NvGspRmResult nv_gsp_rm_control(NvGspRpc& rpc, uint32_t client, uint32_t object, uint32_t cmd, ByteView params, uint64_t timeout_us) {
  namespace C = r535::rpc_gsp_rm_control_v03_00;   // the same layout in 570.144
  NvGspRmResult result;
  if (params.size() > UINT32_MAX - C::kBytes) [[unlikely]] {
    result.status = S::TooLarge;
    return result;
  }
  ByteBuffer request(rpc.allocator());
  if (!request.put_zeros(C::kBytes) || !request.append(ConstByteView(params))) [[unlikely]] {
    result.status = S::OutOfMemory;
    return result;
  }
  const ByteView header = request.writable_view();
  put32(header, C::kHClient, client);
  put32(header, C::kHObject, object);
  put32(header, C::kCmd, cmd);
  put32(header, C::kParamsSize, static_cast<uint32_t>(params.size()));
  ByteBuffer reply(rpc.allocator());
  result.status = rpc.call(Rpc::GspRmControl, request.view(), NvGspWait::Reply, &reply, timeout_us);
  if (result.status != S::Ok) [[unlikely]] return result;
  const ConstByteView answer = reply.view();
  if (answer.size() < C::kBytes || get32(answer, C::kHClient) != client || get32(answer, C::kHObject) != object || get32(answer, C::kCmd) != cmd) [[unlikely]] {
    result.status = S::BadReply;
    return result;
  }
  const uint32_t size = get32(answer, C::kParamsSize);
  if (size != params.size() || size > answer.size() - C::kBytes) [[unlikely]] {
    result.status = S::BadReply;
    return result;
  }
  result.rm_status = get32(answer, C::kStatus);
  result.status = nv_gsp_rm_status(result.rm_status);
  (void)params.copy_from(answer.subview(C::kBytes, size));   // the output parameters, also on an RM error (they may carry detail)
  return result;
}

NvGspRmResult nv_gsp_rm_free(NvGspRpc& rpc, uint32_t client, uint32_t object, uint64_t timeout_us) {
  namespace F = r535::NVOS00_PARAMETERS_v03_00;
  NvGspRmResult result;
  uint8_t request[F::kBytes] = {};
  const ByteView header(request, sizeof(request));
  put32(header, F::kHRoot, client);
  put32(header, F::kHObjectParent, 0);
  put32(header, F::kHObjectOld, object);
  ByteBuffer reply(rpc.allocator());
  result.status = rpc.call(Rpc::Free, ConstByteView(request, sizeof(request)), NvGspWait::Reply, &reply, timeout_us);
  if (result.status != S::Ok) [[unlikely]] return result;
  const ConstByteView answer = reply.view();
  if (answer.size() < F::kBytes || get32(answer, F::kHRoot) != client || get32(answer, F::kHObjectOld) != object) [[unlikely]] {
    result.status = S::BadReply;
    return result;
  }
  result.rm_status = get32(answer, F::kStatus);
  result.status = nv_gsp_rm_status(result.rm_status);
  return result;
}

}  // namespace hardware::nv_gsp
