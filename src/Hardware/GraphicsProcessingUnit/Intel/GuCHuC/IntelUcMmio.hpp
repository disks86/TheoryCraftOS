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

// The MMIO message transport to the GuC (docs/Hardware/Intel/GuCHuC.md 6.2): up to four dwords in scratch registers, a host-to-GuC interrupt,
// and a reply in the same registers. Used before the CT buffers exist (CT registration, the hwconfig query) and whenever CT is down (soft
// reset). Gen9 uses SOFT_SCRATCH(0..3) and GUC_SEND_INTERRUPT; Gen11 and later VF_SW_FLAG(0..3) and GUC_HOST_INTERRUPT, or their MED_ copies
// on a standalone media GT.
//
// Only one request may be in flight: send() takes the transport's mutex for the whole exchange, so it may be called from several threads,
// but never from an interrupt routine (it sleeps through ITimeSource).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// Timing of 6.2 (xe's values), in microseconds.
inline constexpr uint64_t kMmioReplyTimeoutUs = 50'000;      // until ORIGIN reads 1
inline constexpr uint64_t kMmioReplyPollUs = 100;
inline constexpr uint64_t kMmioBusyTimeoutUs = 2'000'000;    // a "busy" answer until the final response
inline constexpr uint64_t kMmioBusyPollUs = 1'000;
inline constexpr uint64_t kMmioLostDelayUs = 256'000;        // a lost request (the GuC went through an FLR) is resent after this
inline constexpr uint32_t kMmioLostResends = 2;
inline constexpr uint64_t kMmioRetryFirstUs = 1'000;         // "retry" answers: exponential back-off from 1 ms, capped at 256 ms
inline constexpr uint64_t kMmioRetryCapUs = 256'000;
// The document sets no limit on "retry" answers; the unit gives up after this many (status file) instead of looping for ever.
inline constexpr uint32_t kMmioMaxRetries = 50;
inline constexpr uint16_t kErrorVfMigrated = 0x107;

enum class UcMmioStatus : uint8_t {
  Ok,               // RESPONSE_SUCCESS: data0 and response[1..3]
  Failure,          // RESPONSE_FAILURE: error and hint
  VfMigrated,       // RESPONSE_FAILURE with error 0x107
  Lost,             // no answer, also after the resends
  BusyTimeout,      // NO_RESPONSE_BUSY and no final response within 2 s
  RetryExhausted,   // kMmioMaxRetries "retry" answers
  ProtocolError,    // an answer of another type
  BadRequest,       // not 1..4 dwords, or not a host request
};
const char* uc_mmio_status_name(UcMmioStatus status);

struct UcMmioReply {
  uint32_t header = 0;              // the final answer's first dword
  uint32_t data0 = 0;               // success: bits 27:0
  uint16_t error = 0, hint = 0;     // failure
  uint32_t response[kHxgMaxMmioDwords] = {};   // [0] is the header, [1..3] the further response dwords
  uint32_t resends = 0;             // lost-request resends and retries made
};

class UcMmioTransport {
 public:
  UcMmioTransport(driver::IRegisterSpace& gt, driver::ITimeSource& time, const UcPlatform& platform);

  // Sends a request (header and up to three parameters) and waits for its answer.
  [[nodiscard]] UcMmioStatus send(ArrayView<const uint32_t> request, UcMmioReply* reply);

  uint32_t data_register(uint32_t index) const;
  uint32_t doorbell_register() const { return doorbell_; }
  uint32_t doorbell_value() const { return doorbell_value_; }
  // Raises the host-to-GuC interrupt alone (the CT channel's doorbell after it published a new H2G tail, 6.3).
  void notify_guc() { gt_.write32(doorbell_, doorbell_value_); }

 private:
  void write_request(ArrayView<const uint32_t> request);

  driver::IRegisterSpace& gt_;
  driver::ITimeSource& time_;
  bool gen9_, media_;
  uint32_t doorbell_ = 0, doorbell_value_ = 0;
  kernel::Mutex mutex_;   // one request in flight
};

}  // namespace hardware::intel_uc
