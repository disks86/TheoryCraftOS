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

// Requests on the three Sandy Bridge rings (docs/Hardware/Intel/Gen6SandyBridge.md sections 10.1 to 10.6, 15.5 step 10, 15.6, 15.7,
// 18 items 14 and 15, 22, 25; the GoldenState and ContextImage companions):
//
//  - tracking (10.1, 10.2): one intel_mem::IntelMemRing per engine (free space with the 64-byte guard, the wrap with MI_NOOP), a 32-bit
//    breadcrumb per request written at status-page byte 0x100 by the request's tail, a driver::FenceTimeline per engine signalled in order
//    as the breadcrumbs pass, the ring's head moved past each retired request;
//  - waiting (14.2, 15.2): wait() opens the engine's user interrupt (two-level masking) and boosts RPS for as long as it waits, checks the
//    status page, and sleeps on the timeline (interrupt line attached) or polls (no line: RequestsConfig::poll is called, which runs the
//    instance's fast routine and deferred work);
//  - ordering between engines (10.6): a request names the requests it must follow; the recommended design is the default: a request
//    whose dependencies have not completed is held in software and written to its ring when they have. With `semaphores` a dependency
//    already in another ring becomes an MI_SEMAPHORE_MBOX wait instead, and every request signals its sequence number to the other
//    engines' mailboxes (IntelGen6Semaphores.hpp); before the 32-bit numbers would wrap every engine is idled, the mailboxes (and the
//    copies render context images keep, 10.6) are cleared and the numbers restart at 1;
//  - contexts (10.5, D11): start() runs the golden state batch (privileged) in the GT's default image with restore inhibit, then switches
//    to the kernel context so that the hardware saves the default image; every context created later starts as a copy of it and is
//    restored. A render request switches with MI_SET_CONTEXT when its context is not current (bits 8 and 3; bit 2 once the image was saved,
//    bit 0 before), then reloads the page directory (10.4), because the restore of a PPGTT image loads the directory registers too;
//  - object busy tracking (18 item 15): IntelGen6Activity keeps the last write and the reads per engine of one object and turns them into
//    the dependencies of the next request;
//  - hang detection (15.6): heartbeat(), called every RequestsConfig::heartbeat_us, queues a heartbeat request behind the work of every
//    busy engine; one that has not completed after `heartbeat_periods` calls is a hang, except an engine parked in a semaphore wait whose
//    awaited signals have all completed (the signal was lost): that wait is ended by writing RING_CTL bit 10 and counted;
//  - recovery (15.5 step 10): the error record captured, IntelGen6Gt::recover() (steps 1 to 9), the guilty request (the oldest incomplete
//    one of each hung engine) signalled as failed, the render context current at the hang reset to the default image, and every other
//    incomplete request written again into the restarted rings, in order, with its context switch and directory reload emitted anew
//    (CCID is 0 after the reset). A wedged GPU fails every outstanding fence and refuses new work;
//  - power (15.1, 15.2, 15.7): the GT is parked when the last request retires and unparked when work arrives; suspend() waits for all
//    requests and switches the render engine to the kernel context before IntelGen6Gt::suspend() (15.7 step 1).
//
// Threading: one mutex guards the tracker (rings, records, contexts); it is never held while waiting or while calling the poll hook. Lock
// order: this tracker, then the GT's mutexes, then a fence timeline's. on_interrupt() runs in the deferred work (a thread), never in the
// fast routine. An IntelGen6Activity is not synchronized: the object's owner serializes its use.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen6 {

// A request that must complete first: `fence` of `engine`'s timeline.
struct Dependency {
  Engine engine = Engine::Render;
  uint64_t fence = 0;
};

// What the wait loops call when no interrupt line is attached (or to run the deferred work where there is no thread): the instance's
// fast routine and DeferredWork::pump(). It may call back into on_interrupt().
class IIntelGen6Poll {
 public:
  virtual void poll() = 0;

