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

// The scheduler of the direct execlist ports (docs/Hardware/Intel/XeHPG.md 10.1 to 10.4, 15.4) for the objects of 17.2: the contexts
// of user exec queues and of the kernel's own copy work run on the engines of both GTs, one context at a time per engine (10.3).
//
//  - A context (10.1) is one block of system memory bound into the GGTT: the PPHWSP and register state made from the GT's recorded
//    default image of the engine class (10.2, 17.3), its ring, the indirect-context batch and, on the copy engine of 12.55 to 12.71, the
//    per-context batch of 10.5. Its address space is the PML4 it is given.
//  - A job is a batch address with the fences it waits for. It is written into the ring (10.4: emit_job, with the sequence number the
//    job stores into the PPHWSP when it is done) only when its waits have signalled and the ring has room; until then it waits in
//    software. Its fence is a standalone IntelMemDmaFence signalled when the PPHWSP shows the sequence number (or failed after a reset).
//  - Each engine runs the runnable context of the highest priority (high, normal, low; first come first served within one), with all
//    of its ready jobs; more ready jobs of the running context go to the hardware as a lite restore (same descriptor, new tail). When a
//    context of the same or a higher priority waits and the running one has had its timeslice, it is preempted (a submission with the
//    other context: 10.3) and goes back to the end of its queue.
//  - A job that does not finish within its timeout (kJobTimeoutUs) hangs the engine: the engine is reset (15.4, through the device),
//    the hung context is banned (its jobs fail, it takes no more), and the other contexts the reset took are resubmitted from their
//    first unfinished job (innocent: their jobs run again from the start).
//  - Destroying a context stops it: its queued jobs fail; if it is on the hardware an idle context (10.3: two MI_NOOPs, software ID 0)
//    preempts it and the memory goes back once it has switched out.
//
// Progress is made by process(): the context status buffer of every engine (10.3.4 of MemoryAndSubmission.md), the sequence numbers,
// the waits, the timeouts, and new submissions. It runs from the device's interrupt thread half (on_interrupt), from the scheduler's
// own thread (start_worker: every kTickUs and at each submission) and from tests. Thread-safe: one kernel::Mutex for everything, never
// held while a fence is waited for.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSubmission.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_xehpg {

class IntelXeHpgDevice;

inline constexpr uint64_t kJobTimeoutUs = 5'000'000;        // a job that runs longer hangs its engine (status file: the choice)
inline constexpr uint64_t kDefaultTimesliceUs = 1'000;      // XeDeviceConfig::timeslice_default_us
inline constexpr uint64_t kTickUs = 1'000;                  // the worker's period
inline constexpr uint32_t kContextRingBytes = 64 * 1024;    // a power of two number of pages (10.1)

enum class XeHpgPriority : uint8_t { Low = 0, Normal = 1, High = 2 };
// What a hang does to its guilty context (15.4). Always: banned (xe; i915 contexts that are not recoverable). Never: only the guilty
// job fails and the context goes on after it (i915 non-bannable contexts). Repeated: like Never, unless its previous guilty hang was less
// than XeHpgContextDesc::fast_hang_us before (i915 bannable, recoverable contexts).
enum class XeHpgBanPolicy : uint8_t { Always, Never, Repeated };
inline constexpr uint32_t kPriorityLevels = 3;

struct XeHpgContextDesc {
  GtKind gt = GtKind::Primary;
  intel_mem::EngineClass engine_class = intel_mem::EngineClass::Render;
  uint32_t instance = 0;
  uint64_t pml4 = 0;              // DMA address of the address space's PML4 (4 KiB aligned, not 0)
  uint64_t scratch_va = 0;        // a writable 4 KiB page of that address space for the copy engine's restore blit (10.5)
  XeHpgPriority priority = XeHpgPriority::Normal;
  uint64_t timeslice_us = 0;      // 0: kDefaultTimesliceUs
  uint64_t job_timeout_us = 0;    // 0: kJobTimeoutUs (kNoJobTimeout: never, for long-running queues)
  // The xe hang-replay state (DRM_XE_EXEC_QUEUE_SET_HANG_REPLAY_STATE): bytes that replace the start of the recorded default image
  // after its status page (at most hang_replay_bytes(class); what lies past the image is ignored). The ring, the address space, the
  // restore-time batches and the other registers the driver owns are set over it as for any context. Empty: the default image.
  ConstByteView replay;
  XeHpgBanPolicy ban = XeHpgBanPolicy::Always;
  uint64_t fast_hang_us = 0;      // Repeated
};

inline constexpr uint64_t kNoJobTimeout = ~uint64_t{0};

// The size of the hang-replay state of a context of `engine_class` on this family: the engine context image after the status page as
// the xe interface counts it for graphics versions below 20 (13 pages for render and compute, 1 for the other classes).
uint64_t hang_replay_bytes(intel_mem::EngineClass engine_class);

