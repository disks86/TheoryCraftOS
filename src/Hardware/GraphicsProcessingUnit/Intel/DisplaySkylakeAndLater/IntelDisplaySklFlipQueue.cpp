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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklFlipQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"

namespace hardware::intel_display_skl {

namespace {
// 10.2: queue memory and the head/tail/current-head registers of pipe A.
constexpr FlipQueueLayout kLayouts[uint32_t(FlipQueueId::Count)] = {
    {0x008, 16, 4, 0x5F128, 0x5F12C, 0x5F130},   // plane 1
    {0x108, 16, 4, 0x5F138, 0x5F13C, 0x5F140},   // plane 2
    {0x208, 16, 4, 0x5F168, 0x5F16C, 0x5F170},   // plane 3
    {0x308, 8, 6, 0x5F174, 0x5F178, 0x5F17C},    // general
    {0x3C8, 8, 6, 0x5F180, 0x5F184, 0x5F188},    // fast
};
constexpr uint32_t kMaxSizeUnits = 0xFFFF;   // [15:0], 64-byte units

constexpr uint32_t size_units(const FlipQueueDsb& dsb) { return dsb.size_bytes / kDsbAlignment; }
}  // namespace

const FlipQueueLayout& flip_queue_layout(FlipQueueId queue) {
  return kLayouts[uint32_t(queue) < uint32_t(FlipQueueId::Count) ? uint32_t(queue) : 0];
}

const char* flip_queue_status_name(FlipQueueStatus status) {
  switch (status) {
    case FlipQueueStatus::Ok: return "ok";
    case FlipQueueStatus::Unsupported: return "unsupported";
    case FlipQueueStatus::NotEnabled: return "not enabled";
    case FlipQueueStatus::BadTiming: return "bad timing";
    case FlipQueueStatus::Full: return "full";
    case FlipQueueStatus::BadEntry: return "bad entry";
    case FlipQueueStatus::PreemptTimeout: return "preempt time-out";
    case FlipQueueStatus::NoDmc: return "no DMC";
    case FlipQueueStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

bool flip_queue_usable(const DisplayInfo& info, bool dmc_loaded, bool vrr_timing_generator_always) {
  if (!dmc_loaded || !info.has_dmc) return false;
  return info.version == 20 || (info.version >= 30 && vrr_timing_generator_always);
}

bool flip_queue_timing(const DisplayInfo& info, const FlipQueueTimingInput& input, FlipQueueTiming* out) {
  if (info.version < 20 || input.cdclk_khz == 0 || input.pixel_clock_khz == 0 || input.htotal == 0) [[unlikely]] return false;
  const uint64_t f = info.version >= 30 ? 120 : 280;
  const uint64_t dmc_us = (uint64_t{input.cdclk_khz} * f + 540000 - 1) / 540000;
  const uint64_t execution = kFlipQueueDsbExecutionUs + dmc_us + input.sagv_block_us;
  // Microseconds to scan lines, rounded up: us x clock (kHz) / (1000 x htotal).
  const uint64_t divisor = uint64_t{1000} * input.htotal;
  const uint64_t lines = (execution * input.pixel_clock_khz + divisor - 1) / divisor;
  // The lower compare is trigger - 2, so the trigger line must be at least 2.
  if (lines + 2 > input.vblank_start || execution > UINT32_MAX) [[unlikely]] return false;
  out->execution_us = static_cast<uint32_t>(execution);
  out->lines = static_cast<uint32_t>(lines);
  out->trigger_line = input.vblank_start - static_cast<uint32_t>(lines);
  return true;
}

bool flip_queue_dsb_of(const DsbBuffer& buffer, FlipQueueDsb* out) {
  if (!buffer.ok() || !buffer.finished() || buffer.head() > UINT32_MAX) [[unlikely]] return false;
  out->head = static_cast<uint32_t>(buffer.head());
  out->size_bytes = buffer.used_bytes();
  out->engine = buffer.id();
  return true;
}

bool IntelDisplaySklFlipQueue::valid() const { return info_.version >= 20 && info_.has_pipe(pipe_) && info_.has_dmc; }

FlipQueueStatus IntelDisplaySklFlipQueue::reset() {
  if (!valid()) [[unlikely]] return FlipQueueStatus::Unsupported;
  if (r_.read32(pipe_reg(0x5F078)) == 0xFFFFFFFFu) [[unlikely]] return FlipQueueStatus::DeviceNotAnswering;
  r_.write32(reg::PipedmcFqCtrl(pipe_), 0);
  r_.write32(reg::PipedmcScanlinecmplower(pipe_), 0);
  r_.write32(reg::PipedmcScanlinecmpupper(pipe_), 0);
  for (const FlipQueueLayout& layout : kLayouts) {
    r_.write32(pipe_reg(layout.hp), 0);
    r_.write32(pipe_reg(layout.chp), 0);
  }
  r_.write32(reg::PipedmcFpqAtomicTp(pipe_), 0);
  for (uint8_t& tail : tails_) tail = 0;
  enabled_ = false;
  return FlipQueueStatus::Ok;
}

FlipQueueStatus IntelDisplaySklFlipQueue::enable(const FlipQueueTimingInput& input) {
  if (!valid()) [[unlikely]] return FlipQueueStatus::Unsupported;
  FlipQueueTiming timing;
  if (!flip_queue_timing(info_, input, &timing)) [[unlikely]] return FlipQueueStatus::BadTiming;
  if (r_.read32(reg::PipedmcFqCtrl(pipe_)) == 0xFFFFFFFFu) [[unlikely]] return FlipQueueStatus::DeviceNotAnswering;
  timing_ = timing;
  if (info_.version >= 30) {
    r_.write32(load_ + kFlipQueueVarLinesOffset, timing.lines);
    r_.write32(load_ + kFlipQueueVarDsbTimeOffset, kFlipQueueDsbExecutionUs);
  }
  r_.write32(reg::PipedmcScanlinecmpupper(pipe_), reg::PipedmcScanlineUpper(timing.trigger_line));
  r_.write32(reg::PipedmcScanlinecmplower(pipe_), reg::kPipedmcScanlineinrangecmpEn.mask() | reg::PipedmcScanlineLower(timing.trigger_line - 2));
  if (!events_.configure_event(pipe_ + 1u, event_id(), true)) [[unlikely]] return FlipQueueStatus::NoDmc;
  r_.write32(reg::PipedmcFqCtrl(pipe_), reg::kPipedmcFqCtrlEnable.mask());
  enabled_ = true;
  return FlipQueueStatus::Ok;
}

FlipQueueStatus IntelDisplaySklFlipQueue::preempt() {
  r_.set_bits32(reg::PipedmcFqCtrl(pipe_), reg::kPipedmcFqCtrlPreempt.mask());
  // The time-out is the execution time rounded up to milliseconds.
  const uint64_t timeout = (uint64_t{timing_.execution_us} + 999) / 1000 * 1000;
  uint32_t last = 0;
  const bool idle = r_.poll32(reg::PipedmcFqStatus(pipe_), reg::kPipedmcFqStatusBusy.mask(), 0, time_, timeout, kPreemptIntervalUs, &last);
  if (last == 0xFFFFFFFFu) [[unlikely]] return FlipQueueStatus::DeviceNotAnswering;
  if (!idle) [[unlikely]] {
    r_.clear_bits32(reg::PipedmcFqCtrl(pipe_), reg::kPipedmcFqCtrlPreempt.mask());
    return FlipQueueStatus::PreemptTimeout;
  }
  return FlipQueueStatus::Ok;
}

void IntelDisplaySklFlipQueue::write_tails() {
  using Q = FlipQueueId;
  r_.write32(reg::PipedmcFpqAtomicTp(pipe_), reg::PipedmcFpqPlaneq1Tp(tails_[uint32_t(Q::Plane1)]) |
                                                 reg::PipedmcFpqPlaneq2Tp(tails_[uint32_t(Q::Plane2)]) |
                                                 reg::PipedmcFpqPlaneq3Tp(tails_[uint32_t(Q::Plane3)]) |
                                                 reg::PipedmcFpqFastqTp(tails_[uint32_t(Q::Fast)]) |
                                                 reg::PipedmcFpqGeneralqTp(tails_[uint32_t(Q::General)]));
}

FlipQueueStatus IntelDisplaySklFlipQueue::queue(FlipQueueId queue, const FlipQueueEntry& entry) {
  if (!valid()) [[unlikely]] return FlipQueueStatus::Unsupported;
  if (!enabled_) [[unlikely]] return FlipQueueStatus::NotEnabled;
  if (queue >= FlipQueueId::Count) [[unlikely]] return FlipQueueStatus::BadEntry;
  const FlipQueueLayout& layout = kLayouts[uint32_t(queue)];
  const bool two = layout.entry_dwords == 6;
  // Each buffer: 64-byte aligned head and length, within the 16-bit size field, an engine 0-2. A second buffer only in a 6-dword queue.
  const auto buffer_ok = [](const FlipQueueDsb& dsb) {
    return dsb.size_bytes != 0 && dsb.size_bytes % kDsbAlignment == 0 && size_units(dsb) <= kMaxSizeUnits && dsb.head % kDsbAlignment == 0 &&
           dsb.engine < kDsbEnginesPerPipe;
  };
  if (!buffer_ok(entry.first) || (entry.second.size_bytes != 0 && (!two || !buffer_ok(entry.second)))) [[unlikely]] return FlipQueueStatus::BadEntry;
  if ((entry.need_push || entry.block_push) && info_.version < 30) [[unlikely]] return FlipQueueStatus::BadEntry;

  const uint32_t current_head = r_.read32(pipe_reg(layout.chp));
  if (current_head == 0xFFFFFFFFu) [[unlikely]] return FlipQueueStatus::DeviceNotAnswering;
  uint8_t& tail = tails_[uint32_t(queue)];
  const uint32_t used = (tail + layout.entries - (current_head % layout.entries)) % layout.entries;
  if (used >= layout.entries - 1u) return FlipQueueStatus::Full;   // (a full queue is a normal back-pressure outcome)

  const uint32_t time = r_.read32(reg::PipedmcFpqTs(pipe_)) + entry.delay;   // wraps like the counter
  const FlipQueueStatus preempted = preempt();
  if (preempted != FlipQueueStatus::Ok) [[unlikely]] return preempted;

  uint32_t dwords[6] = {};
  const bool has_second = entry.second.size_bytes != 0;
  dwords[0] = time;
  if (info_.version >= 30) {
    dwords[2] = (uint32_t(entry.interrupt) << 31) | (uint32_t(entry.need_push) << 30) | (uint32_t(entry.block_push) << 29) |
                (uint32_t{entry.first.engine} << 24) | size_units(entry.first);
    dwords[3] = entry.first.head;
    if (has_second) {
      dwords[4] = (uint32_t{entry.second.engine} << 24) | size_units(entry.second);
      dwords[5] = entry.second.head;
    }
  } else {
    dwords[1] = entry.first.head;
    dwords[2] = (uint32_t(entry.interrupt) << 31) | (uint32_t{entry.first.engine} << 29) | size_units(entry.first);
    if (has_second) {
      dwords[4] = entry.second.head;
      dwords[5] = (uint32_t{entry.second.engine} << 29) | size_units(entry.second);
    }
  }
  const uint32_t base = load_ + layout.memory_offset + 4u * (uint32_t{tail} * layout.entry_dwords);
  for (uint32_t i = 0; i < layout.entry_dwords; ++i) r_.write32(base + 4u * i, dwords[i]);
  tail = static_cast<uint8_t>((tail + 1u) % layout.entries);
  write_tails();
  r_.clear_bits32(reg::PipedmcFqCtrl(pipe_), reg::kPipedmcFqCtrlPreempt.mask());
  r_.write32(reg::PipedmcFpqCtl1(pipe_), reg::kPipedmcSwDmcWake.mask());
  return FlipQueueStatus::Ok;
}

FlipQueueStatus IntelDisplaySklFlipQueue::disable() {
  if (!valid()) [[unlikely]] return FlipQueueStatus::Unsupported;
  if (!enabled_) return FlipQueueStatus::Ok;
  const FlipQueueStatus preempted = preempt();
  // Disabled whatever the preempt gave: the pipe is going down.
  r_.write32(reg::PipedmcFqCtrl(pipe_), 0);
  const bool event_off = events_.configure_event(pipe_ + 1u, event_id(), false);
  r_.write32(reg::PipedmcScanlinecmplower(pipe_), 0);
  r_.write32(reg::PipedmcScanlinecmpupper(pipe_), 0);
  enabled_ = false;
  if (preempted != FlipQueueStatus::Ok) [[unlikely]] return preempted;
  if (!event_off) [[unlikely]] return FlipQueueStatus::NoDmc;
  return FlipQueueStatus::Ok;
}

bool IntelDisplaySklFlipQueue::take_interrupt(FlipQueueInterrupt* out) {
  *out = FlipQueueInterrupt();
  if (!valid()) [[unlikely]] return false;
  const uint32_t status = r_.read32(reg::PipedmcInterrupt(pipe_));
  if (status == 0xFFFFFFFFu) [[unlikely]] return false;
  const uint32_t bits = status & (reg::kPipedmcFlipqProgDone.mask() | reg::kPipedmcError.mask() | reg::kPipedmcGttFault.mask() |
                                  reg::kPipedmcAtsFault.mask());
  if (bits) r_.write32(reg::PipedmcInterrupt(pipe_), bits);
  out->programming_done = bits & reg::kPipedmcFlipqProgDone.mask();
  out->error = bits & reg::kPipedmcError.mask();
  out->gtt_fault = bits & reg::kPipedmcGttFault.mask();
  out->ats_fault = bits & reg::kPipedmcAtsFault.mask();
  return true;
}

void flip_queue_dsb_prologue(const DisplayInfo& info, DsbBuffer& buffer) {
  if (workaround_applies(info, PchType::None, Workaround::Wa18034343758)) buffer.wait_us(2);
}

void flip_queue_dsb_epilogue(const DisplayInfo& info, DsbBuffer& buffer) {
  if (workaround_applies(info, PchType::None, Workaround::Wa18034343758)) buffer.write(reg::PipedmcCtl(buffer.pipe()), 0);
}

}  // namespace hardware::intel_display_skl
