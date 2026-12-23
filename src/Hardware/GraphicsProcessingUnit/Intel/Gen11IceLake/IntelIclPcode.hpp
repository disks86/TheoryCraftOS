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

// The PCODE commands Gen11 uses (docs/Hardware/Intel/Gen11IceLake.md 6.4), on intel_mem's mailbox (IntelMemPcode: one command at a time
// under its mutex, the busy check, the 500/250 us busy polls and the slow phases, the Gen7+ error codes):
//
//   0x05 read RC6 voltage IDs          0x08 / 0x09 write / read the minimum-frequency (ring) table
//   0x07 CD clock change control       0x0D memory subsystem information (QGV points), subcommand in bits 15:8
//   0x0E SAGV configuration            0x12 leave Type-C cold (data 0; three tries 1 ms apart, then 1 ms)
//   0x1A dynamic duty cycle / efficient frequency
//
// and "request until acknowledged" (6.4 end), which the CD clock change uses.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"

namespace hardware::intel_icl {

namespace pcode {
inline constexpr uint8_t kReadRc6Vids = 0x05;
inline constexpr uint8_t kCdclkControl = 0x07;
inline constexpr uint8_t kWriteMinFrequencyTable = 0x08;
inline constexpr uint8_t kReadMinFrequencyTable = 0x09;
inline constexpr uint8_t kMemSubsystemInfo = 0x0D;
inline constexpr uint8_t kSagvConfig = 0x0E;
inline constexpr uint8_t kExitTcCold = 0x12;
inline constexpr uint8_t kDynamicDutyCycle = 0x1A;
inline constexpr uint32_t kExitTcColdTries = 3;
inline constexpr uint64_t kExitTcColdPauseUs = 1'000;
inline constexpr uint64_t kRequestRetryUs = 10;
inline constexpr uint64_t kRequestTimeoutBaseUs = 3'000;
inline constexpr uint64_t kRequestLongUs = 50'000;
}  // namespace pcode

class IntelIclPcode {
 public:
  IntelIclPcode(intel_mem::IntelMemPcode& mailbox, driver::ITimeSource& time) : mailbox_(mailbox), time_(time) {}

  // 0x05: the RC6 voltage IDs (DATA0 as the firmware returns it).
  [[nodiscard]] intel_mem::PcodeStatus read_rc6_vids(uint32_t* vids);
  // 0x08: one row of the minimum-frequency table: GPU ratio bits 7:0, IA ratio bits 15:8, ring ratio bits 23:16 (50 MHz units).
  [[nodiscard]] intel_mem::PcodeStatus write_min_frequency(uint32_t gpu_ratio, uint32_t ia_ratio, uint32_t ring_ratio);
  // 0x09: the row of a GPU ratio; `*row` gets DATA0 (the same layout).
  [[nodiscard]] intel_mem::PcodeStatus read_min_frequency(uint32_t gpu_ratio, uint32_t* row);
  // 0x0D with a subcommand (bits 15:8) and a parameter (bits 23:16, the QGV point): DATA0 and DATA1 of the reply.
  [[nodiscard]] intel_mem::PcodeStatus read_memory_info(uint8_t subcommand, uint8_t parameter, uint32_t* data0, uint32_t* data1);
  // 0x0E: the SAGV configuration word.
  [[nodiscard]] intel_mem::PcodeStatus write_sagv(uint32_t value);
  // 0x1A: the efficient (RPe) frequency in 50 MHz units, reply bits 15:8.
  [[nodiscard]] intel_mem::PcodeStatus read_efficient_frequency(uint32_t* ratio_50mhz);
  // 0x12 with data 0, tried up to three times 1 ms apart, then 1 ms for the PHYs to come up. The last failure when no try succeeded.
  [[nodiscard]] intel_mem::PcodeStatus exit_tc_cold();
  // Request until acknowledged: done when the mailbox reports success and (DATA0 & reply_mask) == reply. Sent once, then every 10 us for
  // `timeout_base_us`, then every 10 us up to 50 ms more; Timeout (or the last mailbox error) if it never is.
  [[nodiscard]] intel_mem::PcodeStatus request(uint32_t command, uint32_t value, uint32_t reply_mask, uint32_t reply,
                                               uint64_t timeout_base_us = pcode::kRequestTimeoutBaseUs);

  // Attempts the last request() made (for tests and the log).
  uint32_t last_request_attempts() const { return last_attempts_; }

 private:
  intel_mem::PcodeStatus request_once(uint32_t command, uint32_t value, uint32_t reply_mask, uint32_t reply, bool* done);

  intel_mem::IntelMemPcode& mailbox_;
  driver::ITimeSource& time_;
  uint32_t last_attempts_ = 0;
};

}  // namespace hardware::intel_icl
