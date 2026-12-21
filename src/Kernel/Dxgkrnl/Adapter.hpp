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

// One graphics adapter as the kernel sees it (WDDM's DXGADAPTER with its VidMm and VidSch): the device below it, its video memory manager, its contexts and the
// scheduler that runs their queues.
//
// Scheduling: each context has an in-order queue of submissions (command streams, fence signals and waits, presents). pump() runs queue heads until every queue is
// empty or its head waits for a fence nobody has signalled. Which head goes next is the GPU scheduler's choice (docs/GpuScheduling.md): a context is an entity of its
// process there, the GPU's time is shared between the processes by class and weight on the time their work took, and inside a process the context of the highest
// priority goes first. The scheduler is the device's when the device has one (graphics::ScheduledDevice: the same accounts then cover the desktop, OpenGL and
// everything else that draws on the device), else one of the adapter's own. A submission that fails (the device refuses it, memory runs out) loses its context: the
// rest of its queue is dropped, except fence signals, which still happen so that nobody waits for them forever.
#pragma once
#include "GpuScheduler/GpuScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Kernel/Dxgkrnl/DxgObjects.hpp"

namespace dxgk {

struct AdapterConfig {
  const char* name = nullptr;                 // default: the device's
  Luid luid;                                  // zero: the kernel gives one
  uint64_t local_memory_budget = 256ull << 20;   // bytes of device objects that may be resident
  uint64_t system_memory_limit = 1ull << 30;     // bytes of system-memory backing
  hardware::IGraphicsProcessingUnit* display = nullptr;   // the screen this adapter drives (mode setting); optional
};

// Who takes a copy of what is presented to the display (screen sharing: PipeWire's screen source sees a program that presents straight to the
// screen, as the desktop's frames do not hold it). Called with the kernel's lock held, right after a present showed the image: it must be quick and
// must not call into the kernel.
class IPresentTap {
 public:
  // Whether it wants this frame (width x height pixels): a buffer for it, at least width * height (empty: not this one).
  virtual ArrayView<uint32_t> present_wanted(uint32_t width, uint32_t height) = 0;
  // The frame is in that buffer (0xAARRGGBB, row after row); 0 x 0 when it could not be read. Follows every present_wanted() that gave a buffer.
  virtual void present_read(uint32_t width, uint32_t height) = 0;

 protected:
  ~IPresentTap() = default;
};

// For finding out why a program draws nothing: a command stream the validator refuses is dropped whole, and the program is not told. A function
// set here is called with the command (CommandStream.hpp's Op) the stream was refused at, the status, how many commands came before it, and - for a
// draw - the line of Adapter.cpp that refused it (0: not known).
using StreamTrace = void (*)(uint32_t op, uint32_t status, uint32_t commands_before, uint32_t line);
// A shader or graphics pipeline the adapter refuses (create_shader, create_pipeline): its status and the line of Adapter.cpp that refused it, for the log.
using PipelineTrace = void (*)(uint32_t status, uint32_t line);
void set_pipeline_trace(PipelineTrace trace);
// A draw or dispatch left out because the texture of unit `unit` is not of the kind its shader declares (graphics::TextureKind numbers; `layers` of the image).
using TextureKindTrace = void (*)(uint32_t unit, uint32_t declared, uint32_t bound, uint32_t layers);
void set_texture_kind_trace(TextureKindTrace trace);
void set_stream_trace(StreamTrace trace);
// How many times a draw or dispatch being run looked through its root arguments' tables to bind what they name (a draw that follows one with the same
// pipeline and tables takes the bindings as they are, and does not count). For tests and measurements.
uint64_t root_argument_walks();
// Who ran the queued work, counted since boot: pieces (a slice of a stream, a present, a fence signal or wait) run in all, those of them a caller ran itself
// because it needed an allocation that queued work used (a lock, a buffer write or read: Adapter::pump_for), how many such calls found the allocation in use, and
// how long those callers spent on it; and the streams and buffer writes programs handed over without the kernel's lock (Kernel::render), with those of them
// that were refused when their turn came (a stream that was not valid, a write to a buffer that was not there or still in use). For tests and measurements.
struct WorkCounts {
  uint64_t pieces = 0;
  uint64_t pieces_by_callers = 0;
  uint64_t calls_that_waited = 0;
  uint64_t caller_ns = 0;
  uint64_t handed_over = 0;
  uint64_t handed_over_refused = 0;
  uint64_t buffer_write_calls = 0;      // (WriteBuffers escapes: the buffers' new bytes a program sends before its lists)
  uint64_t buffer_writes = 0;           // (the buffers in them)
  uint64_t buffer_write_bytes = 0;
};
WorkCounts work_counts();
void count_handed_over(bool refused);
void count_buffer_writes(uint64_t buffers, uint64_t bytes);
// The GPU scheduler's clock as the adapters read it (nanoseconds; nullptr: the time stamp counter's, gpusched::clock_ns). For tests, which give work a made-up cost.
void set_scheduler_clock(uint64_t (*clock_ns)());
// How long a command stream runs before it lets others in when others are waiting - it stops between two passes, and goes on when the scheduler picks its
// context again (4 ms by default). `always`: at every place it can stop, waiting or not (tests: every stream then runs in as many slices as it has places).
void set_stream_slicing(uint64_t slice_ns, bool always);

class Adapter {
 public:
  static constexpr uint32_t kMaxQueuedSubmissions = 4096;
  static constexpr uint64_t kMaxQueuedBytes = 64ull << 20;

