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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpOa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpCommands.hpp"

namespace hardware::intel_xelp {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;
using namespace oa;
namespace oareg = reg::oa;

namespace {
constexpr uint32_t kLriMax = 128;
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }
}  // namespace

bool oa_metric_register_allowed(uint32_t offset) {
  if ((offset & 3) != 0) [[unlikely]] return false;
  bool allowed = false;
  for (const oareg::Range& r : oareg::kMetricAllowList) allowed |= (offset >= r.first) & (offset <= r.last);
  return allowed;
}

uint64_t oa_metric_set_dwords(uint64_t registers) {
  const uint64_t commands = (registers + kLriMax - 1) / kLriMax;
  return commands + 2 * registers;
}

MemStatus emit_oa_metric_set(IntelMemCommandWriter& w, ArrayView<const RegisterWrite> writes) {
  if (writes.empty()) [[unlikely]] return MemStatus::BadArgument;
  for (const RegisterWrite& rw : writes)
    if (!oa_metric_register_allowed(rw.offset)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(oa_metric_set_dwords(writes.size()))) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  for (uint64_t first = 0; first < writes.size(); first += kLriMax) {
    const uint64_t left = writes.size() - first;
    const uint64_t n = left < kLriMax ? left : kLriMax;
    const MemStatus st = emit_lri(w, writes.subview(first, n));
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

XeLpOarContext oar_context_values(bool enable, uint32_t format) {
  XeLpOarContext v;
  v.oar_control = enable ? ((format << kOarFormatShift) | kOarEnable) : 0u;
  v.context_control = enable ? masked_set(kContextControlOarEnable) : masked_clear(kContextControlOarEnable);
  return v;
}

bool decode_oa_report(ArrayView<const uint32_t> report, XeLpOaReport* out) {
  if (!out || report.size() < kReportDwords) [[unlikely]] return false;
  XeLpOaReport r;
  r.report_id = report[0];
  r.reason = (report[0] >> 19) & 0x7f;
  r.context_valid = ((report[0] >> 16) & 1u) != 0;
  r.timestamp = report[1];
  r.context_id = report[2];
  r.gpu_ticks = report[3];
  // A counters 0-31: low 32 bits in dwords 4-35, the high byte of counter i in byte i % 4 of dword 40 + i / 4 (little-endian packing).
  for (uint32_t i = 0; i < 32; ++i) {
    const uint64_t high = (report[40 + i / 4] >> (8 * (i % 4))) & 0xff;
    r.a[i] = (high << 32) | report[4 + i];
  }
  for (uint32_t i = 0; i < 4; ++i) r.a[32 + i] = report[36 + i];
  for (uint32_t i = 0; i < 8; ++i) {
    r.b[i] = report[48 + i];
    r.c[i] = report[56 + i];
  }
  *out = r;
  return true;
}

void XeLpOa::program_buffer() {
  // 13.5 step 2: the buffer register after the head and before the tail.
  bar0_.write32(oareg::kOagOastatus, 0);
  bar0_.write32(oareg::kOagOaheadptr, stream_.buffer & kPointerMask);
  bar0_.write32(oareg::kOagOabuffer, stream_.buffer | (kBufferSize16MiB << kBufferSizeShift) | kBufferGgtt);
  bar0_.write32(oareg::kOagOatailptr, stream_.buffer & kPointerMask);
  head_ = 0;
}

MemStatus XeLpOa::open(const XeLpOaStream& stream) {
  if (open_) [[unlikely]] return MemStatus::Busy;
  if (stream.buffer == 0 || (stream.buffer % kBufferBytes) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (stream.period_exponent > kMaxPeriodExponent || stream.format > 31) [[unlikely]] return MemStatus::BadArgument;
  if (bar0_.read32(oareg::kOagOacontrol) == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  stream_ = stream;
  program_buffer();
  // Step 3: no clock-ratio reports, the ratio in every report; context-switch reports only when wanted in the buffer.
  bar0_.write32(oareg::kOagOaDebug, masked_set(kDebugNoClockRatioReports | kDebugIncludeClockRatio));
  bar0_.write32(oareg::kOagOaDebug, stream.reports_in_buffer ? masked_clear(kDebugNoContextSwitchReports) : masked_set(kDebugNoContextSwitchReports));
  // Step 4.
  bar0_.write32(oareg::kOagOaglbctxctrl,
                stream.periodic ? (kGlbCounterResume | kGlbTimerEnable | (stream.period_exponent << kGlbPeriodShift)) : 0u);
  // Step 5 (the global part; a single-context stream also writes oar_context_values(true) into its image).
  bar0_.set_bits32(oareg::kSqcnt1, kSqcnt1PerfEnable);
  open_ = true;
  started_ = false;
  return MemStatus::Ok;
}

MemStatus XeLpOa::start() {
  if (!open_ || started_) [[unlikely]] return MemStatus::NotReady;
  time_.delay_us(kNoaSettleUs);
  program_buffer();
  bar0_.write32(oareg::kOagOacontrol, (stream_.format << kControlFormatShift) | kControlEnable);
  started_ = true;
  return MemStatus::Ok;
}

MemStatus XeLpOa::stop(bool* tlb_step) {
  if (tlb_step) *tlb_step = false;
  bar0_.write32(oareg::kOagOacontrol, 0);
  started_ = false;
  uint32_t last = 0;
  if (!bar0_.poll32(oareg::kOagOacontrol, kControlEnable, 0, time_, kDisableTimeoutUs, kPollUs, &last)) [[unlikely]]
    return last == 0xFFFFFFFFu ? MemStatus::Dead : MemStatus::Timeout;
  bar0_.write32(oareg::kOaTlbInvCr, 1);
  if (!bar0_.poll32(oareg::kOaTlbInvCr, 1, 0, time_, kDisableTimeoutUs, kPollUs, &last)) [[unlikely]] {
    if (tlb_step) *tlb_step = true;
    return last == 0xFFFFFFFFu ? MemStatus::Dead : MemStatus::Timeout;
  }
  return MemStatus::Ok;
}

MemStatus XeLpOa::close() {
  if (!open_) [[unlikely]] return MemStatus::NotReady;
  MemStatus st = MemStatus::Ok;
  if (started_) st = stop();
  // Whatever the stop did, the stream is gone: the NOA routing and the performance-monitor enable go off.
  bar0_.clear_bits32(oareg::kRpmConfig1, kRpmConfig1NoaEnable);
  bar0_.clear_bits32(oareg::kSqcnt1, kSqcnt1PerfEnable);
  open_ = false;
  return st;
}

MemStatus XeLpOa::pending(uint32_t* offset, uint32_t* bytes) {
  if (!open_ || !offset || !bytes) [[unlikely]] return MemStatus::NotReady;
  const uint32_t tail = bar0_.read32(oareg::kOagOatailptr);
  if (tail == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  const uint32_t tail_offset = (tail & kPointerMask) - stream_.buffer;   // unsigned: below the base wraps to a huge value
  if (tail_offset >= kBufferBytes) [[unlikely]] return MemStatus::Invalid;
  const uint32_t aligned_tail = tail_offset - tail_offset % kReportBytes;   // only whole reports
  const uint32_t size = static_cast<uint32_t>(kBufferBytes);
  *offset = head_;
  *bytes = (aligned_tail + size - head_) % size;
  return MemStatus::Ok;
}

MemStatus XeLpOa::consume(uint32_t bytes) {
  if (!open_) [[unlikely]] return MemStatus::NotReady;
  if (bytes % kReportBytes != 0 || bytes >= kBufferBytes) [[unlikely]] return MemStatus::BadArgument;
  uint32_t first = 0, available = 0;
  const MemStatus st = pending(&first, &available);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (bytes > available) [[unlikely]] return MemStatus::BadArgument;   // past the tail: reports the hardware has not written
  head_ = static_cast<uint32_t>((uint64_t{head_} + bytes) % kBufferBytes);
  bar0_.write32(oareg::kOagOaheadptr, (stream_.buffer + head_) & kPointerMask);
  return MemStatus::Ok;
}

uint32_t XeLpOa::status(bool clear) {
  const uint32_t value = bar0_.read32(oareg::kOagOastatus);
  if (clear && value != 0xFFFFFFFFu) bar0_.write32(oareg::kOagOastatus, 0);
  return value;
}

}  // namespace hardware::intel_xelp
