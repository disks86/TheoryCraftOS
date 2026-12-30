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

// The i915 execbuffer's scheduler on a Gen4/G4X/Ironlake device (docs/Hardware/Intel/Gen4Gen5.md 10.3, 10.4, 10.6, 14.3 and 17): the
// requests MemoryAndSubmission's IntelMemI915Execbuffer makes, put on the unit's rings in order, and their fences signalled from the
// status page.
//
// Model:
//  - Ring-buffer submission without a scheduler (17: HAS_SCHEDULER 0): each engine runs its requests in the order they were made. A
//    request is a fence on the engine's timeline (IntelMemDmaFence, Kind::Request), numbered in creation order; it waits in the engine's
//    queue until it was queued by the execbuffer and every fence it awaits allows it to start, then becomes one 10.4 request on the ring
//    (IntelGen4Core::submit_tagged: invalidating flush, the batch start, breadcrumb, user interrupt). Requests behind a waiting one wait
//    too, as they would on the ring.
//  - Awaits: a fence of this scheduler's own engine that is already on the ring is satisfied at once (the ring runs in order and each
//    request starts with the invalidating flush, 10.4); `submit_only` is satisfied once the fence's request is on its ring (its work has
//    started, as far as a ring can tell); anything else once it has signalled.
//  - The payload the execbuffer emits must be the one MI_BATCH_BUFFER_START it builds for gen 4 (two dwords, GTT, non-secure bit 8 or
//    secure); it is turned into the unit's own request (0x18800180 / 0x18800080, 10.4). Anything else is EINVAL.
//  - Completion: the status page's sequence (10.4) passed the request's: its fence signals, failed if a recovery abandoned it (10.6),
//    and the resources the execbuffer gave (context, objects) are dropped. A skipped request signals failed when its turn comes.
//  - Hangs (10.6): pump() checks for a hang every kHangCheckUs while requests are on a ring (IntelGen4Core::check_hang recovers at once).
//    After a recovery the reset is counted on the device state; an abandoned request's context is told it was guilty (the ring that
//    hung) or a victim (the other ring, which the reset took too) through the reset sink, for GET_RESET_STATS. A recovery that fails
//    wedges the device: every waiting request is failed and new ones get EIO.
//  - Nothing runs without pump(): the interrupt line is not delivered (R3/R4), so whoever waits pumps (IntelGen4I915Waiter), as do
//    ring_space(), queue() and the device's service().
//
// Threads: every call takes one mutex; it is held while the core is called (the core never calls back). Fences are signalled with it
// held (signalling only wakes waiters).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Core.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Execbuffer.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_gen4 {

// Told which contexts a recovery hit (GET_RESET_STATS); the DRM layer forwards to IntelMemI915File::note_guilty / note_victim.
class IIntelGen4I915ResetSink {
 public:
  virtual void guilty(intel_mem::IntelMemI915Context& context) = 0;
  virtual void victim(intel_mem::IntelMemI915Context& context) = 0;

 protected:
  ~IIntelGen4I915ResetSink() = default;
};

class IntelGen4I915Scheduler final : public intel_mem::IIntelMemI915Submission {
 public:
  static constexpr uint64_t kHangCheckUs = 1'500'000;   // 10.6: the reference's interval
  // Ring bytes a request waiting in the queue will take (10.4's request with its padding), held back from ring_space().
  static constexpr uint32_t kRequestBytes = 256;

  IntelGen4I915Scheduler(IntelGen4Core& core, intel_mem::IntelMemI915DeviceState& device, driver::ITimeSource& time,
                         allocators::IAllocator& allocator);
  ~IntelGen4I915Scheduler();   // every request not yet finished is failed
  IntelGen4I915Scheduler(const IntelGen4I915Scheduler&) = delete;
  IntelGen4I915Scheduler& operator=(const IntelGen4I915Scheduler&) = delete;

  // A request whose context belongs to the file behind `sink` (null: nobody is told about resets). forget_sink(): that file closed;
  // its requests still finish, nobody is told.
  [[nodiscard]] int32_t create_request_for(IIntelGen4I915ResetSink* sink, intel_mem::IntelMemI915Context& context,
                                           const intel_mem::I915ExecEngines& engines, uint32_t batch,
                                           const intel_mem::I915RequestParams& params, intel_mem::I915RequestSlot* slot);
  void forget_sink(IIntelGen4I915ResetSink* sink);