struct XeHpgJobDesc {
  uint64_t batch = 0;             // dword aligned, below 2^48
  bool ppgtt = true;              // false: a GGTT batch (kernel work only)
  bool tlb_invalidate = false;    // the address space changed since the context's last job
  bool user_fence = false;        // 10.4 step 10
  uint64_t user_fence_address = 0;
  uint64_t user_fence_value = 0;
  ArrayView<const SharedPointer<intel_mem::IntelMemDmaFence>> waits;
  // Not null: one fence the job waits for besides `waits` (an array the caller merged beforehand: taken without allocating).
  SharedPointer<intel_mem::IntelMemDmaFence> wait;
  // Uses a slot reserve_job() made: with a caller fence and no `waits`, the submission cannot fail for want of memory.
  bool reserved = false;
  // Not empty: the job's own commands in place of the batch start (XeHpgJob::payload, at most kMaxJobPayloadDwords); `batch` unused.
  ArrayView<const uint32_t> payload;
  // Not null: an unsignalled standalone fence the caller made, which the job signals (and `*fence` returns); null: a new one.
  SharedPointer<intel_mem::IntelMemDmaFence> fence;
};

struct XeHpgContextState {
  uint32_t jobs_in_flight = 0;    // queued, on the hardware, not yet signalled
  bool banned = false;            // it hung its engine: it takes no more jobs
  bool reset = false;             // an engine reset took it (guilty or innocent)
  uint32_t engine = 0;            // index into the scheduler's engines
  uint32_t guilty = 0;            // hangs it caused
  uint32_t innocent = 0;          // engine resets it was caught in without causing them
};

class XeHpgScheduler {
 public:
  XeHpgScheduler(IntelXeHpgDevice& device, allocators::IAllocator& allocator, driver::ITimeSource& time);
  ~XeHpgScheduler();
  XeHpgScheduler(const XeHpgScheduler&) = delete;
  XeHpgScheduler& operator=(const XeHpgScheduler&) = delete;

  // One port per engine of both GTs (the GSC engine excepted: it runs only the GSC firmware's commands, 13), on the engine's global
  // status page with the CSB pointers reset, and its idle context. NotReady unless the device runs and has recorded its default contexts.
  [[nodiscard]] XeHpgStatus start();
  // Every job fails, the engines are idled, every context is freed. Safe in any state.
  void stop();
  // The worker thread (process() every kTickUs and after each submission). False without threads (process() must then be called).
  [[nodiscard]] bool start_worker();
  void stop_worker();

  // A context on the engine `desc` names. BadArgument for an engine the device does not have, the GSC engine, a missing PML4; NotReady
  // before start(); OutOfMemory / NoSpace (GGTT) otherwise. `*id` is never 0.
  [[nodiscard]] XeHpgStatus create_context(const XeHpgContextDesc& desc, uint32_t* id);
  // Stops the context (see above). Unknown ids are ignored.
  void destroy_context(uint32_t id);
  [[nodiscard]] XeHpgStatus set_priority(uint32_t id, XeHpgPriority priority);
  // Queues a job. BadArgument for a bad batch address or an unknown context; Busy (ECANCELED for the caller) for a banned context;
  // OutOfMemory. `*fence` signals when the job is done (failed when a reset abandoned it).
  [[nodiscard]] XeHpgStatus submit(uint32_t id, const XeHpgJobDesc& job, SharedPointer<intel_mem::IntelMemDmaFence>* fence);
  // Room for one more job of the context, kept until a submit with `reserved` uses it or release_job() gives it back: a caller whose own
  // interface cannot fail at the point of submission (the i915 request, 17.2) takes the memory first. BadArgument for an unknown context.
  [[nodiscard]] XeHpgStatus reserve_job(uint32_t id);
  void release_job(uint32_t id);
  // False for an unknown context.
  [[nodiscard]] bool context_state(uint32_t id, XeHpgContextState* out);
  // Retires what has completed, then the ring bytes left for jobs that are not written yet (the ring's free bytes less what the queued,
  // unwritten jobs will take) and the oldest job not done (null: none). False for an unknown context.
  [[nodiscard]] bool ring_state(uint32_t id, uint32_t* free, SharedPointer<intel_mem::IntelMemDmaFence>* oldest);
  // The first out.size() bytes of the context's image (PPHWSP first), for tests and error captures. False for an unknown context or more
  // bytes than the image has.
  [[nodiscard]] bool read_image(uint32_t id, ByteView out);

  // See above. Also from the device's interrupt thread half.
  void process();
  // True when no job is queued or running anywhere.
  bool idle();
  // Engine resets the scheduler made (hangs).
  uint32_t hangs() const { return __atomic_load_n(&hangs_, __ATOMIC_RELAXED); }
  uint32_t engine_count() const { return engine_count_; }

