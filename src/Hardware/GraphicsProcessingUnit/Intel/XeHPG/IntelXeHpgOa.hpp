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

// The observation architecture of the family (docs/Hardware/Intel/XeHPG.md 13.3): the OA units, the report formats, and one OA stream
// on a unit from open to close.
//
//  - Units: OAG on the primary GT (render and compute counters; OAR and OAC are its per-context forms, read through the OAG buffer), and
//    on Meteor Lake / Arrow Lake the three OAM units of the media GT (SAG at 0x13000, SCMI 0 at 0x14000, SCMI 1 at 0x14800, each with the
//    register set at control 0x194 ... MMIO trigger 0x1d0 from its base; the media GT's IntelMemUncore adds the 0x380000).
//  - Formats: the six of 13.3 with their unit, counter select, report size and header width. Counter size and the B/C report bit are 0
//    for every one of them (the document leaves them open; see the status file's open gaps).
//  - A stream (XeHpgOaStream): open() runs steps 1 to 9 of "Enabling a stream", read() the "Reading" paragraph (status first, the tail
//    walk back over reports that have not landed, whole reports copied out with their header zeroed, the new head written), close()
//    "Disabling". Batches (the per-context registers of step 6 and the metric set of step 7) run through IXeHpgOaBatchRunner, which the
//    submission side provides.
//
// Thread safety: a stream's calls take its lock; the buffer pointers (head, tail) are only touched under it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
class IntelMemMcr;
}

