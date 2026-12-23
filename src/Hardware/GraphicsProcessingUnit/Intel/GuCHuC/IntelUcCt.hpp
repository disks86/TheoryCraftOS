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

// The CT (command transport) channel to the GuC (docs/Hardware/Intel/GuCHuC.md 6.3, 8.6): two rings in GGTT memory, host-to-GuC (H2G) and
// GuC-to-host (G2H), each with a 64-byte descriptor {head, tail, status}. The channel
//   - lays the rings out as xe does (graphics IP 12.00 and later) or as i915 does (Gen9, Gen11) and registers them over MMIO with the six
//     HOST2GUC_SELF_CFG KLVs, then HOST2GUC_CONTROL_CTB (enable());
//   - sends fast requests (no answer on success; a failure answer carries the fence with bit 15 set) and blocking requests (the caller waits
//     for the answer with the same fence: busy waits again, retry resends after 5 ms x attempt up to 50 times, 1 s per wait);
//   - keeps G2H credit: a message that will be answered or completed by an event reserves the length of that answer in the G2H ring, and
//     the host only promises part of the ring (xe: half, i915: three quarters) so that unsolicited events always fit;
//   - drains the G2H ring (receive()): answers go to their waiter, events to the listener;
//   - detects a broken channel (bad descriptor status, indices outside the ring, a message longer than what is there, an answer to an
//     untracked fence, a message not from the GuC, a wait without progress) and reports it once through IUcCtListener::on_broken: the owner
//     then resets the GT and reloads the GuC (8.6); every later call fails with UcCtStatus::Broken until enable() runs again.
//
// Threads and locks. Any thread may send and receive. Three locks, never held across each other except as said:
//   h2g_mutex_      writing the H2G ring (held only while one message is written; never while waiting);
//   receive_mutex_  draining the G2H ring and calling the listener, so that events reach it in ring order;
//   pending_mutex_  the table of waiting blocking requests and the record of recent fast requests (innermost).
// Senders that must wait (no space, no credit, an answer) call try_receive() and sleep through ITimeSource between attempts: they work with
// no interrupt and no thread (the owner's interrupt path calls receive() as well). The listener runs with receive_mutex_ held: it may send
// fast requests with UcCtWait::No, and must not call receive() or send blocking requests.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::intel_uc {

// --- Layout (8.6)
enum class UcCtLayout : uint8_t { Xe, I915 };

struct UcCtGeometry {
  bool split = false;                 // xe: two allocations, H2G and G2H; i915: one
  uint32_t h2g_descriptor = 0;        // byte offsets inside the allocation of that direction
  uint32_t h2g_ring = 0, h2g_ring_bytes = 0;
  uint32_t g2h_descriptor = 0;
  uint32_t g2h_ring = 0, g2h_ring_bytes = 0;
  uint32_t h2g_allocation_bytes = 0;  // the single allocation when !split
  uint32_t g2h_allocation_bytes = 0;  // 0 when !split
  uint32_t g2h_reserve_divisor = 0;   // the host keeps g2h_ring / divisor back for unsolicited events
};

constexpr UcCtGeometry uc_ct_geometry(UcCtLayout layout) {
  UcCtGeometry g;
  if (layout == UcCtLayout::I915) {
    g.split = false;
    g.h2g_descriptor = 0;
    g.g2h_descriptor = 2048;
    g.h2g_ring = 4096;
    g.h2g_ring_bytes = 4096;
    g.g2h_ring = 8192;
    g.g2h_ring_bytes = 16384;
    g.h2g_allocation_bytes = 8192 + 16384;
    g.g2h_allocation_bytes = 0;
    g.g2h_reserve_divisor = 4;
  } else {
    g.split = true;
    g.h2g_descriptor = 0;
    g.h2g_ring = 4096;
    g.h2g_ring_bytes = 16384;
    g.g2h_descriptor = 2048;
    g.g2h_ring = 4096;
    g.g2h_ring_bytes = 128 * 1024;
    g.h2g_allocation_bytes = 4096 + 16384;
    g.g2h_allocation_bytes = 4096 + 128 * 1024;
    g.g2h_reserve_divisor = 2;
  }
  return g;
}
constexpr UcCtLayout uc_ct_layout(const UcPlatform& p) { return uc_follows_i915(p) ? UcCtLayout::I915 : UcCtLayout::Xe; }