 protected:
  ~IIntelGen6Poll() = default;
};

struct RequestsConfig {
  bool semaphores = false;              // 10.6 hardware waits (off: the recommended software ordering)
  bool interrupts = false;              // an interrupt line is attached: waits sleep on the timeline between checks
  IIntelGen6Poll* poll = nullptr;
  uint32_t first_sequence = 1;          // the first breadcrumb (1 to sem::kLastSequence; tests start near the wrap)
  uint64_t wait_step_us = 100;          // between two status-page checks of a wait
  uint64_t heartbeat_us = 2'500'000;    // 15.6: Linux's period (the caller's timer calls heartbeat())
  uint32_t heartbeat_periods = 2;       // a heartbeat not done after this many heartbeat() calls is a hang
  uint64_t idle_timeout_us = 2'000'000; // start(), stop(), suspend() and destroy_context() waits
  uint32_t max_pending = 64;            // requests held back per engine (dependencies, a full ring)
};

// A render context (10.5). Owned by the tracker: create_context() / destroy_context().
class IntelGen6Context {
 public:
  uint64_t ggtt() const { return ggtt_; }
  uint64_t bytes() const { return view_.size(); }
  bool saved() const { return saved_; }          // the hardware has saved into the image: the next switch restores it
  ByteView image() const { return view_; }
  bool kernel() const { return kernel_; }

 private:
  friend class IntelGen6Requests;
  driver::DmaBuffer buffer_;     // empty for the GT's default image, which the GT owns
  ByteView view_;
  uint64_t ggtt_ = 0;
  uint64_t last_fence_ = 0;      // the last render request that ran in it
  bool saved_ = false, kernel_ = false, owned_ = false;
};

struct Submission {
  Engine engine = Engine::Render;
  uint64_t batch = 0;                    // GGTT (privileged) or PPGTT address of the batch; 0: no batch (a flush, a switch, a heartbeat)
  bool privileged = false;               // 10.3: from the GGTT, every command allowed
  IntelGen6Context* context = nullptr;   // render only: the context to run in; null keeps the current one (the kernel context after a reset)
  ArrayView<const Dependency> after;     // requests that must complete first (on any engine)
};

struct HeartbeatReport {
  uint8_t hung = 0;                      // engines found hung (bit n = Engine n)
  uint8_t released = 0;                  // engines whose lost semaphore wait was ended (RING_CTL bit 10)
  intel_mem::MemStatus recovery = intel_mem::MemStatus::Ok;   // recover()'s status when there was a hang
};

class IntelGen6Requests {
 public:
  // Null if memory runs out or the configuration is out of range (first_sequence 0 or above sem::kLastSequence, no wait step).
  static UniquePointer<IntelGen6Requests> create(IntelGen6Gt& gt, allocators::IAllocator& allocator, driver::ITimeSource& time,
                                                 const RequestsConfig& config);
  IntelGen6Requests(IntelGen6Gt& gt, allocators::IAllocator& allocator, driver::ITimeSource& time, const RequestsConfig& config);
  ~IntelGen6Requests();
  IntelGen6Requests(const IntelGen6Requests&) = delete;
  IntelGen6Requests& operator=(const IntelGen6Requests&) = delete;

  // With the GT running and its engines idle: the rings taken over where the engines are (offset 0 after the GT's bring-up), the
  // breadcrumbs set, the kernel context and the golden buffer allocated and bound, the golden batch run in the default image and saved
  // (10.5, D11). NotReady unless the GT runs; OutOfMemory; Timeout or Invalid if the golden requests did not complete (the memory is
  // freed again; what was written to the render ring stays there: the caller stops or resets the GT).
  [[nodiscard]] intel_mem::MemStatus start();
  // Waits for the outstanding requests (idle_timeout_us), fails what is left, frees every context. The GT keeps running.
  void stop();
  bool started() const;
  bool wedged() const;