namespace hardware::intel_xehpg {

namespace oa {
// OAG (13.3 table; GT offsets of the primary GT).
inline constexpr uint32_t kOagControl = 0xdaf4, kOagDebug = 0xdaf8, kOagStatus = 0xdafc;
inline constexpr uint32_t kOagHead = 0xdb00, kOagTail = 0xdb04, kOagBuffer = 0xdb08, kOagMmioTrigger = 0xdb1c;
inline constexpr uint32_t kOagGlobalContextControl = 0x2b28;
// OAM units (media GT offsets) and the offsets of their registers from the unit's base.
inline constexpr uint32_t kOamSagBase = 0x13000, kOamScmi0Base = 0x14000, kOamScmi1Base = 0x14800;
inline constexpr uint32_t kOamControl = 0x194, kOamDebug = 0x198, kOamStatus = 0x19c, kOamHead = 0x1a0, kOamTail = 0x1a4;
inline constexpr uint32_t kOamBuffer = 0x1a8, kOamContextControl = 0x1bc, kOamMmioTrigger = 0x1d0;
// Per-context registers (step 6).
inline constexpr uint32_t kOarControl = 0x2960, kOacControl = 0x15114;
inline constexpr uint32_t kOaContextControl = 0x360;        // engine base +
inline constexpr uint32_t kRingContextControl = 0x244;      // engine base +, masked
inline constexpr uint32_t kCtxOaEnable = 1u << 8, kCtxRunAlone = 1u << 7;
// Others.
inline constexpr uint32_t kSqcnt1 = 0x8718, kSqcnt1PmonEnable = 1u << 30, kSqcnt1BytesPerClock = 1u << 29;
inline constexpr uint32_t kRpmConfig1 = 0xd04, kNoaEnable = 1u << 9;
inline constexpr uint32_t kOaTlbInvalidate = 0xceec;
inline constexpr uint32_t kRowChicken = 0xe4f0, kStallDopGatingDisable = 1u << 5;
inline constexpr uint32_t kRowChicken2 = 0xe4f4, kDisableDopGating = 1u << 0;
// OACONTROL fields: OAG counter select 4:2, OAM 3:1; CCS select 18:16 (OAG); report B/C bit 9; counter size bit 8; enable bit 0.
inline constexpr uint32_t kControlEnable = 1u << 0, kControlCounterSize = 1u << 8, kControlReportBc = 1u << 9;
inline constexpr uint32_t kControlCcsShift = 16, kControlCcsMask = 7u << 16;
inline constexpr uint32_t kOagCounterSelectShift = 2, kOamCounterSelectShift = 1, kCounterSelectBits = 7;
// OA_DEBUG (masked).
inline constexpr uint16_t kDebugDisableMmioTrigger = 1u << 14, kDebugBufferSizeSelect = 1u << 12, kDebugIncludeClockRatio = 1u << 6;
inline constexpr uint16_t kDebugDisableClockRatioReports = 1u << 5, kDebugDisableContextSwitchReports = 1u << 1;
// OASTATUS.
inline constexpr uint32_t kStatusTriggerQueueFull = 1u << 6, kStatusCounterOverflow = 1u << 2, kStatusBufferOverflow = 1u << 1;
inline constexpr uint32_t kStatusReportLost = 1u << 0;
inline constexpr uint32_t kStatusErrorBits = kStatusTriggerQueueFull | kStatusCounterOverflow | kStatusBufferOverflow | kStatusReportLost;
// OAGLBCTXCTRL.
inline constexpr uint32_t kCtxCounterResume = 1u << 0, kCtxTimerEnable = 1u << 1, kCtxTimerPeriodShift = 2, kMaxPeriodExponent = 63;
// OABUFFER and the pointers.
inline constexpr uint32_t kBufferGgtt = 1u << 0, kBufferSizeShift = 3, kPointerMask = 0xFFFFFFC0u;
inline constexpr uint64_t kMinBufferBytes = 128u << 10, kMaxBufferBytes = 128u << 20, kLargeBufferBytes = 16u << 20;
// Waits.
inline constexpr uint64_t kNoaSettleUs = 500, kDisableTimeoutUs = 50'000, kTlbTimeoutUs = 50'000, kPollUs = 10;
}  // namespace oa

enum class OaUnit : uint8_t { Oag, OamSag, OamScmi0, OamScmi1 };
inline constexpr uint32_t kOaUnitCount = 4;

// The kind of counters a format is for (which also tells the per-context register of step 6).
enum class OaFormatType : uint8_t { Oag, Oar, Oac, OamMpec };

enum class OaFormat : uint8_t {
  A24u40_A14u32_B8_C8,   // OAG
  A32u40_A4u32_B8_C8,    // OAR (render contexts)
  A24u64_B8_C8,          // OAC (compute contexts)
  A22u32_R2u32_B8_C8,    // OAC
  Mpec8u64_B8_C8,        // OAM, Meteor Lake / Arrow Lake
  Mpec8u32_B8_C8,        // OAM
};
inline constexpr uint32_t kOaFormatCount = 6;

struct OaFormatInfo {
  OaFormat format;
  OaFormatType type;
  uint8_t counter_select;
  uint16_t size;          // bytes per report (a multiple of 64)
  bool header64;          // 64-bit report ID and timestamp (32-bit otherwise)
  bool counter_size;      // OACONTROL bit 8 (0 for every format of the family)
  bool report_bc;         // OACONTROL bit 9 (0 for every format of the family)
};

// The format's row of 13.3; nullptr for a value outside the enum.
const OaFormatInfo* oa_format_info(OaFormat format);

// The registers of a unit, as offsets for the uncore of the unit's GT.
struct OaUnitRegisters {
  uint32_t control, debug, status, head, tail, buffer, context_control, mmio_trigger;
  uint8_t counter_select_shift;
  bool media_gt;
};
// False for a unit outside the enum.
[[nodiscard]] bool oa_unit_registers(OaUnit unit, OaUnitRegisters* out);
// Whether the platform has the unit (OAG everywhere, the OAM units on Meteor Lake / Arrow Lake only).
bool oa_unit_present(const XeHpgIdentity& identity, OaUnit unit);
// Whether `format` can be used on `unit` of the platform (OAG/OAR/OAC formats on OAG, MPEC formats on the OAM units).
bool oa_format_allowed(const XeHpgIdentity& identity, OaUnit unit, OaFormat format);
// Step 8: the OABUFFER size code of a buffer of `bytes` (a power of two from 128 KiB to 128 MiB): log2 - 17 up to 16 MiB, log2 - 20 with
// the OA_DEBUG size select above. False for any other size.
[[nodiscard]] bool oa_buffer_size_code(uint64_t bytes, uint32_t* code, bool* large);
// Wa_1508761755 (graphics 12.55): DOP gating off while a stream is open.
bool oa_needs_dop_gating_workaround(const XeHpgIdentity& identity);
// OA_TLB_INV_CR after disabling: graphics versions up to 12.70.
bool oa_needs_tlb_invalidate(const XeHpgIdentity& identity);

// At probe, for each unit of a GT: OACONTROL = 0 and OA_DEBUG with the MMIO trigger disabled, so nothing reports before a stream.
// NoWake from the GT.
[[nodiscard]] XeHpgStatus oa_unit_quiesce(intel_mem::IntelMemUncore& uncore, OaUnit unit);

// The per-context registers of step 6 for a render (OAR) or compute (OAC) context as MI_LOAD_REGISTER_IMM: OACTXCONTROL = counter resume
// (0 when `enable` is false), OAR_OACONTROL or OAC_OACONTROL = counter select | enable (0), RING_CONTEXT_CONTROL masked bit 8 (compute
// also bit 7) set (cleared). `engine_base` is the MMIO base of the context's engine. BadArgument for a format that is not OAR or OAC;
// NoSpace when the writer is full (the writer is failed).
[[nodiscard]] XeHpgStatus build_oa_context_batch(const XeHpgIdentity& identity, const OaFormatInfo& format, uint32_t engine_base, bool enable,
                                                intel_mem::IntelMemCommandWriter& w);

// Runs a batch for the OA code and waits for it to finish (the submission side of the driver; a test double in the tests).
class IXeHpgOaBatchRunner {
 public:
  // `batch` ends with MI_BATCH_BUFFER_END. `context` 0: the driver's own context on the stream's engine (the metric set); otherwise the
  // target context of the per-context counters (step 6), as the caller named it in OaStreamConfig.
  [[nodiscard]] virtual XeHpgStatus run(uint64_t context, ArrayView<const uint32_t> batch) = 0;

