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

// The two command channels to the GMU firmware (docs/Hardware/Qualcomm/AdrenoGmu.md sections 10.2, 10.11 and 10.12):
//
// - AdrenoGmuHfiChannel: send an HFI command and wait for its acknowledgement (MSGQ poll, error messages skipped, acknowledgements matched by
//   the echoed id and sequence number, the error word, and from HFI 2.5 on the status word), and the legacy and v2 startup sequences;
// - AdrenoGmuOob: the out-of-band register handshakes (legacy, v2 and the A612 RGMU bit sets), with the perf-counter request reference-counted.
//
// Neither locks. The GMU instance that owns them serializes every use (one command in flight at a time, as both reference drivers do), and
// they are never used from an interrupt routine: send() and set() wait through the ITimeSource.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"

namespace hardware::adreno_gmu {

enum class HfiResult : uint8_t {
  Ok,
  NotReady,       // bind() was not called, or the queues are not initialized
  QueueFull,      // the command queue had no room (the queue's dropped count went up)
  Timeout,        // no acknowledgement within 1 s
  Rejected,       // the acknowledgement's error word (or, from HFI 2.5, its status) is non-zero
  NotSupported,   // HFI 2.5 status 8: the firmware does not know the message (an optional feature can be skipped)
  Corrupt,        // the response queue holds an impossible index or size
  BadMessage,     // the message is longer than a header can describe, or a builder refused its input
  // HWSCHED (a request handler is set; AdrenoGmu.Hfi.md sections 4 and 9.1):
  FirmwareError,  // the GMU sent ERR (id 100): a fatal GMU fault
  Hung,           // an acknowledgement's dword 2 is 0xffffffff: the GMU is hung
  Unexpected,     // the GMU sent a message the host may not receive now (Hfi.md 9.1 step 7: any id but the four requests)
  RequestFailed,  // a request of the GMU could not be served (no memory, a malformed request, a refused mapping)
};
const char* hfi_result_name(HfiResult result);

// HFI 2.5 status codes (Hfi.md section 4).
enum HfiStatus : uint32_t {
  kHfiStatusSuccess = 0, kHfiStatusFatal = 1, kHfiStatusNoMemory = 2, kHfiStatusInvalid = 3, kHfiStatusNullPointer = 4, kHfiStatusOutOfBounds = 5,
  kHfiStatusTimeout = 6, kHfiStatusNotSupported = 7, kHfiStatusNoEntry = 8,
};

// What an acknowledgement carried.
struct HfiReply {
  static constexpr uint32_t kMaxWords = 32;
  uint32_t value = 0;    // dword 2: the error word (the return value from HFI 2.5 on)
  uint32_t status = 0;   // dword 3 from HFI 2.5 on, else 0
  uint32_t word[kMaxWords] = {};   // the payload after the result word(s)
  uint32_t count = 0;
};

// Serves the messages the GMU sends while the host waits for an acknowledgement, and after start (KGSL's HWSCHED mode, AdrenoGmu.Hfi.md
// section 9.1 step 7). `message` is one whole message as read from the response queue, header first (its length bounds every read). The handler
// may answer through AdrenoGmuHfiChannel::send_reply(). Anything but Ok ends the wait with that result.
class IAdrenoGmuRequestHandler {
 public:
  [[nodiscard]] virtual HfiResult serve(ArrayView<const uint32_t> message) = 0;

 protected:
  IAdrenoGmuRequestHandler() = default;
  ~IAdrenoGmuRequestHandler() = default;
};

class AdrenoGmuHfiChannel {
 public:
  static constexpr uint64_t kAckTimeoutUs = 1'000'000;
  static constexpr uint64_t kAckPollUs = 100;

  void bind(AdrenoGmuRegisterMap& map, AdrenoGmuHfiQueues& queues, driver::ITimeSource& time);
  bool bound() const { return map_ != nullptr; }
  // The firmware's HFI version word (MAJOR 31:28, MINOR 27:16): from 2.5 on, acknowledgements carry a status word (Hfi.md 4).
  void set_firmware_hfi_version(uint32_t version) { hfi_version_ = version; }
  bool status_word() const;

  // Sends message `id` with `payload` and waits for its acknowledgement.
  [[nodiscard]] HfiResult send(uint32_t id, ArrayView<const uint32_t> payload, HfiReply* reply = nullptr);
  [[nodiscard]] HfiResult send(uint32_t id, const HfiPayload& payload, HfiReply* reply = nullptr) { return send(id, payload.view(), reply); }
  // The same with header flags (kHfiHeaderNop | kHfiHeaderRecord, bits 18-19; anything else is BadMessage): the recorded second START of a
  // warm-boot-enabled cold boot (Hfi.md 9.1 step 8).
  [[nodiscard]] HfiResult send_flagged(uint32_t id, uint32_t header_flags, ArrayView<const uint32_t> payload, HfiReply* reply = nullptr);

  // HWSCHED mode: every message that is neither an acknowledgement of the command nor (without a handler) skipped goes to `handler`, ERR
  // included; an acknowledgement whose dword 2 is 0xffffffff is Hung. Null (the default) restores the Linux behaviour: ERR is counted and
  // skipped, other messages skipped.
  void set_request_handler(IAdrenoGmuRequestHandler* handler) { handler_ = handler; }
  IAdrenoGmuRequestHandler* request_handler() const { return handler_; }
  // Warm-boot recording (Hfi.md 9.8): while on, every message written to the command queue (replies included) carries the RECORD bit, except
  // START, GET_VALUE, GX_BW_PERF_VOTE and WARMBOOT_CMD, which are never recorded.
  void set_recording(bool on) { recording_ = on; }
  bool recording() const { return recording_; }

