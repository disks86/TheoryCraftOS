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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Oa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// 15.8: A0 at 7, A1 6, A2 5, A3 4, A4 3, A5 to A12 at 15 down to 8, A13 to A20 at 23 down to 16, A21 to A28 at 31 down to 24.
constexpr uint8_t kCounterDword[oa::kCounters] = {7,  6,  5,  4,  3,  15, 14, 13, 12, 11, 10, 9,  8,  23, 22,
                                                  21, 20, 19, 18, 17, 16, 31, 30, 29, 28, 27, 26, 25, 24};

bool buffer_ok(uint64_t buffer, uint32_t bytes) {
  return buffer != 0 && buffer % oa::kBufferAlign == 0 && buffer < k4G && bytes >= oa::kBufferUnit && bytes <= 8 * oa::kBufferUnit &&
         bytes % oa::kBufferUnit == 0 && bytes <= k4G - buffer;
}

}  // namespace

uint32_t oa_counter_dword(uint32_t counter) { return kCounterDword[counter % oa::kCounters]; }

Optional<OaReport> decode_oa_report(ConstByteView report) {
  if (report.size() != oa::kReportBytes) [[unlikely]] return {};
  uint32_t dwords[oa::kReportDwords];
  ByteReader reader(report);
  for (uint32_t& d : dwords) d = reader.le32();
  if (!reader.ok()) [[unlikely]] return {};
  OaReport out;
  out.report_id = dwords[0];
  out.timestamp = dwords[1];
  out.reserved = dwords[2];
  for (uint32_t i = 0; i < oa::kCounters; ++i) out.counters[i] = dwords[kCounterDword[i]];
  return out;
}

OaReport oa_delta(const OaReport& earlier, const OaReport& later) {
  OaReport d;
  d.report_id = later.report_id;
  d.timestamp = later.timestamp - earlier.timestamp;
  for (uint32_t i = 0; i < oa::kCounters; ++i) d.counters[i] = later.counters[i] - earlier.counters[i];
  return d;
}

