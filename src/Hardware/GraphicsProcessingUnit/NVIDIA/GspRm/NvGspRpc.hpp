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

// The RPC engine over the shared queues (docs/Hardware/Nvidia/GspRm.md sections 6, 10.3 to 10.5): RPC and event numbers of the bound
// firmware version, the per-queue sequence number, one sender mutex, the four wait policies of 10.4, events dispatched while a caller waits,
// the RM status of the object and control RPCs mapped as 10.4 step 6 gives it, and one drain lock shared by every reader of the message
// queue (a caller waiting for its reply and the interrupt path's deferred drain, 14.1).
//
// Replies. Each caller that waits for a reply owns a waiter slot, registered before its RPC is sent. Whoever drains the message queue hands
// a reply to the slot whose sequence the reply carries; a reply with sequence 0 goes to the oldest waiting slot of its function (replies come
// in order, 10.4). A reply nobody waits for (an RPC sent without waiting, or one whose caller gave up) is counted and dropped.
//
// Events. An event read while draining is appended to a backlog under the drain lock and dispatched to the event sink outside it, by
// whichever thread holds the dispatch mutex, in the order the events arrived. A sink may itself call RPCs, even ones that wait: their drains
// add to the backlog, which the outer dispatch loop then continues with. PollReply callers do not dispatch (the backlog waits for the next
// drain).
//
// Lock order: dispatch mutex, then sender mutex, then drain lock. The drain lock is never held while a sink runs or while the sender mutex is
// taken. No lock is taken in an interrupt routine: drain() belongs to the interrupt's thread half (DeferredWork) or to a polling loop.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspQueue.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_gsp {

// NV_STATUS values the engine interprets (10.4 step 6).
inline constexpr uint32_t kNvOk = 0x00;
inline constexpr uint32_t kNvErrNoMemory = 0x51;
inline constexpr uint32_t kNvErrNotReady = 0x55;
inline constexpr uint32_t kNvErrNotSupported = 0x56;
inline constexpr uint32_t kNvErrTimeoutRetry = 0x66;

enum class NvGspRpcStatus : uint8_t {
  Ok,
  Busy,            // RM status 0x55 or 0x66: try again
  RmNoMemory,      // RM status 0x51
  RmInvalid,       // any other non-zero RM status
  Transport,       // the reply's rpc_result was non-zero
  Timeout,         // no reply (or no queue space) in time
  Corrupt,         // the message queue broke its format
  OutOfMemory,     // host memory ran out
  TooLarge,        // the RPC cannot be carried
  BadReply,        // the reply does not answer the request (short, other handles)
  NoSlot,          // more callers wait at once than the engine has slots for
  NotInVersion,    // the bound firmware version has no such RPC
  InvalidArgument, // the caller's input cannot be encoded
};
[[nodiscard]] const char* nv_gsp_rpc_status_name(NvGspRpcStatus status);
// The engine status of an RM status (10.4 step 6).
[[nodiscard]] NvGspRpcStatus nv_gsp_rm_status(uint32_t nv_status);

// The four wait policies (10.4).
enum class NvGspWait : uint8_t {
  Reply,        // send and wait for the reply, dispatching events meanwhile
  NoReply,      // send and return; a reply, if any, is drained later as an unexpected message
  PollReply,    // send and poll the queue for the reply without dispatching events
  NoSequence,   // send with sequence 0 and return (the two boot RPCs, 7.1 step 5)
};

// Receives the events GSP-RM posts (14.2). Called from the thread that holds the dispatch mutex, never with the drain lock held.
class INvGspEventSink {
 public:
  // An event of the bound version's table. `payload` follows the RPC header.
  virtual void on_event(Event event, ConstByteView payload) = 0;
  // An event number the bound version does not define (14.2: discarded after logging).
  virtual void on_unknown_event(uint32_t number, ConstByteView payload) = 0;

 protected:
  ~INvGspEventSink() = default;
};

class NvGspRpc {
 public:
  static constexpr uint64_t kReplyTimeoutUs = 5'000'000;   // see the status file: the document gives no general reply timeout
  static constexpr uint64_t kPollIntervalUs = 100;
  static constexpr uint64_t kElementTimeoutUs = 100'000;   // a started element must complete within this
  static constexpr uint32_t kWaiterSlots = 32;

  NvGspRpc(allocators::IAllocator& allocator, NvGspQueue& queue, NvGspVersion version, driver::IRegisterSpace& bar0, driver::ITimeSource& time)
      : allocator_(allocator), queue_(queue), version_(version), bar0_(bar0), time_(time), message_(allocator), backlog_(allocator), dispatch_(allocator) {}
  NvGspRpc(const NvGspRpc&) = delete;
  NvGspRpc& operator=(const NvGspRpc&) = delete;

  NvGspVersion version() const { return version_; }
  allocators::IAllocator& allocator() const { return allocator_; }
  // Set before the first message can arrive; null drops events (they are still counted).
  void set_event_sink(INvGspEventSink* sink) { sink_ = sink; }