  // The engine index of (gt, class, instance), or false.
  [[nodiscard]] bool engine_index(GtKind gt, intel_mem::EngineClass engine_class, uint32_t instance, uint32_t* index) const;
  // The i915 / xe user engine class of a hardware class (17.2: 0 render, 1 copy, 2 video, 3 video enhance, 4 compute).
  static uint16_t user_class(intel_mem::EngineClass engine_class);

 private:
  struct Job {
    uint64_t batch = 0;
    bool ppgtt = true;
    bool tlb_invalidate = false;
    bool user_fence = false;
    uint64_t user_fence_address = 0, user_fence_value = 0;
    uint32_t payload[kMaxJobPayloadDwords] = {};
    uint32_t payload_count = 0;
    uint32_t sequence = 0;
    uint32_t ring_start = 0, ring_end = 0;   // where it was written (when written)
    bool written = false;
    uint64_t started_us = 0;                 // when it was first on the hardware
    SharedPointer<intel_mem::IntelMemDmaFence> fence;
    SharedPointer<intel_mem::IntelMemDmaFence> wait;   // the merge of its waits (null: none)
  };
  struct Context {
    explicit Context(allocators::IAllocator& a, const intel_mem::IntelMemDevice& device) : logical(device), jobs(a) {}
    uint32_t id = 0;
    uint32_t engine = 0;
    XeHpgPriority priority = XeHpgPriority::Normal;
    uint64_t timeslice_us = kDefaultTimesliceUs, job_timeout_us = kJobTimeoutUs;
    driver::DmaBuffer memory;
    uint64_t ggtt = 0;                       // the GGTT range of `memory`
    uint64_t image_ggtt = 0;
    ArrayView<uint32_t> image, ring;
    intel_mem::IntelMemLogicalContext logical;
    List<Job> jobs;                          // in order: written ones first
    uint32_t next_sequence = 1;
    uint32_t reserved = 0;                   // job slots reserve_job() holds
    uint32_t tail = 0;                       // the ring's write position
    uint32_t software_id = 0;                // of its current stay on the hardware
    bool queued = false;                     // runnable and waiting for its engine
    uint64_t ticket = 0;                     // when it was queued (first come first served within a priority)
    bool on_hardware = false;                // submitted and not switched out
    bool banned = false, reset = false, dead = false;
    XeHpgBanPolicy ban = XeHpgBanPolicy::Always;
    uint64_t fast_hang_us = 0;
    uint64_t last_guilty_us = 0;             // its previous guilty hang (0: none)
    uint32_t guilty = 0, innocent = 0;
    bool force_restore = false;
  };
  struct Engine {
    const XeHpgEngine* engine = nullptr;
    GtKind gt = GtKind::Primary;
    UniquePointer<intel_mem::IntelMemExeclistEngine> port;
    uint32_t running = 0;                    // the context on the hardware (0: none)
    uint32_t pending = 0;                    // submitted, not yet promoted
    bool idle_pending = false;               // the idle context was submitted to preempt a dying context
    uint64_t slice_started_us = 0;
    driver::DmaBuffer idle_memory;
    uint64_t idle_ggtt = 0;
    uint64_t idle_descriptor = 0;
  };
  static constexpr uint32_t kIdleTag = 0xFFFFFFFFu;

  [[nodiscard]] XeHpgStatus make_engine(GtKind gt, uint32_t index);
  [[nodiscard]] XeHpgStatus make_idle(Engine& e);
  Context* find(uint32_t id);
  void enqueue(Context& c);
  void dequeue(Context& c);
  // The queued context of engine `index` with a job it can run, of priority `minimum` or higher: highest priority, then oldest ticket.
  Context* next_runnable(uint32_t index, uint32_t minimum);
  bool ready(const Job& j) const;
  [[nodiscard]] bool write_jobs(Context& c);
  [[nodiscard]] XeHpgStatus submit_context(Engine& e, Context& c);
  void complete(Context& c);
  void kick(uint32_t index);
  void handle_events(uint32_t index);
  void check_timeout(uint32_t index);
  void hang(uint32_t index);
  void fail_jobs(Context& c, bool written_too);
  void release(Context& c);
  void free_dead();
  uint32_t ring_free(const Context& c) const;

  IntelXeHpgDevice& device_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  bool started_ = false;
  Engine engines_[2 * kMaxEngines];
  uint32_t engine_count_ = 0;
  Dictionary<uint32_t, SharedPointer<Context>> contexts_;
  uint64_t next_ticket_ = 0;
  uint32_t next_id_ = 0;
  uint32_t hangs_ = 0;
  // The worker: woken by every submission and at least every kTickUs.
  kernel::Thread* worker_ = nullptr;
  kernel::Event wake_{true};
  bool stopping_ = false;
  static void worker_main(void* context);
};

}  // namespace hardware::intel_xehpg
