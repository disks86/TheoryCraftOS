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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Hang.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr Engine kEngines[] = {Engine::Render, Engine::Video, Engine::Blitter, Engine::VideoEnhance};
constexpr uint32_t kAllOnes = 0xffffffffu;

uint64_t elapsed(uint64_t now, uint64_t since) { return now >= since ? now - since : 0; }

}  // namespace

bool record_guilty_hang(Gen7ContextHangState& state, uint64_t now_us) {
  ++state.hangs;
  // Banned when not recoverable, or when the older of the two previous hangs is less than 120 s ago (this is the third in 120 s).
  const bool third = state.previous_count == 2 && elapsed(now_us, state.previous_hang_us[0]) < kBanWindowUs;
  if (state.previous_count < 2) {
    state.previous_hang_us[state.previous_count++] = now_us;
  } else {
    state.previous_hang_us[0] = state.previous_hang_us[1];
    state.previous_hang_us[1] = now_us;
  }
  if (state.bannable && !state.banned && (!state.recoverable || third)) {
    state.banned = true;
    if (state.client) ++state.client->bans;
  }
  return state.banned;
}

IntelGen7Hang::IntelGen7Hang(allocators::IAllocator& allocator, IIntelGen7Mmio& mmio, driver::ITimeSource& time,
                             const Gen7Variant& variant, IntelGen7Completion& completion, IntelGen7Reset& reset,
                             IIntelGen7ResetHooks& reset_hooks, IIntelGen7HangHooks& hooks)
    : allocator_(allocator), mmio_(mmio), time_(time), variant_(variant), completion_(completion), reset_(reset),
      reset_hooks_(reset_hooks), hooks_(hooks) {}

bool IntelGen7Hang::valid(Engine engine) const {
  return static_cast<uint32_t>(engine) < kEngineCount && has_engine(variant_, engine);
}

void IntelGen7Hang::publish_due(EngineState& s, uint64_t due) { __atomic_store_n(&s.next_due_us, due, __ATOMIC_RELEASE); }

MemStatus IntelGen7Hang::set_heartbeat_interval_ms(Engine engine, uint64_t ms) {
  if (!valid(engine) || ms > UINT64_MAX / 1000 / 2) [[unlikely]] return MemStatus::BadArgument;
  EngineState& s = state(engine);
  __atomic_store_n(&s.interval_us, ms * 1000, __ATOMIC_RELAXED);
  s.beat_from_us = time_.now_us();
  s.kicked = false;
  s.failed_beats = 0;
  publish_due(s, ms == 0 ? UINT64_MAX : s.beat_from_us + s.interval_us);
  return MemStatus::Ok;
}

uint64_t IntelGen7Hang::heartbeat_interval_ms(Engine engine) const {
  if (!valid(engine)) [[unlikely]] return 0;
  return engines_[static_cast<uint32_t>(engine)].interval_us / 1000;
}

MemStatus IntelGen7Hang::track(Engine engine, const Gen7TrackedRequest& request) {
  if (!valid(engine)) [[unlikely]] return MemStatus::BadArgument;
  if (lost_) [[unlikely]] return MemStatus::Dead;
  EngineState& s = state(engine);
  if (s.count > 0) {
    const Gen7TrackedRequest& last = s.requests[(s.first + s.count - 1) % kMaxTrackedRequests];
    if (request.fence <= last.fence) [[unlikely]] return MemStatus::BadArgument;
  }
  if (s.count == kMaxTrackedRequests) {
    retire(engine);
    if (s.count == kMaxTrackedRequests) [[unlikely]] return MemStatus::NoSpace;
  }
  if (s.count == 0) {
    // The engine becomes busy: the first heartbeat is due one interval from now.
    s.beat_from_us = time_.now_us();
    if (s.interval_us != 0) publish_due(s, s.beat_from_us + s.interval_us);
  }
  s.requests[(s.first + s.count) % kMaxTrackedRequests] = request;
  ++s.count;
  return MemStatus::Ok;
}

void IntelGen7Hang::retire(Engine engine) {
  EngineState& s = state(engine);
  (void)completion_.update(engine);
  while (s.count > 0 && completion_.finished(engine, s.requests[s.first].fence)) {
    s.first = (s.first + 1) % kMaxTrackedRequests;
    --s.count;
  }
}

