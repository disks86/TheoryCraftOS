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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgOa.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xehpg {

using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;
using namespace oa;

namespace {

constexpr OaFormatInfo kFormats[kOaFormatCount] = {
    {OaFormat::A24u40_A14u32_B8_C8, OaFormatType::Oag, 5, 256, false, false, false},
    {OaFormat::A32u40_A4u32_B8_C8, OaFormatType::Oar, 5, 256, false, false, false},
    {OaFormat::A24u64_B8_C8, OaFormatType::Oac, 1, 320, true, false, false},
    {OaFormat::A22u32_R2u32_B8_C8, OaFormatType::Oac, 2, 192, true, false, false},
    {OaFormat::Mpec8u64_B8_C8, OaFormatType::OamMpec, 1, 192, true, false, false},
    {OaFormat::Mpec8u32_B8_C8, OaFormatType::OamMpec, 2, 128, true, false, false},
};

constexpr uint32_t kOamBases[3] = {kOamSagBase, kOamScmi0Base, kOamScmi1Base};

// Metric-set writes per MI_LOAD_REGISTER_IMM batch: 1 + 2n dwords, MI_BATCH_BUFFER_END and a pad stay inside a small stack buffer.
constexpr uint32_t kMetricWritesPerBatch = 32;
constexpr uint32_t kMetricBatchDwords = 1 + 2 * kMetricWritesPerBatch + 2;
// The per-context batch: three LRIs of one register each (3 dwords) and the end.
constexpr uint32_t kContextBatchDwords = 3 * 3 + 2;

uint32_t load32(ConstByteView v, uint32_t offset) {
  return uint32_t{v[offset]} | (uint32_t{v[offset + 1]} << 8) | (uint32_t{v[offset + 2]} << 16) | (uint32_t{v[offset + 3]} << 24);
}

bool is_power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

XeHpgStatus finish_batch(const XeHpgIdentity& identity, IntelMemCommandWriter& w) {
  const IntelMemCommands mi(identity.graphics_version);
  if (mi.batch_buffer_end(w) != MemStatus::Ok || !w.pad_to(2)) [[unlikely]] return XeHpgStatus::NoSpace;
  return XeHpgStatus::Ok;
}

}  // namespace

const OaFormatInfo* oa_format_info(OaFormat format) {
  const uint32_t i = static_cast<uint32_t>(format);
  if (i >= kOaFormatCount) [[unlikely]] return nullptr;
  return &kFormats[i];
}

bool oa_unit_registers(OaUnit unit, OaUnitRegisters* out) {
  const uint32_t i = static_cast<uint32_t>(unit);
  if (i >= kOaUnitCount) [[unlikely]] return false;
  if (unit == OaUnit::Oag) {
    *out = {kOagControl, kOagDebug, kOagStatus, kOagHead, kOagTail, kOagBuffer, kOagGlobalContextControl, kOagMmioTrigger,
            static_cast<uint8_t>(kOagCounterSelectShift), false};
    return true;
  }
  const uint32_t base = kOamBases[i - 1];
  *out = {base + kOamControl, base + kOamDebug, base + kOamStatus, base + kOamHead, base + kOamTail, base + kOamBuffer,
          base + kOamContextControl, base + kOamMmioTrigger, static_cast<uint8_t>(kOamCounterSelectShift), true};
  return true;
}

bool oa_unit_present(const XeHpgIdentity& identity, OaUnit unit) {
  if (!identity.valid() || static_cast<uint32_t>(unit) >= kOaUnitCount) [[unlikely]] return false;
  return unit == OaUnit::Oag || identity.mtl_class();
}

bool oa_format_allowed(const XeHpgIdentity& identity, OaUnit unit, OaFormat format) {
  const OaFormatInfo* f = oa_format_info(format);
  if (f == nullptr || !oa_unit_present(identity, unit)) [[unlikely]] return false;
  return (unit == OaUnit::Oag) == (f->type != OaFormatType::OamMpec);
}

bool oa_buffer_size_code(uint64_t bytes, uint32_t* code, bool* large) {
  if (!is_power_of_two(bytes) || bytes < kMinBufferBytes || bytes > kMaxBufferBytes) [[unlikely]] return false;
  const uint32_t log2 = static_cast<uint32_t>(__builtin_ctzll(bytes));
  *large = bytes > kLargeBufferBytes;
  *code = *large ? log2 - 20 : log2 - 17;
  return true;
}

bool oa_needs_dop_gating_workaround(const XeHpgIdentity& identity) { return identity.graphics_version == 1255; }
bool oa_needs_tlb_invalidate(const XeHpgIdentity& identity) { return identity.graphics_version <= 1270; }

XeHpgStatus oa_unit_quiesce(intel_mem::IntelMemUncore& uncore, OaUnit unit) {
  OaUnitRegisters r{};
  if (!oa_unit_registers(unit, &r) || r.media_gt != uncore.media_gt()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!uncore.write32(r.control, 0)) [[unlikely]] return XeHpgStatus::NoWake;
  if (!uncore.masked_set(r.debug, kDebugDisableMmioTrigger)) [[unlikely]] return XeHpgStatus::NoWake;
  return XeHpgStatus::Ok;
}

XeHpgStatus build_oa_context_batch(const XeHpgIdentity& identity, const OaFormatInfo& format, uint32_t engine_base, bool enable,
                                   IntelMemCommandWriter& w) {
  if (format.type != OaFormatType::Oar && format.type != OaFormatType::Oac) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool compute = format.type == OaFormatType::Oac;
  const uint32_t control = compute ? kOacControl : kOarControl;
  const uint32_t select = (uint32_t{format.counter_select} & kCounterSelectBits) << 1;   // bits 3:1 of OAR/OAC_OACONTROL
  const uint16_t ctx_bits = static_cast<uint16_t>(kCtxOaEnable | (compute ? kCtxRunAlone : 0u));
  const RegisterWrite writes[3] = {
      {engine_base + kOaContextControl, enable ? kCtxCounterResume : 0u},
      {control, enable ? (select | kControlEnable) : 0u},
      {engine_base + kRingContextControl, (uint32_t{ctx_bits} << 16) | (enable ? ctx_bits : 0u)},
  };
  const IntelMemCommands mi(identity.graphics_version);
  for (const RegisterWrite& one : writes) {
    if (mi.load_register_imm(w, ArrayView<const RegisterWrite>(&one, 1)) != MemStatus::Ok) [[unlikely]] {
      w.fail();
      return XeHpgStatus::NoSpace;
    }
  }
  return XeHpgStatus::Ok;
}

// --- the stream

XeHpgOaStream::XeHpgOaStream(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr& mcr,
                             IXeHpgOaBatchRunner& runner)
    : identity_(identity), uncore_(uncore), mcr_(mcr), runner_(runner) {}

XeHpgOaStream::~XeHpgOaStream() {
  kernel::ScopedMutex lock(mutex_);
  if (open_) (void)close_locked();
}

bool XeHpgOaStream::is_open() const {
  kernel::ScopedMutex lock(mutex_);
  return open_;
}

XeHpgStatus XeHpgOaStream::write(uint32_t offset, uint32_t value) {
  return uncore_.write32(offset, value) ? XeHpgStatus::Ok : XeHpgStatus::NoWake;
}

XeHpgStatus XeHpgOaStream::read_reg(uint32_t offset, uint32_t* value) {
  if (!uncore_.read32(offset, value)) [[unlikely]] return XeHpgStatus::NoWake;
  if (*value == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgOaStream::rmw(uint32_t offset, uint32_t clear, uint32_t set) {
  uint32_t v = 0;
  const XeHpgStatus s = read_reg(offset, &v);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  return write(offset, (v & ~clear) | set);
}

XeHpgStatus XeHpgOaStream::mcr_rmw(uint32_t offset, uint32_t clear, uint32_t set) {
  uint32_t v = 0;
  MemStatus m = mcr_.read(offset, &v);
  if (m != MemStatus::Ok) [[unlikely]] return from_mem_status(m);
  if (v == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  m = mcr_.write_multicast(offset, (v & ~clear) | set);
  return m == MemStatus::Ok ? XeHpgStatus::Ok : from_mem_status(m);
}

XeHpgStatus XeHpgOaStream::mcr_masked(uint32_t offset, uint16_t bits, bool on) {
  const MemStatus m = mcr_.write_multicast(offset, (uint32_t{bits} << 16) | (on ? bits : 0u));
  return m == MemStatus::Ok ? XeHpgStatus::Ok : from_mem_status(m);
}

uint32_t XeHpgOaStream::control_bits() const {
  uint32_t v = (uint32_t{format_->counter_select} & kCounterSelectBits) << regs_.counter_select_shift;
  if (format_->type == OaFormatType::Oac) v |= uint32_t{config_.compute_engine} << kControlCcsShift;
  v |= format_->report_bc ? kControlReportBc : 0u;
  v |= format_->counter_size ? kControlCounterSize : 0u;
  return v | kControlEnable;
}

uint32_t XeHpgOaStream::control_used_bits() const {
  uint32_t v = (kCounterSelectBits << regs_.counter_select_shift) | kControlEnable;
  if (!regs_.media_gt) v |= kControlCcsMask | kControlReportBc | kControlCounterSize;
  return v;
}

XeHpgStatus XeHpgOaStream::run_context_batch(bool enable) {
  uint32_t dwords[kContextBatchDwords] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(dwords)};
  XeHpgStatus s = build_oa_context_batch(identity_, *format_, config_.target_engine_base, enable, w);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if ((s = finish_batch(identity_, w)) != XeHpgStatus::Ok) [[unlikely]] return s;
  return runner_.run(config_.target_context, w.written());
}

XeHpgStatus XeHpgOaStream::load_metric_set() {
  const IntelMemCommands mi(identity_.graphics_version);
  ArrayView<const RegisterWrite> rest = config_.metric_set;
  while (!rest.empty()) {
    const uint64_t n = rest.size() < kMetricWritesPerBatch ? rest.size() : kMetricWritesPerBatch;
    uint32_t dwords[kMetricBatchDwords] = {};
    IntelMemCommandWriter w{ArrayView<uint32_t>(dwords)};
    if (mi.load_register_imm(w, rest.first(n)) != MemStatus::Ok) [[unlikely]] return XeHpgStatus::NoSpace;
    XeHpgStatus s = finish_batch(identity_, w);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    if ((s = runner_.run(0, w.written())) != XeHpgStatus::Ok) [[unlikely]] return s;
    rest = rest.dropped(n);
  }
  // The NOA programming settles 500 us after the last write.
  uncore_.time().delay_us(kNoaSettleUs);
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgOaStream::open(const OaStreamConfig& config) {
  kernel::ScopedMutex lock(mutex_);
  if (open_) [[unlikely]] return XeHpgStatus::Busy;
  OaUnitRegisters regs{};
  if (!oa_unit_registers(config.unit, &regs) || !oa_unit_present(identity_, config.unit)) [[unlikely]] return XeHpgStatus::Unsupported;
  if (regs.media_gt != uncore_.media_gt()) [[unlikely]] return XeHpgStatus::Unsupported;
  if (!oa_format_allowed(identity_, config.unit, config.format)) [[unlikely]] return XeHpgStatus::BadArgument;
  const OaFormatInfo* format = oa_format_info(config.format);
  // Step 1: the buffer.
  uint32_t size_code = 0;
  bool large = false;
  const uint64_t size = config.buffer.size();
  if (!oa_buffer_size_code(size, &size_code, &large)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (config.buffer_ggtt == 0 || (config.buffer_ggtt & (size - 1)) != 0 || uint64_t{config.buffer_ggtt} > 0xFFFFFFFFull - (size - 1))
      [[unlikely]] {
    return XeHpgStatus::BadArgument;
  }
  if (config.periodic && config.period_exponent > kMaxPeriodExponent) [[unlikely]] return XeHpgStatus::BadArgument;
  if (config.compute_engine > 7) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool per_context = config.target_context != 0;
  if (per_context && format->type != OaFormatType::Oar && format->type != OaFormatType::Oac) [[unlikely]] return XeHpgStatus::BadArgument;

  regs_ = regs;
  config_ = config;
  format_ = format;
  mask_ = static_cast<uint32_t>(size - 1);
  head_ = tail_ = 0;
  open_ = true;
  dop_set_ = debug_set_ = sqcnt_set_ = context_set_ = control_set_ = false;

  auto fail = [&](XeHpgStatus s) {
    (void)close_locked();
    return s;
  };
  XeHpgStatus s = XeHpgStatus::Ok;
  // Step 2: Wa_1508761755.
  if (oa_needs_dop_gating_workaround(identity_)) {
    dop_set_ = true;
    if ((s = mcr_masked(kRowChicken, kStallDopGatingDisable, true)) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
    if ((s = mcr_masked(kRowChicken2, kDisableDopGating, true)) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  }
  // Step 3: OA_DEBUG (masked): every bit this stream decides is written, set or clear.
  {
    const uint16_t touched = kDebugIncludeClockRatio | kDebugDisableClockRatioReports | kDebugDisableContextSwitchReports |
                             kDebugBufferSizeSelect | kDebugDisableMmioTrigger;
    uint16_t on = kDebugIncludeClockRatio | kDebugDisableClockRatioReports;
    on |= config.sample ? 0u : kDebugDisableContextSwitchReports;
    on |= large ? kDebugBufferSizeSelect : 0u;
    on |= config.sample ? 0u : kDebugDisableMmioTrigger;
    debug_set_ = true;
    if ((s = write(regs_.debug, (uint32_t{touched} << 16) | on)) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  }
  // Step 4: the global context control (counter resume, the timer).
  {
    uint32_t v = kCtxCounterResume;
    if (config.periodic) v |= kCtxTimerEnable | (uint32_t{config.period_exponent} << kCtxTimerPeriodShift);
    if ((s = write(regs_.context_control, v)) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  }
  // Step 5: SQCNT1 PMON enable and bytes-per-clock reporting.
  sqcnt_set_ = true;
  if ((s = mcr_rmw(kSqcnt1, 0, kSqcnt1PmonEnable | kSqcnt1BytesPerClock)) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  // Step 6: the per-context counters (compute: the CCS select in OAG OACONTROL first).
  if (per_context) {
    if (format->type == OaFormatType::Oac) {
      control_set_ = true;
      if ((s = rmw(regs_.control, kControlCcsMask, uint32_t{config.compute_engine} << kControlCcsShift)) != XeHpgStatus::Ok) [[unlikely]] {
        return fail(s);
      }
    }
    context_set_ = true;
    if ((s = run_context_batch(true)) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  }
  // Step 7: the metric set, then 500 us.
  if ((s = load_metric_set()) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  // Step 8: the buffer: status, head, buffer (after the head and before the tail), tail; then zeroed.
  if ((s = write(regs_.status, 0)) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  if ((s = write(regs_.head, config.buffer_ggtt & kPointerMask)) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  if ((s = write(regs_.buffer, config.buffer_ggtt | (size_code << kBufferSizeShift) | kBufferGgtt)) != XeHpgStatus::Ok) [[unlikely]] {
    return fail(s);
  }
  if ((s = write(regs_.tail, config.buffer_ggtt & kPointerMask)) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  config.buffer.fill(0);
  driver::dma_clean(config.buffer);
  // Step 9: OACONTROL.
  control_set_ = true;
  if ((s = rmw(regs_.control, control_used_bits(), control_bits())) != XeHpgStatus::Ok) [[unlikely]] return fail(s);
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgOaStream::close() {
  kernel::ScopedMutex lock(mutex_);
  if (!open_) return XeHpgStatus::Ok;
  return close_locked();
}

XeHpgStatus XeHpgOaStream::close_locked() {
  XeHpgStatus first = XeHpgStatus::Ok;
  auto note = [&](XeHpgStatus s) {
    if (s != XeHpgStatus::Ok && first == XeHpgStatus::Ok) [[unlikely]] first = s;
  };
  if (control_set_) {
    note(rmw(regs_.control, control_used_bits(), 0));
    const bool stopped = driver::IRegisterSpace::poll(uncore_.time(), kDisableTimeoutUs, kPollUs, [&] {
      uint32_t v = 0;
      return uncore_.read32(regs_.control, &v) && (v & kControlEnable) == 0;
    });
    if (!stopped) [[unlikely]] note(XeHpgStatus::Timeout);
    if (oa_needs_tlb_invalidate(identity_)) {
      note(write(kOaTlbInvalidate, 1));
      const bool done = driver::IRegisterSpace::poll(uncore_.time(), kTlbTimeoutUs, kPollUs, [&] {
        uint32_t v = 0;
        return uncore_.read32(kOaTlbInvalidate, &v) && (v & 1u) == 0;
      });
      if (!done) [[unlikely]] note(XeHpgStatus::Timeout);
    }
  }
  if (dop_set_) {
    note(mcr_masked(kRowChicken, kStallDopGatingDisable, false));
    note(mcr_masked(kRowChicken2, kDisableDopGating, false));
  }
  if (debug_set_) {
    // Back to the probe state: only the MMIO trigger disabled.
    const uint16_t touched = kDebugIncludeClockRatio | kDebugDisableClockRatioReports | kDebugDisableContextSwitchReports |
                             kDebugBufferSizeSelect | kDebugDisableMmioTrigger;
    note(write(regs_.debug, (uint32_t{touched} << 16) | kDebugDisableMmioTrigger));
    note(write(regs_.context_control, 0));
  }
  if (context_set_) note(run_context_batch(false));
  if (sqcnt_set_) {
    note(rmw(kRpmConfig1, kNoaEnable, 0));
    note(mcr_rmw(kSqcnt1, kSqcnt1PmonEnable | kSqcnt1BytesPerClock, 0));
  }
  open_ = dop_set_ = debug_set_ = sqcnt_set_ = context_set_ = control_set_ = false;
  return first;
}

XeHpgStatus XeHpgOaStream::trigger() {
  kernel::ScopedMutex lock(mutex_);
  if (!open_ || !config_.sample) [[unlikely]] return XeHpgStatus::NotReady;
  return write(regs_.mmio_trigger, 1);
}

uint64_t XeHpgOaStream::header_at(uint32_t offset) const {
  // Report offsets are multiples of 64 bytes and the header is at most 16, so it never crosses the end of the buffer.
  const ConstByteView b = config_.buffer;
  if (format_->header64) {
    const uint64_t id = uint64_t{load32(b, offset)} | (uint64_t{load32(b, offset + 4)} << 32);
    const uint64_t ts = uint64_t{load32(b, offset + 8)} | (uint64_t{load32(b, offset + 12)} << 32);
    return id | ts;
  }
  return uint64_t{load32(b, offset)} | uint64_t{load32(b, offset + 4)};
}

void XeHpgOaStream::clear_report(uint32_t offset) {
  const uint32_t size = mask_ + 1, report = format_->size;
  if (size % report == 0) {
    config_.buffer.subview(offset, format_->header64 ? 16 : 8).fill(0);
    return;
  }
  // Report slots move from one lap to the next: zero all of it, in two parts at the end of the buffer.
  const uint32_t part = size - offset;
  if (report <= part) {
    config_.buffer.subview(offset, report).fill(0);
  } else {
    config_.buffer.subview(offset, part).fill(0);
    config_.buffer.first(report - part).fill(0);
  }
}

XeHpgStatus XeHpgOaStream::update_tail_locked() {
  uint32_t raw = 0;
  if (!uncore_.read32(regs_.tail, &raw)) [[unlikely]] return XeHpgStatus::NoWake;
  const uint32_t hw = (raw & kPointerMask) - config_.buffer_ggtt;
  if (raw == 0xFFFFFFFFu || hw > mask_) [[unlikely]] return XeHpgStatus::Dead;
  // The tail moves in 64-byte steps, not whole reports: leave a partly written report out.
  const uint32_t report = format_->size;
  uint32_t tail = (hw - circ_diff(hw, tail_) % report) & mask_;
  driver::dma_invalidate(config_.buffer);
  // Walk back over reports whose header has not landed.
  while (circ_diff(tail, tail_) >= report) {
    const uint32_t previous = (tail - report) & mask_;
    if (header_at(previous) != 0) break;
    tail = previous;
  }
  tail_ = tail;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgOaStream::available(uint32_t* bytes) {
  kernel::ScopedMutex lock(mutex_);
  *bytes = 0;
  if (!open_) [[unlikely]] return XeHpgStatus::NotReady;
  const XeHpgStatus s = update_tail_locked();
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  *bytes = circ_diff(tail_, head_) / format_->size * format_->size;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgOaStream::read(ByteView out, OaReadResult* result) {
  kernel::ScopedMutex lock(mutex_);
  *result = {};
  if (!open_) [[unlikely]] return XeHpgStatus::NotReady;
  // Status first: error bits written back as 0, the others left alone.
  uint32_t status = 0;
  XeHpgStatus s = read_reg(regs_.status, &status);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if ((status & kStatusErrorBits) != 0) {
    result->status = status & kStatusErrorBits;
    return write(regs_.status, status & ~kStatusErrorBits);
  }
  if ((s = update_tail_locked()) != XeHpgStatus::Ok) [[unlikely]] return s;
  const uint32_t size = mask_ + 1, report = format_->size;
  uint64_t written = 0;
  uint32_t head = head_;
  while (circ_diff(tail_, head) >= report && out.size() - written >= report) {
    const uint32_t part = size - head;
    if (report <= part) {
      (void)out.subview(written, report).copy_from(config_.buffer.subview(head, report));
    } else {
      (void)out.subview(written, part).copy_from(config_.buffer.subview(head, part));
      (void)out.subview(written + part, report - part).copy_from(config_.buffer.first(report - part));
    }
    clear_report(head);
    written += report;
    ++result->reports;
    head = (head + report) & mask_;
  }
  result->bytes = static_cast<uint32_t>(written);
  if (written == 0) return XeHpgStatus::Ok;
  driver::dma_clean(config_.buffer);
  head_ = head;
  return write(regs_.head, (head + config_.buffer_ggtt) & kPointerMask);
}

}  // namespace hardware::intel_xehpg
