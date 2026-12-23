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

// The V3D device (docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 7, 9.4, 10, 14, 15.3-15.5 and the performance monitors of 5.10 and 17.4):
// bring-up, buffer objects in the one GPU address space, the job queues with their fences, the interrupt routines, the binner's overflow memory,
// hang detection with the GPU reset, runtime suspend after 50 ms of idleness and resume, and the performance monitors.
//
//   Vc6V3dBuffer cl;
//   if (device.create_buffer(64 * 1024, &cl) != BufferError::None) ...          // zeroed, mapped; cl.gpu_address is its GPU address
//   ... write the BCL and RCL into cl.view(), cl.clean() ...
//   Vc6V3dClSubmit job;  job.bcl_start = ...; job.rcl_start = ...;
//   Vc6V3dSubmitted done;
//   if (device.submit_cl(job, &done) != SubmitError::None) ...
//   if (device.wait(done.last, 1'000'000) != driver::FenceStatus::Done) ...       // Failed: hang (reset), a failed dependency, the device stopped
//
// Queues (10.1): BIN, RENDER, TFU, CSD, CACHE_CLEAN and the CPU queue of section 17.4, one job in flight on each. Jobs of different
// queues run at the same time; a render job waits for its bin job, a cache clean for the job before it, and a job with its own performance monitor
// for every job submitted before it (and every later job for it). A job whose own bin job (or the job a cache clean follows) failed fails too; a job
// waiting on a fence the caller gave only waits for it.
//
// Who does the work: the interrupt routines (lock-free, registers and atomics only) acknowledge and note what happened and signal a DeferredWork,
// whose thread completes jobs, hands the binner its overflow memory and starts the next jobs. A housekeeping thread calls poll() every 10 ms for
// the 500 ms hang checks and the idle power-down. Without a thread, or for a line that could not be attached, poll() does all of it, and wait() calls
// poll() while it waits.
//
// Lock order: the device's mutex (every queue, the power state, the address space, the monitors, every register sequence) -> the caches' lock ->
// a fence timeline's mutex -> the resource control's own lock. The interrupt routines take no lock; they look at the hardware only while
// `irq_enabled_` is set, and suspend waits for any routine still inside before the power goes.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dMmu.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::vc6_v3d {

// The queues of section 10.1, numbered as the user interface numbers them (wait_stage).
enum class Queue : uint8_t { Bin = 0, Render = 1, Tfu = 2, Csd = 3, CacheClean = 4, Cpu = 5 };
inline constexpr uint32_t kQueueCount = 6;
const char* queue_name(Queue queue);

inline constexpr uint32_t kQueueDepth = 32;           // jobs waiting or running on one queue
inline constexpr uint32_t kMaxWaits = 8;              // fences a job may be given to wait for
inline constexpr uint32_t kMaxDependencies = kMaxWaits + kQueueCount + 2;
inline constexpr uint64_t kJobTimeoutUs = 500'000;    // 10.7
inline constexpr uint64_t kAutosuspendUs = 50'000;    // 15.3
inline constexpr uint64_t kHousekeepingUs = 10'000;
inline constexpr uint32_t kMaxOverflowBlocks = 64;    // 256 KiB each (10.3): 16 MiB for the bin jobs in flight
inline constexpr uint32_t kMaxPerfmons = 64;
inline constexpr uint32_t kMaxPerfmonCounters = 32;
inline constexpr uint32_t kRememberedJobFailures = 32;
inline constexpr uint64_t kMeasureClockUs = 1'000'000;   // 15.5: one second

// "Job n of queue q": what submit returns and what jobs wait for.
struct Vc6V3dFence {
  Queue queue = Queue::Bin;
  uint64_t value = 0;
  bool valid() const { return value != 0; }
};

struct Vc6V3dWaits {
  Vc6V3dFence fences[kMaxWaits];
  uint32_t count = 0;
};

// Device memory with a GPU address (section 9.4). Made and given back by Vc6V3dDevice; the device must outlive it.
struct Vc6V3dBuffer {
  driver::DmaBuffer memory;
  uint32_t gpu_address = 0;   // of memory.view()[0]; 4 KiB aligned; reserved for the buffer's whole life
  uint64_t size = 0;          // the size asked for, rounded up to the CPU page
  bool valid() const { return memory.valid(); }
  ByteView view() const { return memory.view(); }
  // The CPU wrote what the GPU will read / the CPU will read what the GPU wrote (the GPU does not see the CPU's caches).
  void clean() const { memory.clean(); }
  void invalidate() const { memory.invalidate(); }
};