// Descriptor dwords and status bits (8.6).
inline constexpr uint32_t kCtDescHead = 0, kCtDescTail = 1, kCtDescStatus = 2, kCtDescriptorBytes = 64;
inline constexpr uint32_t kCtStatusOverflow = 1u << 0, kCtStatusUnderflow = 1u << 1, kCtStatusMismatch = 1u << 2, kCtStatusDisabled = 1u << 3;

// CT message header (8.6): 31:16 fence, 15:12 format (0 = HXG), 7:0 length of the HXG message in dwords.
inline constexpr uint32_t kCtFormatHxg = 0;
constexpr uint32_t ct_header(uint16_t fence, uint32_t hxg_dwords) { return (uint32_t{fence} << 16) | (kCtFormatHxg << 12) | (hxg_dwords & 0xFF); }
constexpr uint16_t ct_header_fence(uint32_t header) { return static_cast<uint16_t>(header >> 16); }
constexpr uint32_t ct_header_format(uint32_t header) { return (header >> 12) & 0xF; }
constexpr uint32_t ct_header_length(uint32_t header) { return header & 0xFF; }

inline constexpr uint32_t kCtMaxHxgDwords = 255;                 // NUM_DWORDS is 8 bits
inline constexpr uint32_t kCtMaxMessageDwords = kCtMaxHxgDwords + 1;
inline constexpr uint32_t kCtBlockingCreditDwords = kCtMaxMessageDwords;   // a blocking request reserves the longest answer
inline constexpr uint16_t kCtFenceUntracked = 0x8000;            // bit 15: no answer is tracked (fast requests)
inline constexpr uint16_t kCtFenceMask = 0x7FFF;

// Timing (8.6, 6.5), in microseconds.
inline constexpr uint64_t kCtResponseTimeoutUs = 1'000'000;      // per wait for an answer; a busy answer starts a new wait
inline constexpr uint64_t kCtRetryStepUs = 5'000;                 // a retry answer: resend after 5 ms x attempt
inline constexpr uint32_t kCtMaxRetries = 50;
inline constexpr uint64_t kCtSpaceTimeoutUs = 1'000'000;         // no space or credit and no progress for this long: the channel is dead
inline constexpr uint64_t kCtWaitPollUs = 100;                   // how often a waiter looks at the G2H ring itself
inline constexpr uint64_t kCtSafeModePollUs = 100'000;           // xe polls G2H this often when the device has no MSI/MSI-X
inline constexpr uint32_t kCtMaxWaiters = 16;                    // blocking requests in flight at once
inline constexpr uint32_t kCtFastRecord = 32;                    // recent fast requests remembered to name a failure's action
inline constexpr uint32_t kCtMaxBatch = 16;                      // messages in one send_fast_batch (xe batches up to 16 page-fault replies)

enum class UcCtStatus : uint8_t {
  Ok,
  NotEnabled,        // enable() has not run (or disable() ran)
  Broken,            // the channel broke; the GT must be reset
  OutOfMemory,       // no GGTT memory for the rings
  RegisterFailed,    // a SELF_CFG or CONTROL_CTB exchange over MMIO failed or was refused
  BadRequest,        // empty, longer than 255 dwords, or the header is not a host request of the kind asked for
  NoSpace,           // UcCtWait::No and no room or credit now
  Timeout,           // no answer within 1 s (the channel is then broken as well)
  Failure,           // RESPONSE_FAILURE: error and hint in the reply
  RetryExhausted,    // 50 retry answers
  ResponseTooLong,   // the answer had more dwords than the caller's buffer
  Busy,              // stop(): requests or completion events are still outstanding (nothing changed)
};
const char* uc_ct_status_name(UcCtStatus status);

enum class UcCtBreak : uint8_t {
  None,
  DescriptorStatus,   // a descriptor's status word reports an error
  BadIndex,           // head or tail outside the ring
  BadLength,          // a message longer than what the ring holds
  BadFormat,          // a CT header whose format is not HXG
  BadOrigin,          // a G2H message not marked as from the GuC
  BadType,            // a G2H message that is neither an answer nor an event
  UntrackedFence,     // an answer to a fence nobody waits for
  NoProgress,         // no space or credit for 1 s
  ResponseTimeout,    // a blocking request got no answer within 1 s
};
const char* uc_ct_break_name(UcCtBreak reason);

enum class UcCtWait : uint8_t { No, Yes };

