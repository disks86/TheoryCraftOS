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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclOa.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_icl {
namespace {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kSmallestBuffer = 128u << 10;
constexpr uint64_t kMaxListWrites = 4096;
constexpr uint32_t kRenderBase = 0x2000;
constexpr uint32_t kLriMax = intel_mem::cmd::kMiLoadRegisterImmMaxRegs;

// Whether a slot holds `reg`: absolute, or relative to the render engine base when the register is inside the engine block.
bool slot_holds(uint32_t slot, uint32_t reg) {
  const bool in_engine = reg - kRenderBase < 0x2000u;
  return slot == reg || (in_engine && slot == reg - kRenderBase);
}

uint32_t le32(ArrayView<const uint8_t> b, uint32_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

uint64_t list_dwords(uint64_t writes) {
  return writes == 0 ? 0 : (writes + kLriMax - 1) / kLriMax + 2 * writes;
}

MemStatus emit_list(IntelMemCommandWriter& w, const intel_mem::IntelMemCommands& commands, ArrayView<const RegisterWrite> list) {
  uint64_t done = 0;
  while (done < list.size()) {
    const uint64_t take = list.size() - done < kLriMax ? list.size() - done : kLriMax;
    const MemStatus st = commands.load_register_imm(w, list.subview(done, take));
    if (st != MemStatus::Ok) [[unlikely]] return st;
    done += take;
  }
  return MemStatus::Ok;
}

bool list_ok(ArrayView<const RegisterWrite> list, bool (*allowed)(uint32_t)) {
  if (list.size() > kMaxListWrites) return false;
  for (const RegisterWrite& r : list)
    if ((r.offset & 3u) != 0 || !allowed(r.offset)) return false;
  return true;
}

}  // namespace

uint32_t oa_report_bytes(OaFormat format) {
  switch (format) {
    case OaFormat::A12: return 64;
    case OaFormat::A12B8C8: return 128;
    case OaFormat::A32u40A4u32B8C8: return 256;
    case OaFormat::C4B8: return 64;
  }
  return 0;
}

MemStatus oa_buffer_value(uint64_t address, uint64_t bytes, uint32_t* value) {
  if (bytes < kSmallestBuffer || (bytes & (bytes - 1)) != 0 || bytes > (kSmallestBuffer << 7)) [[unlikely]] return MemStatus::BadArgument;
  if ((address & (bytes - 1)) != 0 || address > 0xFFFFFFFFull - (bytes - 1)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t code = static_cast<uint32_t>(__builtin_ctzll(bytes) - __builtin_ctzll(kSmallestBuffer));
  *value = static_cast<uint32_t>(address) | (code << 3) | kOaBufferGgtt;
  return MemStatus::Ok;
}

MemStatus oa_context_control(bool timer, uint32_t exponent, uint32_t* value) {
  if (exponent > 31) [[unlikely]] return MemStatus::BadArgument;
  *value = (exponent << 2) | (timer ? 2u : 0u) | 1u;
  return MemStatus::Ok;
}

bool oa_mux_register_allowed(uint32_t offset) {
  // NOA_WRITE, the PERF_CNT pair (0x91B8-0x91C7) and the Gen11 addition 0x91C8-0x91DC (17).
  return offset == 0x9888 || (offset - 0x91B8u) <= (0x91DCu - 0x91B8u);
}

bool oa_b_counter_register_allowed(uint32_t offset) {
  return (offset - 0x2710u) <= 0x1Cu || (offset - 0x2740u) <= 0x1Cu || (offset - 0x2770u) <= 0x3Cu;
}

bool oa_flex_register_allowed(uint32_t offset) {
  for (uint32_t r : kFlexEuRegisters)
    if (r == offset) return true;
  return false;
}

MemStatus check_metric_set(const OaMetricSet& set) {
  if (!list_ok(set.mux, oa_mux_register_allowed) || !list_ok(set.b_counter, oa_b_counter_register_allowed) ||
      !list_ok(set.flex, oa_flex_register_allowed)) [[unlikely]]
    return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus emit_metric_set(IntelMemCommandWriter& w, const OaMetricSet& set) {
  const MemStatus checked = check_metric_set(set);
  if (checked != MemStatus::Ok) [[unlikely]] return checked;
  const uint64_t dwords = list_dwords(set.mux.size()) + list_dwords(set.b_counter.size()) + list_dwords(set.flex.size());
  if (!w.room(dwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const intel_mem::IntelMemCommands commands(1100);
  MemStatus st = emit_list(w, commands, set.mux);
  if (st == MemStatus::Ok) st = emit_list(w, commands, set.b_counter);
  if (st == MemStatus::Ok) st = emit_list(w, commands, set.flex);
  return st;
}

MemStatus write_context_slots(ArrayView<uint32_t> state, const OaContextValues& values) {
  const uint64_t needed = kFlexEuSlot + 2u * 7u;
  if (state.size() < needed) [[unlikely]] return MemStatus::BadArgument;
  if (!slot_holds(state[kOaContextControlSlot], kOaContextControl)) [[unlikely]] return MemStatus::Invalid;
  for (uint32_t n = 0; n < 7; ++n)
    if (!slot_holds(state[kFlexEuSlot + 2u * n], kFlexEuRegisters[n])) [[unlikely]] return MemStatus::Invalid;
  state[kOaContextControlSlot + 1] = values.context_control;
  for (uint32_t n = 0; n < 7; ++n) state[kFlexEuSlot + 2u * n + 1] = values.flex[n];
  return MemStatus::Ok;
}

MemStatus emit_context_values(IntelMemCommandWriter& w, const OaContextValues& values) {
  RegisterWrite writes[8];
  writes[0] = RegisterWrite{kOaContextControl, values.context_control};
  for (uint32_t n = 0; n < 7; ++n) writes[n + 1] = RegisterWrite{kFlexEuRegisters[n], values.flex[n]};
  return intel_mem::IntelMemCommands(1100).load_register_imm(w, ArrayView<const RegisterWrite>(writes));
}

// --- the stream

bool IntelIclOa::rd(uint32_t offset, uint32_t* value) { return uncore_.read32(offset, value); }
bool IntelIclOa::wr(uint32_t offset, uint32_t value) { return uncore_.write32(offset, value); }

MemStatus IntelIclOa::init_buffer() {
  uint32_t buffer = 0;
  const MemStatus st = oa_buffer_value(config_.buffer, config_.buffer_bytes, &buffer);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const uint32_t base = static_cast<uint32_t>(config_.buffer);
  // Gen9 15.7 step 4 / Gen8 17.1 step 5: OABUFFER after the head and before the tail.
  if (!wr(kOaStatus, 0) || !wr(kOaHead, base) || !wr(kOaBufferUpper, 0) || !wr(kOaBuffer, buffer) || !wr(kOaTail, base)) [[unlikely]]
    return MemStatus::NoWake;
  config_.memory.fill(0);
  head_ = 0;
  return MemStatus::Ok;
}

MemStatus IntelIclOa::enable(const OaStreamConfig& config) {
  if (open_) [[unlikely]] return MemStatus::Busy;
  const uint32_t size = oa_report_bytes(config.format);
  uint32_t buffer = 0;
  if (size == 0 || config.memory.size() != config.buffer_bytes) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus valid = oa_buffer_value(config.buffer, config.buffer_bytes, &buffer);
  if (valid != MemStatus::Ok) [[unlikely]] return valid;
  uint32_t rpm = 0;
  if (!rd(kRpmConfig1, &rpm)) [[unlikely]] return MemStatus::NoWake;
  if (rpm == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (!wr(kRpmConfig1, rpm | kRpmConfig1NoaEnable)) [[unlikely]] return MemStatus::NoWake;
  config_ = config;
  MemStatus st = init_buffer();
  if (st == MemStatus::Ok && config.context_filter && !wr(kOaContextId, config.context_id)) [[unlikely]] st = MemStatus::NoWake;
  control_ = (static_cast<uint32_t>(config.format) << 2) | (config.context_filter ? kOaControlContextFilter : 0u) | kOaControlEnable;
  if (st == MemStatus::Ok && !wr(kOaControl, control_)) [[unlikely]] st = MemStatus::NoWake;
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)wr(kOaControl, 0);
    (void)wr(kRpmConfig1, rpm & ~kRpmConfig1NoaEnable);
    return st;
  }
  open_ = true;
  return MemStatus::Ok;
}

MemStatus IntelIclOa::disable() {
  if (!open_) [[unlikely]] return MemStatus::NotReady;
  open_ = false;
  MemStatus st = MemStatus::Ok;
  if (!wr(kOaControl, 0)) [[unlikely]] st = MemStatus::NoWake;
  const bool stopped = driver::IRegisterSpace::poll(uncore_.time(), kDisableTimeoutUs, kPollUs, [&] {
    uint32_t v = 0;
    return rd(kOaControl, &v) && v != kAllOnes && (v & kOaControlEnable) == 0;
  });
  if (!stopped && st == MemStatus::Ok) [[unlikely]] st = MemStatus::Timeout;
  uint32_t rpm = 0;
  if (!rd(kRpmConfig1, &rpm) || !wr(kRpmConfig1, rpm & ~kRpmConfig1NoaEnable)) [[unlikely]] st = MemStatus::NoWake;
  return st;
}

bool IntelIclOa::report_landed(ArrayView<const uint8_t> report) { return (le32(report, 0) | le32(report, 4)) != 0; }

void IntelIclOa::clear_report(ArrayView<uint8_t> report) { report.first(8).fill(0); }

MemStatus IntelIclOa::begin_read(uint32_t* first, uint32_t* count, ReadResult* result) {
  *result = ReadResult{};
  *first = head_;
  *count = 0;
  if (!open_) [[unlikely]] return MemStatus::NotReady;
  uint32_t status = 0, tail = 0;
  if (!rd(kOaStatus, &status) || !rd(kOaTail, &tail)) [[unlikely]] return MemStatus::NoWake;
  if (status == kAllOnes || tail == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (status & kOaStatusBufferOverflow) {
    // Gen8 17.1 reading step 4: disable and enable again, which reinitialises the buffer.
    if (!wr(kOaControl, 0)) [[unlikely]] return MemStatus::NoWake;
    const MemStatus st = init_buffer();
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (!wr(kOaControl, control_)) [[unlikely]] return MemStatus::NoWake;
    result->overflow_recovered = true;
    *first = 0;
    return MemStatus::Ok;
  }
  if (status & kOaStatusReportLost) {
    const uint32_t cleared = (status & ~(kOaStatusReportLost | kOaStatusCounterOverflow)) | kOaStatusHeadWrap | kOaStatusTailWrap;
    if (!wr(kOaStatus, cleared)) [[unlikely]] return MemStatus::NoWake;
    result->reports_lost = true;
  }
  const uint64_t base = config_.buffer;
  const uint64_t t = tail & kOaPointerMask;
  if (t < base || t - base >= config_.buffer_bytes) [[unlikely]] return MemStatus::Invalid;
  const uint32_t size = oa_report_bytes(config_.format);
  const uint64_t tail_offset = t - base;
  const uint64_t available = (tail_offset + config_.buffer_bytes - head_) % config_.buffer_bytes;
  const uint64_t whole = available / size;
  uint32_t offset = head_;
  for (uint64_t i = 0; i < whole; ++i) {
    if (!report_landed(config_.memory.subview(offset, size))) break;
    ++*count;
    offset = static_cast<uint32_t>((offset + size) % config_.buffer_bytes);
  }
  return MemStatus::Ok;
}

MemStatus IntelIclOa::end_read(uint32_t head, uint32_t count, ReadResult* result) {
  result->reports = count;
  if (count == 0) return MemStatus::Ok;
  head_ = head;
  if (!wr(kOaHead, static_cast<uint32_t>(config_.buffer) + head)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_icl
