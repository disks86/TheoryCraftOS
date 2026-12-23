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

// A Mali Utgard GPU as one device (docs/Hardware/Arm/MaliUtgard.md 7, 9, 10.1, 10.5, 10.6, 10.8, 14, 15.1 and 15.3): bring-up, the address spaces and
// memory jobs use, a queue of jobs per pipe (one GP job and one PP job at a time, 6), PP jobs that wait for the GP job of their frame, the fast interrupt
// routines of every line, completion through driver::DeferredWork or polling, the job timeout with recovery, and power that follows the work.
//
//   MaliUtgardDevice device;
//   if (device.start(config) != MaliUtgardDevice::StartError::None) ...      // 7: resources, PMU, discovery, versions, every unit
//   UniquePointer<MaliUtgardAddressSpace> space;
//   if (!device.create_address_space(&space)) ...                            // (Mali-450/470: with the DLBU page, 9.4)
//   MaliUtgardBuffer lists;  if (!device.create_buffer(*space, bytes, &lists)) ...
//   MaliUtgardHeap heap;     if (!device.create_heap(*space, 16 << 20, &heap)) ...
//   GpSubmit gp;  gp.job = {...};  gp.space = space.get();  gp.heap = &heap;
//   MaliUtgardJobHandle frame;  if (device.submit_gp(gp, &frame) != SubmitError::None) ...
//   PpSubmit pp;  ...;  pp.after_gp = frame.fence;                           // the PP job reads the PLB the GP job writes (10.1)
//   MaliUtgardJobHandle render;  (void)device.submit_pp(pp, &render);
//   if (device.wait(render, 1'000'000) != driver::FenceStatus::Done) ...      // Failed: an error, a fault, a timeout, a failed GP job
//
// Each job (10.1): its dependency, a flush of every L2 cache the pipe uses, the pipe's MMUs switched to the job's address space (ZAP_CACHE alone when the
// space is already loaded), the start, a timeout (10 s). A job that ends well starts an asynchronous soft reset waited for before the next job. A GP
// job whose PLBU runs out of heap gets more of a growable heap (10.5). A failed job is not soft reset: the pipe goes through the recovery of 15.3
// (the vendor's gentler fault-flush sequence after an MMU fault, or Linux's), and its fence is signalled as failed. A job that times out is run again
// up to `hang_limit` times. When both pipes have been idle for 200 ms the GPU is powered down (15.1), and powered up with the next job.
//
// Who does the work: the fast routines (registers and atomics only) note what happened and signal one DeferredWork, whose thread services both pipes
// under the device's mutex. A housekeeping thread calls poll() every 10 ms for the timeouts and the idle power-down. Where no thread can be started or
// a line could not be attached, poll() calls the routines itself, and wait() calls poll() while it waits.
//
// Lock order: the device's mutex (every register sequence, both queues, power) -> an address space's mutex, a fence timeline's mutex, the resource
// control's own lock. The fast routines take no lock; power-down waits until no routine is inside the device before the domains go off.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardBroadcast.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGp.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardL2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPp.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardResources.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::mali_utgard {

inline constexpr uint64_t kDefaultJobTimeoutUs = 10'000'000;   // Linux `sched_timeout_ms` (15.3)
inline constexpr uint64_t kAutosuspendUs = 200'000;            // 15.1
inline constexpr uint64_t kHousekeepingUs = 10'000;
inline constexpr uint32_t kJobQueueDepth = 16;                 // jobs waiting or running on one pipe
inline constexpr uint32_t kRememberedFailures = 16;            // per pipe, for failure()
inline constexpr uint32_t kRememberedCounters = 16;            // per pipe, for job_counters()

enum class Pipe : uint8_t { Gp = 0, Pp = 1 };

struct MaliUtgardJobHandle {
  Pipe pipe = Pipe::Gp;
  uint64_t fence = 0;   // on that pipe's timeline; 0: no job
};

struct GpSubmit {
  GpJob job;                                // the six job words (10.2); with a heap, heap_start/heap_end are taken from it
  MaliUtgardAddressSpace* space = nullptr;  // made by create_address_space()
  MaliUtgardHeap* heap = nullptr;           // a growable tile heap, or null: the fixed heap of `job`
};