struct UcCtReply {
  uint32_t header = 0;        // the answer's HXG header
  uint32_t data0 = 0;         // success: bits 27:0
  uint16_t error = 0, hint = 0;
  uint32_t length = 0;        // answer dwords after the header (copied into the caller's buffer)
  uint32_t retries = 0, busy = 0;
};

class IUcCtListener {
 public:
  // An event (HXG type 1): its action, DATA0 and the dwords after the HXG header.
  virtual void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) = 0;
  // A fast request was refused. `action` is 0 when the request is no longer in the record of recent ones.
  virtual void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) = 0;
  // The channel broke (called once per enable()); the owner resets the GT and reloads the GuC. May run with a channel lock held: record the
  // reason and schedule the reset, do not call the channel from here.
  virtual void on_broken(UcCtBreak reason) = 0;

 protected:
  ~IUcCtListener() = default;
};

struct UcCtCounters {
  uint64_t sent = 0, received = 0, events = 0, wraps = 0, fast_failures = 0, credit_underflows = 0, skipped = 0;
};

class UcCtChannel {
 public:
  // `ggtt_floor` and `ggtt_top` bound the GGTT addresses the GuC can reach (UcWopcmLayout::ggtt_floor(), kGucGgttTop).
  UcCtChannel(UcMmioTransport& mmio, IUcGgtt& ggtt, driver::ITimeSource& time, const UcPlatform& platform, uint64_t ggtt_floor, uint64_t ggtt_top);
  UcCtChannel(const UcCtChannel&) = delete;
  UcCtChannel& operator=(const UcCtChannel&) = delete;

  void set_listener(IUcCtListener* listener) { listener_ = listener; }

  // Allocates the rings (first time only), zeroes them and their descriptors, registers them and enables the channel. Run after every GuC
  // boot. On failure nothing stays enabled; the memory is kept for the next try (release() frees it).
  [[nodiscard]] UcCtStatus enable();
  // HOST2GUC_CONTROL_CTB(0) when `tell_guc` (the GuC is alive), then marks the channel down; waiting requests end with NotEnabled.
  [[nodiscard]] UcCtStatus disable(bool tell_guc);
  // Frees the rings (after disable()).
  void release();

  // Runtime suspend with the GuC kept loaded (15.3, xe in D3hot): the channel stops on the host side only and stays registered in the
  // GuC. Only when nothing is outstanding (all G2H credit back): Busy otherwise, and the channel goes on. NotEnabled when it is not enabled.
  [[nodiscard]] UcCtStatus stop();
  // Back from stop(): the H2G ring's contents are cleared, the host's tail moves to the GuC's head (anything the GuC did not take is
  // dropped) and the channel works again. NotEnabled when it was not stopped; Broken when the descriptor's head lies outside the ring.
  [[nodiscard]] UcCtStatus restart();
  bool stopped() const { return __atomic_load_n(&stopped_, __ATOMIC_ACQUIRE) != 0; }

  // A fast request: `message` is the whole HXG message, its header a host FastRequest. `g2h_dwords` is the length of the completion event it
  // will cause (CT header included; 0 for none), reserved as credit until that event arrives.
  [[nodiscard]] UcCtStatus send_fast(ArrayView<const uint32_t> message, uint32_t g2h_dwords, UcCtWait wait = UcCtWait::Yes);
  // Several fast requests without completion events (e.g. page-fault replies, 9.2), written one after the other and published with one tail
  // update and one doorbell (more only when the ring fills on the way). `messages` holds them back to back, `lengths` their dword counts (at
  // most kCtMaxBatch). Nothing is sent when one of them is malformed.
  [[nodiscard]] UcCtStatus send_fast_batch(ArrayView<const uint32_t> messages, ArrayView<const uint8_t> lengths, UcCtWait wait = UcCtWait::Yes);
  // A blocking request: `message` is the whole HXG message, its header a host Request. The answer's dwords after its header go to
  // `response` (may be empty).
  [[nodiscard]] UcCtStatus send_blocking(ArrayView<const uint32_t> message, ArrayView<uint32_t> response, UcCtReply* reply);

  // Drains the G2H ring. try_receive() returns at once when another thread is draining it.
  void receive();
  bool try_receive();