// SUBMIT_CL (sections 10.2 and 17.4): a bin job when bcl_start != bcl_end, the render job always, and a cache clean after it with flush_cache.
struct Vc6V3dClSubmit {
  uint32_t bcl_start = 0, bcl_end = 0, rcl_start = 0, rcl_end = 0;
  uint32_t qma = 0, qms = 0, qts = 0;   // tile allocation address and size, tile state address (0: none)
  bool flush_cache = false;
  uint32_t perfmon = 0;                 // a monitor of its own (0: none)
  uint32_t client = 0;                  // whom a reset caused by this job is counted against
  Vc6V3dWaits bin_waits, render_waits;
};
// SUBMIT_TFU (10.4): the register values, passed through as the user gave them (the TFU reaches memory only through the MMU).
struct Vc6V3dTfuSubmit {
  uint32_t icfg = 0, iia = 0, iis = 0, ica = 0, iua = 0, ioa = 0, ios = 0;
  uint32_t ioc = 0;                     // 7.1 only
  uint32_t coef[4] = {};
  uint32_t client = 0;
  Vc6V3dWaits waits;
};
// SUBMIT_CSD (10.6): QUEUED_CFG0-6 (section 11.7); a cache clean always follows.
struct Vc6V3dCsdSubmit {
  uint32_t cfg[7] = {};
  uint32_t perfmon = 0;
  uint32_t client = 0;
  Vc6V3dWaits waits;
};
// SUBMIT_CPU (17.4): a job the kernel runs on the CPU, in queue order, once its waits are done. Buffers are named by pointer and must stay alive
// (and not be destroyed) until the job's fence has signalled, as for the buffers a GPU job reads.
enum class CpuJobKind : uint8_t {
  IndirectCsd,             // three u32 workgroup counts read from `buffer` at `offset` patched into the CSD job that follows (`csd`)
  TimestampQuery,          // the time in ns (u64) at queries[0].offset of `buffer`, 0 at the other queries' offsets
  ResetTimestampQuery,     // `count` u64 zeroed at `offset` of `buffer`, 8 bytes apart
  CopyTimestampQuery,      // queries' values from `second` (the query buffer) to `buffer` (the destination) at offset + i * stride
  ResetPerformanceQuery,   // each query's monitors stopped without capture and zeroed
  CopyPerformanceQuery,    // each available query's monitors stopped, captured and written to `buffer` at offset + i * stride
};
inline constexpr uint32_t kMaxCpuQueries = 32;
inline constexpr uint32_t kMaxQueryPerfmons = 4;      // 4 x 32 counters: more than the 93 sources of 7.1
inline constexpr uint32_t kNoUniformOffset = 0xFFFFFFFFu;

struct Vc6V3dCpuQuery {
  uint32_t offset = 0;                 // timestamp queries: of the query's u64 in the query buffer
  Vc6V3dFence available;               // copies: the query is available once this fence has signalled (none: never)
  bool signaled = false;               // copies: available without a fence (a syncobj created or set signalled)
  uint32_t perfmons[kMaxQueryPerfmons] = {};   // performance queries: the query's monitors (perfmons_per_query of them; 0: none, skipped)
};

struct Vc6V3dCpuSubmit {
  CpuJobKind kind = CpuJobKind::TimestampQuery;
  const Vc6V3dBuffer* buffer = nullptr;   // bo_handles[0]: the counts, the query buffer, or the destination of a copy
  const Vc6V3dBuffer* second = nullptr;   // indirect CSD: the uniform buffer patched with the counts (`indirect`); copy timestamp: the query buffer
  uint32_t offset = 0, stride = 0, count = 0;
  // timestamp query: the queries continue a longer list split over several jobs, so none of them is the first (all get 0)
  bool continuation = false;
  // indirect CSD
  uint32_t workgroup_size = 0;            // 1 .. 256
  uint32_t uniform_offsets[3] = {kNoUniformOffset, kNoUniformOffset, kNoUniformOffset};   // u32 word indices in `second`
  Vc6V3dCsdSubmit csd;                    // the CSD job that runs after (its cfg[0..2] and cfg[4] are replaced)
  // copies
  bool do_64bit = false, do_partial = false, availability_bit = false;
  uint32_t perfmons_per_query = 0;        // performance queries: 1 .. kMaxQueryPerfmons
  uint32_t counters = 0;                  // copy performance query: counters per query (at most perfmons_per_query * 32)
  Vc6V3dCpuQuery queries[kMaxCpuQueries];
  uint32_t client = 0;
  Vc6V3dWaits waits;
};