struct PpSubmit {
  PpFrame frame;                            // frame words 0 and 12 are filled in per PP
  MaliUtgardAddressSpace* space = nullptr;
  uint32_t pp_count = 0;                    // the job runs on the first pp_count present PPs (17: num_pp)
  uint32_t tile_lists[kMaxPp] = {};         // the tile stream of the k-th of those PPs (without the DLBU)
  uint32_t stacks[kMaxPp] = {};             // the fragment stack of the k-th of those PPs
  bool use_dlbu = false;                    // Mali-450/470: the DLBU hands out the tiles; frame word 0 is the DLBU page (10.6)
  DlbuJob dlbu;
  uint64_t after_gp = 0;                    // a GP fence this job waits for (0: none); a failed GP job fails this one too
};

enum class SubmitError : uint8_t {
  None,
  Stopped,        // not started, stopping or suspended
  DeviceLost,     // the pipe could not be reset after a failure and takes no more jobs
  BadJob,         // a job the hardware cannot run (empty lists, start after end, too many PPs, DLBU on Mali-400, a misaligned DLBU PLB, a foreign heap)
  NoAddressSpace, // the space is not one of this device's or not ready
  QueueFull,      // kJobQueueDepth jobs already wait on the pipe
};
const char* submit_error_name(SubmitError error);

// Why a job failed (failure()).
enum class JobFailure : uint8_t {
  None,
  ProcessorError,   // an error bit of the GP or a PP (14)
  MmuFault,         // a page fault or a read bus error of an MMU of the pipe
  HeapExhausted,    // the PLBU ran out of heap and the heap could not grow (fixed, fully backed, or no memory)
  Timeout,          // ran out of time more than hang_limit times
  StartFailed,      // a soft reset, an L2 flush or an MMU switch timed out before the start
  Dependency,       // its GP job failed
  PowerFailed,      // the GPU could not be powered up for it
  Stopped,          // the device stopped (or the pipe was lost) before it ran
};
const char* job_failure_name(JobFailure failure);

struct MaliUtgardStatistics {
  uint64_t jobs_done[2] = {}, jobs_failed[2] = {};
  uint64_t timeouts = 0, resubmissions = 0, recoveries = 0, failed_recoveries = 0;
  uint64_t heap_growths = 0, mmu_faults = 0;
  uint64_t power_ups = 0, power_downs = 0, power_up_failures = 0;
  uint64_t pmu_timeouts = 0;   // a PMU power-down that did not report completion (the domains are taken to be off anyway)
  uint64_t busy_us[2] = {};
  uint64_t gpu_busy_us = 0;    // either pipe running (what the frequency governor measures, 15.2)
};

// The performance counters of one job that ran with counters selected (5.1, 5.2): the job's count of each event.
struct JobCounterValues {
  uint64_t fence = 0;
  CounterPair events;           // GP job: the GP events; PP job: the PP events
  uint32_t value[2] = {};       // GP: the GP's counters; PP: the sum over the job's PPs
  uint32_t pp_mask = 0;         // PP job: the PPs it ran on
  uint32_t per_pp[kMaxPp][2] = {};
};

// The free-running L2 counters (5.4), summed since set_counters() selected their events.
struct L2CounterTotals {
  CounterPair events;
  uint32_t l2_mask = 0;
  uint64_t value[kMaxL2][2] = {};
};

class MaliUtgardDevice final : public IMaliUtgardMemory {
 public:
  enum class Recovery : uint8_t { Vendor, Linux };
  struct Config {
    allocators::IAllocator* allocator = nullptr;
    driver::ITimeSource* time = nullptr;
    driver::IRegisterSpace* region = nullptr;          // the whole GPU region (4.1)
    const driver::PlatformDevice* device = nullptr;    // for the resources and the interrupt names
    driver::IResourceControl* resources = nullptr;     // may be null: everything as the firmware set it
    driver::IInterruptLines* interrupts = nullptr;     // may be null: everything is polled
    Model model = Model::Mali400;
    uint64_t job_timeout_us = kDefaultJobTimeoutUs;
    uint32_t hang_limit = 0;                           // Linux `job_hang_limit`: times a timed-out job is run again
    uint64_t autosuspend_us = kAutosuspendUs;          // 0: never powered down while started
    Recovery recovery = Recovery::Vendor;              // after an MMU fault (15.3); other failures always take Linux's sequence
    const OppTable* operating_points = nullptr;        // 15.2: the core clock's points (null or empty: the clock is left as it is)
    uint64_t frequency_sample_us = kFrequencySampleUs; // the governor's interval
  };
  enum class StartError : uint8_t { None, BadConfig, Resources, PowerUp, Discover, Unsupported, OutOfMemory, UnitInit };

