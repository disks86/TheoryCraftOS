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

// The PCODE parts of docs/Hardware/Intel/Gen12XeLP.md section 6.4 that the wave 1 mailbox (IntelMemPcode: one command, its busy and
// error handling) does not have:
//
//  - the "request until acknowledged" transaction: a read repeated every 10 us with DATA0 = request until DATA0 & reply_mask == reply,
//    a non-zero status, or the caller's time limit;
//  - the DG1 start-up wait (7.1 step 2): the mailbox free within 10 s, then the status command 0x7e until DATA0 bit 0 within 10 s; if
//    either fails, both again with 180 s; if that fails too, the probe is deferred.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"

namespace hardware::intel_xelp {

class XeLpPcode {
 public:
  static constexpr uint8_t kStatusCommand = 0x7e;           // DG1: initialisation status, DATA0 bit 0 = complete
  static constexpr uint32_t kInitComplete = 1u << 0;
  static constexpr uint64_t kRequestPollUs = 10;            // 6.4: the transaction polls every 10 us
  static constexpr uint64_t kInitTimeoutUs = 10'000'000;    // 10 s
  static constexpr uint64_t kRetryTimeoutUs = 180'000'000;  // 180 s
  // The interval of the "mailbox free" wait. 6.4 gives the limit but no interval; this wait sleeps (status file).
  static constexpr uint64_t kFreePollUs = 1'000;

  XeLpPcode(driver::IRegisterSpace& bar0, driver::ITimeSource& time, intel_mem::IntelMemPcode& pcode) : bar0_(bar0), time_(time), pcode_(pcode) {}

  // The transaction of 6.4. Ok when the reply came; the mailbox's own status (Busy, Dead, a firmware error, ...) as soon as one is not Ok;
  // Timeout when `timeout_us` passed without the reply. `*last`, if given, gets the last DATA0.
  [[nodiscard]] intel_mem::PcodeStatus request(uint32_t command, uint32_t request, uint32_t reply_mask, uint32_t reply, uint64_t timeout_us,
                                               uint32_t* last = nullptr);

  enum class InitResult : uint8_t {
    Ready,             // within the first 10 s
    ReadyAfterRetry,   // the first pass failed (the notice of 6.4), the 180 s pass succeeded
    Defer,             // both passes failed: defer the probe
    Dead,              // the mailbox reads all-ones: the device does not answer
  };
  // DG1 start-up (6.4).
  [[nodiscard]] InitResult wait_dg1_init();
  // How the last wait_dg1_init() went, for the status text: which step of which pass failed and with what.
  struct InitReport {
    bool first_pass_failed = false;
    bool mailbox_free_failed = false;   // of the last pass that ran
    intel_mem::PcodeStatus status = intel_mem::PcodeStatus::Ok;
  };
  const InitReport& report() const { return report_; }

 private:
  enum class Pass : uint8_t { Ok, Failed, Dead };
  [[nodiscard]] Pass init_pass(uint64_t timeout_us);
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  intel_mem::IntelMemPcode& pcode_;
  InitReport report_;
};

}  // namespace hardware::intel_xelp