struct Vc6V3dSubmitted {
  Vc6V3dFence jobs[3];   // in queue order of the submission (bin, render, clean / csd, clean / tfu)
  uint32_t count = 0;
  Vc6V3dFence last;      // the fence the submission's out-fence takes
};

enum class SubmitError : uint8_t {
  None,
  Stopped,         // not started, stopping or suspended
  Lost,            // a reset did not bring the GPU back
  BadJob,          // an empty or reversed control list, a misaligned address
  NotMapped,       // a control list (with the CLE read-ahead), the tile allocation or the tile state is not mapped
  BadFence,        // a wait names a queue that does not exist or a fence not yet handed out
  QueueFull,       // kQueueDepth jobs already wait on a queue the submission needs
  NoSuchPerfmon,   // -ENOENT
  PerfmonGlobal,   // a global monitor is set: no job may carry its own (-EAGAIN)
  Unsupported,     // no TFU (HUB_IDENT1.WITH_TFU) or no CSD (below 4.1)
};
const char* submit_error_name(SubmitError error);

// Why a job's fence was signalled as failed.
// BadCpuJob: an indirect CSD count above 65535, or a batch count that does not fit CFG4.
enum class JobError : uint8_t { None, Hang, DependencyFailed, Stopped, PowerFailed, CacheCleanTimeout, DeviceLost, BadCpuJob };
const char* job_error_name(JobError error);

enum class BufferError : uint8_t { None, Stopped, BadSize, OutOfMemory, OutOfAddresses, BeyondPhysicalLimit, FlushFailed };
const char* buffer_error_name(BufferError error);

// Errors of the monitor calls, as section 17.4 maps them: Invalid -EINVAL, NotFound -ENOENT, Busy -EBUSY.
enum class PerfmonError : uint8_t { None, Invalid, NotFound, Busy, Full };

struct Vc6V3dQueueStatistics {
  uint64_t jobs_done = 0, jobs_failed = 0, hangs = 0, resubmitted = 0, busy_us = 0;
};
struct Vc6V3dStatistics {
  Vc6V3dQueueStatistics queues[kQueueCount];
  uint64_t resets = 0, reset_failures = 0;
  uint64_t mmu_faults = 0, gmp_violations = 0;
  uint64_t overflow_blocks = 0, overflow_late = 0, overflow_refused = 0;   // 10.3: given, arrived after the bin job ended, could not be given
  uint64_t power_ups = 0, power_downs = 0, power_up_failures = 0, suspend_refusals = 0;
  uint64_t cache_clean_timeouts = 0, axi_idle_timeouts = 0, gca_timeouts = 0, mmu_flush_failures = 0;
  uint32_t last_error_status = 0;      // ERR_STAT as read at the last reset (15.4 step 1)
  MmuFault last_fault;                 // the last MMU fault (14.3)
};

class Vc6V3dDevice {
 public:
  struct Config {
    allocators::IAllocator* allocator = nullptr;
    driver::ITimeSource* time = nullptr;
    const Vc6V3dChipInfo* chip = nullptr;
    driver::IRegisterSpace* hub = nullptr;
    driver::IRegisterSpace* core = nullptr;
    driver::IRegisterSpace* sms = nullptr;      // 7.1
    driver::IRegisterSpace* gca = nullptr;      // below 4.1
    driver::IRegisterSpace* bridge = nullptr;   // 3.3 and 4.1 without a reset controller
    // Power domain, clock and reset (section 4), switched for `device` with the binding's empty names. May be null when the node names none.
    driver::IResourceControl* resources = nullptr;
    const driver::PlatformDevice* device = nullptr;
    bool has_power_domain = false, has_clock = false, has_reset = false;
    driver::IInterruptLines* interrupts = nullptr;   // may be null: everything is polled
    bool has_hub_line = false, has_core_line = false; // without a core line the hub line carries both blocks (BCM2711)
    uint32_t hub_line = 0, core_line = 0;
    uint64_t cpu_page_bytes = 4096;             // buffer sizes are rounded to it (16 KiB on some Raspberry Pi 5 kernels)
    bool large_pages = false;                   // big and super pages where the memory allows (SUPPORTS_SUPER_PAGES)
  };
  enum class StartError : uint8_t { None, BadConfig, OutOfMemory, PowerFailed, SmsFailed, Identity, MmuFailed };
  static const char* start_error_name(StartError error);