  // Queues a request and returns its fence on the engine's timeline. Unsupported for an engine the GT does not use; BadArgument for an
  // unaligned or out-of-range batch, a context on another engine or not this tracker's, a dependency on a fence not yet created;
  // NotReady before start() or while suspended; Invalid once wedged; Busy when `max_pending` requests are held back already.
  [[nodiscard]] intel_mem::MemStatus submit(const Submission& submission, uint64_t* fence);
  // Waits for a fence of `engine`. Ok, Timeout, Invalid (the request was abandoned by hang recovery or a wedged GPU), BadArgument (0 or a
  // fence never created).
  [[nodiscard]] intel_mem::MemStatus wait(Engine engine, uint64_t fence, uint64_t timeout_us);
  bool completed(Engine engine, uint64_t fence) const;
  driver::FenceTimeline& timeline(Engine engine) { return engines_[index(engine)].timeline; }

  // Reads the breadcrumbs, signals what completed, moves the ring heads, writes held-back requests whose dependencies completed, parks
  // the GT when nothing is left.
  void retire();
  // The deferred work's half of the interrupt (14.4): engine events from split_gt_events().
  void on_interrupt(const EngineInterrupts& events);

  // 15.7 step 1: every request completed, then the render engine switched to the kernel context. Timeout if they did not complete.
  [[nodiscard]] intel_mem::MemStatus idle(uint64_t timeout_us);
  // 15.7: idle(), then IntelGen6Gt::suspend(). Requests submitted while suspended are refused (NotReady).
  [[nodiscard]] intel_mem::MemStatus suspend();
  // IntelGen6Gt::resume(), the rings empty again at offset 0, CCID 0 (the next render request loads its context).
  [[nodiscard]] intel_mem::MemStatus resume();

  // 15.6, called every heartbeat_us. Ok, or recover()'s status after a hang (in the report too).
  [[nodiscard]] intel_mem::MemStatus heartbeat(HeartbeatReport* report);
  // 15.5 for the engines in `hung` (bit n = Engine n): error record, reset, guilty requests failed, the rest replayed.
  [[nodiscard]] intel_mem::MemStatus recover(uint8_t hung);
  const ErrorRecord& last_error() const { return last_error_; }
  const ResetReport& last_reset() const { return last_reset_; }

  // 10.5: a new render context, a copy of the saved default image. NotReady before the default image was saved; OutOfMemory.
  [[nodiscard]] intel_mem::MemStatus create_context(IntelGen6Context** context);
  // Waits until no request uses the context, switches the render engine to the kernel context if it is current (the image must stay
  // bound until another MI_SET_CONTEXT has completed), then unbinds and frees it. Timeout (the context stays) or BadArgument.
  [[nodiscard]] intel_mem::MemStatus destroy_context(IntelGen6Context* context);
  IntelGen6Context* kernel_context() { return kernel_; }
  IntelGen6Context* default_context() { return &default_; }
  const IntelGen6Context* current_context() const;   // the context of the last render request written (null: CCID 0)

  // Counters.
  uint32_t hangs() const;
  uint32_t released_waits() const;
  uint32_t restarts() const;      // sequence-number restarts (10.6)
  uint32_t replayed() const;      // requests written again after a reset
  uint32_t tail_timeouts() const; // VCS tail writes whose sleep indicator never cleared (10.3: logged)
  uint32_t pending(Engine engine) const;
  uint32_t in_flight(Engine engine) const;
  uint32_t next_sequence(Engine engine) const;

