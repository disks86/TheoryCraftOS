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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Engine.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kFourGiB = uint64_t{1} << 32;
constexpr uint32_t masked_set(uint16_t bits) { return (uint32_t{bits} << 16) | bits; }
constexpr uint32_t masked_clear(uint16_t bits) { return uint32_t{bits} << 16; }

MemStatus fail(EngineReport* report, EngineStep step, MemStatus status) {
  report->failed = step;
  return status;
}

}  // namespace

const char* engine_step_name(EngineStep step) {
  switch (step) {
    case EngineStep::None: return "none";
    case EngineStep::Wake: return "forcewake";
    case EngineStep::StopRing: return "stop ring";
    case EngineStep::StatusPage: return "status page";
    case EngineStep::SyncFlush: return "sync flush";
    case EngineStep::Head: return "head";
    case EngineStep::TailCheck: return "tail check";
    case EngineStep::Valid: return "ring valid";
    case EngineStep::Idle: return "idle";
    case EngineStep::ClearRegisters: return "clear registers";
  }
  return "unknown";
}

MemStatus IntelGen6Engines::rd(uint32_t offset, uint32_t* value) {
  if (!uncore_.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  if (*value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

MemStatus IntelGen6Engines::wr(uint32_t offset, uint32_t value) {
  return uncore_.write32(offset, value) ? MemStatus::Ok : MemStatus::NoWake;
}

// 7.4 step 1 and 10.7 step 4: HEAD = TAIL, CTL = 0, HEAD = 0, TAIL = 0, then HEAD must read 0 (retried for `retry_us`).
MemStatus IntelGen6Engines::clear_ring(uint32_t base, uint64_t retry_us, EngineReport* report) {
  driver::ITimeSource& time = uncore_.time();
  const uint64_t begin = time.now_us();
  for (;;) {
    uint32_t tail = 0, head = 0;
    MemStatus st = rd(base + reg::kRingTail, &tail);
    if (st == MemStatus::Ok) st = wr(base + reg::kRingHead, tail & kTailMask);
    if (st == MemStatus::Ok) st = wr(base + reg::kRingCtl, 0);
    if (st == MemStatus::Ok) st = wr(base + reg::kRingHead, 0);
    if (st == MemStatus::Ok) st = wr(base + reg::kRingTail, 0);
    if (st == MemStatus::Ok) st = rd(base + reg::kRingHead, &head);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    report->head = head;
    if ((head & kHeadMask) == 0) return MemStatus::Ok;
    if (time.now_us() - begin >= retry_us) break;
    time.delay_us(kPollStepUs);
  }
  return MemStatus::Timeout;
}

MemStatus IntelGen6Engines::start(Engine engine, const EngineStart& s, EngineReport* report) {
  EngineReport local;
  EngineReport* r = report ? report : &local;
  *r = EngineReport{};
  if (s.ring_size < 4096 || s.ring_size > (2u << 20) || s.ring_size % kPage != 0) [[unlikely]] return MemStatus::BadArgument;
  if (s.ring_ggtt % kPage != 0 || s.ring_ggtt >= kFourGiB || s.status_page % kPage != 0 || s.status_page >= kFourGiB) [[unlikely]]
    return MemStatus::BadArgument;
  if (s.head >= s.ring_size || (s.head & 7u) != 0 || s.queued_tail >= s.ring_size || (s.queued_tail & 7u) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (s.ppgtt && (s.directory_base & 0xFFFFu) != 0) [[unlikely]] return MemStatus::BadArgument;   // bits 31:16 only

  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Wake, hold.status());
  const uint32_t base = engine_base(engine);
  driver::ITimeSource& time = uncore_.time();

  // 1. Stop the ring.
  MemStatus st = clear_ring(base, 0, r);
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::StopRing, st);
  // 2. Status page, read back.
  uint32_t value = 0;
  st = wr(base + reg::kRingHwsPga, static_cast<uint32_t>(s.status_page));
  if (st == MemStatus::Ok) st = uncore_.read32(base + reg::kRingHwsPga, &value) ? MemStatus::Ok : MemStatus::NoWake;
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::StatusPage, st);
  // 3. HWSTAM: only the render engine's user interrupt reaches the status page.
  st = wr(base + reg::kRingHwstam, engine == Engine::Render ? kHwstamRender : kHwstamOther);
  // 4. Idle check (logged only).
  if (st == MemStatus::Ok) st = rd(base + reg::kRingMiMode, &value);
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::StatusPage, st);
  r->was_not_idle = (value & kMiModeIdle) == 0;
  // 5. TLB invalidate and sync flush; wait up to 2 ms for the flush bit (logged only).
  st = wr(base + reg::kRingInstpm, masked_set(kInstpmTlbInvalidate | kInstpmSyncFlush));
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::SyncFlush, st);
  MemStatus poll_status = MemStatus::Ok;
  const bool flushed = driver::IRegisterSpace::poll(time, kSyncFlushUs, kSpinStepUs, [&] {
    uint32_t instpm = 0;
    poll_status = rd(base + reg::kRingInstpm, &instpm);
    return poll_status != MemStatus::Ok || (instpm & kInstpmSyncFlush) == 0;
  });
  if (poll_status != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::SyncFlush, poll_status);
  r->sync_flush_timeout = !flushed;
  // 6. Posting read of HEAD. 7. RING_START. 8. The page directory.
  st = rd(base + reg::kRingHead, &value);
  if (st == MemStatus::Ok) st = wr(base + reg::kRingStart, static_cast<uint32_t>(s.ring_ggtt));
  if (st == MemStatus::Ok && s.ppgtt) {
    st = wr(base + reg::kRingPpDirDclv, 0xFFFFFFFFu);
    if (st == MemStatus::Ok) st = wr(base + reg::kRingPpDirBase, s.directory_base);
  }
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Head, st);
  // 9. HEAD, rewritten until it reads back (50 ms).
  const uint64_t begin = time.now_us();
  for (;;) {
    st = wr(base + reg::kRingHead, s.head);
    if (st == MemStatus::Ok) st = uncore_.read32(base + reg::kRingHead, &value) ? MemStatus::Ok : MemStatus::NoWake;
    if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Head, st);
    if ((value & kHeadMask) == s.head) break;
    if (time.now_us() - begin >= kHeadRetryUs) [[unlikely]] {
      r->head = value;
      (void)wr(base + reg::kRingCtl, 0);
      return fail(r, EngineStep::Head, MemStatus::Timeout);
    }
    time.delay_us(kPollStepUs);
  }
  // 10. TAIL to the same offset; HEAD == TAIL.
  uint32_t head = 0, tail = 0;
  st = wr(base + reg::kRingTail, s.head);
  if (st == MemStatus::Ok) st = uncore_.read32(base + reg::kRingTail, &tail) ? MemStatus::Ok : MemStatus::NoWake;
  if (st == MemStatus::Ok) st = uncore_.read32(base + reg::kRingHead, &head) ? MemStatus::Ok : MemStatus::NoWake;
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::TailCheck, st);
  if ((head & kHeadMask) != (tail & kTailMask)) [[unlikely]] {
    r->head = head;
    r->tail = tail;
    return fail(r, EngineStep::TailCheck, MemStatus::Invalid);
  }
  // 11. Size and valid. 12. Wait 5 ms for the valid bit.
  st = wr(base + reg::kRingCtl, (s.ring_size - 4096u) | kCtlValid);
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Valid, st);
  uint32_t ctl = 0;
  const bool valid = driver::IRegisterSpace::poll(time, kValidUs, kSpinStepUs, [&] {
    poll_status = rd(base + reg::kRingCtl, &ctl);
    return poll_status != MemStatus::Ok || (ctl & kCtlValid) != 0;
  });
  if (poll_status != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Valid, poll_status);
  if (!valid) [[unlikely]] {
    // The engine is dead: what the document asks to log.
    r->ctl = ctl;
    (void)uncore_.read32(base + reg::kRingHead, &r->head);
    (void)uncore_.read32(base + reg::kRingTail, &r->tail);
    (void)uncore_.read32(base + reg::kRingStart, &r->start);
    (void)wr(base + reg::kRingCtl, 0);
    return fail(r, EngineStep::Valid, MemStatus::Timeout);
  }
  r->ctl = ctl;
  r->head = head;
  r->tail = tail;
  r->start = static_cast<uint32_t>(s.ring_ggtt);
  // 13. Let it run.
  st = wr(base + reg::kRingMiMode, masked_clear(kMiModeStopRing));
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Valid, st);
  // 14. Requests already queued.
  if (s.queued_tail != s.head) return write_tail(engine, s.queued_tail);
  return MemStatus::Ok;
}