  // IIntelMemI915Submission.
  uint32_t ring_space(intel_mem::IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines, uint32_t batch,
                      SharedPointer<intel_mem::IntelMemDmaFence>* oldest) override;
  [[nodiscard]] int32_t create_request(intel_mem::IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines, uint32_t batch,
                                       const intel_mem::I915RequestParams& params, intel_mem::I915RequestSlot* slot) override;
  [[nodiscard]] int32_t await(intel_mem::I915RequestSlot& slot, const SharedPointer<intel_mem::IntelMemDmaFence>& fence,
                              bool submit_only) override;
  [[nodiscard]] int32_t emit(intel_mem::I915RequestSlot& slot, ArrayView<const uint32_t> dwords) override;
  void queue(intel_mem::I915RequestSlot& slot, bool skip, SharedPointer<intel_mem::I915RequestResources> resources) override;
  void chipset_flush() override { core_.chipset_flush(); }

  // Retires what completed, notices recoveries, checks for hangs at kHangCheckUs and puts every request that may start on its ring.
  void pump();
  // Fails every request not yet finished and drops what it holds (before the GEM device goes).
  void shutdown();
  // Requests made and not yet finished on `engine`.
  uint32_t pending(Engine engine);
  // Requests on the ring of `engine`.
  uint32_t on_ring(Engine engine);
  driver::FenceTimeline& timeline(Engine engine) { return timelines_[index(engine)]; }

 private:
  enum class State : uint8_t { Building, Ready, Skipped, OnRing };
  struct Await {
    SharedPointer<intel_mem::IntelMemDmaFence> fence;
    bool submit_only = false;
  };
  struct Entry {
    explicit Entry(allocators::IAllocator& allocator) : awaits(allocator) {}
    uint64_t token = 0;
    uint64_t seqno = 0;
    uint32_t engine = 0;
    State state = State::Building;
    bool emitted = false;
    bool user_batch = true;     // non-secure (bit 8)
    uint32_t batch = 0;
    uint32_t tag = 0;           // given to the core (nonzero): names the request after a recovery
    uint32_t hw_sequence = 0;   // the ring's sequence number once on the ring
    IIntelGen4I915ResetSink* sink = nullptr;
    SharedPointer<intel_mem::IntelMemDmaFence> fence;
    List<Await> awaits;
    SharedPointer<intel_mem::I915RequestResources> resources;
  };
  static constexpr uint32_t kEngines = IntelGen4Core::kEngines;
  static uint32_t index(Engine engine) { return engine == Engine::Render ? 0u : 1u; }
  static Engine engine_of(uint32_t i) { return i == 0 ? Engine::Render : Engine::Video; }

  Entry* entry_locked(uint64_t token);
  [[nodiscard]] bool may_start_locked(const Entry& entry) const;
  void retire_locked();
  void submit_locked();
  void notice_recovery_locked();
  void finish_locked(uint32_t engine, Entry& entry, bool failed);
  void fail_all_locked();
  void pump_locked();

  IntelGen4Core& core_;
  intel_mem::IntelMemI915DeviceState& device_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  driver::FenceTimeline timelines_[kEngines];
  Hive<Entry> entries_;
  List<Entry*> queues_[kEngines];             // in seqno order: the head is the oldest unfinished request
  Dictionary<uint64_t, Entry*> by_token_;
  uint64_t last_on_ring_[kEngines] = {};       // the highest seqno put on each ring
  uint64_t next_token_ = 1;
  uint32_t next_tag_ = 1;
  uint32_t recoveries_seen_ = 0;
  uint64_t last_hang_check_us_ = 0;
};

// The fence waiter of the i915 layer on these polled devices (14.3): looks at the fence, pumps the scheduler, sleeps 100 us, until the
// fence signalled or the time ran out. Kernel threads take no signals: never Interrupted.
class IntelGen4I915Waiter final : public intel_mem::IIntelMemFenceWaiter {
 public:
  static constexpr uint64_t kStepUs = 100;
  IntelGen4I915Waiter(IntelGen4I915Scheduler& scheduler, driver::ITimeSource& time, uint64_t tick_us)
      : scheduler_(scheduler), time_(time), tick_us_(tick_us ? tick_us : 1) {}
  uint64_t now_ns() override { return time_.now_us() * 1000u; }
  uint64_t tick_ns() override { return tick_us_ * 1000u; }
  [[nodiscard]] Result wait(const intel_mem::IntelMemDmaFence& fence, uint64_t timeout_ns) override;

 private:
  IntelGen4I915Scheduler& scheduler_;
  driver::ITimeSource& time_;
  uint64_t tick_us_;
};

}  // namespace hardware::intel_gen4