  Adapter(allocators::IAllocator& allocator, graphics::IGraphicsDevice& device, const AdapterConfig& config, uint32_t index, Luid luid);
  ~Adapter();
  Adapter(const Adapter&) = delete;
  Adapter& operator=(const Adapter&) = delete;

  uint32_t index() const { return index_; }
  Luid luid() const { return luid_; }
  const AdapterCaps& caps() const { return caps_; }
  VidMm& vidmm() { return vidmm_; }
  graphics::IGraphicsDevice& device() { return device_; }
  // The GPU's timestamp clock was interrupted (reset, power transition, frequency change): the next TimestampDisjoint query on this adapter says 1.
  void interrupt_clock() { device_.interrupt_clock(); }
  hardware::IGraphicsProcessingUnit* display() { return display_; }
  allocators::IAllocator& allocator() { return allocator_; }
  // (Kernel::make_default_adapter: where the adapter now stands in the machine's list, and the screen it drives, when no process has the kernel open)
  void set_index(uint32_t index) { index_ = index; }
  void set_display(hardware::IGraphicsProcessingUnit* display) { display_ = display; }

  // --- Shaders and pipelines. kNotSupported when the device has no way to run the shader; kInvalidParameter for bad input.
  NtStatus create_shader(const ShaderDesc& desc, SharedPointer<ShaderObject>* out);
  NtStatus create_compute_pipeline(const SharedPointer<ShaderObject>& shader, SharedPointer<PipelineObject>* out);
  NtStatus create_pipeline(const PipelineDesc& desc, const SharedPointer<ShaderObject>& vertex, const SharedPointer<ShaderObject>& fragment, SharedPointer<PipelineObject>* out,
                         const SharedPointer<ShaderObject>& geometry = SharedPointer<ShaderObject>(), const SharedPointer<ShaderObject>& hull = SharedPointer<ShaderObject>(),
                         const SharedPointer<ShaderObject>& domain = SharedPointer<ShaderObject>());

  // --- Contexts and their queues.
  // `owner`: the process the context's work is charged to.
  NtStatus create_context(const SharedPointer<DeviceObject>& device, ContextPriority priority, SharedPointer<ContextObject>* out, ProcessId owner = 0,
                          ClientHint hint = ClientHint::None, uint32_t gl_token = 0);
  // Drops the context from the scheduler. What it has queued is dropped (fence signals are still carried out).
  void destroy_context(const SharedPointer<ContextObject>& context);

  // Checks a command stream against its allocation list and pipelines and queues it. Nothing is queued when it is not valid (kInvalidParameter).
  NtStatus queue_render(ContextObject& context, ConstByteView commands, ArrayView<const SharedPointer<Allocation>> allocations, IPipelineLookup& pipelines);
  // The same for a stream that was copied already: `stream` holds the commands and nothing else yet.
  NtStatus queue_render(ContextObject& context, UniquePointer<Submission> stream, ArrayView<const SharedPointer<Allocation>> allocations, IPipelineLookup& pipelines);
  // Would a stream of `bytes` fit in the context's queue now (false: queue_render says kGraphicsTryAgainLater)?
  bool queue_room(const ContextObject& context, uint64_t bytes) const;
  NtStatus queue_signal(ContextObject& context, const SharedPointer<SyncObject>& sync, uint64_t value);
  NtStatus queue_wait(ContextObject& context, const SharedPointer<SyncObject>& sync, uint64_t value);
  // A GL command stream queued on an OpenGL context: the dxg-worker runs it as one submission of the context (IGlSubmitter).
  NtStatus queue_gl(ContextObject& context, ConstByteView words, uint64_t kept_base, ConstByteView kept);
  NtStatus queue_present(ContextObject& context, const PresentArgs& args, const SharedPointer<Allocation>& source, const SharedPointer<Allocation>& destination);

