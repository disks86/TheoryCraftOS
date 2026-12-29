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

// The OA (observation architecture) unit of a Gen9 GT, docs/Hardware/Intel/Gen9Skylake.md 15.7, with the metric sets and counters of
// the OaConfigs and OaCounters companions (generated into IntelSklOaTables.hpp):
//
//  - which metric sets a part has (oa_platform: GT1 parts have none) and finding one by symbol or GUID;
//  - the hardware variables the conditions and equations use (OaVariables, from the topology and the clocks);
//  - a set's register programming as MI_LOAD_REGISTER_IMM batches, NOA rows, then OA rows, then FLEX rows, each row only when its
//    condition holds; the repeated 0x9888 writes are kept as written (a write stream into the NOA multiplexer);
//  - the per-context values (OACTXCONTROL at register-state dword 0x129, the seven EU flexible counter selects at 0x3DF + 2n,
//    R_PWR_CLK_STATE with every slice powered) and their placement in a render context image;
//  - IntelSklOaStream: the enabling order of 15.7 (RC6 off and render forcewake held, the context values, the configuration batch and
//    the 500 us NOA settling delay, the OA buffer registers and its memory cleared, OACONTROL), reading reports out of the OA buffer
//    (report lost, buffer overflow with a restart of the buffer, the tail checked against the buffer), and stopping (OACONTROL = 0, a
//    50 ms wait for bit 0 to clear, GDT_CHICKEN_BITS and RC6 restored);
//  - MI_REPORT_PERF_COUNT for snapshots from a batch;
//  - the report layout of format 5 (A32u40_A4u32_B8_C8), deltas with the 40-bit and 32-bit wraps, an accumulator over a series of
//    reports (periodic reports between two snapshots extend counters that wrapped), and the counter equations (RPN) evaluated on the
//    accumulated deltas. Floating-point equations are evaluated with an integer implementation of IEEE double rounding (no FPU use: the
//    AArch64 kernel has no floating-point registers), so a float counter's result is the bit pattern of the double the reference computes.
//
// What the device instance supplies (IIntelSklOaHost): turning RC6 off and on, writing the context values into every context image and
// the kernel context and letting them reload, and running a batch on the render engine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklOaTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

namespace oareg {
inline constexpr uint32_t kControl = 0x2B00;          // bits 4:2 format, bit 1 context filter, bit 0 counter enable
inline constexpr uint32_t kDebug = 0x2B04;            // masked
inline constexpr uint32_t kStatus = 0x2B08;
inline constexpr uint32_t kHead = 0x2B0C;
inline constexpr uint32_t kTail = 0x2B10;
inline constexpr uint32_t kBuffer = 0x2B14;
inline constexpr uint32_t kBufferUdw = 0x23B4;
inline constexpr uint32_t kContextControl = 0x2360;   // bits 7:2 timer exponent, bit 1 timer enable, bit 0 counter resume
inline constexpr uint32_t kContextId = 0x2364;
inline constexpr uint32_t kGdtChickenBits = 0x9840;
inline constexpr uint32_t kNoaEnable = 0x80;
inline constexpr uint32_t kFlex[7] = {0xE458, 0xE558, 0xE658, 0xE758, 0xE45C, 0xE55C, 0xE65C};

inline constexpr uint32_t kControlEnable = 1u << 0;
inline constexpr uint32_t kControlContextFilter = 1u << 1;
inline constexpr uint32_t kDebugNoContextSwitchReports = 1u << 1;
inline constexpr uint32_t kDebugNoGoReports = 1u << 2;
inline constexpr uint32_t kDebugNoClockRatioReports = 1u << 5;
inline constexpr uint32_t kDebugIncludeClockRatio = 1u << 6;
inline constexpr uint32_t kStatusReportLost = 1u << 0;
inline constexpr uint32_t kStatusBufferOverflow = 1u << 1;
inline constexpr uint32_t kStatusCounterOverflow = 1u << 2;
inline constexpr uint32_t kStatusOverrun = 1u << 3;
inline constexpr uint32_t kStatusHeadWrapped = 1u << 16;
inline constexpr uint32_t kStatusTailWrapped = 1u << 17;
inline constexpr uint32_t kBufferGgtt = 1u << 0;
inline constexpr uint32_t kPointerMask = 0xFFFFFFC0u;

// Register-state dword indices of the per-context OA registers (15.7 step 2): the register offset, the value one dword after it.
inline constexpr uint32_t kContextControlSlot = 0x128;
inline constexpr uint32_t kFlexSlot = 0x3DE;          // + 2n for selector n

inline constexpr uint64_t kNoaDelayUs = 500;          // step 3
inline constexpr uint64_t kStopTimeoutUs = 50'000;    // step 6
inline constexpr uint64_t kPollUs = 10;
}  // namespace oareg

