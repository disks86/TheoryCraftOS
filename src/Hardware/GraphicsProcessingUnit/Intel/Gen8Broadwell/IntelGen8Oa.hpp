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

// The OA (Observation Architecture) unit of docs/Hardware/Intel/Gen8Broadwell.md 17.1 and the metric sets of
// Gen8Broadwell.OaMetrics.md (generated into IntelGen8OaMetrics.hpp):
//
//  - reports: the four formats and their sizes, the report ID's reason bits, the decode of every counter a format carries (A0 to A31 as
//    40-bit values with their high bytes in format 5, A32 to A35, B0 to B7, C0 to C7), and differences modulo 2^40 / 2^32;
//  - metric sets: lookup by symbol or GUID, the writes of a set for a topology (the NOA groups whose slice / subslice condition holds,
//    in priority order, then the OA and FLEX groups), the MI_LOAD_REGISTER_IMM batch that loads them (17.1 step 4), the per-context
//    values (OACTXCONTROL and the seven EU_PERF_CNT_CTL registers) written into a render context image's register-state page (step 3)
//    and loaded into the running context by MI_LOAD_REGISTER_IMM;
//  - IntelGen8OaUnit: the MMIO half: the buffer initialisation in the order of step 5, OACONTROL (step 6), reading (steps 1 to 4 of
//    "Reading": the tail stepped back over reports not yet written, the consumed reports' ID and timestamp dwords zeroed, the head
//    written back, an overflow restarting the buffer, a lost report acknowledged with the Gen8 wrap bits), and disabling (OACONTROL 0,
//    the 50 ms wait, NOA enable cleared).
//
// The session (forcewake held, RC6 off, the buffer pinned, every render context image written) is IntelGen8Gt's (open_oa / read_oa /
// close_oa), which uses these pieces.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8OaMetrics.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Topology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

// ---------------------------------------------------------------- registers (17.1)
namespace oa_reg {
inline constexpr uint32_t kOaControl = 0x2b00;
inline constexpr uint32_t kOaDebug = 0x2b04;
inline constexpr uint32_t kOaStatus = 0x2b08;
inline constexpr uint32_t kOaHeadPtr = 0x2b0c;
inline constexpr uint32_t kOaTailPtr = 0x2b10;
inline constexpr uint32_t kOaBuffer = 0x2b14;
inline constexpr uint32_t kOaBufferUdw = 0x23b4;
inline constexpr uint32_t kOaCtxControl = 0x2360;
inline constexpr uint32_t kOaCtxId = 0x2364;
inline constexpr uint32_t kGdtChickenBits = 0x9840;
inline constexpr uint32_t kNoaWrite = 0x9888;
inline constexpr uint32_t kEuPerfCntCtl[7] = {0xe458, 0xe558, 0xe658, 0xe758, 0xe45c, 0xe55c, 0xe65c};
inline constexpr uint32_t kPerfCnt1 = 0x91b8, kPerfCnt2 = 0x91c0;
// The counters as MMIO (Mesa intel_perf_regs.h): A0..A31 low at 0x2800 + 8n, high byte at 0x2804 + 8n; A32..A35 at 0x2900 + 4n; the GPU
// tick counter at 0x2910; B0..B7 at 0x2920 + 4n; C0..C7 at 0x2940 + 4n.
inline constexpr uint32_t kA40Low = 0x2800, kA32 = 0x2900, kGpuTicks = 0x2910, kB = 0x2920, kC = 0x2940;

inline constexpr uint32_t kControlEnable = 1u << 0;
inline constexpr uint32_t kControlContextFilter = 1u << 1;
inline constexpr uint32_t kStatusReportLost = 1u << 0;
inline constexpr uint32_t kStatusBufferOverflow = 1u << 1;
inline constexpr uint32_t kStatusCounterOverflow = 1u << 2;
inline constexpr uint32_t kStatusOverrun = 1u << 3;
inline constexpr uint32_t kStatusHeadWrap = 1u << 16;
inline constexpr uint32_t kStatusTailWrap = 1u << 17;
inline constexpr uint32_t kPointerMask = 0xffffffc0u;
inline constexpr uint32_t kBufferGgtt = 1u << 0;
inline constexpr uint32_t kNoaEnable = 1u << 7;
}  // namespace oa_reg

// ---------------------------------------------------------------- reports
enum class Gen8OaFormat : uint8_t {
  A12 = 0,               // 64 bytes: A7 to A18 low dwords
  A12B8C8 = 2,           // 128 bytes
  A32u40A4u32B8C8 = 5,   // 256 bytes: what Mesa and i915 use on Gen8
  C4B8 = 7,              // 64 bytes
};
// 0 for a value that is not one of the four formats.
constexpr uint32_t gen8_oa_report_bytes(Gen8OaFormat format) {
  switch (format) {
    case Gen8OaFormat::A12: return 64;
    case Gen8OaFormat::A12B8C8: return 128;
    case Gen8OaFormat::A32u40A4u32B8C8: return 256;
    case Gen8OaFormat::C4B8: return 64;
  }
  return 0;
}