  MaliUtgardDevice() = default;
  ~MaliUtgardDevice() { stop(); }
  MaliUtgardDevice(const MaliUtgardDevice&) = delete;
  MaliUtgardDevice& operator=(const MaliUtgardDevice&) = delete;

  // 7: resources up, PMU, discovery (7.2), the versions (a Mali-200, or products that do not fit the model, are refused: Unsupported), the empty
  // address space, the fault-flush directory and the DLBU page, every unit, the interrupt lines. On failure everything is undone and
  // failed_step() says where.
  [[nodiscard]] StartError start(const Config& config);
  // Fails what is queued, quiets the units, powers down, gives the lines back. Address spaces, buffers and heaps must have been destroyed before.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }
  const char* failed_step() const { return failed_step_; }
  driver::ResourceStatus resource_status() const { return resource_status_; }
  const Topology& topology() const { return topology_; }
  uint32_t gp_version() const { return gp_version_; }
  uint32_t pp_version() const { return pp_version_; }
  const MaliUtgardResources& resources() const { return resources_; }
  bool threaded() const { return housekeeping_ != nullptr; }
  // Whether the routines of the GP, PP pipe are reached by an attached line (false: polled).
  bool interrupt_driven(Pipe pipe) const;
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  bool lost(Pipe pipe) const { return __atomic_load_n(&pipes_[static_cast<uint32_t>(pipe)].lost, __ATOMIC_ACQUIRE); }

  // --- memory
  [[nodiscard]] bool create_address_space(UniquePointer<MaliUtgardAddressSpace>* out);
  // False (nothing done) while a queued or running job uses it. A space loaded on idle MMUs is replaced there by the empty space first (9.1).
  [[nodiscard]] bool destroy_address_space(UniquePointer<MaliUtgardAddressSpace>& space);
  [[nodiscard]] bool create_buffer(MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardBuffer* out) override;
  // The caller has made sure no job uses it.
  void destroy_buffer(MaliUtgardBuffer& buffer) override;
  [[nodiscard]] bool create_heap(MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardHeap* out) override;
  void destroy_heap(MaliUtgardHeap& heap) override;

  // --- jobs
  [[nodiscard]] SubmitError submit_gp(const GpSubmit& job, MaliUtgardJobHandle* handle);
  [[nodiscard]] SubmitError submit_pp(const PpSubmit& job, MaliUtgardJobHandle* handle);
  // TimedOut only if `timeout_us` runs out first (the job is still queued or running).
  [[nodiscard]] driver::FenceStatus wait(const MaliUtgardJobHandle& handle, uint64_t timeout_us);
  // Why one of the last kRememberedFailures failed jobs of the pipe failed; None for any other.
  JobFailure failure(const MaliUtgardJobHandle& handle) const;
  // Completions, timeouts and the idle power-down, in the caller. Safe from any thread.
  void poll();

  // --- power (15.1)
  // No new jobs; the queued ones finish (or time out); the GPU is powered down. False (jobs taken again) if they did not end in time.
  [[nodiscard]] bool suspend();
  // Powers up again (section 7) and takes jobs. False: the GPU did not come back (failed_step()); jobs are refused.
  [[nodiscard]] bool resume();

  // --- performance counters (5.1, 5.2, 5.4)
  // The events every GP and PP job started from now on counts, and the events of the L2 counters (programmed at once when the GPU is powered, and
  // again after every power-up; their totals start from 0). False, nothing changed, if an event is not one of MaliUtgard.Counters.md.
  [[nodiscard]] bool set_counters(const CounterSelection& selection);
  CounterSelection counters() const;
  // The counts of one of the last kRememberedCounters jobs of the pipe that ran with counters selected. False for any other job.
  [[nodiscard]] bool job_counters(const MaliUtgardJobHandle& handle, JobCounterValues* out) const;
  // The L2 totals, with what the counters hold now added (and the counters restarted) when the GPU is powered.
  L2CounterTotals l2_counters();

  // --- frequency scaling (15.2, 15.4)
  bool frequency_scaling() const;
  uint64_t frequency_hertz() const;
  // The highest operating point the governor may choose (a cooling device's limit, 15.4).
  void set_frequency_cap(uint32_t highest);
  MaliUtgardFrequency::Statistics frequency_statistics() const;

  MaliUtgardStatistics statistics() const;
  // The last MMU fault of the GP MMU (`mmu` 0) or PP MMU i (`mmu` 1 + i).
  MmuFault last_fault(uint32_t mmu) const;

