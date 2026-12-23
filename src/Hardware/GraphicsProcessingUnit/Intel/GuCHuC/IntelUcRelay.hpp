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

// The PF/VF relay of one GT (docs/Hardware/Intel/GuCHuC.SrIov.md 4.1, 4.2): HXG messages between the VF driver and the PF driver, carried by
// the GuC inside four CT actions.
//
//   VF -> GuC  VF2GUC_RELAY_TO_PF   (0x5103, blocking CT request)  relay id, relay message
//   GuC -> PF  GUC2PF_RELAY_FROM_VF (0x5100, event)                VFID, relay id, relay message
//   PF -> GuC  PF2GUC_RELAY_TO_VF   (0x5101, blocking CT request)  VFID, relay id, relay message
//   GuC -> VF  GUC2VF_RELAY_FROM_PF (0x5102, event)                relay id, relay message
//
// Client side (request()): the sender picks the relay id (an incrementing counter), sends the request and waits up to 2.5 s for the reply
// with the same id from the same remote: a response or a failure ends the wait, BUSY starts a new 2.5 s wait, RETRY sends the request again.
// Server side: requests, fast requests and events that arrive are queued in the CT receive path (on_event()) and served on the owner's
// worker (process_incoming()) by an IUcRelayService; a service that answers Busy sends BUSY and is asked again later. Failures sent to a VF
// are "undisclosed" with hint 0 unless set_disclose_errors(true) (xe's production behaviour, 4.2).
//
// Threads. request() may be called from several threads (each waits for its own reply and drains the G2H ring itself, as UcCtChannel's
// blocking requests do); never from the CT receive path. on_event() runs in the CT receive path. process_incoming() runs on one worker at a
// time. One mutex (pending_mutex_) guards the table of waiting requests and the incoming queue; it is never held across a CT call.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSriov.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

enum class UcRelayStatus : uint8_t {
  Ok,               // a RESPONSE_SUCCESS: data0 and the dwords after the header
  BadRequest,       // empty, longer than kRelayMaxDwords, not a host request, or a target that is not a VF number (PF) or not 0 (VF)
  NotReady,         // the CT channel is not enabled, or reset() ended the wait
  Transport,        // the CT exchange that carries the message failed (ct_status() says how)
  Timeout,          // no reply within 2.5 s (also: no free slot within 2.5 s)
  Failure,          // RESPONSE_FAILURE from the remote: error (an errno number, 4.2) and hint
  RetryExhausted,   // kRelayMaxRetries RETRY answers
  ResponseTooLong,  // the reply had more dwords than the caller's buffer
};
const char* uc_relay_status_name(UcRelayStatus status);

struct UcRelayReply {
  uint32_t header = 0;   // the reply's HXG header
  uint32_t data0 = 0;    // success: bits 27:0
  uint16_t error = 0, hint = 0;
  uint32_t length = 0;   // dwords after the header (copied into the caller's buffer)
  uint32_t retries = 0, busy = 0;
  UcCtStatus ct = UcCtStatus::Ok;   // Transport: the CT status
};

enum class UcRelayAnswerKind : uint8_t { Response, Failure, Busy, Retry };
struct UcRelayAnswer {
  UcRelayAnswerKind kind = UcRelayAnswerKind::Failure;
  uint32_t length = 0;            // Response: dwords written to `response`, its HXG RESPONSE_SUCCESS header included
  uint16_t error = 0, hint = 0;   // Failure
  static UcRelayAnswer response(uint32_t dwords) { return UcRelayAnswer{UcRelayAnswerKind::Response, dwords, 0, 0}; }
  static UcRelayAnswer failure(uint16_t error, uint16_t hint = 0) { return UcRelayAnswer{UcRelayAnswerKind::Failure, 0, error, hint}; }
  static UcRelayAnswer busy() { return UcRelayAnswer{UcRelayAnswerKind::Busy, 0, 0, 0}; }
  static UcRelayAnswer retry() { return UcRelayAnswer{UcRelayAnswerKind::Retry, 0, 0, 0}; }
};

