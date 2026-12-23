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

// One Ethos-U as a device that runs jobs (docs/Hardware/Arm/EthosU.md 6, 7.1, 10.1, 14, 15, 17): a queue of jobs of which one at a time is on the
// hardware, a FenceTimeline, the completion from the interrupt, the 500 ms job timeout with the progress test and recovery, the reset after a failed job,
// and runtime power (clocks `core`/`apb` and the power domain, autosuspend 50 ms after the last job).
//
//   driver::DmaBuffer weights, io;                               // region buffers (allocate_region_buffer): the caller owns them
//   EthosUJob job;
//   job.stream = words_as_bytes;                                 // copied into device memory at submit and validated there (17)
//   job.regions[0] = &weights;  job.regions[1] = &io;  job.sram_bytes = sram_needed;
//   EthosUJobHandle handle;
//   if (device.submit(job, &handle) != JobError::None) ...
//   if (device.wait(handle, 1'000'000) != driver::FenceStatus::Done) ...      // Failed: error bits, timeout, power or reset failure, device stopped
//
// Around a job (9.2, contract 3.7): the stream copy and every bound region buffer are cleaned before the start; the regions the stream writes (the
// validator's written set) are invalidated after the job ends, whatever the outcome, before its fence is signalled. Buffers must stay alive and must not
// be touched by the CPU from submit() until wait() has returned Done or Failed.
//
// Decisions (docs/Hardware/Status/Arm/EthosU.md):
// - The stream is copied into memory the caller cannot reach and validated there (Linux does the same: the stream buffer is never mapped to user space).
// - A failed job (an error bit, or a stop without cmd_end_reached: 14) is recovered by a soft reset at once (Arm's drivers), not by the progress test
//   Linux applies (16).
// - On a timeout (15.2) a still-moving stream gets another 500 ms; a stopped or stuck one is abandoned: power cycle and reset, its fence failed, the
//   queue goes on. If that recovery fails the device is given up: every queued job fails and submit() answers Broken.
// - The PMU counts are collected before every reset and every power-down, so a counter set keeps its totals across them (Linux loses them: 15.3, 16).
// - Without a resource control (services.resources null) the clocks and the power domain are taken as the firmware left them (on), and the device is
//   never powered down at run time; clocks_assumed() says so. A clock or domain that answers Unsupported is treated the same way, per resource.
//
// Who does the work: the core's interrupt routine (lock-free) signals a DeferredWork whose thread takes the completion and starts the next job. A
// housekeeping thread calls poll() every 10 ms for timeouts and autosuspend. Where no thread can be started or no interrupt line is attached, poll() does
// all of it and wait() calls poll() while it waits.
//
// Lock order: life_ (start, stop, suspend, resume) -> mutex_ (queue, core, power, validator) -> the fence timeline's lock, the resource control's lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCore.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUStream.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::ethos_u {

inline constexpr uint32_t kJobQueueDepth = 16;        // jobs waiting or running
inline constexpr uint64_t kJobTimeoutUs = 500'000;    // 10.1 step 6, 15.2
inline constexpr uint64_t kAutosuspendUs = 50'000;    // 7.1 step 8, 15.1
inline constexpr uint64_t kHousekeepingUs = 10'000;
inline constexpr uint32_t kFailedJobsKept = 16;

// Cache maintenance around jobs. The default forwards to driver::dma_clean / dma_invalidate; a test passes one that records the calls.
class IEthosUCacheMaintenance {
 public:
  virtual void clean(ConstByteView bytes) = 0;
  virtual void invalidate(ConstByteView bytes) = 0;

 protected:
  constexpr IEthosUCacheMaintenance() = default;
  ~IEthosUCacheMaintenance() = default;
};

struct EthosUJob {
  ConstByteView stream;                                   // the command stream (any memory: it is copied); at most 16 MiB, a multiple of 4
  const driver::DmaBuffer* regions[kRegionCount] = {};    // region n's buffer, or null
  uint64_t sram_bytes = 0;                                // what the job uses of the SoC SRAM as region 2 (17), 0: none
};

struct EthosUJobHandle {
  uint64_t fence = 0;   // 0: no job
};

