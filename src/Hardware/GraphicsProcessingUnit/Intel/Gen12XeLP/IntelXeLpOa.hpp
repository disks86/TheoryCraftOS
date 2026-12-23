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

// The observation architecture of docs/Hardware/Intel/Gen12XeLP.md section 13.5: the global sampling unit (OAG) with its 16 MiB report
// buffer, the per-context part (OAR) as context-image values, the metric-set batch with the register allow list, and the decoding of
// format-5 reports. The registers come from IntelXeLpBlocks.hpp (generated from 13.5).
//
// The caller holds forcewake on every domain (7.1) and owns the buffer: step 1 of the enable sequence (16 MiB, 16 MiB aligned in the GGTT,
// cleared) is the address space's, and the metric-set batch runs on the render engine through the normal submission.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpBlocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

namespace oa {
inline constexpr uint32_t kControlEnable = 1u << 0;
inline constexpr uint32_t kControlFormatShift = 2;
inline constexpr uint32_t kFormatA32u40A4u32B8C8 = 5;                 // 256-byte reports
inline constexpr uint32_t kReportBytes = 256, kReportDwords = 64;
inline constexpr uint32_t kDebugNoContextSwitchReports = 1u << 1, kDebugNoGoReports = 1u << 2;
inline constexpr uint32_t kDebugNoClockRatioReports = 1u << 5, kDebugIncludeClockRatio = 1u << 6;
inline constexpr uint32_t kStatusReportLost = 1u << 0, kStatusBufferOverflow = 1u << 1, kStatusCounterOverflow = 1u << 2;
inline constexpr uint32_t kPointerMask = 0xffffffc0u;
inline constexpr uint32_t kBufferGgtt = 1u << 0, kBufferSizeShift = 3, kBufferSize16MiB = 7;
inline constexpr uint64_t kBufferBytes = uint64_t{16} << 20;
inline constexpr uint32_t kGlbCounterResume = 1u << 0, kGlbTimerEnable = 1u << 1, kGlbPeriodShift = 2;
inline constexpr uint32_t kMaxPeriodExponent = 29;                    // the field runs from bit 2 to bit 31 (13.5 gives no upper bit)
inline constexpr uint32_t kOarEnable = 1u << 0, kOarFormatShift = 1;
inline constexpr uint32_t kContextControlOarEnable = 1u << 8;         // CONTEXT_CONTROL (masked)
inline constexpr uint32_t kSqcnt1PerfEnable = 1u << 30;
inline constexpr uint32_t kRpmConfig1NoaEnable = 1u << 9;
inline constexpr uint64_t kDisableTimeoutUs = 50'000, kPollUs = 10;
// 13.5 step 6 asks for "a short wait for the NOA network to settle" without a duration; the unit waits 500 us (status file).
inline constexpr uint64_t kNoaSettleUs = 500;
inline constexpr uint32_t kOarImageDwords = 192, kOarImageDword = 0x518;   // render context image (13.5)
inline constexpr uint32_t kImageOarControlDword = 0x5b0, kImageOaCtxControlDword = 0x140;
// Report reasons (dword 0 bits 25:19).
inline constexpr uint32_t kReasonTimer = 0x1, kReasonContextSwitch = 0x8, kReasonClockRatio = 0x20;
}  // namespace oa

// True when a metric set may write `offset` (13.5's list; a dword register inside one of its ranges).
[[nodiscard]] bool oa_metric_register_allowed(uint32_t offset);

// Step 6: the metric set's register writes as MI_LOAD_REGISTER_IMM (at most 128 registers each). BadArgument, with nothing written,
// when the list is empty or any register is not on the allow list; NoSpace when the writer has no room for all of it.
[[nodiscard]] intel_mem::MemStatus emit_oa_metric_set(intel_mem::IntelMemCommandWriter& w, ArrayView<const intel_mem::RegisterWrite> writes);
uint64_t oa_metric_set_dwords(uint64_t registers);

struct XeLpOaStream {
  uint32_t buffer = 0;              // GGTT address of the cleared 16 MiB buffer, 16 MiB aligned (step 1)
  bool reports_in_buffer = true;    // context-switch reports in the buffer (OA_DEBUG bit 1 clear)
  bool periodic = true;             // timer reports; the period is 2^(exponent + 1) timestamp ticks
  uint32_t period_exponent = 0;
  uint32_t format = oa::kFormatA32u40A4u32B8C8;
};

// The context-image values of a single-context stream (step 5) and of its close: OAR_OACONTROL (image dword 0x5b0) and the masked
// CONTEXT_CONTROL write that sets or clears bit 8.
struct XeLpOarContext {
  uint32_t oar_control = 0;
  uint32_t context_control = 0;
};
XeLpOarContext oar_context_values(bool enable, uint32_t format = oa::kFormatA32u40A4u32B8C8);

// One decoded format-5 report.
struct XeLpOaReport {
  uint32_t report_id = 0;
  uint32_t reason = 0;               // bits 25:19 of dword 0
  bool context_valid = false;        // bit 16
  uint32_t timestamp = 0;
  uint32_t context_id = 0;
  uint32_t gpu_ticks = 0;
  uint64_t a[36] = {};               // 0-31 are 40 bits, 32-35 are 32 bits
  uint32_t b[8] = {};
  uint32_t c[8] = {};
};
// False (and `out` untouched) for fewer than 64 dwords.
[[nodiscard]] bool decode_oa_report(ArrayView<const uint32_t> report, XeLpOaReport* out);

class XeLpOa {
 public:
  XeLpOa(driver::IRegisterSpace& bar0, driver::ITimeSource& time) : bar0_(bar0), time_(time) {}

  // Steps 2 to 5 of the enable sequence: the buffer (status, head, buffer, tail in that order), OA_DEBUG, OAG_OAGLBCTXCTRL, SQCNT1.
  // BadArgument (nothing written) for a buffer not 16 MiB aligned or zero, an exponent above 29, a format outside 0-31. Busy when a
  // stream is open.
  [[nodiscard]] intel_mem::MemStatus open(const XeLpOaStream& stream);
  // Step 7, after the metric-set batch (step 6) has completed: the NOA settle wait, the buffer again and OAG_OACONTROL.
  [[nodiscard]] intel_mem::MemStatus start();
  // The disable: OAG_OACONTROL = 0, bit 0 clear within 50 ms, OA_TLB_INV_CR = 1 and clear within 50 ms. Timeout names the step
  // (`*tlb_step` true for the second). The control is written 0 whatever happens.
  [[nodiscard]] intel_mem::MemStatus stop(bool* tlb_step = nullptr);
  // The close: stop (if started), RPM_CONFIG1 bit 9 and SQCNT1 bit 30 cleared (the context's OAR enable is oar_context_values(false)).
  [[nodiscard]] intel_mem::MemStatus close();

  // Reading: the bytes of reports between the head and the tail (wrapping in the 16 MiB buffer), the offset of the first, and the
  // head moved past `bytes` (a multiple of 256). Invalid when the tail reads outside the buffer.
  [[nodiscard]] intel_mem::MemStatus pending(uint32_t* offset, uint32_t* bytes);
  [[nodiscard]] intel_mem::MemStatus consume(uint32_t bytes);
  // OAG_OASTATUS, then written 0 when `clear`.
  uint32_t status(bool clear);

  bool is_open() const { return open_; }
  bool started() const { return started_; }

 private:
  void program_buffer();
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  XeLpOaStream stream_;
  uint32_t head_ = 0;   // offset into the buffer
  bool open_ = false;
  bool started_ = false;
};

}  // namespace hardware::intel_xelp