class IUcRelayService {
 public:
  // A request, fast request or event from `origin` (PF side: the VFID; VF side: 0, the PF). `response` has room for kRelayMaxDwords. Runs on
  // the worker that called process_incoming(); may send over CT.
  virtual UcRelayAnswer serve(uint32_t origin, ArrayView<const uint32_t> message, ArrayView<uint32_t> response) = 0;
  // Something was queued: schedule a worker that calls process_incoming(). CT receive path.
  virtual void relay_work_ready() = 0;

 protected:
  ~IUcRelayService() = default;
};

struct UcRelayCounters {
  uint64_t requests = 0, replies_matched = 0, unmatched = 0, malformed = 0, incoming = 0, served = 0, dropped = 0, queue_full = 0;
};

inline constexpr uint32_t kRelayMaxPending = 8;    // requests of this side waiting for replies at once
inline constexpr uint32_t kRelayIncomingSlots = 8;  // incoming messages waiting for the worker

class UcRelay {
 public:
  enum class Side : uint8_t { Pf, Vf };
  UcRelay(UcCtChannel& ct, driver::ITimeSource& time, Side side);
  UcRelay(const UcRelay&) = delete;
  UcRelay& operator=(const UcRelay&) = delete;

  void set_service(IUcRelayService* service) { service_ = service; }
  void set_disclose_errors(bool disclose) { disclose_ = disclose; }

  // Sends `message` (an HXG host request) to `target` (PF side: VF 1..63; VF side: 0) and waits for the reply; its dwords after the header
  // go to `response`.
  [[nodiscard]] UcRelayStatus request(uint32_t target, ArrayView<const uint32_t> message, ArrayView<uint32_t> response, UcRelayReply* reply);

  // CT receive path: an event. True when it was this side's relay event (GUC2PF_RELAY_FROM_VF on the PF, GUC2VF_RELAY_FROM_PF on a VF),
  // whether or not it was well formed.
  bool on_event(uint16_t action, ArrayView<const uint32_t> payload);
  // Worker: serves what on_event() queued, oldest first.
  void process_incoming();
  // The channel went down (GuC reset, VF FLR, migration): waiting requests end with NotReady and the incoming queue is dropped.
  void reset();
  // Drops the waiting state and queued messages of one VF (PF side, its FLR).
  void forget(uint32_t vfid);

  UcRelayCounters counters() const;
  Side side() const { return side_; }

 private:
  enum class SlotState : uint8_t { Free, Waiting, Answered, RetryAsked, Aborted };
  struct Pending {
    SlotState state = SlotState::Free;
    uint32_t remote = 0, rid = 0;
    uint32_t header = 0, length = 0;
    bool overflow = false;
    uint32_t busy_seen = 0;
    ArrayView<uint32_t> buffer;
  };
  struct Incoming {
    bool used = false;
    uint32_t origin = 0, rid = 0, length = 0;
    uint64_t sequence = 0;   // arrival order
    uint32_t message[kRelayMaxDwords] = {};
  };

  [[nodiscard]] UcCtStatus send(uint32_t remote, uint32_t rid, ArrayView<const uint32_t> message);
  // on_event's locked part: queues or matches the message; true when a full queue must be answered with RETRY now.
  bool queue_or_match(ArrayView<const uint32_t> payload, uint32_t* retry_origin, uint32_t* retry_rid);
  void reply_now_retry(uint32_t origin, uint32_t rid);
  uint32_t next_rid();

  UcCtChannel& ct_;
  driver::ITimeSource& time_;
  const Side side_;
  IUcRelayService* service_ = nullptr;
  bool disclose_ = false;

  mutable kernel::Mutex pending_mutex_;
  uint32_t last_rid_ = 0;
  Pending pending_[kRelayMaxPending];
  Incoming incoming_[kRelayIncomingSlots];
  uint64_t incoming_sequence_ = 0;
  UcRelayCounters counters_;
  // The worker's copy of the message it serves and its reply (process_incoming runs on one worker at a time).
  kernel::Mutex worker_mutex_;
  uint32_t work_message_[kRelayMaxDwords] = {};
  uint32_t work_response_[kRelayMaxDwords] = {};
};

}  // namespace hardware::intel_uc