// Report formats of OACONTROL bits 4:2.
enum class OaFormat : uint8_t { A12 = 0, A12B8C8 = 2, A32u40A4u32B8C8 = 5, C4B8 = 7 };
// Bytes of one report; 0 for a code that names no format.
uint32_t oa_report_bytes(OaFormat format);

// The metric-set platform of a part. False for parts the reference ships no metric sets for (the Skylake, Kaby Lake and Coffee Lake
// GT1 and GT1.5 parts).
[[nodiscard]] bool oa_platform(const IntelSklIdentity& identity, oa::Platform* out);
const oa::MetricSet* oa_find_set(oa::Platform platform, const char* symbol);
const oa::MetricSet* oa_find_set_by_guid(const char* guid);

// The hardware variables of the conditions and equations.
struct OaVariables {
  uint64_t value[static_cast<uint32_t>(oa::Var::Count)] = {};
  uint64_t get(oa::Var v) const { return value[static_cast<uint32_t>(v)]; }
  void set(oa::Var v, uint64_t x) { value[static_cast<uint32_t>(v)] = x; }
};
// From the topology (masks, totals), the identity (revision, threads per EU), the timestamp frequency (15.5) and the RPS limits in Hz.
// $SubsliceMask packs each enabled slice's subslices in four bits per slice, slice 0 lowest.
OaVariables oa_variables(const IntelSklIdentity& identity, const IntelSklTopology& topology, uint64_t timestamp_hz, uint64_t min_hz,
                         uint64_t max_hz);

// Whether a row's condition holds. False when the condition is malformed (it cannot be, for the generated table; checked anyway).
[[nodiscard]] bool oa_row_applies(const oa::ConfigRow& row, const OaVariables& vars, bool* holds);
// The register writes of a set for these variables, in order (NOA rows, OA rows, FLEX rows). `out` may be shorter: *count is the full
// number either way; false if a condition is malformed.
[[nodiscard]] bool oa_set_writes(const oa::MetricSet& set, const OaVariables& vars, ArrayView<intel_mem::RegisterWrite> out, uint32_t* count);
// The set's programming as MI_LOAD_REGISTER_IMM commands of at most 126 registers each (no batch end). NoSpace (nothing usable written)
// when the writer is too small; *dwords (optional) says how many were written.
[[nodiscard]] intel_mem::MemStatus oa_emit_config(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                  const oa::MetricSet& set, const OaVariables& vars);
// Dwords oa_emit_config writes.
uint32_t oa_config_dwords(const oa::MetricSet& set, const OaVariables& vars);

// The per-context register values (15.7 step 2).
struct OaContextValues {
  uint32_t context_control = 0;      // OACTXCONTROL
  uint32_t flex[7] = {};             // EU_PERF_CNTL0-6, in the order of oareg::kFlex
  uint32_t power_clock_state = 0;    // R_PWR_CLK_STATE (0: leave the slot as it is)
};
// The values for a stream of `set` (null: no set, the values a context has without a stream: 0). Periodic reports every
// 2^(exponent + 1) timestamp ticks when `periodic` (exponent 0 to 63). The power clock state requests every slice, subslice and EU.
[[nodiscard]] bool oa_context_values(const oa::MetricSet* set, const OaVariables& vars, const IntelSklTopology& topology, bool periodic,
                                     uint32_t timer_exponent, OaContextValues* out);
// Writes the values into the register state of a Gen9 render context image (`table`: its register table). The offset slots must name
// the registers (or be 0 in an image that never ran, and are then written); Invalid otherwise. BadArgument for a short register state.
[[nodiscard]] intel_mem::MemStatus oa_apply_context(ArrayView<uint32_t> register_state, const intel_mem::layout::Table& table,
                                                    const OaContextValues& values);