 protected:
  ~IXeHpgOaBatchRunner() = default;
};

struct OaStreamConfig {
  OaUnit unit = OaUnit::Oag;
  OaFormat format = OaFormat::A24u40_A14u32_B8_C8;
  ByteView buffer;                    // CPU view of the OA buffer: a power of two from 128 KiB to 128 MiB
  uint32_t buffer_ggtt = 0;           // its GGTT address, aligned to its size
  bool sample = true;                 // reports for the consumer: MMIO trigger and context-switch reports on
  bool periodic = false;
  uint8_t period_exponent = 0;        // a report every 2^(exponent + 1) timestamp ticks (0..63)
  uint8_t compute_engine = 0;         // OAC formats: the CCS instance (OACONTROL bits 18:16)
  uint64_t target_context = 0;        // OAR / OAC formats: the context whose image gets the per-context registers (0: none)
  uint32_t target_engine_base = 0;    // MMIO base of that context's engine
  ArrayView<const intel_mem::RegisterWrite> metric_set;   // NOA mux and counter configuration (validated by the caller)
};

struct OaReadResult {
  uint32_t bytes = 0;          // bytes copied (whole reports)
  uint32_t reports = 0;
  uint32_t status = 0;         // the OASTATUS error bits that were set (then no data is copied)
};

class XeHpgOaStream {
 public:
  // `uncore` / `mcr` are those of the unit's GT (the media GT for the OAM units).
  XeHpgOaStream(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr& mcr, IXeHpgOaBatchRunner& runner);
  XeHpgOaStream(const XeHpgOaStream&) = delete;
  XeHpgOaStream& operator=(const XeHpgOaStream&) = delete;
  ~XeHpgOaStream();

  // Steps 2 to 9 of "Enabling a stream" (the buffer of step 1 is the caller's). Busy when open; Unsupported for a unit the platform
  // lacks or that is not on this uncore's GT; BadArgument for a format the unit does not take, a buffer that breaks step 1 (size,
  // alignment, view size), a period exponent above 63, a CCS instance above 7, or a target context with a format that is not OAR / OAC.
  // NoWake / Dead from the registers, the runner's status for a batch. A failure undoes what was done (as close() does).
  [[nodiscard]] XeHpgStatus open(const OaStreamConfig& config);
  // "Reading": OASTATUS first (error bits cleared by a read-modify-write and returned in `result->status` instead of data), then the
  // tail; complete reports between head and tail copied to `out` (as many whole ones as fit), their header zeroed (the whole report when
  // the buffer is not a multiple of the report size), the new head written. NotReady when not open; Dead when the tail lies outside the
  // buffer (a device that stopped answering or was reset); NoWake.
  [[nodiscard]] XeHpgStatus read(ByteView out, OaReadResult* result);
  // Bytes of complete, landed reports now waiting (the poll of a consumer). NotReady / Dead / NoWake as for read().
  [[nodiscard]] XeHpgStatus available(uint32_t* bytes);
  // A report on request (MMIOTRIGGER). NotReady when not open or not sampling.
  [[nodiscard]] XeHpgStatus trigger();
  // "Disabling": OACONTROL's used bits cleared and the enable bit waited for (50 ms), the OA TLB invalidated where 12.70 or earlier, the
  // debug, SQCNT1 and context settings undone, NOA off, the DOP gating bits back. Every step runs; the first failure is returned
  // (Timeout for a unit that does not stop). Ok when not open.
  [[nodiscard]] XeHpgStatus close();

  bool is_open() const;
  const OaUnitRegisters& registers() const { return regs_; }

 private:
  [[nodiscard]] XeHpgStatus close_locked();
  [[nodiscard]] XeHpgStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] XeHpgStatus read_reg(uint32_t offset, uint32_t* value);
  [[nodiscard]] XeHpgStatus rmw(uint32_t offset, uint32_t clear, uint32_t set);
  [[nodiscard]] XeHpgStatus mcr_rmw(uint32_t offset, uint32_t clear, uint32_t set);
  [[nodiscard]] XeHpgStatus mcr_masked(uint32_t offset, uint16_t bits, bool on);
  [[nodiscard]] XeHpgStatus run_context_batch(bool enable);
  [[nodiscard]] XeHpgStatus load_metric_set();
  [[nodiscard]] XeHpgStatus update_tail_locked();
  uint64_t header_at(uint32_t offset) const;
  void clear_report(uint32_t offset);
  uint32_t control_bits() const;
  uint32_t control_used_bits() const;
  uint32_t circ_diff(uint32_t a, uint32_t b) const { return (a - b) & mask_; }

  XeHpgIdentity identity_;
  intel_mem::IntelMemUncore& uncore_;
  intel_mem::IntelMemMcr& mcr_;
  IXeHpgOaBatchRunner& runner_;
  mutable kernel::Mutex mutex_;
  OaUnitRegisters regs_{};
  OaStreamConfig config_{};
  const OaFormatInfo* format_ = nullptr;
  uint32_t mask_ = 0;          // buffer size - 1
  uint32_t head_ = 0, tail_ = 0;
  // What open() has done, for close() and for a failed open().
  bool open_ = false, dop_set_ = false, debug_set_ = false, sqcnt_set_ = false, context_set_ = false, control_set_ = false;
};

}  // namespace hardware::intel_xehpg
