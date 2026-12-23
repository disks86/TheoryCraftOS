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

// The observation architecture (OA) counters of the Sandy Bridge render engine (docs/Hardware/Intel/Gen6SandyBridge.md 15.8, the OA row
// of section 16). Linux has no OA interface for this generation, so the unit programs it directly:
//
//  enable()   forcewake held for as long as the unit counts (as igt-gpu-tools does); RC6 off by the PRM's recipe (RC_STATE = 0,
//             RC_CONTROL = bit 31 alone) with both registers saved; EU clock gating off (UCGCTL1 bit 16, the EU thread-control unit);
//             OACONTROL cleared; the trigger and custom-event registers; then the report buffer in the order 15.8 requires
//             (OASTATUS2 = head and the GGTT bit, OABUFFER, OASTATUS1 = tail and size with its status bits 2:0 clear, head == tail);
//             last OACONTROL with counter select 1 (the 32-dword report), the timer, the context filter and bit 0, read back.
//  move_buffer()  15.8's sequence for moving or resetting the buffer: OACONTROL bit 0 clear, OASTATUS2, OABUFFER, OASTATUS1, bit 0 set.
//  disable()  OACONTROL = 0, then UCGCTL1, RC_CONTROL and RC_STATE as they were, then forcewake let go.
//
// MI_REPORT_PERF_COUNT (opcode 0x28, 3 dwords on the render ring) snapshots the counters from a batch; it is undefined while OACONTROL
// bit 0 is clear, so emit_snapshot() refuses while the unit does not count. decode_oa_report() reads a 32-dword report (counter
// select 1) at the dword positions igt-gpu-tools uses, and oa_delta() gives the change between two reports (32-bit counters wrap).
//
// While the unit counts the GT must not be parked into RC6: IntelGen6Gt::set_oa_active() keeps park() away from RC6 (the caller sets it
// around enable() / disable()). A reset or resume reprograms RC6 and clears the OA registers: lost() reports it, and enable() starts
// again.
//
// Threading: one owner (the profiling interface) calls these; the class holds no lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen6 {

namespace oa {
inline constexpr uint32_t kEnable = 1u << 0;
inline constexpr uint32_t kContextFilter = 1u << 1;
inline constexpr uint32_t kCounterSelectShift = 2;      // bits 4:2
inline constexpr uint32_t kCounterSelect1 = 1u << 2;    // the 32-dword report
inline constexpr uint32_t kTimerEnable = 1u << 5;
inline constexpr uint32_t kTimerExponentShift = 6;      // bits 11:6
inline constexpr uint32_t kContextShift = 12;           // bits 31:12
inline constexpr uint32_t kStatusReportLost = 1u << 0;  // OASTATUS1
inline constexpr uint32_t kStatusBufferOverflow = 1u << 1;
inline constexpr uint32_t kStatusCounterOverflow = 1u << 2;
inline constexpr uint32_t kStatusBits = 7u;
inline constexpr uint32_t kSizeShift = 3;               // OASTATUS1 bits 5:3: (n + 1) * 16 KiB
inline constexpr uint32_t kPointerMask = 0xFFFFFFC0u;   // bits 31:6 of OASTATUS1 / 2 and OABUFFER
inline constexpr uint32_t kHeadGgtt = 1u << 0;          // OASTATUS2
inline constexpr uint32_t kTriggerSelect = 1u << 2;     // OABUFFER
inline constexpr uint64_t kBufferAlign = 512 * 1024;
inline constexpr uint32_t kBufferUnit = 16 * 1024;
inline constexpr uint32_t kReportDwords = 32;
inline constexpr uint32_t kReportBytes = kReportDwords * 4;
inline constexpr uint32_t kCounters = 29;               // A0 to A28
inline constexpr uint32_t kRc6HardwareOnly = 1u << 31;  // RC_CONTROL during counting (15.8)
inline constexpr uint32_t kEuThreadGatingDisable = 1u << 16;   // UCGCTL1 (5.4: EU thread control)
inline constexpr uint32_t kReportPerfCountDwords = 3;
inline constexpr uint32_t kReportPerfCountGgtt = 1u << 0;
}  // namespace oa

// The dword of a report that holds counter An (15.8: A0 7, A1 6, A2 5, A3 4, A4 3, A5 to A12 at 15 down to 8, ...).
uint32_t oa_counter_dword(uint32_t counter);

