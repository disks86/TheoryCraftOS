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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Completion.hpp"

namespace hardware::intel_gen7 {

using driver::FenceStatus;
using intel_mem::MemStatus;

namespace {
constexpr Engine kEngines[] = {Engine::Render, Engine::Video, Engine::Blitter, Engine::VideoEnhance};
constexpr uint32_t kSeqnoDword = kSeqnoOffset / 4;
static_assert(kSeqnoOffset == 0x100 && kSeqnoDword == 0x40);
}  // namespace

uint32_t IntelGen7StatusPageMemory::read_seqno(Engine engine) {
  const uint32_t i = static_cast<uint32_t>(engine);
  if (i >= kEngineCount || pages_[i] == nullptr) [[unlikely]] return 0;
  // The GPU writes the dword behind the CPU's back: an atomic load, so that the compiler reads it every time.
  return __atomic_load_n(pages_[i] + kSeqnoDword, __ATOMIC_ACQUIRE);
}

IntelGen7Completion::IntelGen7Completion(IIntelGen7StatusPages& pages, IntelGen7Interrupts* interrupts, const Gen7Variant& variant)
    : pages_(pages), interrupts_(interrupts), variant_(variant) {}

uint64_t IntelGen7Completion::widen(uint32_t value, uint64_t signalled, uint64_t created) {
  uint64_t candidate = (signalled & ~uint64_t{0xffffffffu}) | value;
  if (candidate <= signalled) candidate += uint64_t{1} << 32;
  return candidate <= created ? candidate : signalled;
}

uint64_t IntelGen7Completion::next(Engine engine) {
  if (!valid(engine)) [[unlikely]] return 0;
  return timeline(engine).create();
}

uint64_t IntelGen7Completion::update(Engine engine) {
  if (!valid(engine)) [[unlikely]] return 0;
  driver::FenceTimeline& t = timeline(engine);
  const uint64_t signalled = t.last_signalled();
  const uint64_t created = t.last_created();
  const uint64_t done = widen(pages_.read_seqno(engine), signalled, created);
  if (done > signalled) t.signal(done);
  return t.last_signalled();
}

void IntelGen7Completion::on_events(const Gen7InterruptEvents& events) {
  for (Engine e : kEngines) {
    if ((events.engine[static_cast<uint32_t>(e)] & intel_mem::kEventUser) != 0 && valid(e)) (void)update(e);
  }
}

bool IntelGen7Completion::finished(Engine engine, uint64_t fence) const { return valid(engine) && timeline(engine).finished(fence); }

uint64_t IntelGen7Completion::last_created(Engine engine) const { return valid(engine) ? timeline(engine).last_created() : 0; }
uint64_t IntelGen7Completion::last_signalled(Engine engine) const { return valid(engine) ? timeline(engine).last_signalled() : 0; }

void IntelGen7Completion::fail_through(Engine engine, uint64_t fence) {
  if (!valid(engine)) [[unlikely]] return;
  driver::FenceTimeline& t = timeline(engine);
  const uint64_t created = t.last_created();
  t.signal(fence < created ? fence : created, true);
}

FenceStatus IntelGen7Completion::wait(Engine engine, uint64_t fence, uint64_t timeout_us) {
  if (!valid(engine) || fence > timeline(engine).last_created()) [[unlikely]] return FenceStatus::TimedOut;
  driver::FenceTimeline& t = timeline(engine);
  if (update(engine) >= fence) return t.wait(fence, 0);
  if (timeout_us == 0) return FenceStatus::TimedOut;

  const bool irq = interrupts_ != nullptr && interrupts_->add_waiter(engine) == MemStatus::Ok;
  // With the user interrupt unmasked now, a breadcrumb that landed before the unmask is seen by this read.
  if (irq && update(engine) >= fence) {
    (void)interrupts_->remove_waiter(engine);   // (a failure leaves the interrupt unmasked: only spurious wake-ups follow)
    return t.wait(fence, 0);
  }
  const uint64_t slice = irq ? kInterruptSliceUs : kPollSliceUs;
  uint64_t remaining = timeout_us;
  FenceStatus status = FenceStatus::TimedOut;
  while (remaining != 0) {
    const uint64_t now = slice < remaining ? slice : remaining;
    status = t.wait(fence, now);
    if (status != FenceStatus::TimedOut) break;
    remaining -= now;
    if (update(engine) >= fence) {
      if (irq) __atomic_fetch_add(&late_, 1u, __ATOMIC_RELAXED);
      status = t.wait(fence, 0);
      break;
    }
  }
  if (irq) (void)interrupts_->remove_waiter(engine);   // (see above)
  return status;
}

}  // namespace hardware::intel_gen7