  // Runs what can run. True if anything did.
  bool pump();
  // Runs one submission that can run (the scheduler's pick). True if one did. `held`: work that can run was left for now - its hardware queue is full (hardware
  // scheduling), or it is Idle work waiting for the other processes to stay quiet - try again shortly. `urgent`: somebody is waiting for the work, so Idle
  // work is not left waiting.
  bool pump_one(bool* held = nullptr, bool urgent = false);
  // Runs submissions, in the scheduler's order, until none in any queue names `a` (a lock of it can go ahead) or none can run. The work of other processes that
  // the scheduler puts first is run on the way; what comes after is left queued.
  bool pump_for(const Allocation& a);   // (true: it ran something)
  // The context whose queue alone holds work that uses `a` (nullptr: none does, or several do).
  ContextObject* sole_user(const Allocation& a) const;
  // A write of `bytes` into the buffer `a` at `offset`, in its turn after the context's queued work (which is what uses `a`): the program need not wait for
  // that work, and its later streams on the context see the bytes. kGraphicsTryAgainLater when the queue is full.
  // (`owner`: the buffer `bytes` lie in, kept by the queued write instead of a copy of them)
  NtStatus queue_write(ContextObject& context, const SharedPointer<Allocation>& a, uint64_t offset, ConstByteView bytes, const SharedPointer<ByteBuffer>* owner = nullptr);
  // The GPU scheduler this adapter's contexts are entities of.
  gpusched::IScheduler& scheduler() { return *scheduler_; }
  // A context's two priorities, -7 .. 7 (gpusched's entity): `in_process` orders its process's contexts (D3DKMTSetContextInProcessSchedulingPriority); the other
  // is its weight against other processes' work (D3DKMTSetContextSchedulingPriority).
  void set_context_priority(ContextObject& context, int32_t priority, bool in_process);
  int32_t context_priority(const ContextObject& context, bool in_process) const;
  // A realtime context's work goes before every other process's (gpusched's realtime entity).
  void set_context_realtime(ContextObject& context, bool realtime);
  // The scheduler of the kernel's lock (SchedulerLock.hpp): told which processes have realtime contexts, whose calls go through the lock first.
  void set_lock_scheduler(gpusched::IScheduler* scheduler) { lock_scheduler_ = scheduler; }
  bool context_realtime(const ContextObject& context) const { return context.entity && scheduler_->entity_realtime(context.entity); }
  // Is the allocation named by a submission waiting in some queue?
  bool allocation_in_use(const Allocation& a) const;
  // The same for a descriptor heap, which the streams that set it read when they run: the context whose queue alone holds such streams (or descriptor writes
  // queued behind them); whether any does; running them now; and a submission of descriptors - `batch`, its `descriptors` filled - into the context's queue
  // behind them (kGraphicsTryAgainLater when it is full, kDeviceRemoved when the context is lost).
  ContextObject* sole_heap_user(const DescriptorHeapObject& heap) const;
  bool heap_in_use(const DescriptorHeapObject& heap) const;
  bool pump_for_heap(const DescriptorHeapObject& heap);
  UniquePointer<Submission> new_descriptor_batch();
  // (`batch` is taken only when it is queued)
  NtStatus queue_descriptors(ContextObject& context, const SharedPointer<DescriptorHeapObject>& heap, UniquePointer<Submission>& batch);
  bool context_idle(const ContextObject& context) const { return context.queue.count() == 0; }
  // Query results a stream left to be counted later (its last command buffer's, which the device did not wait for): those that write `a` - and every one before them,
  // in order - are counted and written now. Before the CPU or a later stream touches `a` (Allocation::results_pending).
  void complete_pending_results(const Allocation& a, uint64_t offset = 0, uint64_t bytes = ~uint64_t{0});   // (only the records that write those bytes of it, and those before)
  // Who can tell that somebody is waiting for the adapter's owner to let go between two slices of a stream (the kernel: a thread stands at its lock). Asked
  // while a stream runs, at the places where it can stop.
  void set_yield_hint(bool (*hint)(void* context), void* context) {
    yield_hint_ = hint;
    yield_context_ = context;
  }
  // (Kernel::set_present_tap)
  void set_present_tap(IPresentTap* tap) { __atomic_store_n(&present_tap_, tap, __ATOMIC_RELEASE); }

