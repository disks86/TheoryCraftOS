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

// The RTKit layer over the coprocessor's mailbox (Agx.md 6.2): the management protocol and its boot handshake (7.2 step 13), the system
// endpoints (crash log, syslog, debug, I/O report, OS log) with their shared buffers, the stop sequence (15.3), and the hand-over of
// application-endpoint messages (0x20 and above: the GPU firmware's own, 6.3) to the owner.
//
// Threading: one thread at a time drives an AgxRtkit (the device's dispatcher: it calls poll() from its deferred work or its wait loops);
// the methods are not reentrant and must not be called from the IAgxRtkitHost callbacks. Waits sleep through the ITimeSource; never call
// them from an interrupt routine.
#pragma once
#include <stdint.h>
#include "AgxMailbox.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::agx {

namespace rtkit {
inline constexpr uint8_t kEndpointManagement = 0, kEndpointCrashLog = 1, kEndpointSyslog = 2, kEndpointDebug = 3, kEndpointIoReport = 4, kEndpointOsLog = 8;
inline constexpr uint8_t kFirstApplicationEndpoint = 0x20;

// Management message types (payload bits 59..52).
inline constexpr uint32_t kHello = 1, kHelloReply = 2, kStartEndpoint = 5, kSetIopPowerState = 6, kSetIopPowerStateAck = 7, kEpMap = 8,
                          kSetApPowerState = 0xB;
// Power states.
inline constexpr uint32_t kPowerOff = 0x00, kPowerSleep = 0x01, kPowerIdle = 0x201, kPowerQuiesced = 0x10, kPowerOn = 0x20, kPowerInit = 0x220;
inline constexpr uint32_t kMinVersion = 11, kMaxVersion = 12;

constexpr uint64_t field(uint64_t value, uint32_t shift, uint32_t bits) { return (value & ((uint64_t{1} << bits) - 1)) << shift; }
constexpr uint64_t take(uint64_t payload, uint32_t shift, uint32_t bits) { return (payload >> shift) & ((uint64_t{1} << bits) - 1); }
constexpr uint32_t type_of(uint64_t payload) { return static_cast<uint32_t>(take(payload, 52, 8)); }
constexpr uint64_t management(uint32_t type, uint64_t rest) { return field(type, 52, 8) | rest; }

constexpr uint64_t hello_reply(uint32_t version) { return management(kHelloReply, field(version, 0, 16) | field(version, 16, 16)); }
// `flag` 2 starts an endpoint, 1 stops it (15.3).
constexpr uint64_t start_endpoint(uint8_t endpoint, uint32_t flag = 2) { return management(kStartEndpoint, field(endpoint, 32, 8) | field(flag, 0, 2)); }
constexpr uint64_t set_iop_power_state(uint32_t state) { return management(kSetIopPowerState, field(state, 0, 16)); }
constexpr uint64_t set_ap_power_state(uint32_t state) { return management(kSetApPowerState, field(state, 0, 16)); }
constexpr uint64_t epmap_reply(uint32_t base, bool last) { return management(kEpMap, field(base, 32, 3) | (last ? uint64_t{1} << 51 : uint64_t{1})); }

// Buffer requests of the crash-log, syslog and I/O-report endpoints: type 1 in 59..52, size in 4 KiB units in 51..44, IOVA in 43..0.
inline constexpr uint32_t kBufferRequest = 1;
constexpr uint64_t buffer_message(uint32_t pages, uint64_t iova) { return field(kBufferRequest, 52, 8) | field(pages, 44, 8) | field(iova, 0, 44); }
// The OS log's: type in 63..56, size in bytes in 55..36, IOVA / 4096 in 35..0.
constexpr uint32_t oslog_type_of(uint64_t payload) { return static_cast<uint32_t>(take(payload, 56, 8)); }
constexpr uint64_t oslog_buffer_message(uint32_t bytes, uint64_t iova) { return field(kBufferRequest, 56, 8) | field(bytes, 36, 20) | field(iova >> 12, 0, 36); }
// Syslog.
inline constexpr uint32_t kSyslogInit = 8, kSyslogLog = 5;
inline constexpr uint32_t kSyslogContextOffset = 8, kSyslogContextBytes = 24, kSyslogTextOffset = 0x20;
// I/O report messages that must be echoed.
inline constexpr uint32_t kIoReportUpdate = 8, kIoReportStart = 0xC;
}  // namespace rtkit

// A shared buffer the coprocessor asked for: where the CPU sees it and the address the coprocessor uses.
struct RtkitBuffer {
  ByteView cpu;
  uint64_t iova = 0;
};

// What the RTKit layer needs from the device that owns it.
class IAgxRtkitHost {
 public:
  // Allocates `bytes` of memory the coprocessor can reach for a system endpoint's buffer, mapped into its address space; Ok fills `out`.
  [[nodiscard]] virtual Status allocate_buffer(uint8_t endpoint, uint64_t bytes, RtkitBuffer* out) = 0;
  // Gives back what allocate_buffer() returned (on stop, or when a later step of the request fails).
  virtual void free_buffer(uint8_t endpoint, const RtkitBuffer& buffer) = 0;
  // A message on an application endpoint (0x20 and above).
  virtual void application_message(uint8_t endpoint, uint64_t payload) = 0;
  // One syslog line (the context and the text, both cut at their first NUL).
  virtual void syslog_line(StringView context, StringView text) = 0;
  // The coprocessor reported a crash; its log is in `crash_log` (empty when it never asked for a buffer).
  virtual void crashed(ConstByteView crash_log) = 0;