void IntelGen7Hang::retire() {
  for (Engine e : kEngines)
    if (valid(e)) retire(e);
}

uint32_t IntelGen7Hang::in_flight(Engine engine) const {
  if (!valid(engine)) [[unlikely]] return 0;
  return engines_[static_cast<uint32_t>(engine)].count;
}

const Gen7TrackedRequest* IntelGen7Hang::first_incomplete(Engine engine) {
  EngineState& s = state(engine);
  return s.count > 0 ? &s.requests[s.first] : nullptr;
}

void IntelGen7Hang::note_missed_tick(Engine engine) {
  if (!valid(engine)) [[unlikely]] return;
  const uint64_t now_us = time_.now_us();
  EngineState& s = state(engine);
  uint64_t due = __atomic_load_n(&s.next_due_us, __ATOMIC_ACQUIRE);
  // Counted once per interval: the miss moves the due time on by one interval (another timer that missed at the same moment loses the
  // exchange and counts nothing).
  if (due == UINT64_MAX || now_us < due) return;
  const uint64_t interval = __atomic_load_n(&s.interval_us, __ATOMIC_RELAXED);
  if (interval == 0) return;
  if (__atomic_compare_exchange_n(&s.next_due_us, &due, now_us + interval, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    __atomic_fetch_add(&s.missed_ticks, 1u, __ATOMIC_ACQ_REL);
}

MemStatus IntelGen7Hang::tick() {
  if (lost_) [[unlikely]] return MemStatus::Dead;
  const uint64_t now_us = time_.now_us();
  MemStatus result = MemStatus::Ok;
  for (Engine e : kEngines) {
    if (!valid(e)) continue;
    const MemStatus status = check_engine(e, now_us);
    if (status == MemStatus::Dead || lost_) [[unlikely]] return status == MemStatus::Ok ? MemStatus::Dead : status;
    if (status != MemStatus::Ok && result == MemStatus::Ok) [[unlikely]] result = status;
  }
  return result;
}

MemStatus IntelGen7Hang::check_engine(Engine engine, uint64_t now_us) {
  EngineState& s = state(engine);
  retire(engine);
  s.failed_beats += __atomic_exchange_n(&s.missed_ticks, 0u, __ATOMIC_ACQ_REL);

  if (s.interval_us == 0 || s.count == 0) {
    // Detection off, or nothing to watch: no heartbeat is owed (item 1 sends them only while the engine is busy).
    s.beat_pending = false;
    s.kicked = false;
    s.failed_beats = 0;
    s.beat_from_us = now_us;
    publish_due(s, s.interval_us == 0 ? UINT64_MAX : now_us + s.interval_us);
    return MemStatus::Ok;
  }

  if (s.beat_pending) {
    if (completion_.finished(engine, s.beat_fence)) {
      // The heartbeat came back: the engine makes progress.
      s.beat_pending = false;
      s.kicked = false;
      s.beat_from_us = s.beat_sent_us;
    } else if (elapsed(now_us, s.beat_sent_us) >= s.interval_us) {
      // Item 2: the previous heartbeat has not completed by the next interval. An engine waiting with RING_WAIT set is kicked once
      // first (section 15) and given one more interval.
      uint32_t ctl = 0;
      const uint32_t ctl_offset = engine_base(engine) + reg::kRingCtl;
      if (!s.kicked && mmio_.read32(ctl_offset, &ctl) && ctl != kAllOnes && (ctl & kRingCtlWait) != 0) {
        if (mmio_.write32(ctl_offset, ctl)) {
          s.kicked = true;
          s.beat_sent_us = now_us;
          ++counters_.kicks;
          publish_due(s, now_us + s.interval_us);
          return MemStatus::Ok;
        }
      }
      return recover(engine, Gen7HangReason::Heartbeat, now_us);
    } else {
      publish_due(s, s.beat_sent_us + s.interval_us);
      return MemStatus::Ok;
    }
  }

  if (s.failed_beats >= 2) [[unlikely]] return recover(engine, Gen7HangReason::NoHeartbeat, now_us);

  if (elapsed(now_us, s.beat_from_us) >= s.interval_us) {
    Gen7TrackedRequest beat;
    const MemStatus status = hooks_.submit_heartbeat(engine, &beat);
    if (status == MemStatus::Ok) {
      beat.context = nullptr;   // the kernel's own request
      s.beat_pending = true;
      s.beat_fence = beat.fence;
      s.beat_sent_us = now_us;
      s.failed_beats = 0;
      ++counters_.heartbeats;
      // Tracked so that a replay knows where it is; if the table is full the heartbeat still runs, only its ring span is not known
      // (it has no payload to blank).
      static_cast<void>(track(engine, beat));
      publish_due(s, now_us + s.interval_us);
      return MemStatus::Ok;
    }
    if (status != MemStatus::Busy && status != MemStatus::NoSpace) [[unlikely]] return status;
    ++counters_.missed_heartbeats;
    if (++s.failed_beats >= 2) [[unlikely]] return recover(engine, Gen7HangReason::NoHeartbeat, now_us);
    s.beat_from_us = now_us;   // the next try one interval later: two failures in a row are a hang
  }
  publish_due(s, s.beat_from_us + s.interval_us);
  return MemStatus::Ok;
}

MemStatus IntelGen7Hang::force_reset(Engine engine) {
  if (!valid(engine)) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t now_us = time_.now_us();
  if (lost_) [[unlikely]] return MemStatus::Dead;
  retire(engine);
  return recover(engine, Gen7HangReason::Forced, now_us);
}

uint32_t IntelGen7Hang::restart_head(Engine engine) {
  const Gen7TrackedRequest* first = first_incomplete(engine);
  if (first) return first->span.start;
  intel_mem::IntelMemRing* ring = hooks_.ring(engine);
  return ring ? ring->tail() : 0;   // nothing to replay: the ring restarts empty
}

void IntelGen7Hang::read_and_clear_registers() {
  if (capture_error_state(mmio_, variant_, &scratch_) != MemStatus::Dead)
    static_cast<void>(clear_error_registers(mmio_, variant_, &scratch_));   // (if it fails, the next capture reads them again)
}

bool IntelGen7Hang::capture(Engine engine, Gen7HangReason reason, uint64_t now_us, const Gen7TrackedRequest* guilty) {
  if (report_) {
    // Item 6: the kept report is not replaced; the error registers are still read and cleared (EIR, the fault registers).
    ++counters_.dropped_reports;
    read_and_clear_registers();
    return false;
  }
  report_ = UniquePointer<Gen7HangReport>::make(allocator_, allocator_);
  if (!report_) [[unlikely]] {
    ++counters_.unrecorded_reports;
    read_and_clear_registers();
    return false;
  }
  Gen7HangReport& r = *report_;
  r.engine = engine;
  r.reason = reason;
  r.time_us = now_us;
  r.guilty = guilty != nullptr;
  r.guilty_fence = guilty ? guilty->fence : 0;
  r.guilty_kernel = guilty != nullptr && guilty->context == nullptr;

  const MemStatus captured = capture_error_state(mmio_, variant_, &r.registers);
  r.registers_valid = captured == MemStatus::Ok;
  if (captured != MemStatus::Dead) r.registers_cleared = clear_error_registers(mmio_, variant_, &r.registers) == MemStatus::Ok;

  auto copy = [&](uint32_t address, uint32_t bytes, ByteBuffer& out) {
    if (bytes == 0) return;
    const uint32_t take = bytes < kMaxReportCopyBytes ? bytes : kMaxReportCopyBytes;
    if (take != bytes) r.copies_complete = false;
    if (!hooks_.copy_gpu_memory(address, take, out)) [[unlikely]] {
      out.clear();
      r.copies_complete = false;
    }
  };
  if (guilty) {
    copy(guilty->batch, guilty->batch_bytes, r.batch);
    if (engine == Engine::Render) copy(guilty->context_image, guilty->context_image_bytes, r.context_image);
  }
  if (intel_mem::IntelMemRing* ring = hooks_.ring(engine)) {
    if (!r.ring.append(words_as_bytes(ArrayView<const uint32_t>(ring->memory())))) [[unlikely]] {
      r.ring.clear();
      r.copies_complete = false;
    }
  }
  return true;
}

void IntelGen7Hang::clear_report() { report_.reset(); }

void IntelGen7Hang::lose_device() {
  lost_ = true;
  for (Engine e : kEngines) {
    if (!valid(e)) continue;
    // Every fence that has not completed fails (one at a time: a fence signalled as failed marks only itself).
    const uint64_t created = completion_.last_created(e);
    for (uint64_t f = completion_.last_signalled(e) + 1; f != 0 && f <= created; ++f) completion_.fail_through(e, f);
    EngineState& s = state(e);
    s.count = 0;
    s.first = 0;
    s.beat_pending = false;
    publish_due(s, UINT64_MAX);
  }
}

MemStatus IntelGen7Hang::recover(Engine engine, Gen7HangReason reason, uint64_t now_us) {
  ++counters_.hangs;
  retire();

  // Item 4: the first request that has not completed is guilty.
  Gen7TrackedRequest guilty;
  const Gen7TrackedRequest* first = first_incomplete(engine);
  const bool has_guilty = first != nullptr;
  if (has_guilty) guilty = *first;

  // Item 6: the registers as the hang left them, before the reset clears them.
  const bool kept = capture(engine, reason, now_us, has_guilty ? &guilty : nullptr);

  uint32_t heads[kEngineCount] = {};
  for (Engine e : kEngines)
    if (valid(e)) heads[static_cast<uint32_t>(e)] = restart_head(e);

  bool banned = false;
  if (has_guilty) {
    completion_.fail_through(engine, guilty.fence);
    intel_mem::IntelMemRing* ring = hooks_.ring(engine);
    // The payload becomes MI_NOOP and the ring restarts at the request (its breadcrumb still signals). A span that cannot be blanked
    // is skipped whole instead, so the guilty batch never runs again.
    if (ring != nullptr && IntelGen7Requests::blank_payload(*ring, guilty.span) == MemStatus::Ok) {
      heads[static_cast<uint32_t>(engine)] = guilty.span.start;
    } else {
      heads[static_cast<uint32_t>(engine)] = guilty.span.end;
    }
    if (guilty.context) banned = record_guilty_hang(*guilty.context, now_us);
    EngineState& s = state(engine);
    s.first = (s.first + 1) % kMaxTrackedRequests;
    --s.count;
  }

  // Item 3: the engine alone, then the whole GT.
  Gen7ResetKind kind = Gen7ResetKind::Engine;
  const uint32_t bit = engine_bit(engine);
  MemStatus status = reset_.reset_engines(bit, IntelGen7Reset::kHangStopUs);
  if (status == MemStatus::Ok) status = reset_.recover_engines(reset_hooks_, bit, heads);
  if (status != MemStatus::Ok && status != MemStatus::Dead) {
    ++counters_.failed_resets;
    kind = Gen7ResetKind::Full;
    status = reset_.reset_full(IntelGen7Reset::kHangStopUs);
    if (status == MemStatus::Ok) status = reset_.recover_full(reset_hooks_, heads);
  }

  if (kept) {
    report_->reset = kind;
    report_->reset_status = status;
    report_->banned = banned;
    report_->ring_head = heads[static_cast<uint32_t>(engine)];
  }
  if (status != MemStatus::Ok) [[unlikely]] {
    // Neither reset brought the GT back: nothing more can run on it.
    lose_device();
    return status;
  }
  if (kind == Gen7ResetKind::Engine) {
    ++counters_.engine_resets;
  } else {
    ++counters_.full_resets;
  }

  // The watch starts again on every engine the reset touched (from the end of the reset, which took time).
  const uint64_t after_us = time_.now_us();
  for (Engine e : kEngines) {
    if (!valid(e) || (kind == Gen7ResetKind::Engine && e != engine)) continue;
    EngineState& s = state(e);
    s.kicked = false;
    s.failed_beats = 0;
    __atomic_store_n(&s.missed_ticks, 0u, __ATOMIC_RELEASE);
    s.beat_sent_us = after_us;
    s.beat_from_us = after_us;
    if (s.beat_pending && completion_.finished(e, s.beat_fence)) s.beat_pending = false;
    publish_due(s, s.interval_us == 0 ? UINT64_MAX : after_us + s.interval_us);
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