MemStatus emit_report_perf_count(IntelMemCommandWriter& w, uint64_t address, uint32_t report_id) {
  if ((address & 63u) != 0 || address >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(oa::kReportPerfCountDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t d[3] = {mi::kReportPerfCount, static_cast<uint32_t>(address) | oa::kReportPerfCountGgtt, report_id};
  if (!w.emit(ArrayView<const uint32_t>(d, 3))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

IntelGen6Oa::~IntelGen6Oa() {
  if (counting_) (void)disable();
}

bool IntelGen6Oa::config_ok(const OaConfig& c) {
  if (c.buffer_bytes != 0 || c.buffer != 0) {
    if (!buffer_ok(c.buffer, c.buffer_bytes)) return false;
  }
  if (c.timer && c.buffer_bytes == 0) return false;   // periodic reports need the buffer
  if (c.timer_exponent > 63 || (!c.timer && c.timer_exponent != 0)) return false;
  if (c.filter_context && ((c.context_image & 0xFFFu) != 0 || c.context_image >= k4G)) return false;
  if (!c.filter_context && c.context_image != 0) return false;
  if (c.edge_trigger && c.buffer_bytes == 0) return false;
  return true;
}

uint32_t IntelGen6Oa::control_value(const OaConfig& c) const {
  uint32_t v = oa::kEnable | oa::kCounterSelect1;
  v |= c.timer ? (oa::kTimerEnable | (uint32_t{c.timer_exponent} << oa::kTimerExponentShift)) : 0u;
  v |= c.filter_context ? (oa::kContextFilter | (static_cast<uint32_t>(c.context_image) & 0xFFFFF000u)) : 0u;
  return v;
}

MemStatus IntelGen6Oa::program_buffer(uint64_t buffer, uint32_t buffer_bytes, bool edge) {
  // 15.8: OASTATUS2, then OABUFFER, then OASTATUS1 (the overflow bit misbehaves otherwise); head == tail; status bits cleared.
  const uint32_t base = static_cast<uint32_t>(buffer) & oa::kPointerMask;
  const uint32_t size_code = buffer_bytes / oa::kBufferUnit - 1u;
  bool ok = uncore_.write32(reg::kOastatus2, base | oa::kHeadGgtt);
  ok = ok && uncore_.write32(reg::kOabuffer, base | (edge ? oa::kTriggerSelect : 0u));
  ok = ok && uncore_.write32(reg::kOastatus1, base | (size_code << oa::kSizeShift));
  return ok ? MemStatus::Ok : MemStatus::NoWake;
}

void IntelGen6Oa::restore() {
  (void)uncore_.write32(reg::kOacontrol, 0);
  (void)uncore_.write32(reg::kGen6Ucgctl1, saved_ucgctl1_);
  (void)uncore_.write32(reg::kGen6RcControl, saved_rc_control_);
  (void)uncore_.write32(reg::kGen6RcState, saved_rc_state_);
  if (held_) uncore_.forcewake().put(uncore_.forcewake().domains());
  held_ = false;
}

MemStatus IntelGen6Oa::enable(const OaConfig& config) {
  if (counting_) [[unlikely]] return MemStatus::Busy;
  if (!config_ok(config)) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemForcewake& fw = uncore_.forcewake();
  const intel_mem::ForcewakeStatus woke = fw.get(fw.domains());
  if (woke != intel_mem::ForcewakeStatus::Ok) [[unlikely]] return woke == intel_mem::ForcewakeStatus::Dead ? MemStatus::Dead : MemStatus::NoWake;
  held_ = true;
  bool ok = uncore_.read32(reg::kGen6RcControl, &saved_rc_control_) && uncore_.read32(reg::kGen6RcState, &saved_rc_state_) &&
            uncore_.read32(reg::kGen6Ucgctl1, &saved_ucgctl1_);
  if (!ok) [[unlikely]] {
    fw.put(fw.domains());
    held_ = false;
    return MemStatus::NoWake;
  }
  if (saved_rc_control_ == kAllOnes && saved_ucgctl1_ == kAllOnes) [[unlikely]] {
    fw.put(fw.domains());
    held_ = false;
    return MemStatus::Dead;
  }
  // RC6 off for coherent counts (the PRM's recipe), EU clock gating off, counting off while the unit is programmed.
  ok = uncore_.write32(reg::kGen6RcState, 0) && uncore_.write32(reg::kGen6RcControl, oa::kRc6HardwareOnly) &&
       uncore_.write32(reg::kGen6Ucgctl1, saved_ucgctl1_ | oa::kEuThreadGatingDisable) && uncore_.write32(reg::kOacontrol, 0);
  const OaTriggers& t = config.triggers;
  ok = ok && uncore_.write32(reg::kOareporttrig1, t.report_trigger1) && uncore_.write32(reg::kOareporttrig2, t.report_trigger2) &&
       uncore_.write32(reg::kOastarttrig1, t.start_trigger1) && uncore_.write32(reg::kOastarttrig2, t.start_trigger2);
  for (uint32_t i = 0; i < 8 && ok; ++i) ok = uncore_.write32(reg::oa_cec(i), t.cec[i]);
  MemStatus st = ok ? MemStatus::Ok : MemStatus::NoWake;
  if (st == MemStatus::Ok && config.buffer_bytes != 0) st = program_buffer(config.buffer, config.buffer_bytes, config.edge_trigger);
  const uint32_t control = control_value(config);
  if (st == MemStatus::Ok && !uncore_.write32(reg::kOacontrol, control)) [[unlikely]] st = MemStatus::NoWake;
  uint32_t back = 0;
  if (st == MemStatus::Ok && !uncore_.read32(reg::kOacontrol, &back)) [[unlikely]] st = MemStatus::NoWake;
  if (st == MemStatus::Ok && back != control) [[unlikely]] st = back == kAllOnes ? MemStatus::Dead : MemStatus::Invalid;
  if (st != MemStatus::Ok) [[unlikely]] {
    restore();
    return st;
  }
  config_ = config;
  counting_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen6Oa::disable() {
  if (!counting_) [[unlikely]] return MemStatus::NotReady;
  restore();
  counting_ = false;
  config_ = OaConfig{};
  return MemStatus::Ok;
}

MemStatus IntelGen6Oa::move_buffer(uint64_t buffer, uint32_t buffer_bytes) {
  if (!counting_) [[unlikely]] return MemStatus::NotReady;
  if (!buffer_ok(buffer, buffer_bytes)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t control = control_value(config_);
  if (!uncore_.write32(reg::kOacontrol, control & ~oa::kEnable)) [[unlikely]] return MemStatus::NoWake;
  MemStatus st = program_buffer(buffer, buffer_bytes, config_.edge_trigger);
  if (st == MemStatus::Ok && !uncore_.write32(reg::kOacontrol, control)) [[unlikely]] st = MemStatus::NoWake;
  if (st == MemStatus::Ok) {
    config_.buffer = buffer;
    config_.buffer_bytes = buffer_bytes;
  }
  return st;
}

MemStatus IntelGen6Oa::status(OaStatus* out) {
  if (!counting_) [[unlikely]] return MemStatus::NotReady;
  uint32_t s1 = 0, s2 = 0;
  if (!uncore_.read32(reg::kOastatus1, &s1) || !uncore_.read32(reg::kOastatus2, &s2)) [[unlikely]] return MemStatus::NoWake;
  if (s1 == kAllOnes && s2 == kAllOnes) [[unlikely]] return MemStatus::Dead;
  out->tail = s1 & oa::kPointerMask;
  out->head = s2 & oa::kPointerMask;
  out->report_lost = (s1 & oa::kStatusReportLost) != 0;
  out->buffer_overflow = (s1 & oa::kStatusBufferOverflow) != 0;
  out->counter_overflow = (s1 & oa::kStatusCounterOverflow) != 0;
  return MemStatus::Ok;
}

MemStatus IntelGen6Oa::consume(uint32_t head) {
  if (!counting_ || config_.buffer_bytes == 0) [[unlikely]] return MemStatus::NotReady;
  const uint64_t base = config_.buffer;
  if ((head & ~oa::kPointerMask) != 0 || head < base || head >= base + config_.buffer_bytes) [[unlikely]] return MemStatus::BadArgument;
  return uncore_.write32(reg::kOastatus2, head | oa::kHeadGgtt) ? MemStatus::Ok : MemStatus::NoWake;
}

MemStatus IntelGen6Oa::clear_status() {
  if (!counting_) [[unlikely]] return MemStatus::NotReady;
  uint32_t s1 = 0;
  if (!uncore_.read32(reg::kOastatus1, &s1)) [[unlikely]] return MemStatus::NoWake;
  if (s1 == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((s1 & oa::kStatusBits) == 0) return MemStatus::Ok;
  return uncore_.write32(reg::kOastatus1, s1 & ~oa::kStatusBits) ? MemStatus::Ok : MemStatus::NoWake;
}

MemStatus IntelGen6Oa::emit_snapshot(IntelMemCommandWriter& w, uint64_t address, uint32_t report_id) const {
  if (!counting_) [[unlikely]] return MemStatus::NotReady;   // MI_REPORT_PERF_COUNT is undefined while OACONTROL bit 0 is clear
  return emit_report_perf_count(w, address, report_id);
}

bool IntelGen6Oa::lost() {
  if (!counting_) return false;
  uint32_t control = 0;
  if (!uncore_.read32(reg::kOacontrol, &control)) [[unlikely]] return true;
  return control == kAllOnes || (control & oa::kEnable) == 0;
}

}  // namespace hardware::intel_gen6