MemStatus IntelGen6Engines::stop(Engine engine, EngineReport* report) {
  EngineReport local;
  EngineReport* r = report ? report : &local;
  *r = EngineReport{};
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Wake, hold.status());
  const uint32_t base = engine_base(engine);
  driver::ITimeSource& time = uncore_.time();
  // 1. Stop fetching.
  MemStatus st = wr(base + reg::kRingMiMode, masked_set(kMiModeStopRing));
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Idle, st);
  // 2. Idle: spin 1 ms, then poll to about 100 ms.
  MemStatus poll_status = MemStatus::Ok;
  auto idle = [&] {
    uint32_t mode = 0;
    poll_status = rd(base + reg::kRingMiMode, &mode);
    return poll_status != MemStatus::Ok || (mode & kMiModeIdle) != 0;
  };
  bool went_idle = driver::IRegisterSpace::poll(time, kIdleSpinUs, kSpinStepUs, idle);
  if (!went_idle && poll_status == MemStatus::Ok) went_idle = driver::IRegisterSpace::poll(time, kIdlePollUs - kIdleSpinUs, kPollStepUs, idle);
  if (poll_status != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Idle, poll_status);
  // 3. Not idle: stopped all the same if HEAD == TAIL.
  if (!went_idle) {
    uint32_t head = 0, tail = 0;
    st = rd(base + reg::kRingHead, &head);
    if (st == MemStatus::Ok) st = rd(base + reg::kRingTail, &tail);
    if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::Idle, st);
    r->head = head;
    r->tail = tail;
    r->stop_timeout = (head & kHeadMask) != (tail & kTailMask);
  }
  // 4. Clear the ring registers (retried for 20 ms: a reset while the ring still fetches can leave the engine unrecoverable).
  st = clear_ring(base, kClearRetryUs, r);
  if (st != MemStatus::Ok) [[unlikely]] return fail(r, EngineStep::ClearRegisters, st);
  if (r->stop_timeout) [[unlikely]] return fail(r, EngineStep::Idle, MemStatus::Timeout);
  return MemStatus::Ok;
}

