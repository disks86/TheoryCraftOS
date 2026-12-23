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

// The Gen11 observation architecture (OA) unit: docs/Hardware/Intel/Gen11IceLake.md section 17 (OA paragraph), with the generic OA
// programming of the documents this one builds on (Gen9Skylake.md 15.7, Gen8Broadwell.md 17.1: the buffer, the report formats, the
// order of the writes, the reading of reports).
//
//  - a metric set (the NOA mux, B-counter and flex-EU register lists user space supplies) is checked against the registers Gen11 allows;
//  - the per-context registers (OACTXCONTROL and the seven flex-EU selects) go into a render context image at the Gen11 slots
//    (register dwords 0x124 and 0x78E + 2n of the register state, values at +1), checked against the register address saved there, and
//    into the running context through MI_LOAD_REGISTER_IMM;
//  - IntelIclOa runs a stream: the NOA network enable (RPM_CONFIG1 bit 9 on Gen11), the buffer initialisation in its order, OACONTROL,
//    reading reports between head and tail, the overflow and lost-report recovery, and the disable with its 50 ms wait.
//
// The slice/subslice configuration forced while a stream is open is `oa_sseu()` (IntelIclI915.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_icl {

// Registers (17).
inline constexpr uint32_t kOaControl = 0x2B00;     // bit 0 counter enable, bit 1 specific-context enable, bits 4:2 report format
inline constexpr uint32_t kOaStatus = 0x2B08;
inline constexpr uint32_t kOaHead = 0x2B0C;
inline constexpr uint32_t kOaTail = 0x2B10;
inline constexpr uint32_t kOaBuffer = 0x2B14;      // address | size code << 3 | 1 (GGTT)
inline constexpr uint32_t kOaBufferUpper = 0x23B4; // OABUFFER_UDW (Gen9 15.7): 0
inline constexpr uint32_t kOaContextControl = 0x2360;   // bit 0 counter resume, bit 1 timer enable, bits 7:2 timer exponent
inline constexpr uint32_t kOaContextId = 0x2364;
inline constexpr uint32_t kRpmConfig1 = 0xD04;
inline constexpr uint32_t kRpmConfig1NoaEnable = 1u << 9;
inline constexpr uint32_t kOaControlEnable = 1u << 0, kOaControlContextFilter = 1u << 1;
inline constexpr uint32_t kOaBufferGgtt = 1u << 0;
inline constexpr uint32_t kOaStatusReportLost = 1u << 0, kOaStatusBufferOverflow = 1u << 1, kOaStatusCounterOverflow = 1u << 2;
inline constexpr uint32_t kOaStatusOverrun = 1u << 3, kOaStatusHeadWrap = 1u << 16, kOaStatusTailWrap = 1u << 17;
inline constexpr uint32_t kOaPointerMask = 0xFFFFFFC0u;
inline constexpr uint32_t kFlexEuRegisters[7] = {0xE458, 0xE558, 0xE658, 0xE758, 0xE45C, 0xE55C, 0xE65C};

// The render context image slots (17): register dwords within the register-state page; the value follows at +1.
inline constexpr uint32_t kOaContextControlSlot = 0x124;
inline constexpr uint32_t kFlexEuSlot = 0x78E;     // + 2n

// Report formats (OACONTROL bits 4:2) and their sizes.
enum class OaFormat : uint8_t { A12 = 0, A12B8C8 = 2, A32u40A4u32B8C8 = 5, C4B8 = 7 };
// Bytes of one report; 0 for a value that is not a format.
uint32_t oa_report_bytes(OaFormat format);

// A buffer of 128 KiB << code (code 0 to 7), aligned to its size, in the GGTT below 4 GiB.
[[nodiscard]] intel_mem::MemStatus oa_buffer_value(uint64_t address, uint64_t bytes, uint32_t* value);
// OACTXCONTROL = exponent << 2 | timer << 1 | 1. The period is 2^(exponent + 1) timestamp ticks; the exponent is 0 to 31.
[[nodiscard]] intel_mem::MemStatus oa_context_control(bool timer, uint32_t exponent, uint32_t* value);

// A metric set as user space supplies it (the three register lists of PERF_ADD_CONFIG, in that order).
struct OaMetricSet {
  ArrayView<const intel_mem::RegisterWrite> mux;        // NOA_WRITE (0x9888), PERF_CNT (0x91B8-0x91C7), Gen11's 0x91C8-0x91DC
  ArrayView<const intel_mem::RegisterWrite> b_counter;  // OASTARTTRIG/OAREPORTTRIG/CEC: 0x2710-0x272C, 0x2740-0x275C, 0x2770-0x27AC
  ArrayView<const intel_mem::RegisterWrite> flex;       // the seven EU_PERF_CNT_CTL registers
};
bool oa_mux_register_allowed(uint32_t offset);
bool oa_b_counter_register_allowed(uint32_t offset);
bool oa_flex_register_allowed(uint32_t offset);
// BadArgument when a register is outside its list's set (or unaligned), or a list is longer than 4096 writes.
[[nodiscard]] intel_mem::MemStatus check_metric_set(const OaMetricSet& set);
// The set as MI_LOAD_REGISTER_IMM batches in the order mux, B-counter, flex (each list split into commands of at most 126 writes; the
// mux stream is kept in order and never merged). The caller waits the mux settling delay after the batch runs.
[[nodiscard]] intel_mem::MemStatus emit_metric_set(intel_mem::IntelMemCommandWriter& w, const OaMetricSet& set);

