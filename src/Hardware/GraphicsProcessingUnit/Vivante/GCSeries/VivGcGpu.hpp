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

// One Vivante GC core as a device (GCSeries.md sections 7, 9, 10, 14 and 15): power-up and identification, its command area, MMU and kernel
// ring, the submission of command streams with their events and fences, completion from the interrupt, the hang check with its recovery and
// post-mortem dump, runtime power management, and thermal throttling.
//
//   VivGcJob job;  job.stream = words;  job.pipe = Pipe::ThreeD;            // a command stream (MMUv1: plus the offsets of its relocations)
//   uint64_t fence = 0;
//   if (gpu.submit(job, &fence) != SubmitStatus::Done) ...
//   if (gpu.wait(fence, 1'000'000) != driver::FenceStatus::Done) ...       // Failed: the core hung or faulted and was reset
//
// Events (section 14): 30 ids; each submission takes one, which its return block raises. The interrupt word can report several at once and
// in any order: the completed fence is the highest fence among the events seen, every job up to it is retired, and an event id is freed only
// when its own bit arrived (so a late bit never completes a newer job). At most kMaxJobsInFlight jobs are on the ring at once.
//
// Hang check (section 15): every kHangCheckUs while jobs are in flight, progress is the completed fence, FE_DMA_ADDRESS (moved backwards or
// by more than 16 bytes; less is the idle WAIT/LINK) and, for 3D jobs, the current primitive id (MC_PROFILE_CONFIG0.FE = CURRENT_PRIM,
// MC_PROFILE_FE_READ). Without progress, or after an MMU exception: the dump (registers, ring, the in-flight command buffers, the MMU's root
// table), the soft reset, every allocated event retired, the hardware initialisation, the guilty job (the oldest unfinished) signalled as
// failed, and the others put on the new ring again in order.
//
// Runtime power (section 15): kAutosuspendUs after the last job, with every unit but FE and MC idle, the FE is stopped, waited idle and the
// clocks gated; the next submission powers up, sets the clock divider, runs the hardware initialisation, restores the MMU and starts the
// ring (the first job re-selects its pipe). System suspend() does the same and refuses new work until resume().
//
// Who does the work: the fast interrupt routine reads (and so clears) the interrupt word, notes events and errors in atomics and signals a
// driver::DeferredWork. Its thread (or poll() where no thread could be started or no line attached) retires jobs. The hang check and the
// autosuspend run in poll(), which wait() and the submission's wait loops call; a platform may call it from a timer as well.
//
// GC355-class VG cores (PIPE_VG with FE20, section 13) have no WAIT/LINK front end: their jobs (Pipe::Vg) run on FE20 one at a time, each
// a block of its own that the FE stops at. The block is the TLB flush (GL_FLUSH_MMU = 0x1F), the user's FE20 stream (check_fe20_stream), the
// job's completion event from the pixel engine (VG21: SOURCE 0x07, older cores: FROM_PE) and END raising kVgStopEvent. The stop interrupt
// starts the next job waiting (0x500/0x504); the completion event signals the job's fence. Reset is the VG sequence (VivGcVgCore), the MMU
// the MMUv1 table registers with the linear window, and the hang check, recovery, power management and throttling are those of the other
// cores (progress is the fence and FE_DMA_ADDRESS; there is no current primitive). Such a core takes no 3D or 2D jobs.
//
// Lock order: the core's mutex (every register sequence, the ring, the job table) -> the fence timeline's mutex. The interrupt routine takes
// no lock and touches only registers and atomics.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommandArea.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFrontEnds.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRing.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::driver {
class DriverRegistry;
}