  bool enabled() const { return __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE); }
  bool broken() const { return __atomic_load_n(&broken_, __ATOMIC_ACQUIRE) != 0; }
  UcCtBreak break_reason() const { return static_cast<UcCtBreak>(__atomic_load_n(&broken_, __ATOMIC_ACQUIRE)); }
  UcCtLayout layout() const { return layout_; }
  const UcCtGeometry& geometry() const { return geometry_; }
  uint64_t h2g_descriptor_ggtt() const;
  uint64_t h2g_ring_ggtt() const;
  uint64_t g2h_descriptor_ggtt() const;
  uint64_t g2h_ring_ggtt() const;
  uint32_t credits_total() const { return credits_total_; }
  uint32_t credits_available() const { return __atomic_load_n(&credits_, __ATOMIC_ACQUIRE); }
  UcCtCounters counters() const;

 private:
  enum class Write : uint8_t { Done, NoRoom, Broken, Down };
  enum class SlotState : uint8_t { Free, Waiting, Busy, Answered, Aborted };
  struct Waiter {
    uint16_t fence = 0;
    SlotState state = SlotState::Free;
    uint32_t header = 0;
    uint32_t length = 0;          // dwords after the header in the answer
    bool overflow = false;        // the answer did not fit in `buffer`
    ArrayView<uint32_t> buffer;
    uint64_t busy_seen = 0;       // busy answers seen (the waiter restarts its wait when this changes)
  };
  struct FastRecord {
    uint16_t fence = 0, action = 0;
    uint32_t credit = 0;   // G2H credit the request holds for its completion event (given back if it is refused)
  };

  [[nodiscard]] UcCtStatus register_rings();
  [[nodiscard]] bool self_config(uint16_t key, uint64_t value, uint32_t length);
  [[nodiscard]] Write write_message(uint16_t fence, ArrayView<const uint32_t> message, uint32_t credit);
  // write_message's parts, with h2g_.mutex held: write one message (the descriptor's tail is not updated), then publish the tail and ring.
  [[nodiscard]] Write write_locked(uint16_t fence, ArrayView<const uint32_t> message, uint32_t credit);
  void publish_locked();
  [[nodiscard]] UcCtStatus send_with_wait(uint16_t fence, ArrayView<const uint32_t> message, uint32_t credit, UcCtWait wait);
  uint16_t next_fence(bool tracked);
  bool take_credit(uint32_t dwords);
  void give_credit(uint32_t dwords);
  void drain();
  void handle(ArrayView<const uint32_t> message);
  void mark_broken(UcCtBreak reason);
  void abort_waiters();
  [[nodiscard]] bool reset_rings();

  UcMmioTransport& mmio_;
  IUcGgtt& ggtt_;
  driver::ITimeSource& time_;
  IUcCtListener* listener_ = nullptr;
  const UcCtLayout layout_;
  const UcCtGeometry geometry_;
  const uint64_t floor_, top_;
  UcGgttAllocation h2g_memory_, g2h_memory_;   // g2h_memory_ unused when !geometry_.split
  UcSharedDwords h2g_desc_, h2g_ring_, g2h_desc_, g2h_ring_;
  uint32_t credits_total_ = 0;
  uint32_t enabled_ = 0;   // (bool as a word: read without a lock)
  uint32_t broken_ = 0;    // a UcCtBreak, 0 = None
  uint32_t stopped_ = 0;   // stop() ran and restart() did not yet (changed under h2g_.mutex)

  // Writer side: touched by senders under h2g_mutex_.
  struct alignas(kCacheLineBytes) Writer {
    mutable kernel::Mutex mutex;
    uint32_t tail = 0;          // dwords
    uint32_t head_cache = 0;    // last head read from the descriptor
    uint16_t fence = 0;
    uint64_t sent = 0, wraps = 0;
  } h2g_;
  // Credits: taken by senders, given back by the receiver.
  alignas(kCacheLineBytes) uint32_t credits_ = 0;
  // Reader side: touched under receive_mutex_.
  struct alignas(kCacheLineBytes) Reader {
    mutable kernel::Mutex mutex;
    uint32_t head = 0;
    uint64_t received = 0, events = 0, skipped = 0, credit_underflows = 0, fast_failures = 0;
    uint32_t message[kCtMaxMessageDwords] = {};
  } g2h_;
  // Waiters and the fast-request record: under pending_mutex_.
  kernel::Mutex pending_mutex_;
  Waiter waiters_[kCtMaxWaiters];
  FastRecord fast_[kCtFastRecord];
  uint32_t fast_next_ = 0;
};

}  // namespace hardware::intel_uc