 private:
  class StreamRunner;
  friend class StreamRunner;
  // The lowest and highest index of a run of an index buffer (StreamRunner::draw's check that every vertex an indexed draw can reach lies in the vertex buffers),
  // kept for the next draw of the same run of the same contents (Allocation::id and version): a scene draws the same meshes frame after frame, and scanning their
  // indices again each time was a tenth of the kernel's work. A strip's cut value names no vertex and is not counted. `any`: some index was. Under the kernel's lock.
  struct IndexRange {
    uint64_t allocation = 0, version = 0, offset = 0;
    uint32_t count = 0, low = 0, high = 0;
    uint8_t index_bytes = 0, cut = 0;   // (cut: 0 for a list, else the strip cut + 1)
    bool any = false, valid = false;
  };
  static constexpr uint32_t kIndexRanges = 1024;   // (a power of two)
  IndexRange index_ranges_[kIndexRanges];
  IndexRange& index_range_slot(uint64_t allocation, uint64_t offset, uint32_t count) {
    uint64_t h = allocation * 0x9E3779B97F4A7C15ull ^ (offset + 0x632BE59BD9B4E019ull) * 0xBF58476D1CE4E5B9ull ^ count;
    h ^= h >> 31;
    return index_ranges_[h & (kIndexRanges - 1)];
  }
  NtStatus queue(ContextObject& context, UniquePointer<Submission> submission);
  bool runnable(const ContextObject& context) const;
  void run_head(ContextObject& context);
  void fault(ContextObject& context, NtStatus why);
  // Streams in the middle of being run (StreamRunner::step): a long one runs in slices, and stays at the head of its context's queue between them.
  struct RunningStream;
  NtStatus run_stream(ContextObject& context, bool* more);
  void drop_running(const ContextObject& context);
  // Is the slice of the stream being run over? (Others are waiting and it has run for the slice's time: set_stream_slicing.)
  bool slice_over();
  NtStatus execute_present(Submission& s);
  void execute_write(Submission& s);
  void execute_descriptors(Submission& s);
  // A query of a stream (StreamRunner), the copies out of query results that wait for the results (StreamRunner::copy_buffer), and the results of a stream's last command
  // buffer that are counted when something needs them (complete_pending_results).
  struct StreamQuery;
  struct DeferredCopy;
  struct PendingResults;
  static bool collect_segments(graphics::ICommandBuffer& cb, ArrayView<StreamQuery> queries);
  static bool store_query_results(VidMm& mm, ArrayView<StreamQuery> queries);
  static bool apply_deferred_copies(VidMm& mm, ArrayView<const DeferredCopy> copies);
  void complete_pending(uint64_t count);   // (the first `count` records)
  void finish_pending(PendingResults& record);
  static constexpr uint64_t kMaxPendingResults = 32;
  void keep_pending(UniquePointer<PendingResults> record);

  allocators::IAllocator& allocator_;
  graphics::IGraphicsDevice& device_;
  hardware::IGraphicsProcessingUnit* display_;
  uint32_t index_;
  Luid luid_;
  AdapterCaps caps_;
  VidMm vidmm_;                                      // (declared before the contexts: the allocations the queues hold go first)
  List<SharedPointer<ContextObject>> contexts_;
  gpusched::Scheduler<gpusched::NoLock> own_scheduler_;   // (used when the device has none: under the kernel's lock)
  gpusched::IScheduler* scheduler_ = nullptr;
  uint32_t hardware_queue_ = 0;                      // own scheduler in hardware mode: the queue of the context being run (StreamRunner's submits go on it)
  List<UniquePointer<RunningStream>> running_;
  uint64_t slice_start_ns_ = 0;                      // (the slice being run: when it began, and whether another context had work then)
  bool slice_others_ = false;
  gpusched::IScheduler* lock_scheduler_ = nullptr;   // (set_lock_scheduler)
  bool (*yield_hint_)(void*) = nullptr;              // (set_yield_hint)
  void* yield_context_ = nullptr;
  IPresentTap* present_tap_ = nullptr;
  List<UniquePointer<PendingResults>> pending_results_;   // (in the order their streams ran)
};

}  // namespace dxgk