namespace hardware::viv_gc {

inline constexpr uint32_t kMaxJobsInFlight = 4;          // section 15
inline constexpr uint64_t kHangCheckUs = 500'000;        // section 15: a job gets 500 ms between progress checks
inline constexpr uint64_t kAutosuspendUs = 200'000;      // section 15: Linux's autosuspend delay
inline constexpr uint64_t kSubmitWaitUs = 10'000'000;    // how long a submission waits for an event, a ring slot or command-area space
inline constexpr uint64_t kPollIntervalUs = 1'000;
inline constexpr uint32_t kFeProgressBytes = 16;         // FE_DMA_ADDRESS moving by at most this is the idle loop, not progress

// The interrupt id of the END that closes every VG job (FE20 stopped): not given to jobs as an event on such cores.
inline constexpr uint32_t kVgStopEvent = kEventCount - 1;

struct VivGcJob {
  ArrayView<const uint32_t> stream;                 // the command stream, a whole number of 64-bit slots
  ArrayView<const uint32_t> relocation_offsets;     // MMUv1: byte offsets of the address words in `stream`, ascending (section 10)
  Pipe pipe = Pipe::ThreeD;
  // H3: performance-counter requests (section 15, 17). With any, the job is bracketed by two sync points: before the stream the FE stops,
  // module clock gating goes off and the PRE requests are sampled; after it (after its return block) the FE stops again, the POST requests
  // are sampled, gating comes back on and every request's sequence is written. The job's fence is signalled only after that. The view and
  // the result buffers must stay valid until the fence is signalled.
  ArrayView<const VivGcPerfRequest> perf;
};

enum class SubmitStatus : uint8_t {
  Done,
  Stopped,        // the core is not started, is stopping or was lost
  Suspended,      // system suspend: no new work until resume()
  BadStream,      // empty, not 64-bit aligned, too large, or (MMUv1, VG) refused by the stream check
  BadPipe,        // the core has no such pipe
  Busy,           // no event, ring slot or command-area space within kSubmitWaitUs
  PowerFailed,    // the runtime resume could not power the core up
  HardwareError,  // the MMU restore or the ring start failed
  BadPerfRequest, // a performance-counter request failed check_perf_requests (last_perf_error() says which rule)
};
const char* submit_status_name(SubmitStatus status);

// Unsupported: a VG core with FE20 that reports MMUv2 (section 13 knows the VG core with the MMUv1 table registers only); NoWaitLinkFe: a core with the multi-channel FE (MCFE) and no WAIT/LINK FE, which this
// core's ring cannot drive (its MCFE submission path is not built yet; VivGcMcfe is).
enum class StartStatus : uint8_t { Done, BadConfig, PowerFailed, NoGpu, Unsupported, ResetFailed, OutOfMemory, NoAddressSpace, NoWaitLinkFe };
const char* start_status_name(StartStatus status);

struct VivGcGpuConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  driver::IRegisterSpace* registers = nullptr;     // the core's register window
  VivGcPower* power = nullptr;                     // null: the core is taken to be powered and clocked as the firmware left it
  driver::IInterruptLines* interrupts = nullptr;   // null, or attach() refused: the core is polled
  bool has_interrupt = false;
  uint32_t interrupt = 0;
  bool interrupt_level = true;                     // section 4: one level interrupt (the devicetree's flags)
  bool interrupt_active_high = true;
  uint32_t freq_scale = 0;                         // the throttle step to start with (0..6)
  VivGcRingOptions ring_options;
  const char* name = "vivante-gc";
};

struct VivGcStatistics {
  uint64_t jobs_submitted = 0, jobs_done = 0, jobs_failed = 0;
  uint64_t hangs = 0, mmu_faults = 0, axi_errors = 0, recoveries = 0, recovery_failures = 0;
  uint64_t spurious_events = 0;
  uint64_t dumps = 0, dump_failures = 0;
  uint64_t runtime_suspends = 0, runtime_resumes = 0;
  uint64_t interrupts = 0;
  uint64_t sync_points = 0;         // sync points served (the FE restarted after the CPU work)
  uint64_t perf_failures = 0;       // a POST sync point could not be put on the ring (the job completed without its samples)
  uint64_t async_blt_events = 0;    // events of the asynchronous BLT FE (HI_BLT_INTR) seen; it has no queue of its own here yet
  uint64_t vg_starts = 0;           // VG cores: FE20 starts (one per job run, again after a recovery)
};

class VivGcGpu {
 public:
  VivGcGpu() = default;
  ~VivGcGpu() { stop(); }
  VivGcGpu(const VivGcGpu&) = delete;
  VivGcGpu& operator=(const VivGcGpu&) = delete;

  // Powers up, identifies, resets, sets the clock, initialises the hardware, builds the command area, the bad page, the address space and
  // the ring, and attaches the interrupt. The MMU restore and the ring start happen with the first job. On failure nothing is left on.
  [[nodiscard]] StartStatus start(const VivGcGpuConfig& config);
  // Fails every job in flight, stops the ring, detaches the interrupt, frees everything and powers down. Idempotent.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }

  const VivGcIdentity& identity() const { return identity_; }
  const char* status() const { return status_; }
  bool interrupt_driven() const { return line_attached_; }
  // A GC355-class VG core driven through FE20 (set by start()).
  bool vg_core() const { return vg_.get() != nullptr; }
  bool threaded() const { return work_.threaded(); }
  VivGcAddressSpace* address_space() { return space_.get(); }

