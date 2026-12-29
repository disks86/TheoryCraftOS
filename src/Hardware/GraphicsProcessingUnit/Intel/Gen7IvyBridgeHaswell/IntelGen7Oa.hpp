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

// The Haswell performance observation (OA) unit (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15, "Performance observation
// (OA) unit, Haswell") and the metric sets of Gen7IvyBridgeHaswell.PerfCounters.md:
//
//  - the register lists of a counter configuration, checked against the address ranges i915 accepts and emitted as
//    MI_LOAD_REGISTER_IMM commands on the render engine;
//  - a stream: the 16 MiB report buffer, the clock gates, the buffer pointers, OACONTROL, reading reports from head to a tail that has
//    been stable for 100 us, the overflow restart, the sticky report-lost bit, and the disable with its 50 ms wait;
//  - the reports of format A45_B8_C8 accumulated as 64-bit differences, and every counter's reverse-Polish equation evaluated on them.
//
// A stream belongs to one owner (the perf interface opens it, reads it and closes it from one thread at a time): it keeps no shared
// state. Ivy Bridge and Bay Trail have no OA unit in the document: Unsupported.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DefaultContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7OaMetrics.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

namespace oa_reg {
inline constexpr uint32_t kControl = 0x2360, kStatus1 = 0x2364, kStatus2 = 0x2368, kBuffer = 0x23b0;
inline constexpr uint32_t kGdtChickenBits = 0x9840, kMiscCpCtl = 0x9424, kUcgCtl1 = 0x9400;
inline constexpr uint32_t kControlEnable = 1u << 0, kControlPerContext = 1u << 1, kControlTimer = 1u << 5;
inline constexpr uint32_t kStatus1Lost = 1u << 0, kStatus1BufferOverflow = 1u << 1, kStatus1CounterOverflow = 1u << 2;
inline constexpr uint32_t kStatus1Size16M = 7u << 3;
inline constexpr uint32_t kStatus2Ggtt = 1u << 0;
inline constexpr uint32_t kGdtNoaEnable = 1u << 7;
inline constexpr uint32_t kMiscCpDopGating = 1u << 0;
inline constexpr uint32_t kUcgCsUnitDisable = 1u << 7;
inline constexpr uint32_t kPointerMask = 0xffffffc0u;
}  // namespace oa_reg

inline constexpr uint32_t kOaBufferBytes = 16u << 20;
inline constexpr uint32_t kOaTailStableUs = 100;
inline constexpr uint32_t kOaDisableTimeoutUs = 50'000;
inline constexpr uint32_t kOaMaxExponent = 31;
inline constexpr uint32_t kOaReportDwords = 64;   // A45_B8_C8

enum class OaFormat : uint8_t { A13 = 0, A29 = 1, A13B8C8 = 2, A29B8C8 = 3, B4C8 = 4, A45B8C8 = 5, B4C8A16 = 6, C4B8 = 7 };
// The size of one report; 0 for format 3 (192 bytes: does not divide the buffer, not used) and for values above 7.
uint32_t oa_report_bytes(OaFormat format);

// Section 15 step 3 / PerfCounters "How to use a set": the address ranges of the two lists.
bool oa_noa_address_allowed(uint32_t address);
bool oa_trigger_address_allowed(uint32_t address);
// BadArgument when an address of either list is outside its ranges or not dword aligned.
[[nodiscard]] intel_mem::MemStatus oa_check_config(ArrayView<const oa::OaRegister> noa, ArrayView<const oa::OaRegister> triggers);
// The lists as MI_LOAD_REGISTER_IMM commands (at most kOaLriRegisters registers each), NOA first, padded to an even dword count.
// All or nothing: NoSpace when `w` has no room for the whole of it.
inline constexpr uint32_t kOaLriRegisters = 64;
[[nodiscard]] intel_mem::MemStatus oa_emit_config(intel_mem::IntelMemCommandWriter& w, ArrayView<const oa::OaRegister> noa,
                                                 ArrayView<const oa::OaRegister> triggers);
// The register lists of a generated metric set.
ArrayView<const oa::OaRegister> oa_noa(const oa::OaMetricSet& set);
ArrayView<const oa::OaRegister> oa_triggers(const oa::OaMetricSet& set);
ArrayView<const oa::OaCounter> oa_counters(const oa::OaMetricSet& set);
ArrayView<const oa::OaMetricSet> oa_metric_sets();
const oa::OaMetricSet* oa_find_set(const char* symbol);

struct OaStreamConfig {
  ArrayView<const oa::OaRegister> noa;        // usually oa_noa(set)
  ArrayView<const oa::OaRegister> triggers;   // usually oa_triggers(set)
  OaFormat format = OaFormat::A45B8C8;
  bool periodic = true;
  uint8_t exponent = 0;          // period = 2^(exponent + 1) timestamp ticks
  bool per_context = false;
  uint32_t context_ggtt = 0;     // the context image to count (page aligned), per-context mode only
};

struct OaReadResult {
  uint32_t reports = 0;          // whole reports copied to the output
  uint32_t skipped = 0;          // reports whose first dword was 0 (not written)
  bool buffer_overflow = false;  // reports were lost: the stream was restarted
  bool report_lost = false;      // the report-lost bit was seen (first time since the last enable)
  bool counter_overflow = false;
};