  // --- the fast routines (14), public for tests that drive them; contexts as attached.
  static bool gp_routine(void* device);
  static bool gp_mmu_routine(void* device);
  static bool pp_routine(void* line);          // a PpLine
  static bool pp_mmu_routine(void* line);      // a PpLine
  static bool pp_merged_routine(void* device); // Mali-450/470 `pp`
  static bool combined_routine(void* device);  // one `combined` line for every unit (4.2)

 private:
  // A register window into the region that can be bound late (units that do not exist stay unbound, and any access to one stops the OS).
  class Window final : public driver::IRegisterSpace {
   public:
    // False (left unbound) when the window does not lie inside `inner`.
    [[nodiscard]] bool bind(driver::IRegisterSpace& inner, uint64_t offset, uint64_t length);
    uint64_t read(uint64_t offset, uint8_t bytes) override;
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
    uint64_t length() const override { return length_; }

   private:
    driver::IRegisterSpace* inner_ = nullptr;
    uint64_t offset_ = 0, length_ = 0;
  };
  // Every unit over its window. Built once per start (the windows must not move: the units keep references).
  struct Units {
    Units(driver::ITimeSource& time, Model model);
    Window gp_window, gp_mmu_window, pmu_window, bcast_window, dlbu_window, pp_broadcast_window, pp_mmu_broadcast_window;
    Window pp_window[kMaxPp], pp_mmu_window[kMaxPp], l2_window[kMaxL2];
    MaliUtgardGp gp;
    MaliUtgardMmu gp_mmu;
    MaliUtgardPmu pmu;
    MaliUtgardBroadcast bcast;
    MaliUtgardDlbu dlbu;
    MaliUtgardPp pp[kMaxPp];
    MaliUtgardMmu pp_mmu[kMaxPp];
    MaliUtgardL2Cache l2[kMaxL2];
  };
  struct PpLine {
    MaliUtgardDevice* device = nullptr;
    uint32_t index = 0;
  };
  struct Job {
    uint64_t fence = 0;
    MaliUtgardAddressSpace* space = nullptr;
    uint32_t hangs = 0;
    // GP
    GpJob gp;
    MaliUtgardHeap* heap = nullptr;
    // PP
    PpFrame frame;
    uint32_t pp_mask = 0;   // the PPs of the job
    uint32_t tile_lists[kMaxPp] = {}, stacks[kMaxPp] = {};   // by PP index
    bool use_dlbu = false;
    DlbuJob dlbu;
    uint64_t after_gp = 0;
    CounterPair counters;   // the events this run of the job counts (taken at its start)
  };
  struct FailedJob {
    uint64_t fence = 0;
    JobFailure failure = JobFailure::None;
  };
  // What the fast routines found since the last service, written with atomic ORs. On lines of their own: interrupts on different cores write them.
  struct alignas(kCacheLineSeparation) PipeEvents {
    uint32_t bits = 0;         // kEvent* (GP pipe)
    uint32_t pp_done = 0;      // PP pipe: PPs that finished their part
    uint32_t pp_failed = 0;    // PP pipe: PPs that raised an error
    uint32_t mmu_faults = 0;   // bit 0: GP MMU; bit 1 + i: PP MMU i
  };
  struct alignas(kCacheLineSeparation) PipeState {
    driver::FenceTimeline timeline;
    // (the device's mutex guards the rest)
    Job queue[kJobQueueDepth];
    uint32_t head = 0, count = 0;
    bool running = false;          // queue[head] is on the hardware
    uint64_t started_us = 0;
    MaliUtgardAddressSpace* loaded = nullptr;   // the space the pipe's MMUs point at (null: the empty space)
    bool lost = false;
    FailedJob failed[kRememberedFailures];
    uint32_t failed_next = 0;
    JobCounterValues counted[kRememberedCounters];
    uint32_t counted_next = 0;
  };
  static constexpr uint32_t kEventGpDone = 1u << 0, kEventGpOutOfMemory = 1u << 1, kEventGpFailed = 1u << 2;