// MI_REPORT_PERF_COUNT: a snapshot of the counters to the 64-byte-aligned `address` (GGTT or PPGTT) with `report_id` in dword 2.
[[nodiscard]] intel_mem::MemStatus oa_emit_report_perf_count(intel_mem::IntelMemCommandWriter& w, uint64_t address, bool ggtt,
                                                             uint32_t report_id);

// ---------------------------------------------------------------- reports

struct OaReport {
  uint32_t report_id = 0;       // dword 0 as a whole
  uint32_t reason = 0;          // bits 24:19 (bit 0 here: timer, bit 3: context switch, bit 5: clock ratio change)
  bool context_valid = false;   // bit 16
  uint32_t timestamp = 0;       // dword 1
  uint32_t context_id = 0;      // dword 2, 21 bits
  uint32_t gpu_clock = 0;       // dword 3
  bool has_counters = false;    // format 5 only (the other formats' counter positions are not in the document)
  uint64_t a[36] = {};          // A0-A31: 40 bits; A32-A35: 32 bits
  uint32_t b[8] = {};
  uint32_t c[8] = {};
};
inline constexpr uint32_t kOaReasonTimer = 1u << 0, kOaReasonContextSwitch = 1u << 3, kOaReasonClockRatio = 1u << 5;

// Decodes one report. False for a view shorter than the format's size or a format code that names no format.
[[nodiscard]] bool oa_parse_report(ArrayView<const uint32_t> report, OaFormat format, OaReport* out);

// Sums of the deltas between consecutive reports (end minus start with the 40- and 32-bit wraps).
class OaAccumulator {
 public:
  // Adds the deltas from `start` to `end`. False when either report has no counters.
  [[nodiscard]] bool add(const OaReport& start, const OaReport& end);
  void clear() { *this = OaAccumulator{}; }

  uint64_t a[36] = {};
  uint64_t b[8] = {};
  uint64_t c[8] = {};
  uint64_t gpu_time = 0;   // timestamp ticks
  uint64_t gpu_clock = 0;  // GPU cycles
  uint32_t reports = 0;    // pairs added
};

// A counter's value: an unsigned integer, or the bit pattern of an IEEE double.
struct OaValue {
  bool is_float = false;
  uint64_t u = 0;
  uint64_t f64 = 0;
};

enum class OaEvalStatus : uint8_t {
  Ok,
  NotOnPlatform,   // the set has no variant of the counter for this platform
  Unsupported,     // the equation reads PERFCNT, whose source the document does not give
  Malformed,       // a stack under- or overflow, a reference loop or a bad index (not in the generated table; checked anyway)
};

// Evaluates counter `symbol` of the counter set `set` (oa::kCounterSets index) on `platform`. `maximum`: the maximum equation (an
// empty one gives Ok with is_float false, u 0).
[[nodiscard]] OaEvalStatus oa_evaluate(uint32_t set, const char* symbol, oa::Platform platform, const OaAccumulator& deltas,
                                       const OaVariables& vars, OaValue* out, bool maximum = false);
// The same for a counter by its index in oa::kCounters (a variant; its platform mask is not checked).
[[nodiscard]] OaEvalStatus oa_evaluate_counter(uint32_t counter, oa::Platform platform, const OaAccumulator& deltas, const OaVariables& vars,
                                               OaValue* out, bool maximum = false);

// IEEE double arithmetic in integers (round to nearest even), exposed for the tests: the operations the equations use.
namespace oafp {
uint64_t from_u64(uint64_t value);
uint64_t add(uint64_t a, uint64_t b);
uint64_t sub(uint64_t a, uint64_t b);
uint64_t mul(uint64_t a, uint64_t b);
uint64_t div(uint64_t a, uint64_t b);   // by zero: +0 (the companion's rule)
uint64_t max(uint64_t a, uint64_t b);
// Truncation toward zero to an unsigned integer (negative and NaN give 0; too large saturates).
uint64_t to_u64(uint64_t value);
// a < b, a == b
bool less(uint64_t a, uint64_t b);
bool equal(uint64_t a, uint64_t b);
}  // namespace oafp

// ---------------------------------------------------------------- the stream