class IntelGen7Oa {
 public:
  IntelGen7Oa(const Gen7Variant& variant, IIntelGen7Mmio& mmio, driver::ITimeSource& time, IIntelGen7GgttObjects& objects,
              IIntelGen7RenderRing& ring)
      : variant_(variant), mmio_(mmio), time_(time), objects_(objects), ring_(ring) {}
  IntelGen7Oa(const IntelGen7Oa&) = delete;
  IntelGen7Oa& operator=(const IntelGen7Oa&) = delete;
  // A stream still open is disabled; if the unit does not stop, its buffer is not released (the hardware may still write it).
  ~IntelGen7Oa() { (void)disable(); }

  // Steps 1 to 5. Unsupported (not Haswell), Busy (already open), BadArgument (format, exponent, context, a register list), the
  // allocation's status, NoWake / Dead (registers), or the ring's status. On failure everything is undone.
  [[nodiscard]] intel_mem::MemStatus enable(const OaStreamConfig& config);
  // Steps 6 and 7: copies whole reports from head to the stable tail into `out` (as many as fit), zeroes the first two dwords of each
  // consumed report and moves the head. NotReady when no stream is open; Invalid when the tail is outside the buffer.
  [[nodiscard]] intel_mem::MemStatus read(ByteView out, OaReadResult* result);
  // Step 8. Ok when no stream is open. Timeout when OACONTROL bit 0 did not clear in 50 ms: the stream stays open (call again or
  // reset the GT), nothing is released.
  [[nodiscard]] intel_mem::MemStatus disable();

  bool enabled() const { return enabled_; }
  uint32_t buffer_ggtt() const { return buffer_.ggtt; }
  uint32_t head() const { return head_; }
  uint32_t report_bytes() const { return report_bytes_; }
  uint32_t restarts() const { return restarts_; }

 private:
  [[nodiscard]] intel_mem::MemStatus write_pointers();
  [[nodiscard]] intel_mem::MemStatus write_control();
  [[nodiscard]] intel_mem::MemStatus wait_stopped();
  [[nodiscard]] intel_mem::MemStatus restart();
  void restore_gates();
  uint32_t dword(uint32_t offset) const;
  void zero_header(uint32_t offset);

  Gen7Variant variant_;
  IIntelGen7Mmio& mmio_;
  driver::ITimeSource& time_;
  IIntelGen7GgttObjects& objects_;
  IIntelGen7RenderRing& ring_;
  OaStreamConfig config_;
  Gen7GgttObject buffer_;
  uint32_t saved_misccpctl_ = 0, saved_ucgctl1_ = 0;
  uint32_t report_bytes_ = 0;
  uint32_t head_ = 0;            // offset in the buffer
  uint32_t trusted_tail_ = 0;    // offset in the buffer, stable for kOaTailStableUs
  uint32_t seen_tail_ = 0;
  uint64_t seen_since_ = 0;
  uint32_t restarts_ = 0;
  bool enabled_ = false, gates_changed_ = false, lost_seen_ = false;
};

// Section 15 / PerfCounters "How to use a set", step 2: the 64-bit sums of the differences between successive A45_B8_C8 reports.
struct OaAccumulator {
  uint64_t gpu_time = 0;   // timestamp ticks
  uint64_t a[45] = {};
  uint64_t b[8] = {};
  uint64_t c[8] = {};
  uint64_t perfcnt[2] = {};   // MI_REPORT_PERF_COUNT snapshots only (query mode); 0 in a periodic stream
  uint32_t samples = 0;
};
// Adds the difference `later - earlier` (each counter modulo 2^32). BadArgument when a view is shorter than 256 bytes.
[[nodiscard]] intel_mem::MemStatus oa_accumulate(OaAccumulator& sums, ConstByteView earlier, ConstByteView later);

// The variables of the equation language.
struct OaVariables {
  uint64_t timestamp_hz = 12'500'000;
  uint64_t eu_count = 0, slice_count = 0, subslice_count = 0, threads_per_eu = 7;
  uint64_t slice_mask = 0, subslice_mask = 0;
  uint64_t min_hz = 0, max_hz = 0;
  uint64_t revision = 0;
  bool query_mode = false;
};
// The variables of a Haswell variant (section 3 resources; frequencies in Hz from the RPS limits, in MHz).
OaVariables oa_variables(const Gen7Variant& variant, uint32_t min_mhz, uint32_t max_mhz, bool query_mode);

struct OaValue {
  bool is_float = false;
  uint64_t u = 0;
  double f = 0.0;
};
enum class OaEvalError : uint8_t { None, Syntax, StackUnderflow, StackOverflow, UnknownName, TooDeep, BadRead, LeftOver };
// Evaluates `equation` (the equation, max or availability text of a counter of `set`). `$Symbol` names a variable or another counter
// of the set. A divisor of 0 gives 0.
[[nodiscard]] OaEvalError oa_evaluate(const oa::OaMetricSet& set, const char* equation, const OaAccumulator& sums, const OaVariables& vars,
                                      OaValue* out);
// A counter's value; false availability gives None with `*available` false.
[[nodiscard]] OaEvalError oa_counter_value(const oa::OaMetricSet& set, const oa::OaCounter& counter, const OaAccumulator& sums,
                                           const OaVariables& vars, OaValue* out, bool* available);

}  // namespace hardware::intel_gen7