// Report ID (dword 0).
inline constexpr uint32_t kOaIdContextValid = 1u << 25;
inline constexpr uint32_t kOaIdReasonTimer = 1u << 19;
inline constexpr uint32_t kOaIdReasonTrigger1 = 1u << 20;
inline constexpr uint32_t kOaIdReasonTrigger2 = 1u << 21;
inline constexpr uint32_t kOaIdReasonContextSwitch = 1u << 22;
inline constexpr uint32_t kOaIdReasonGoTransition = 1u << 23;
inline constexpr uint32_t kOaIdReasonMask = 0x3fu << 19;   // bits 24:19
inline constexpr uint32_t kOaIdStartTrigger = 1u << 18;
inline constexpr uint32_t kOaIdThresholdEnable = 1u << 17;
inline constexpr uint32_t kOaIdTimerEnabled = 1u << 16;
// i915's context ID for the context it watches, compared on the low 21 bits of dword 2.
inline constexpr uint32_t kOaContextIdMask = 0x1fffffu;

inline constexpr uint32_t kOaACounters = 36, kOaBCounters = 8, kOaCCounters = 8;

struct Gen8OaReport {
  uint32_t id = 0;
  uint32_t timestamp = 0;      // 80 ns ticks, low 32 bits
  uint32_t context_id = 0;
  uint32_t gpu_ticks = 0;
  uint64_t a[kOaACounters] = {};
  uint32_t b[kOaBCounters] = {};
  uint32_t c[kOaCCounters] = {};
  uint64_t a_present = 0;      // bit n: An is in the format
  uint64_t a_wide = 0;         // bit n: An has its high byte (40 bits); otherwise its low 32 bits only
  bool b_present = false, c_present = false;

  uint32_t reason() const { return id & kOaIdReasonMask; }
};

// The counters a report of `format` carries. False for a report shorter than the format or a format that does not exist.
[[nodiscard]] bool gen8_oa_decode(Gen8OaFormat format, ConstByteView report, Gen8OaReport* out);
// `end` - `start` for every counter both carry: 40-bit counters modulo 2^40, the others (and the timestamp and tick dwords) modulo
// 2^32. False if the two reports do not carry the same counters.
[[nodiscard]] bool gen8_oa_difference(const Gen8OaReport& start, const Gen8OaReport& end, Gen8OaReport* out);

// Timer period: 2^(exponent + 1) timestamp ticks of 80 ns.
inline constexpr uint32_t kOaMaxExponent = 31;
constexpr uint64_t gen8_oa_period_ns(uint32_t exponent) { return exponent > kOaMaxExponent ? 0 : (uint64_t{2} << exponent) * 80; }
// OACTXCONTROL (step 3): exponent << 2 | timer enable << 1 | counter resume.
constexpr uint32_t gen8_oa_context_control(uint32_t exponent, bool timer) {
  return ((exponent & 0x3fu) << 2) | (timer ? 2u : 0u) | 1u;
}

// ---------------------------------------------------------------- metric sets
uint32_t gen8_oa_set_count(Gen8Platform platform);
// Null past the end.
const oa::MetricSet* gen8_oa_set(Gen8Platform platform, uint32_t index);
// By symbol (RenderBasic) or hw_config_guid; null if the platform has no such set.
const oa::MetricSet* gen8_oa_find_set(Gen8Platform platform, StringView symbol_or_guid);
ArrayView<const oa::Counter> gen8_oa_counters(const oa::MetricSet& set);

// The slice and subslice masks the conditions test (OaMetrics "Reading the conditions": subslices numbered across slices, 3 bits per
// slice).
struct Gen8OaMasks {
  uint32_t slices = 0;
  uint32_t subslices = 0;
};
Gen8OaMasks gen8_oa_masks(const Gen8Topology& topology);
// Whether a NOA group or a counter applies. QueryMode counters apply only when `query_mode` (they are not in the OA buffer).
bool gen8_oa_condition_holds(oa::Condition condition, uint8_t mask, const Gen8OaMasks& masks, bool query_mode = false);