  // (the device's mutex held for all of these)
  StartError bring_up();                    // section 7 after resources: PMU, every unit; on failure the caller brings down
  [[nodiscard]] bool power_up();            // resources and bring_up(), for runtime PM and resume
  void power_down();                        // shut_units() and the resources, if powered
  void shut_units();                        // close the routines' gate, quiesce, PMU domains off (the units must be powered)
  [[nodiscard]] bool revive(Pipe pipe);     // a lost pipe: a power cycle when the other pipe is idle
  void quiesce_units();
  void wait_for_routines();
  void service();                           // both pipes
  void service_gp();
  void service_pp();
  void start_next(Pipe pipe);
  [[nodiscard]] JobFailure start_gp(Job& job);
  [[nodiscard]] JobFailure start_pp(Job& job);
  [[nodiscard]] bool load_space(Pipe pipe, MaliUtgardAddressSpace* space);
  void finish_job(Pipe pipe, JobFailure failure);
  void after_success(Pipe pipe, const Job& job);
  // 15.3 for one pipe. `mmu_faults`: the MMUs whose routine reported a fault (bit 0 GP MMU, bit 1 + i PP MMU i).
  void recover(Pipe pipe, uint32_t mmu_faults);
  [[nodiscard]] bool recover_gp(bool vendor, bool mmu_faulted);
  [[nodiscard]] bool recover_pp(bool vendor, uint32_t pp_mmu_faults);
  [[nodiscard]] bool point_at_empty(Pipe pipe);   // the pipe's MMUs to the empty space (a faulting one is reset there)
  void abort_start();
  [[nodiscard]] bool bind_units();
  void lose(Pipe pipe);
  void check_timeouts();
  void check_idle();
  [[nodiscard]] bool grow_heap(Job& job);
  [[nodiscard]] bool program_counters(Pipe pipe, Job& job);   // before a start: waits for the soft reset, then SRC and ENABLE
  void collect_counters(Pipe pipe, const Job& job, bool remember);   // after the job: read, remember (if `remember`), switch off
  void program_l2_counters(bool force);                     // `force`: also when every L2 counter is off (writes the zeros)
  void take_l2_counters();
  void note_busy();
  void check_frequency();
  void invalidate(const TouchedPages& touched);
  bool space_in_use(const MaliUtgardAddressSpace* space) const;
  bool owns(const MaliUtgardAddressSpace* space) const;
  void attach_lines();
  void detach_lines();
  void poll_unattached();
  uint32_t pp_mask_of(uint32_t pp_count) const;
  uint32_t pp_l2_mask() const;
  static SubmitError queue_job(PipeState& pipe, const Job& job, MaliUtgardJobHandle* handle, Pipe which);

  static void work_routine(void* context);
  static void housekeeping_main(void* context);
  static bool enter(MaliUtgardDevice* device);   // the fast routines' gate (counts them in)
  static void leave(MaliUtgardDevice* device);

  Config config_;
  allocators::IAllocator* allocator_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  UniquePointer<Units> units_;
  MaliUtgardResources resources_;
  Topology topology_;
  InterruptMap lines_;
  UniquePointer<MaliUtgardAddressSpace> empty_space_;
  MaliUtgardFlushDirectory flush_directory_;
  driver::DmaBuffer dlbu_page_;
  PipeEvents events_;
  PipeState pipes_[2];
  PpLine pp_lines_[kMaxPp];
  driver::DeferredWork work_;
  kernel::Thread* housekeeping_ = nullptr;
  mutable kernel::Mutex mutex_;
  MaliUtgardStatistics statistics_;
  CounterSelection selection_;
  L2CounterTotals l2_totals_;
  MaliUtgardFrequency frequency_;
  uint64_t busy_since_us_ = 0, last_sample_us_ = 0, last_sample_busy_us_ = 0;
  bool busy_open_ = false;
  uint32_t gp_version_ = 0, pp_version_ = 0;
  uint32_t pp_job_mask_ = 0;     // the PPs of the running PP job, for the merged routine (atomic)
  uint32_t routines_inside_ = 0; // fast routines running (atomic)
  bool gate_open_ = false;       // the routines may touch the units (atomic)
  // Lines: what is attached (false: the routine is called from poll()).
  bool gp_attached_ = false, gp_mmu_attached_ = false, merged_attached_ = false, combined_attached_ = false;
  bool pp_attached_[kMaxPp] = {}, pp_mmu_attached_[kMaxPp] = {};
  bool use_merged_ = false;
  uint64_t idle_since_us_ = 0;
  const char* failed_step_ = "";
  driver::ResourceStatus resource_status_ = driver::ResourceStatus::Ok;
  bool units_bound_ = false;
  bool started_ = false, accepting_ = false, stopping_ = false, powered_ = false;
};

}  // namespace hardware::mali_utgard