  Vc6V3dDevice() = default;
  ~Vc6V3dDevice() { stop(); }
  Vc6V3dDevice(const Vc6V3dDevice&) = delete;
  Vc6V3dDevice& operator=(const Vc6V3dDevice&) = delete;

  // Section 7.1: the address space, power, identification and its checks, the MMU widths, invariant state, MMU, interrupts; the interrupt lines
  // and threads. The device then powers down when idle. On failure nothing is left on (identity_error() and failed_step() say why).
  [[nodiscard]] StartError start(const Config& config);
  // Fails every queued job, frees the overflow memory, powers down, gives the lines back. Buffers must have been destroyed before. Idempotent.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }
  bool lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }

  const Vc6V3dIdentity& identity() const { return identity_; }
  uint64_t cpu_page_bytes() const { return config_.cpu_page_bytes; }
  bool large_pages() const { return config_.large_pages; }
  driver::ITimeSource* time_source() const { return time_; }
  // GET_PARAM 0-6 (17.3): UIFCFG, HUB_IDENT1-3, core IDENT0-2 read live, the device powered up for the read (it powers down again when idle).
  enum class LiveRegister : uint8_t { Uifcfg, HubIdent1, HubIdent2, HubIdent3, CoreIdent0, CoreIdent1, CoreIdent2 };
  [[nodiscard]] bool read_live_register(LiveRegister which, uint32_t* value);
  const Vc6V3dFeatures& features() const { return features_; }
  IdentityError identity_error() const { return identity_error_; }
  const char* failed_step() const { return failed_step_; }
  driver::ResourceStatus resource_status() const { return resource_status_; }
  bool clock_assumed() const { return clock_assumed_; }   // the clock could not be switched (Unsupported): taken to be running
  bool powered() const;
  bool threaded() const { return housekeeping_ != nullptr; }
  bool interrupt_driven() const { return hub_attached_ && (core_attached_ || !config_.has_core_line); }

  // --- memory (9.4)
  // `bytes` rounded up to the CPU page, zeroed and cleaned, mapped writeable at a new GPU address and the MMU flushed (only while powered: the resume
  // reloads the table and flushes anyway).
  [[nodiscard]] BufferError create_buffer(uint64_t bytes, Vc6V3dBuffer* out);
  // Unmaps (and flushes), frees. The caller has waited for every job that uses it.
  void destroy_buffer(Vc6V3dBuffer& buffer);
  // Whether [address, address + bytes) is mapped (and writeable when asked).
  bool range_mapped(uint32_t address, uint64_t bytes, bool writeable) const;

  // --- jobs (10)
  [[nodiscard]] SubmitError submit_cl(const Vc6V3dClSubmit& job, Vc6V3dSubmitted* out);
  [[nodiscard]] SubmitError submit_tfu(const Vc6V3dTfuSubmit& job, Vc6V3dSubmitted* out);
  [[nodiscard]] SubmitError submit_csd(const Vc6V3dCsdSubmit& job, Vc6V3dSubmitted* out);
  // Section 17.4. Indirect CSD queues the CPU job, the CSD job and its cache clean (jobs[0..2], last = the clean); the others one CPU job.
  [[nodiscard]] SubmitError submit_cpu(const Vc6V3dCpuSubmit& job, Vc6V3dSubmitted* out);
  // TimedOut only if `timeout_us` runs out first.
  [[nodiscard]] driver::FenceStatus wait(const Vc6V3dFence& fence, uint64_t timeout_us);
  bool finished(const Vc6V3dFence& fence) const;
  // Why a failed job failed (for the last kRememberedJobFailures failures of each queue); None otherwise.
  JobError job_error(const Vc6V3dFence& fence) const;
  uint64_t last_fence(Queue queue) const;   // the last one handed out on the queue
  // Completions, overflow memory, hang checks, idle power-down, done in the caller. Safe from any thread at any time.
  void poll();

  // --- power (15.3)
  // System sleep: no new jobs, the queued ones finish (or hang and are reset), the device is powered down. False if it would not go quiet.
  [[nodiscard]] bool suspend();
  // Jobs are taken again; the device powers up with its first job.
  void resume();

  // --- performance monitors (5.10, 17.4)
  [[nodiscard]] PerfmonError perfmon_create(const uint8_t* sources, uint32_t count, uint32_t* id);
  [[nodiscard]] PerfmonError perfmon_destroy(uint32_t id);
  // Captures the counters first if the monitor is counting, then copies its totals (one per counter, `out_count` at least its count).
  // `copied` (if given) receives the monitor's number of counters.
  [[nodiscard]] PerfmonError perfmon_values(uint32_t id, uint64_t* out, uint32_t out_count, uint32_t* copied = nullptr);
  // flags bit 0 CLEAR. Busy if a monitor is already counting (per-job or global); Invalid for other flags, an unknown id, or CLEAR with none set.
  [[nodiscard]] PerfmonError perfmon_set_global(uint32_t flags, uint32_t id);
  uint32_t global_perfmon() const { return global_perfmon_; }
  // Section 15.5: counter 0 on the cycle-count source for one second. False while a monitor is counting or when the device cannot be powered.
  // PERFMON_GET_COUNTER (17.4): the category and name of counter source `index` of this version (87 on 4.x, 93 on 7.1); Invalid past the end.
  [[nodiscard]] PerfmonError perfmon_counter(uint32_t index, const char** category, const char** name) const;
  [[nodiscard]] bool measure_clock(uint64_t* hertz);

  // --- resets (10.7)
  uint64_t reset_count() const;
  uint64_t client_reset_count(uint32_t client) const;
  Vc6V3dStatistics statistics() const;

  Vc6V3dAddressSpace* address_space() { return space_.get(); }

 private:
  struct Dependency {
    Vc6V3dFence fence;
    bool propagate = false;   // a failure of it fails this job (its own bin job; the job a cache clean follows)
  };
  struct Job {
    uint64_t fence = 0;
    uint32_t regs[12] = {};        // bin: bcl start, end, qma, qms, qts; render: rcl start, end; tfu: the 12 values; csd: cfg0-6
    uint32_t perfmon = 0;
    uint32_t client = 0;
    uint64_t render_fence = 0;     // bin: the render job that consumes its tile lists (keeps its overflow memory)
    Dependency deps[kMaxDependencies];
    uint32_t dep_count = 0;
    // while running
    uint64_t started_us = 0, armed_us = 0;
    uint32_t progress[2] = {};
  };
  struct FailedJob {
    uint64_t fence = 0;
    JobError error = JobError::None;
  };
  struct QueueState {
    driver::FenceTimeline timeline;
    Job jobs[kQueueDepth];
    uint32_t head = 0, count = 0;
    bool running = false;
    FailedJob failed[kRememberedJobFailures];
    uint32_t failed_next = 0;
    Vc6V3dQueueStatistics statistics;
  };
  struct OverflowBlock {
    Vc6V3dBuffer buffer;
    uint64_t render_fence = 0;   // freed once the render queue passed it
  };
  struct Perfmon {
    uint32_t id = 0;             // 0: free slot
    uint32_t count = 0;
    uint8_t sources[kMaxPerfmonCounters] = {};
    uint64_t values[kMaxPerfmonCounters] = {};
  };
  struct ClientResets {
    uint32_t client = 0;
    uint64_t count = 0;
    bool used = false;
  };

  static bool hub_routine(void* context);
  static bool core_routine(void* context);
  static bool shared_routine(void* context);
  static void work_routine(void* context);
  static void housekeeping_main(void* context);
  bool handle_core();
  bool handle_hub();

  // (the mutex held for all of these)
  [[nodiscard]] bool power_up();
  [[nodiscard]] bool power_down();
  [[nodiscard]] bool resources_on();
  void resources_off();
  [[nodiscard]] bool restore_state();   // invariant state, MMU, interrupts, global monitor (15.3 resume step 3-4, 15.4 step 6)
  void irq_on();
  void irq_off();
  [[nodiscard]] bool gpu_reset();
  void hang(Queue queue);
  void service();
  void schedule();
  void check_hangs();
  bool idle() const;
  void finish(Queue queue, bool failed, JobError error);
  void fail_all(JobError error);
  [[nodiscard]] bool start_job(Queue queue, Job& job);
  [[nodiscard]] JobError run_cpu_job(const Vc6V3dCpuSubmit& job, uint64_t csd_fence);
  [[nodiscard]] SubmitError check_cpu_job(const Vc6V3dCpuSubmit& job) const;
  void handle_out_of_memory();
  void release_overflow(bool all);
  [[nodiscard]] BufferError map_buffer(uint64_t bytes, Vc6V3dBuffer* out);
  void unmap_buffer(Vc6V3dBuffer& buffer);
  [[nodiscard]] bool flush_mmu();
  [[nodiscard]] SubmitError check_waits(const Vc6V3dWaits& waits) const;
  [[nodiscard]] SubmitError check_perfmon(uint32_t id) const;
  void add_common_dependencies(Job& job, bool own_perfmon);
  Job& enqueue(Queue queue);
  bool dependency_state(const Dependency& dep, bool* failed);
  Perfmon* find_perfmon(uint32_t id);
  void perfmon_start(Perfmon& monitor);
  void perfmon_capture(Perfmon& monitor);
  void perfmon_stop(bool capture);
  void switch_perfmon(uint32_t id);
  void job_perfmon_done(const Job& job, Queue queue);
  void count_client_reset(uint32_t client);
  QueueState& q(Queue queue) { return queues_[static_cast<uint32_t>(queue)]; }
  const QueueState& q(Queue queue) const { return queues_[static_cast<uint32_t>(queue)]; }
  uint32_t version() const { return config_.chip ? config_.chip->version : 0; }

  Config config_;
  allocators::IAllocator* allocator_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  UniquePointer<Vc6V3dAddressSpace> space_;
  UniquePointer<Vc6V3dMmu> mmu_;
  UniquePointer<Vc6V3dCaches> caches_;
  Vc6V3dIdentity identity_;
  Vc6V3dFeatures features_;
  IdentityError identity_error_ = IdentityError::None;
  const char* failed_step_ = "";
  driver::ResourceStatus resource_status_ = driver::ResourceStatus::Ok;
  MmuWidths widths_;
  uint32_t core_sources_ = 0, hub_sources_ = 0;

  mutable kernel::Mutex mutex_;
  QueueState queues_[kQueueCount];
  // The CPU queue's jobs, slot for slot beside q(Queue::Cpu).jobs (the job's regs hold the following CSD job's fence for an indirect CSD).
  Vc6V3dCpuSubmit cpu_jobs_[kQueueDepth];
  OverflowBlock overflow_[kMaxOverflowBlocks];
  Perfmon perfmons_[kMaxPerfmons];
  ClientResets client_resets_[16];
  uint32_t next_perfmon_id_ = 1;
  uint32_t active_perfmon_ = 0;    // the monitor the counters are programmed for (0: none)
  uint32_t global_perfmon_ = 0;
  Vc6V3dFence perfmon_barrier_;    // the last job with its own monitor: later jobs wait for it
  Vc6V3dStatistics statistics_;
  bool powered_ = false;
  bool resources_on_ = false;
  bool accepting_ = false;
  bool stopping_ = false;
  bool hub_attached_ = false, core_attached_ = false;
  bool clock_assumed_ = false;
  bool started_ = false;
  bool lost_ = false;
  uint64_t idle_since_us_ = 0;
  driver::DeferredWork work_;
  kernel::Thread* housekeeping_ = nullptr;

  // Written by the interrupt routines on any core: on lines of their own, away from the state the mutex guards.
  alignas(kCacheLineSeparation) uint32_t pending_core_ = 0;
  uint32_t pending_hub_ = 0;
  uint32_t mmu_faults_ = 0, gmp_violations_ = 0;
  // The last MMU fault, written by the hub routine with atomic stores (read back into Vc6V3dStatistics::last_fault).
  uint64_t fault_address_ = 0;
  uint32_t fault_axi_id_ = 0, fault_status_ = 0, fault_control_ = 0;
  alignas(kCacheLineSeparation) bool irq_enabled_ = false;
  uint32_t in_routine_ = 0;
};

}  // namespace hardware::vc6_v3d