// The register writes of `set` for `masks`, in the order OaMetrics "How to use a set" gives: every NOA group whose condition holds, by
// ascending priority (the companion's order for equal priorities), then the OA group, then the FLEX group. NoSpace if `out` is too
// small (`*count` then says how many are needed).
[[nodiscard]] MemStatus gen8_oa_set_writes(const oa::MetricSet& set, const Gen8OaMasks& masks, ArrayView<oa::RegisterWrite> out, uint32_t* count);
// The seven EU_PERF_CNT_CTL values of a set, in register order (0 for a register the set does not write).
void gen8_oa_flex_values(const oa::MetricSet& set, uint32_t (&values)[7]);

// The writes as MI_LOAD_REGISTER_IMM commands of at most kOaLriPairs registers each (17.1 step 4). NoSpace when the writer is full.
inline constexpr uint32_t kOaLriPairs = 120;
[[nodiscard]] MemStatus gen8_oa_emit_writes(intel_mem::IntelMemCommandWriter& w, ArrayView<const oa::RegisterWrite> writes);
// The per-context registers (step 3) as one MI_LOAD_REGISTER_IMM: OACTXCONTROL and the seven flexible counter controls.
[[nodiscard]] MemStatus gen8_oa_emit_context_registers(intel_mem::IntelMemCommandWriter& w, uint32_t context_control, const uint32_t (&flex)[7]);
// The same values into a render context image's register-state page (10.5: OACTXCONTROL's value at dword 0x121, EU_PERF_CNT_CTLn's at
// 0x2cf + 2n, or after the register address wherever a default image put it). Invalid when a slot is not in the page.
[[nodiscard]] MemStatus gen8_oa_write_context_image(ArrayView<uint32_t> state_page, uint32_t context_control, const uint32_t (&flex)[7]);

// ---------------------------------------------------------------- the MMIO half
struct Gen8OaBufferPlacement {
  uint64_t ggtt = 0;              // aligned to its size, below 4 GiB
  ByteView cpu;                   // the CPU's view of the same memory (write-back, LLC coherent: 17.1 step 2)
};
// The OABUFFER size code of a size: 0 for 128 KiB doubling to 7 for 16 MiB; false for any other size.
[[nodiscard]] bool gen8_oa_size_code(uint64_t bytes, uint32_t* code);

struct Gen8OaReadResult {
  uint32_t reports = 0;           // complete reports copied out
  uint64_t bytes = 0;
  bool overflow_restarted = false;   // OASTATUS bit 1: the buffer was reinitialised (reports since the last read are lost)
  bool report_lost = false;          // OASTATUS bit 0, acknowledged
};

class IntelGen8OaUnit {
 public:
  static constexpr uint64_t kDisableTimeoutUs = 50'000;
  static constexpr uint64_t kPollUs = 100;

  IntelGen8OaUnit(intel_mem::IntelMemUncore& uncore, driver::ITimeSource& time) : uncore_(uncore), time_(time) {}
  IntelGen8OaUnit(const IntelGen8OaUnit&) = delete;
  IntelGen8OaUnit& operator=(const IntelGen8OaUnit&) = delete;

  // Steps 5 and 6: OASTATUS 0, OAHEADPTR, OABUFFER_UDW 0, OABUFFER (address | size | GGTT), OATAILPTR, the buffer cleared, OACONTROL
  // format << 2 | enable (no context filter). BadArgument for a size or alignment the register cannot hold or a format that does not
  // exist; NoWake / Dead from the hardware. The caller holds forcewake for the session.
  [[nodiscard]] MemStatus start(const Gen8OaBufferPlacement& buffer, Gen8OaFormat format);
  // Reading, steps 1 to 4. Copies complete reports in order into `out` (as many as fit) and gives their space back. NotReady when not
  // started.
  [[nodiscard]] MemStatus read(ByteView out, Gen8OaReadResult* result);
  // "Disabling", first half: OACONTROL 0 and the wait for bit 0 (Timeout after 50 ms; the unit is treated as stopped either way). Ok
  // and nothing written when not started. The caller then clears the context images and calls disable_noa().
  [[nodiscard]] MemStatus stop();
  // "Disabling", last step: GDT_CHICKEN_BITS bit 7 (NOA enable) cleared.
  [[nodiscard]] MemStatus disable_noa();

  bool running() const { return running_; }
  uint32_t head() const { return head_; }   // offset of the next report in the buffer

 private:
  [[nodiscard]] MemStatus program_buffer();
  [[nodiscard]] bool write(uint32_t offset, uint32_t value) { return uncore_.write32(offset, value); }

  intel_mem::IntelMemUncore& uncore_;
  driver::ITimeSource& time_;
  Gen8OaBufferPlacement buffer_;
  Gen8OaFormat format_ = Gen8OaFormat::A32u40A4u32B8C8;
  uint32_t report_bytes_ = 0;
  uint32_t size_code_ = 0;
  uint32_t head_ = 0;
  bool running_ = false;
};

}  // namespace hardware::intel_gen8