  // Sends `rpc` with `payload` under `wait`. For Reply and PollReply, `reply` receives the reply's payload (after the RPC header) and the
  // result is Ok, Transport (rpc_result non-zero), Timeout or a queue failure; the RM status inside a payload is the caller's (the wrappers
  // below). `reply` may be null for the other two policies.
  [[nodiscard]] NvGspRpcStatus call(Rpc rpc, ConstByteView payload, NvGspWait wait, ByteBuffer* reply, uint64_t timeout_us = kReplyTimeoutUs);
  // The same with a raw function number (tests, and RPCs addressed by number).
  [[nodiscard]] NvGspRpcStatus call_number(uint32_t function, ConstByteView payload, NvGspWait wait, ByteBuffer* reply, uint64_t timeout_us);

  // Reads every message GSP has posted and dispatches the events (the interrupt's thread half, and polling loops). Ok, or the queue failure.
  [[nodiscard]] NvGspRpcStatus drain();
  // Dispatches events still in the backlog (after PollReply calls). Does nothing when another thread is dispatching.
  void dispatch_backlog();

  uint64_t unexpected_replies() const { return __atomic_load_n(&unexpected_replies_, __ATOMIC_RELAXED); }
  uint64_t dropped_events() const { return __atomic_load_n(&dropped_events_, __ATOMIC_RELAXED); }
  uint64_t events_dispatched() const { return __atomic_load_n(&events_dispatched_, __ATOMIC_RELAXED); }
  // A queue failure was seen; every later call fails with Corrupt (GSP-RM is no longer trustworthy).
  bool broken() const { return __atomic_load_n(&broken_, __ATOMIC_ACQUIRE); }

 private:
  struct Waiter {
    bool used = false;
    bool done = false;
    bool dropped = false;     // the reply is wanted only to be thrown away (no buffer)
    uint32_t function = 0;
    uint32_t sequence = 0;
    uint64_t order = 0;       // registration order, for replies without a sequence
    NvGspRpcStatus status = NvGspRpcStatus::Ok;
    ByteBuffer* reply = nullptr;
  };

  // Under the drain lock: reads what is queued, hands replies to their slots, appends events to the backlog.
  [[nodiscard]] NvGspRpcStatus drain_locked();
  void deliver_reply_locked(const NvGspRpcHeader& header, ConstByteView message);
  Waiter* find_waiter_locked(const NvGspRpcHeader& header);
  [[nodiscard]] bool append_backlog_locked(ConstByteView message);
  void mark_broken() { __atomic_store_n(&broken_, true, __ATOMIC_RELEASE); }

  allocators::IAllocator& allocator_;
  NvGspQueue& queue_;
  NvGspVersion version_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  INvGspEventSink* sink_ = nullptr;

  kernel::Mutex send_mutex_;       // the one producer of the command queue; guards sequence_
  uint32_t sequence_ = 0;          // last sequence number used (0 is "no sequence")

  kernel::Mutex drain_mutex_;      // the one consumer of the message queue; guards waiters_, message_, backlog_
  Waiter waiters_[kWaiterSlots];
  uint64_t waiter_order_ = 0;
  ByteBuffer message_;             // the message being read
  ByteBuffer backlog_;             // events not yet dispatched: records of {u32 length, message}

  kernel::Mutex dispatch_mutex_;   // guards dispatch_ and the order of dispatched events
  ByteBuffer dispatch_;            // the backlog taken over by the dispatcher

  uint64_t unexpected_replies_ = 0;
  uint64_t dropped_events_ = 0;
  uint64_t events_dispatched_ = 0;
  bool broken_ = false;
};

// --- the object and control RPCs (10.5)

struct NvGspRmResult {
  NvGspRpcStatus status = NvGspRpcStatus::Ok;   // the engine status, or the mapped RM status
  uint32_t rm_status = 0;                       // the RM status inside the reply (0 when there was no reply)
  bool ok() const { return status == NvGspRpcStatus::Ok; }
};

// GSP_RM_ALLOC: allocates object `object` of class `class_id` under `parent` in `client` with `params`. On success `params_out` (may be
// null) receives the parameters as RM updated them.
[[nodiscard]] NvGspRmResult nv_gsp_rm_alloc(NvGspRpc& rpc, uint32_t client, uint32_t parent, uint32_t object, uint32_t class_id, ConstByteView params,
                                            ByteBuffer* params_out, uint64_t timeout_us = NvGspRpc::kReplyTimeoutUs);
// GSP_RM_CONTROL: control `cmd` on `object`; `params` goes in and the reply's output parameters are written back into it.
[[nodiscard]] NvGspRmResult nv_gsp_rm_control(NvGspRpc& rpc, uint32_t client, uint32_t object, uint32_t cmd, ByteView params,
                                              uint64_t timeout_us = NvGspRpc::kReplyTimeoutUs);
// FREE: frees `object` of `client` (hObjectParent 0, 10.5).
[[nodiscard]] NvGspRmResult nv_gsp_rm_free(NvGspRpc& rpc, uint32_t client, uint32_t object, uint64_t timeout_us = NvGspRpc::kReplyTimeoutUs);

}  // namespace hardware::nv_gsp