  // Answers a request of the GMU (MEM_ALLOC, GMU_CNTR_REGISTER, CONTEXT_BAD; AdrenoGmu.Hfi.md sections 9.2, 9.4, 9.7): an acknowledgement-type
  // message (header type 1) with id `id` and the next sequence number on the command queue, then the doorbell. It does not wait: the firmware
  // does not acknowledge a reply.
  [[nodiscard]] HfiResult send_reply(uint32_t id, ArrayView<const uint32_t> payload);
  [[nodiscard]] HfiResult send_reply(uint32_t id, const HfiPayload& payload) { return send_reply(id, payload.view()); }

  // Diagnostics: error messages (id 100) seen, the last one's code, acknowledgements and other messages skipped while waiting.
  uint32_t error_messages() const { return error_messages_; }
  uint32_t last_error_code() const { return last_error_code_; }
  uint32_t skipped_messages() const { return skipped_; }
  uint32_t last_sequence() const { return sequence_; }

 private:
  AdrenoGmuRegisterMap* map_ = nullptr;
  AdrenoGmuHfiQueues* queues_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  [[nodiscard]] HfiResult post(uint32_t id, uint32_t type, uint32_t flags, ArrayView<const uint32_t> payload, uint32_t* sequence);
  [[nodiscard]] HfiResult wait(uint32_t id, uint32_t sequence, HfiReply* reply);
  IAdrenoGmuRequestHandler* handler_ = nullptr;
  bool recording_ = false;

  uint32_t hfi_version_ = 0;
  uint32_t sequence_ = 0;
  uint32_t error_messages_ = 0, last_error_code_ = 0, skipped_ = 0;
};

// ------------------------------------------------------------------------------------------------------------------------------ startup

// Everything the startup sequences send (section 10.11). The tables are built by AdrenoGmuVotes; the caller keeps them alive.
struct HfiStartInput {
  PerfTableInput perf;
  const BandwidthTable* bandwidth = nullptr;
  bool ifpc = false;                    // the idle level is IFPC
  // Legacy only.
  BootState boot_state = BootState::Cold;
  uint32_t debug_address = 0, debug_bytes = 0;
};
// What the sequence did, for the caller's log and the tests.
struct HfiStartReport {
  HfiResult result = HfiResult::Ok;
  uint32_t failed_message = 0xffffffffu;   // the id that failed (0xffffffff: none)
  uint32_t firmware_version = 0;           // legacy: the FW_VERSION reply
  bool sent_acd = false, sent_clx = false, sent_limits = false, test_failed = false;
};

// Legacy (A630 family): INIT, FW_VERSION, PERF_TABLE v1, BW_TABLE, TEST (a TEST failure is ignored).
[[nodiscard]] HfiStartReport start_hfi_legacy(AdrenoGmuHfiChannel& channel, const ChipInfo& chip, const HfiStartInput& input);
// HFI v2: PERF_TABLE (TABLE type 1 on A8xx), BW_TABLE, FEATURE_CTRL(ACD) + ACD when a level has one, FEATURE_CTRL(CLX) + CLX_TBL and
// FEATURE_CTRL(IFF_PCLX) + limits TABLE when the chip has them, FEATURE_CTRL(IFPC, 1, 0x1680), FEATURE_CTRL(THINMEM_CFG), CORE_FW_START, START.
[[nodiscard]] HfiStartReport start_hfi_v2(AdrenoGmuHfiChannel& channel, const ChipInfo& chip, const HfiStartInput& input);

// ------------------------------------------------------------------------------------------------------------------------------ OOB

enum class OobRequest : uint8_t { Gpu, PerfCounter, BootSlumber, Dcvs };
enum class OobStatus : uint8_t {
  Ok,
  Timeout,        // the acknowledgement bit did not set within the timeout
  NotAvailable,   // the request does not exist for this power control (BOOT_SLUMBER and DCVS outside legacy; anything on a wrapper chip)
};
const char* oob_status_name(OobStatus status);

// The bits of one request: set and clear in HOST2GMU_INTR_SET, ack in GMU2HOST_INTR_INFO (section 10.12, Hfi.md 10).
struct OobBits {
  uint8_t set, ack, clear;
};
[[nodiscard]] bool oob_bits(PowerControl power, OobRequest request, OobBits* out);

class AdrenoGmuOob {
 public:
  static constexpr uint64_t kTimeoutUs = 10'000;   // Linux; KGSL waits 100 ms
  static constexpr uint64_t kPollUs = 100;

  void bind(AdrenoGmuRegisterMap& map, driver::ITimeSource& time, PowerControl power);
  // Sets the request and waits for its acknowledgement, which is then cleared. On a timeout `last_info()` holds GMU2HOST_INTR_INFO.
  [[nodiscard]] OobStatus set(OobRequest request);
  // Releases the request.
  [[nodiscard]] OobStatus clear(OobRequest request);
  // The perf-counter request with a reference count (KGSL): the first holder sets it, the last one clears it.
  [[nodiscard]] OobStatus acquire_perf_counter();
  [[nodiscard]] OobStatus release_perf_counter();
  uint32_t perf_counter_holders() const { return perf_counter_holders_; }
  // Forgets the holders (the GMU was stopped: the firmware has no request any more).
  void forget_perf_counter() { perf_counter_holders_ = 0; }
  uint32_t last_info() const { return last_info_; }

 private:
  AdrenoGmuRegisterMap* map_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  PowerControl power_ = PowerControl::Wrapper;
  uint32_t perf_counter_holders_ = 0;
  uint32_t last_info_ = 0;
};

}  // namespace hardware::adreno_gmu