  // --- jobs
  [[nodiscard]] SubmitStatus submit(const VivGcJob& job, uint64_t* fence);
  // Waits for a fence, polling meanwhile. TimedOut only if `timeout_us` passed first.
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us);
  // Completions (without a thread or line), the hang check and the autosuspend, in the caller. Safe from any thread.
  void poll();
  uint64_t completed_fence() const;
  // The newest fence a submission returned (0: none since start).
  uint64_t last_fence() const { return timeline_.last_created(); }
  uint32_t jobs_in_flight() const;

  // --- buffers in the core's address space (section 9), under the core's lock so that a submission never sees a half-made change. A
  // buffer must be idle on this core before it is unmapped. All answer NotReady when the core is not started.
  // An address this space chooses (MMUv1: the linear window unless `force_mmu` or out of its reach; MMUv2: the user range).
  [[nodiscard]] MapStatus map_buffer(uint64_t physical, uint64_t bytes, bool force_mmu, uint32_t* gpu_address);
  // MMUv2 softpin: at the address user space chose (at or above VivGcAddressSpace::kSoftpinStart).
  [[nodiscard]] MapStatus map_buffer_at(uint32_t gpu_address, uint64_t physical, uint64_t bytes);
  // Pages that are not contiguous (GEM_USERPTR), through the table: VivGcAddressSpace::map_list / map_list_at.
  [[nodiscard]] MapStatus map_page_list(ArrayView<const uint64_t> pages, bool writeable, uint32_t* gpu_address);
  [[nodiscard]] MapStatus map_page_list_at(uint32_t gpu_address, ArrayView<const uint64_t> pages, bool writeable);
  [[nodiscard]] bool unmap_buffer(uint32_t gpu_address, uint64_t bytes);
  // Counts start(): a mapping made in one session is gone after stop() (the address space went with it).
  uint64_t session() const { return __atomic_load_n(&session_, __ATOMIC_ACQUIRE); }
  // The last stream check that refused a job (MMUv1).
  StreamCheck last_stream_check() const { return last_check_; }
  // The rule the last refused performance-counter request broke.
  PerfRequestError last_perf_error() const { return last_perf_error_; }

  // --- power
  // System sleep: refuses while jobs are in flight or a unit other than FE and MC is busy; otherwise stops the FE, waits for idle and
  // powers down. While suspended, submit() answers Suspended.
  [[nodiscard]] bool suspend();
  // Powers up again (clock, hardware initialisation); the MMU and ring follow with the next job. False: the core did not come back.
  [[nodiscard]] bool resume();
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  bool runtime_suspended() const { return runtime_suspended_; }
  // Runtime power management on or off (on by default). Off: the core stays powered while started.
  void set_runtime_pm(bool enabled);

  // H2: the throttle step 0..6 (a thermal cooling device with 7 states). Cores with DYNAMIC_FREQUENCY_SCALING scale the SoC core and shader
  // clocks to base >> step; the others load HI_CLOCK_CONTROL.FSCALE_VAL = 1 << (6 - step). The idle loop's WAIT is rescaled with it. False:
  // a step above 6, or the platform refused the rates (the old step stays).
  [[nodiscard]] bool set_freq_scale(uint32_t step);
  uint32_t freq_scale() const { return freq_scale_; }
  uint32_t wait_cycles() const { return wait_cycles_; }

  // --- post-mortem
  // The dump of the last recovery (devcoredump layout, VivGcDump.hpp); empty when none was taken. Valid until the next recovery or stop().
  ConstByteView last_dump() const;
  VivGcMmuFault last_mmu_fault() const { return last_fault_; }
  VivGcAxiError last_axi_error() const { return last_axi_; }
  VivGcStatistics statistics() const;

 private:
  struct Job {
    uint64_t fence = 0;
    uint32_t event = 0;
    VivGcCommandArea::Block block;
    uint32_t words = 0;       // the copy, LINK slot included
    Pipe pipe = Pipe::ThreeD;
    ArrayView<const VivGcPerfRequest> perf;
  };
  // What an event id stands for: a job's completion; the return block of a job with performance requests (its completion is its POST sync
  // point); or one of its two sync points.
  enum class EventKind : uint8_t { Completion, Body, SyncPre, SyncPost };
  struct EventSlot {
    uint64_t fence = 0;
    EventKind kind = EventKind::Completion;
  };

  static bool on_interrupt(void* context);
  static void on_work(void* context);
  static void pump_from_area(void* context);

  // (all below: the mutex is held)
  void tear_down();
  // The kernel ring and (GC8000 r6205) the flop-reset buffers in the command area, for cores with the WAIT/LINK FE.
  [[nodiscard]] bool build_ring_locked();
  // VivGcHardware::initialize() and, on ASYNC_BLT cores, the asynchronous BLT FE's set-up (its interrupt enable, the free count).
  void initialize_hardware_locked();
  void process_locked();
  void retire_locked();
  void hang_check_locked();
  void recover_locked(bool mmu_fault);
  void take_dump_locked();
  void fail_all_locked();
  [[nodiscard]] bool power_up_locked();
  void power_down_locked();
  [[nodiscard]] bool apply_clock_locked(uint32_t step);
  [[nodiscard]] bool ensure_running_locked();
  [[nodiscard]] bool put_on_ring_locked(Job& job);
  // VG cores: the job's flush, completion event (a new one) and END written into its block; started later by vg_start_next_locked().
  [[nodiscard]] bool vg_prepare_locked(Job& job);
  // VG cores: when FE20 is stopped, starts the oldest job that has not run yet. False: FE20 refused the block (cannot happen: checked at start).
  [[nodiscard]] bool vg_start_next_locked();
  [[nodiscard]] bool runtime_suspend_locked();
  [[nodiscard]] bool units_idle_but_fe_mc();
  [[nodiscard]] Optional<uint32_t> allocate_event_locked();
  uint32_t free_events_locked() const;
  // A sync point's event arrived: the CPU work for its job (if it is still in flight), then the FE restarted after the END.
  void serve_sync_point_locked(const EventSlot& slot);
  Job* job_by_fence_locked(uint64_t fence);
  void poll_locked();
  // Drops the mutex for one poll interval (another thread may complete jobs meanwhile).
  void wait_a_moment_locked();

  // Read by the interrupt routine and written by the thread half: on a line of their own.
  struct alignas(kCacheLineSeparation) InterruptState {
    uint32_t pending_events = 0;
    uint32_t mmu_exception = 0;
    uint32_t axi_error = 0;
    uint32_t blt_events = 0;    // HI_BLT_INTR bits 30:0 (ASYNC_BLT cores)
    uint64_t count = 0;
  };
  InterruptState irq_;

  mutable kernel::Mutex mutex_;
  driver::FenceTimeline timeline_;
  driver::DeferredWork work_;

  VivGcGpuConfig config_;
  allocators::IAllocator* allocator_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  driver::IRegisterSpace* registers_ = nullptr;
  VivGcIdentity identity_;
  UniquePointer<VivGcHardware> hardware_;
  UniquePointer<VivGcAddressSpace> space_;
  UniquePointer<VivGcRing> ring_;
  VivGcCommandArea area_;
  VivGcBadPage bad_page_;
  VivGcPta pta_;
  uint32_t pta_index_ = 0;
  VivGcFlopReset flop_reset_;
  VivGcAsyncBltFe async_blt_;
  bool has_async_blt_ = false;      // (read by the interrupt routine; set before the line is attached)
  UniquePointer<VivGcVgCore> vg_;   // VG cores with FE20
  bool fe20_busy_ = false;          // FE20 was started and its stop interrupt has not arrived
  uint32_t vg_started_ = 0;         // jobs from the head that FE20 has started
  uint32_t event_pool_ = 0;         // the event ids jobs may take (VG cores: all but kVgStopEvent)
  VivGcCommandArea::Block ring_block_;
  VivGcCommandArea::Block flop_block_;
  bool has_flop_block_ = false;
  uint32_t memory_base_ = 0;

  uint64_t session_ = 0;
  bool started_ = false;
  bool stopping_ = false;
  bool powered_ = false;            // (atomic: the interrupt routine reads it)
  bool running_ = false;            // MMU restored and the FE in the ring's idle loop
  bool suspended_ = false;          // system suspend
  bool runtime_suspended_ = false;
  bool runtime_pm_ = true;
  bool lost_ = false;               // a reset failed: nothing more is accepted
  bool line_attached_ = false;
  uint32_t freq_scale_ = 0;
  uint32_t wait_cycles_ = 200;
  uint64_t flushed_generation_ = 0;
  const char* status_ = "not started";

  Job jobs_[kMaxJobsInFlight];
  uint32_t job_head_ = 0, job_count_ = 0;
  EventSlot events_[kEventCount];
  uint32_t events_used_ = 0;        // bit per event id
  uint64_t completed_ = 0;          // the highest fence whose event arrived

  uint64_t hang_check_us_ = 0;      // when the last progress check ran (or the first job went in)
  uint64_t hang_fence_ = 0;
  uint32_t hang_dma_address_ = 0;
  uint32_t hang_primitive_ = 0;
  uint64_t idle_since_us_ = 0;

  StreamCheck last_check_;
  PerfRequestError last_perf_error_ = PerfRequestError::None;
  VivGcMmuFault last_fault_;
  VivGcAxiError last_axi_;
  UniquePointer<ByteBuffer> dump_;
  VivGcStatistics statistics_;
};

// --- The registry (VivGcRegistration.cpp)

// Adds the unit's description ("vivante,gc" devicetree nodes, one instance per core) to the registry.
void register_viv_gc(driver::DriverRegistry& registry);

// Section 17 "Pipes": the cores the registry started, numbered 0..3 in the order they were bound (a core takes the lowest free number
// when it starts and gives it back when it stops). Null for a number no running core has. The pointer is valid until that core's instance
// stops; callers on other threads must not keep it past that.
inline constexpr uint32_t kMaxPipes = 4;
VivGcGpu* viv_gc_core(uint32_t pipe);

}  // namespace hardware::viv_gc