class IIntelSklOaHost {
 public:
  // Step 1: RC6 must not be entered while the stream runs (the counters do not survive it); allowed again after.
  [[nodiscard]] virtual intel_mem::MemStatus set_rc6_allowed(bool allowed) = 0;
  // Step 2: write the values into every context image and the kernel context (oa_apply_context) and let them reload.
  [[nodiscard]] virtual intel_mem::MemStatus load_context_values(const OaContextValues& values) = 0;
  // Step 3: run `batch` (ends with MI_BATCH_BUFFER_END) on the render engine and wait for it.
  [[nodiscard]] virtual intel_mem::MemStatus run_render_batch(ArrayView<const uint32_t> batch) = 0;

 protected:
  ~IIntelSklOaHost() = default;
};

struct OaStreamConfig {
  const oa::MetricSet* set = nullptr;
  OaFormat format = OaFormat::A32u40A4u32B8C8;
  uint32_t buffer_ggtt = 0;              // GGTT address, 64-byte aligned (OABUFFER bits 31:6; OABUFFER_UDW is 0)
  ArrayView<uint32_t> buffer;            // the CPU's view of the buffer: 128 KiB to 16 MiB, a power of two
  bool periodic = true;
  uint32_t timer_exponent = 0;           // reports every 2^(exponent + 1) timestamp ticks, 0 to 63
  bool single_context = false;           // only reports of `context_id` (OACONTROL bit 1, OACTXID)
  uint32_t context_id = 0;
  uint32_t normal_power_clock_state = 0; // R_PWR_CLK_STATE the contexts carry without a stream (restored at the end)
};

struct OaReadResult {
  uint32_t reports = 0;        // copied to the caller
  bool lost = false;           // OASTATUS report lost
  bool overflowed = false;     // buffer overflow or overrun: the buffer was restarted and its reports dropped
  bool counter_overflow = false;
};

enum class OaStreamState : uint8_t { Closed, Open };

// Threading: one owner (the stream's file in the reference); no internal lock.
class IntelSklOaStream {
 public:
  IntelSklOaStream(intel_mem::IntelMemUncore& uncore, driver::ITimeSource& time, const IntelSklIdentity& identity,
                   const IntelSklTopology& topology, IIntelSklOaHost& host)
      : uncore_(uncore), time_(time), identity_(identity), topology_(topology), host_(host), commands_(uint16_t{900}) {}
  IntelSklOaStream(const IntelSklOaStream&) = delete;
  IntelSklOaStream& operator=(const IntelSklOaStream&) = delete;

  // Steps 1 to 5. `batch_space` holds the configuration batch while it runs (oa_config_dwords + 1). BadArgument for a bad config (no
  // set, a set of another platform, a format code, a buffer size, alignment or address above 4 GiB, a timer exponent, a context ID wider
  // than 21 bits, too small a batch space), Busy when already open; NoWake / Dead when the GT does not answer; the host's status when a
  // host step fails. A failure undoes every earlier step.
  [[nodiscard]] intel_mem::MemStatus open(const OaStreamConfig& config, const OaVariables& vars, ArrayView<uint32_t> batch_space);
  // Copies the reports that landed since the last read into `out` (a multiple of the report size; fewer if it is full) and advances
  // OAHEADPTR. NotReady when closed; Invalid when the tail points outside the buffer; NoWake / Dead when the GT does not answer.
  [[nodiscard]] intel_mem::MemStatus read(ArrayView<uint32_t> out, OaReadResult* result);
  // Step 6. Timeout when OACONTROL bit 0 stays set for 50 ms (the rest is still undone).
  [[nodiscard]] intel_mem::MemStatus close();

  OaStreamState state() const { return state_; }
  uint32_t head() const { return head_; }

 private:
  [[nodiscard]] intel_mem::MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus read32(uint32_t offset, uint32_t* value);
  [[nodiscard]] intel_mem::MemStatus start_buffer();
  [[nodiscard]] intel_mem::MemStatus stop_counters();
  void undo(uint32_t steps_done);

  intel_mem::IntelMemUncore& uncore_;
  driver::ITimeSource& time_;
  IntelSklIdentity identity_;
  IntelSklTopology topology_;
  IIntelSklOaHost& host_;
  intel_mem::IntelMemCommands commands_;
  OaStreamConfig config_;
  OaStreamState state_ = OaStreamState::Closed;
  uint32_t saved_chicken_ = 0;
  uint32_t head_ = 0;
  uint32_t report_dwords_ = 0;
};

}  // namespace hardware::intel_skl