enum class JobError : uint8_t {
  None,
  Stopped,        // not started, stopping, or suspended
  Broken,         // a recovery failed and the device was given up
  BadStream,      // the validator refused the stream (detail->check says why)
  BadRegions,     // check_submit() refused the buffers (detail->regions, detail->region)
  Unreachable,    // a region buffer that is empty or lies beyond the device's address width
  OutOfMemory,    // the stream's copy could not be allocated
  QueueFull,      // kJobQueueDepth jobs are already queued (wait for one and try again)
};
const char* job_error_name(JobError error);

struct EthosUSubmitDetail {
  StreamCheck check;
  SubmitError regions = SubmitError::None;
  uint32_t region = 0;
};

// Why a job failed (job_failure()).
enum class JobFailure : uint8_t {
  None,
  ErrorBits,       // the STATUS word after the interrupt had an error bit, or the stream stopped before its end (14)
  Timeout,         // no completion within 500 ms and no progress (15.2)
  StartRefused,    // the core refused the start (EthosUCore::start)
  PowerFailed,     // the power-up or the reset before the job failed
  Stopped,         // the device was stopped with the job queued or running
};
const char* job_failure_name(JobFailure failure);

struct EthosUStatistics {
  uint64_t jobs_done = 0, jobs_failed = 0, jobs_timed_out = 0;
  uint64_t error_resets = 0;          // soft resets after a failed job (D3)
  uint64_t recoveries = 0;            // power cycles after a timeout (D2)
  uint64_t extensions = 0;            // timeouts that found the stream still moving (15.2 step 2)
  uint64_t power_ups = 0, power_downs = 0;
  uint64_t irq_events = 0;            // NPU_OP_IRQ or PMU interrupts while a stream ran (not completions)
  uint64_t cleans = 0, invalidates = 0;
  uint64_t busy_us = 0;
  uint32_t hang_offset = 0, hang_word = 0;   // 15.2 step 3: QREAD of the last abandoned job and the command word there
};

class EthosUDevice {
 public:
  struct Config {
    allocators::IAllocator* allocator = nullptr;
    driver::ITimeSource* time = nullptr;
    driver::IRegisterSpace* registers = nullptr;           // the NPU's register block
    driver::IResourceControl* resources = nullptr;         // may be null: clocks and power as the firmware left them
    const driver::PlatformDevice* device = nullptr;        // needed with `resources` (the calls name it)
    driver::IInterruptLines* interrupts = nullptr;         // may be null: polled
    bool has_interrupt = false;
    uint32_t interrupt = 0;
    bool level = true, active_high = true;
    EthosUSram* sram = nullptr;                            // the SoC SRAM the NPU owns (bound by the caller), or null
    IEthosUCacheMaintenance* cache = nullptr;              // null: driver::dma_clean / dma_invalidate
    CoreSettings settings;
  };
  enum class StartError : uint8_t { None, BadConfig, OutOfMemory, NoPower, NoDevice };

  EthosUDevice() = default;
  ~EthosUDevice() { stop(); }
  EthosUDevice(const EthosUDevice&) = delete;
  EthosUDevice& operator=(const EthosUDevice&) = delete;

  // 7.1: the interrupt, power and clocks, identification and the reset (7.2), the PMU size. Stays powered until the first autosuspend. A failure leaves
  // nothing on, attached or allocated; failed_step() and core_error() say where.
  [[nodiscard]] StartError start(const Config& config);
  // Fails what is queued (JobFailure::Stopped), quiets and powers down the NPU, gives the interrupt back. Idempotent.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }

  const char* failed_step() const { return failed_step_; }
  CoreError core_error() const { return core_error_; }
  driver::ResourceStatus resource_status() const { return resource_status_; }
  const Identity& identity() const { return identity_; }
  bool interrupt_driven() const { return line_attached_; }
  bool threaded() const { return housekeeping_ != nullptr; }
  bool clocks_assumed() const { return clocks_assumed_; }
  bool broken() const { return __atomic_load_n(&broken_, __ATOMIC_ACQUIRE); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  uint64_t sram_bytes() const { return sram_ ? sram_->bytes() : 0; }
  uint32_t pmu_counters() const { return pmu_counters_; }

  // --- jobs
  [[nodiscard]] JobError submit(const EthosUJob& job, EthosUJobHandle* handle, EthosUSubmitDetail* detail = nullptr);
  // TimedOut only if `timeout_us` runs out first (the job is still queued or running: wait again before touching its buffers).
  [[nodiscard]] driver::FenceStatus wait(const EthosUJobHandle& handle, uint64_t timeout_us);
  // For the last kFailedJobsKept failed jobs: why, and the STATUS word that ended it (0 when no interrupt did). None otherwise.
  JobFailure job_failure(const EthosUJobHandle& handle, uint32_t* status = nullptr) const;
  // Completions, timeouts and autosuspend, in the caller. Safe from any thread at any time.
  void poll();

  // --- counters (15.3): the set counts every job from now on, across resets and power cycles, until stop_counting().
  [[nodiscard]] PmuError count_events(const PmuCounterSet& set);
  // The totals so far (events, then the cycle count in `cycles`); collects first when the NPU is powered.
  void counter_totals(uint64_t* events, uint32_t count, uint64_t* cycles);
  void stop_counting();

  // --- system sleep
  // No new jobs; the queued ones finish or time out; the NPU is powered down. False (and jobs accepted again) if it would not go quiet.
  [[nodiscard]] bool suspend();
  // Jobs are accepted again; power comes back with the first job (15.1: resume runs the reset).
  void resume();

  EthosUStatistics statistics() const;

 private:
  struct Job {
    driver::DmaBuffer stream;   // the device's copy of the stream
    uint32_t stream_bytes = 0;
    const driver::DmaBuffer* regions[kRegionCount] = {};
    uint64_t sram_bytes = 0;
    uint8_t used = 0, written = 0;
    uint64_t fence = 0;
  };
  struct FailedJob {
    uint64_t fence = 0;
    uint32_t status = 0;
    JobFailure failure = JobFailure::None;
  };

  static void work_routine(void* context);
  static void housekeeping_main(void* context);
  // (mutex_ held for these)
  [[nodiscard]] bool power_up();
  void power_down();
  void undo_resources(uint32_t taken);
  [[nodiscard]] bool recover_by_reset();       // D3: soft reset; a power cycle if that fails
  [[nodiscard]] bool recover_by_power_cycle(); // D2
  void give_up();
  void service();
  void start_next();
  void finish_job(JobFailure failure, uint32_t status);
  void check_timeout();
  void clean(ConstByteView bytes);
  void invalidate(ConstByteView bytes);

  allocators::IAllocator* allocator_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  driver::IResourceControl* resources_ = nullptr;
  const driver::PlatformDevice* device_ = nullptr;
  driver::IInterruptLines* interrupts_ = nullptr;
  IEthosUCacheMaintenance* cache_ = nullptr;
  EthosUSram* sram_ = nullptr;
  UniquePointer<EthosUCore> core_;
  UniquePointer<EthosUStreamValidator> validator_;
  driver::FenceTimeline timeline_;
  driver::DeferredWork work_;
  kernel::Mutex life_;
  mutable kernel::Mutex mutex_;
  kernel::Thread* housekeeping_ = nullptr;
  Identity identity_;
  // (mutex_ guards the rest)
  Job queue_[kJobQueueDepth];
  uint32_t head_ = 0, count_ = 0;
  bool running_ = false;
  uint64_t job_started_us_ = 0;
  uint64_t idle_since_us_ = 0;
  FailedJob failed_[kFailedJobsKept];
  uint32_t failed_next_ = 0;
  EthosUStatistics statistics_;
  bool counting_ = false;
  uint32_t interrupt_ = 0;
  uint32_t pmu_counters_ = 0;
  const char* failed_step_ = "";
  CoreError core_error_ = CoreError::None;
  driver::ResourceStatus resource_status_ = driver::ResourceStatus::Ok;
  uint32_t taken_ = 0;                 // the resources power_up() switched on
  bool has_domain_ = false, has_core_clock_ = false, has_apb_clock_ = false;
  bool line_attached_ = false;
  bool clocks_assumed_ = false;
  bool started_ = false;
  bool accepting_ = false;
  bool stopping_ = false;
  bool broken_ = false;
  bool powered_ = false;
};

}  // namespace hardware::ethos_u