 private:
  struct Record {
    uint64_t fence = 0;
    uint64_t batch = 0;
    IntelGen6Context* context = nullptr;    // render: requested context (null: keep the current one)
    uint64_t after[kEngineCount] = {};      // per engine, the latest fence that must complete first (0: none)
    uint32_t seq = 0;                       // the breadcrumb (assigned when written)
    uint32_t tail = 0;                      // the ring offset after it
    IntelGen6Context* ran_in = nullptr;     // render: the context it was written with
    bool privileged = false, heartbeat = false, failed = false;
  };
  struct EngineState {
    bool in_use = false;
    intel_mem::IntelMemRing ring;
    ArrayView<uint32_t> status;
    EngineAddresses at;
    driver::FenceTimeline timeline;
    List<Record> inflight;      // in the ring, oldest first
    List<Record> held;          // not yet written, oldest first
    uint32_t next_seq = 1;
    uint64_t heartbeat_fence = 0;
    uint32_t heartbeat_age = 0;
    uint32_t last_seen = 0;     // the breadcrumb at the last heartbeat()
    EngineState(allocators::IAllocator& allocator) : inflight(allocator), held(allocator) {}   // NOLINT: brace-initialized in an array
  };

  static constexpr uint32_t index(Engine engine) { return static_cast<uint32_t>(engine) % kEngineCount; }
  uint32_t breadcrumb(const EngineState& e) const;
  bool dependency_ready(Engine engine, uint64_t fence) const;
  const Record* find_inflight(Engine engine, uint64_t fence) const;
  [[nodiscard]] intel_mem::MemStatus queue_locked(Engine engine, Record&& record);
  [[nodiscard]] intel_mem::MemStatus write_locked(Engine engine, Record& record);
  void retire_locked();
  [[nodiscard]] bool write_held_locked(uint32_t engine);
  void flush_held_locked();
  bool idle_locked() const;
  [[nodiscard]] bool restart_locked();
  void fail_all_locked();
  [[nodiscard]] intel_mem::MemStatus recover_locked(uint8_t hung);
  void reset_to_default_locked(IntelGen6Context* context);
  [[nodiscard]] intel_mem::MemStatus submit_locked(const Submission& submission, uint64_t* fence);
  [[nodiscard]] intel_mem::MemStatus bind_context(IntelGen6Context& context);
  void release_context(IntelGen6Context& context);
  [[nodiscard]] intel_mem::MemStatus wait_all(uint64_t timeout_us);
  [[nodiscard]] intel_mem::MemStatus switch_to_kernel(uint64_t timeout_us);
  void unwind_start();

  IntelGen6Gt& gt_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  RequestsConfig config_;
  mutable kernel::Mutex mutex_;
  EngineState engines_[kEngineCount];
  Hive<IntelGen6Context> contexts_;
  IntelGen6Context default_;              // the GT's default image (the template, D11)
  IntelGen6Context* kernel_ = nullptr;    // in contexts_
  IntelGen6Context* current_ = nullptr;   // what CCID will hold once the written requests ran (null: 0)
  driver::DmaBuffer golden_;
  uint64_t golden_ggtt_ = 0;
  uint8_t engine_mask_ = 0;
  bool started_ = false, suspended_ = false, wedged_ = false, restart_due_ = false, parked_ = false;
  ErrorRecord last_error_;
  ResetReport last_reset_;
  uint32_t hangs_ = 0, released_ = 0, restarts_ = 0, replayed_ = 0, tail_timeouts_ = 0;
};

// Busy tracking of one object (18 item 15): which requests read and wrote it. A request that writes the object must follow the last
// write and every read since; one that reads it must follow the last write.
class IntelGen6Activity {
 public:
  static constexpr uint32_t kMaxDependencies = kEngineCount;

  // Fills `out` (room for kMaxDependencies) and returns the count.
  uint32_t dependencies(bool write, Dependency* out) const;
  // The object is used by `fence` on `engine` (after submit()).
  void mark(Engine engine, uint64_t fence, bool write);
  bool busy(const IntelGen6Requests& requests) const;
  // Waits until the CPU may touch the object: for reading, the last write; for writing, every use.
  [[nodiscard]] intel_mem::MemStatus wait(IntelGen6Requests& requests, bool write, uint64_t timeout_us) const;

 private:
  uint64_t read_[kEngineCount] = {};
  uint64_t write_ = 0;
  Engine write_engine_ = Engine::Render;
};

}  // namespace hardware::intel_gen6