struct OaTriggers {
  uint32_t report_trigger1 = 0, report_trigger2 = 0;   // OAREPORTTRIG1 / 2
  uint32_t start_trigger1 = 0, start_trigger2 = 0;     // OASTARTTRIG1 / 2
  uint32_t cec[8] = {};                                // CEC0-0 to CEC3-1
};

struct OaConfig {
  uint64_t buffer = 0;             // GGTT address of the timer report buffer: 512 KiB aligned, below 4 GiB
  uint32_t buffer_bytes = 0;       // 16 to 128 KiB in steps of 16 KiB (0 with no buffer: snapshots only, no timer)
  bool timer = false;              // periodic reports into the buffer
  uint8_t timer_exponent = 0;      // a report every 2^n timestamp periods (0 to 63)
  bool filter_context = false;     // count only the context whose image is at `context_image`
  uint64_t context_image = 0;      // GGTT address of that context image (4 KiB aligned, below 4 GiB): bits 31:12 go to OACONTROL
  bool edge_trigger = false;       // OABUFFER bit 2 (15.8: which value is level and which edge is not given)
  OaTriggers triggers;
};

struct OaStatus {
  uint32_t tail = 0;               // OASTATUS1 bits 31:6
  uint32_t head = 0;               // OASTATUS2 bits 31:6
  bool report_lost = false, buffer_overflow = false, counter_overflow = false;
};

struct OaReport {
  uint32_t report_id = 0;          // dword 0
  uint32_t timestamp = 0;          // dword 1 (render timestamp, 80 ns)
  uint32_t reserved = 0;           // dword 2 (not described)
  uint32_t counters[oa::kCounters] = {};
};

// Empty for a view that is not exactly one report.
Optional<OaReport> decode_oa_report(ConstByteView report);
// later - earlier, counter by counter and for the timestamp, modulo 2^32.
OaReport oa_delta(const OaReport& earlier, const OaReport& later);
// MI_REPORT_PERF_COUNT: header 0x14000001, the GGTT address with bit 0 set (64-byte aligned, below 4 GiB), the report ID.
[[nodiscard]] intel_mem::MemStatus emit_report_perf_count(intel_mem::IntelMemCommandWriter& w, uint64_t address, uint32_t report_id);

class IntelGen6Oa {
 public:
  explicit IntelGen6Oa(intel_mem::IntelMemUncore& uncore) : uncore_(uncore) {}
  ~IntelGen6Oa();
  IntelGen6Oa(const IntelGen6Oa&) = delete;
  IntelGen6Oa& operator=(const IntelGen6Oa&) = delete;

  // BadArgument for a configuration 15.8 refuses; Busy when already counting; NoWake / Dead; Invalid when OACONTROL does not hold.
  // On failure the registers are put back as they were.
  [[nodiscard]] intel_mem::MemStatus enable(const OaConfig& config);
  [[nodiscard]] intel_mem::MemStatus disable();
  // A new buffer (or the same one emptied): head and tail back to its base. NotReady unless counting.
  [[nodiscard]] intel_mem::MemStatus move_buffer(uint64_t buffer, uint32_t buffer_bytes);
  // The pointers and status bits. NotReady unless counting.
  [[nodiscard]] intel_mem::MemStatus status(OaStatus* out);
  // Software consumed reports up to `head` (inside the buffer, 64-byte aligned): written to OASTATUS2.
  [[nodiscard]] intel_mem::MemStatus consume(uint32_t head);
  // Clears the OASTATUS1 status bits that are set (written back as 0).
  [[nodiscard]] intel_mem::MemStatus clear_status();
  // MI_REPORT_PERF_COUNT into a batch; NotReady unless counting.
  [[nodiscard]] intel_mem::MemStatus emit_snapshot(intel_mem::IntelMemCommandWriter& w, uint64_t address, uint32_t report_id) const;
  // True when the unit thinks it counts but OACONTROL bit 0 is clear (a reset or resume cleared it).
  [[nodiscard]] bool lost();

  bool counting() const { return counting_; }
  const OaConfig& config() const { return config_; }

 private:
  [[nodiscard]] static bool config_ok(const OaConfig& config);
  [[nodiscard]] intel_mem::MemStatus program_buffer(uint64_t buffer, uint32_t buffer_bytes, bool edge);
  [[nodiscard]] uint32_t control_value(const OaConfig& config) const;
  void restore();

  intel_mem::IntelMemUncore& uncore_;
  OaConfig config_;
  bool counting_ = false;
  bool held_ = false;
  uint32_t saved_rc_control_ = 0, saved_rc_state_ = 0, saved_ucgctl1_ = 0;
};

}  // namespace hardware::intel_gen6
