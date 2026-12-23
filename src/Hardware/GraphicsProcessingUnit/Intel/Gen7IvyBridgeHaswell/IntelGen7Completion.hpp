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

// Per-engine completion (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 10 "Submitting" and "Breadcrumb", section 14 handler
// step 2): every request ends with a breadcrumb that stores its 32-bit sequence number at dword 0x40 of the engine's status page and
// raises the user interrupt; "completion is judged by the sequence number in the status page". Each engine has a driver::FenceTimeline
// of 64-bit fences whose low 32 bits are the sequence numbers the breadcrumbs store.
//
//  - next() hands out the fence of a new request (its seqno() goes into the breadcrumb).
//  - update() reads the status page and signals every fence up to the one it names (the 32-bit value is widened against the last
//    signalled and last created fences, so the numbers may wrap). The interrupt thread half calls it for each engine whose user
//    interrupt fired; waiters call it too.
//  - wait() waits for a fence: with interrupts, the engine's user interrupt is unmasked for the time of the wait
//    (IntelGen7Interrupts::add_waiter, section 14 setup step 4) and the status page is read again after unmasking (a breadcrumb that
//    landed before the unmask raised no interrupt); the wait is made in slices with a status-page read between them, so a lost
//    interrupt costs one slice and not the whole wait. Without interrupts (none configured, or the waiter could not be added) it polls
//    the status page.
//  - fail_through() signals fences as failed (hang recovery: the guilty request; device loss: everything).
//
// Thread-safe: the timelines are; update() may run from any number of threads at once (signalling is monotonic).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"

namespace hardware::intel_gen7 {

// The CPU's view of the engines' status pages: the dword the breadcrumb writes (byte offset kSeqnoOffset).
class IIntelGen7StatusPages {
 public:
  virtual uint32_t read_seqno(Engine engine) = 0;

 protected:
  ~IIntelGen7StatusPages() = default;
};

// Over the CPU mappings of the four status pages (each 4 KiB, written by the GPU: read with atomic loads). A null page is an engine
// the chip lacks, which reads 0.
class IntelGen7StatusPageMemory final : public IIntelGen7StatusPages {
 public:
  // `pages[engine]` points at the start of the engine's page (a hardware boundary: GPU-written memory), or null.
  explicit IntelGen7StatusPageMemory(const uint32_t* const (&pages)[kEngineCount]) {
    for (uint32_t i = 0; i < kEngineCount; ++i) pages_[i] = pages[i];
  }
  uint32_t read_seqno(Engine engine) override;

 private:
  const uint32_t* pages_[kEngineCount] = {};
};

class IntelGen7Completion {
 public:
  static constexpr uint64_t kInterruptSliceUs = 10'000;   // with interrupts: the status page is read again at least this often
  static constexpr uint64_t kPollSliceUs = 100;           // without interrupts

  // `interrupts` null: completion by polling only.
  IntelGen7Completion(IIntelGen7StatusPages& pages, IntelGen7Interrupts* interrupts, const Gen7Variant& variant);
  IntelGen7Completion(const IntelGen7Completion&) = delete;
  IntelGen7Completion& operator=(const IntelGen7Completion&) = delete;

  // The fence of a new request on the engine (0 for an engine the chip lacks).
  [[nodiscard]] uint64_t next(Engine engine);
  // The 32-bit sequence number the request's breadcrumb stores.
  static uint32_t seqno(uint64_t fence) { return static_cast<uint32_t>(fence); }

  // Reads the engine's status page and signals what it says is complete. Returns the last signalled fence.
  uint64_t update(Engine engine);
  // The interrupt thread half: update() for every engine whose user interrupt fired.
  void on_events(const Gen7InterruptEvents& events);

  [[nodiscard]] bool finished(Engine engine, uint64_t fence) const;
  // Waits up to `timeout_us` (0: only looks). TimedOut also for an engine the chip lacks or a fence not created yet.
  [[nodiscard]] driver::FenceStatus wait(Engine engine, uint64_t fence, uint64_t timeout_us);
  // Signals every fence up to `fence` as finished, `fence` itself as failed (a fence beyond the last created is clamped to it).
  void fail_through(Engine engine, uint64_t fence);

  uint64_t last_created(Engine engine) const;
  uint64_t last_signalled(Engine engine) const;
  // How often a slice of an interrupt wait ended with the fence found complete by the status-page read (an interrupt that was missed or
  // came late), for diagnostics.
  uint64_t late_completions() const { return __atomic_load_n(&late_, __ATOMIC_RELAXED); }

  // The widening of a 32-bit status-page value: the fence after `signalled` (and not after `created`) whose low half is `value`, or
  // `signalled` when there is none (a stale or garbage value).
  static uint64_t widen(uint32_t value, uint64_t signalled, uint64_t created);

 private:
  [[nodiscard]] bool valid(Engine engine) const {
    return static_cast<uint32_t>(engine) < kEngineCount && has_engine(variant_, engine);
  }
  driver::FenceTimeline& timeline(Engine engine) { return timelines_[static_cast<uint32_t>(engine)]; }
  const driver::FenceTimeline& timeline(Engine engine) const { return timelines_[static_cast<uint32_t>(engine)]; }

  IIntelGen7StatusPages& pages_;
  IntelGen7Interrupts* interrupts_;
  Gen7Variant variant_;
  driver::FenceTimeline timelines_[kEngineCount];
  uint64_t late_ = 0;
};

}  // namespace hardware::intel_gen7