// The per-context values of a stream: OACTXCONTROL and the seven flex-EU selects (zero when the stream closes).
struct OaContextValues {
  uint32_t context_control = 0;
  uint32_t flex[7] = {};
};
// Writes the values into a saved render image's register state (the page after the PPHWSP). Invalid when a slot does not hold its
// register address (an image the hardware has not saved yet, or not a render image), BadArgument when the view is too short; nothing
// is written then. The address is accepted in absolute form or relative to the render engine base (0x2000) for OACTXCONTROL.
[[nodiscard]] intel_mem::MemStatus write_context_slots(ArrayView<uint32_t> register_state, const OaContextValues& values);
// The same values for the running context: one MI_LOAD_REGISTER_IMM of eight registers.
[[nodiscard]] intel_mem::MemStatus emit_context_values(intel_mem::IntelMemCommandWriter& w, const OaContextValues& values);

struct OaStreamConfig {
  OaFormat format = OaFormat::A32u40A4u32B8C8;
  uint64_t buffer = 0;              // GGTT address of the buffer
  uint64_t buffer_bytes = 16u << 20;
  ArrayView<uint8_t> memory;        // the buffer as the CPU sees it (buffer_bytes long)
  bool context_filter = false;      // OACONTROL bit 1 with OACTXID
  uint32_t context_id = 0;
};

// One stream at a time. enable() and disable() run under the caller's GT lock; read() may run from a polling thread with the same lock.
class IntelIclOa {
 public:
  explicit IntelIclOa(intel_mem::IntelMemUncore& uncore) : uncore_(uncore) {}

  // NOA network on (RPM_CONFIG1 bit 9, kept bits read first), the buffer (OASTATUS = 0, OAHEAD = base, OABUFFER_UDW = 0, OABUFFER,
  // OATAIL = base, the memory cleared), OACTXID when filtering, then OACONTROL = format << 2 | filter << 1 | 1. The metric set and the
  // context values are the caller's, written before (17: the mux needs every slice powered, which the context values give). Busy when a
  // stream is open, BadArgument for a bad buffer or format, NoWake/Dead for the device.
  [[nodiscard]] intel_mem::MemStatus enable(const OaStreamConfig& config);
  // OACONTROL = 0, bit 0 read back 0 within 50 ms (Timeout otherwise; the rest is still done), NOA network off.
  [[nodiscard]] intel_mem::MemStatus disable();

  struct ReadResult {
    uint32_t reports = 0;        // complete reports passed to the sink
    bool overflow_recovered = false;   // the buffer overflowed: the unit was disabled and enabled again (reports lost)
    bool reports_lost = false;         // OASTATUS bit 0 was set and cleared
  };
  // Passes each complete report between head and tail to `sink` (one report's bytes), oldest first, clears its ID and timestamp dwords
  // and advances OAHEAD. A report whose ID and timestamp are still zero ends the pass (the hardware moved the tail before the data
  // landed). NotReady without a stream.
  template <typename Sink>
  [[nodiscard]] intel_mem::MemStatus read(Sink&& sink, ReadResult* result) {
    uint32_t first = 0, count = 0;
    intel_mem::MemStatus st = begin_read(&first, &count, result);
    if (st != intel_mem::MemStatus::Ok) [[unlikely]] return st;
    const uint32_t size = oa_report_bytes(config_.format);
    uint32_t offset = first;
    for (uint32_t i = 0; i < count; ++i) {
      ArrayView<uint8_t> report = config_.memory.subview(offset, size);
      sink(ArrayView<const uint8_t>(report.data(), report.size()));
      clear_report(report);
      offset = static_cast<uint32_t>((offset + size) % config_.buffer_bytes);
    }
    return end_read(offset, count, result);
  }

  bool open() const { return open_; }

  static constexpr uint64_t kDisableTimeoutUs = 50'000;
  static constexpr uint64_t kPollUs = 100;

 private:
  intel_mem::MemStatus init_buffer();
  intel_mem::MemStatus begin_read(uint32_t* first, uint32_t* count, ReadResult* result);
  intel_mem::MemStatus end_read(uint32_t head, uint32_t count, ReadResult* result);
  static void clear_report(ArrayView<uint8_t> report);
  static bool report_landed(ArrayView<const uint8_t> report);
  bool rd(uint32_t offset, uint32_t* value);
  bool wr(uint32_t offset, uint32_t value);

  intel_mem::IntelMemUncore& uncore_;
  OaStreamConfig config_;
  uint32_t control_ = 0;
  uint32_t head_ = 0;    // offset in the buffer of the next report to read
  bool open_ = false;
};

}  // namespace hardware::intel_icl