 protected:
  constexpr IAgxRtkitHost() = default;
  ~IAgxRtkitHost() = default;
};

class AgxRtkit {
 public:
  static constexpr uint64_t kWaitTimeoutUs = 1'000'000;   // every wait of the handshake: 1000 ms (6.2)
  static constexpr uint64_t kPollIntervalUs = 100;

  AgxRtkit(AgxMailbox& mailbox, driver::ITimeSource& time, IAgxRtkitHost& host) : mailbox_(mailbox), time_(time), host_(host) {}
  ~AgxRtkit() { release_buffers(); }
  AgxRtkit(const AgxRtkit&) = delete;
  AgxRtkit& operator=(const AgxRtkit&) = delete;

  // The boot handshake of 7.2 step 13: HELLO and the version, the endpoint map, START_EP of every system endpoint it lists, the IOP power
  // acknowledgement ON, then AP power ON. NoDevice for a version outside 11..12 or a crash; Io for a power acknowledgement of another
  // state; TimedOut when an answer does not come within 1000 ms; the mailbox's status when a send fails.
  [[nodiscard]] Status boot();

  // Starts an application endpoint (only while running).
  [[nodiscard]] Status start_endpoint(uint8_t endpoint);
  // Sends on an application endpoint (only while running: NoDevice otherwise).
  [[nodiscard]] Status send(uint8_t endpoint, uint64_t payload);

  // Takes every waiting message and handles it. False when a message could not be handled (a failed echo or reply send); the rest are
  // still drained.
  [[nodiscard]] bool poll();

  // The stop sequence of 15.3: stop every started application endpoint, AP QUIESCED (wait until the acknowledged AP state is no longer
  // ON), then IOP QUIESCED and its acknowledgement. Afterwards running() is false. The coprocessor cannot be booted again (Open gaps).
  [[nodiscard]] Status shutdown();

  bool running() const;
  bool crashed() const { return crashed_; }
  uint32_t version() const { return version_; }
  uint32_t iop_power_state() const { return iop_state_; }
  uint32_t ap_power_state() const { return ap_state_; }
  // The endpoints the coprocessor listed (bit n of word n / 64).
  bool has_endpoint(uint8_t endpoint) const { return (endpoints_[endpoint / 64] >> (endpoint % 64)) & 1; }
  bool endpoint_started(uint8_t endpoint) const { return (started_[endpoint / 64] >> (endpoint % 64)) & 1; }
  const RtkitBuffer* buffer(uint8_t endpoint) const;
  // Counters for the log: messages nobody could interpret, buffer requests refused.
  uint32_t unknown_messages() const { return unknown_; }
  uint32_t refused_buffers() const { return refused_buffers_; }

 private:
  enum Slot : uint8_t { kSlotCrashLog, kSlotSyslog, kSlotIoReport, kSlotOsLog, kSlotCount };
  struct Buffer {
    RtkitBuffer buffer;
    bool allocated = false;
  };

  [[nodiscard]] bool handle(MailboxMessage message);
  [[nodiscard]] bool handle_management(uint64_t payload);
  [[nodiscard]] bool handle_buffer_request(uint8_t endpoint, uint64_t bytes, uint64_t iova, bool oslog);
  [[nodiscard]] bool handle_syslog_entry(uint64_t payload);
  [[nodiscard]] Status send_raw(uint8_t endpoint, uint64_t payload);
  // Polls the mailbox until `ready()` or the timeout.
  template <class Ready>
  [[nodiscard]] Status wait(Ready&& ready);
  static int slot_of(uint8_t endpoint);
  void release_buffers();
  void mark(uint64_t* bits, uint8_t endpoint) { bits[endpoint / 64] |= uint64_t{1} << (endpoint % 64); }
  void unmark(uint64_t* bits, uint8_t endpoint) { bits[endpoint / 64] &= ~(uint64_t{1} << (endpoint % 64)); }

  AgxMailbox& mailbox_;
  driver::ITimeSource& time_;
  IAgxRtkitHost& host_;
  uint64_t endpoints_[4] = {}, started_[4] = {};
  Buffer buffers_[kSlotCount];
  uint32_t version_ = 0;
  uint32_t iop_state_ = rtkit::kPowerOff, ap_state_ = rtkit::kPowerOff;
  bool hello_seen_ = false, hello_failed_ = false, epmap_done_ = false, iop_acked_ = false, ap_acked_ = false;
  bool crash_buffer_requested_ = false, crashed_ = false, stopped_ = false;
  uint32_t syslog_entries_ = 0, syslog_message_bytes_ = 0;
  uint32_t unknown_ = 0, refused_buffers_ = 0;
  Status failure_ = Status::Ok;   // the first send failure inside a handler, reported by the wait that is running
};

}  // namespace hardware::agx