MemStatus IntelGen6Engines::write_tail(Engine engine, uint32_t tail) {
  if ((tail & 7u) != 0 || tail > kTailMask) [[unlikely]] return MemStatus::BadArgument;
  if (engine == Engine::Video) {
    intel_mem::IntelMemRingEngine ring(uncore_);
    return ring.write_tail(intel_mem::EngineClass::Video, 0, tail);
  }
  return wr(engine_base(engine) + reg::kRingTail, tail);
}

MemStatus IntelGen6Engines::read_head(Engine engine, uint32_t* head) {
  uint32_t value = 0;
  const MemStatus st = rd(engine_base(engine) + reg::kRingHead, &value);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  *head = value & kHeadMask;
  return MemStatus::Ok;
}

MemStatus IntelGen6Engines::waiting(Engine engine, bool* semaphore, bool* event) {
  uint32_t ctl = 0;
  const MemStatus st = rd(engine_base(engine) + reg::kRingCtl, &ctl);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  *semaphore = (ctl & kCtlSemaphoreWait) != 0;
  *event = (ctl & kCtlEventWait) != 0;
  return MemStatus::Ok;
}

MemStatus IntelGen6Engines::release_wait(Engine engine, uint32_t bit) {
  if (bit != kCtlSemaphoreWait && bit != kCtlEventWait) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  const uint32_t offset = engine_base(engine) + reg::kRingCtl;
  uint32_t ctl = 0;
  MemStatus st = rd(offset, &ctl);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // Keep size and valid; write 1 only to the wait bit asked for (the other wait bit is written 0: a 1 would end that wait too).
  return wr(offset, (ctl & ~(kCtlSemaphoreWait | kCtlEventWait)) | bit);
}

}  // namespace hardware::intel_gen6
