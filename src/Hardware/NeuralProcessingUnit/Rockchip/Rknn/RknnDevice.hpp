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

// The RKNN NPU as one device over its cores (docs/Hardware/Rockchip/RknnNpu.md 7.2, 9.1, 10, 14, 15): the address space every buffer lives in, a queue of
// jobs per core, the completion of tasks from the cores' interrupts, the job timeout with its reset, and power that follows the work.
//
//   RknnBuffer list;                                         // device memory with an NPU address
//   if (!device.create_buffer(bytes, &list)) ...
//   ... write register commands into list.memory.view(), list.clean() ...
//   RknnJobDescription job;  job.tasks[0] = {list.iova, words};  job.task_count = 1;
//   RknnJobHandle handle;
//   if (device.submit(job, &handle) != SubmitError::None) ...
//   if (device.wait(handle, 1'000'000) != driver::FenceStatus::Done) ...     // Failed: timed out and reset, a bus error, or the device stopped
//
// A job's tasks run in order on one core, an interrupt after each (10.1); the core's IOMMU carries the address space while the job runs (10.4). A job that
// has not finished 500 ms after it started is taken for hung: the core is reset (15.2), the job's fence is signalled as failed, and the next job starts.
// A core with nothing to do for 50 ms loses its clocks and its power domain (15.1) until the next job.
//
// Who does the work: each core's interrupt routine notes the completion and signals a driver::DeferredWork, whose thread starts the next task. A
// housekeeping thread calls poll() every 10 ms for the timeouts and the idle power-down. Where no thread can be started (early boot, single-threaded
// host tests) or a core's interrupt line could not be attached, poll() does all of it, and wait() calls poll() while it waits.
//
// Lock order: the device's mutex (start, stop, suspend) -> one core's mutex (its queue, its running job, every register sequence) -> the address
// space's mutex, a fence timeline's mutex, the resource control's own lock. No two core mutexes are held together. The interrupt routines take no lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnCore.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::rknn {

inline constexpr uint32_t kMaxCores = 3;
inline constexpr uint32_t kJobQueueDepth = 16;        // jobs waiting or running on one core
inline constexpr uint32_t kMaxTasksPerJob = 64;
inline constexpr uint64_t kJobTimeoutUs = 500'000;    // 15.2
inline constexpr uint64_t kAutosuspendUs = 50'000;    // 15.1
inline constexpr uint64_t kHousekeepingUs = 10'000;

// Device memory the NPU can address. Made and given back by RknnDevice (create_buffer / destroy_buffer); the device must outlive it.
struct RknnBuffer {
  driver::DmaBuffer memory;
  uint32_t iova = 0;   // the NPU's address of memory.view()[0]; 4 KiB aligned
  bool valid() const { return memory.valid(); }
  ByteView view() const { return memory.view(); }
  // After the CPU wrote what the NPU will read / before the CPU reads what the NPU wrote (9.1).
  void clean() const { memory.clean(); }
  void invalidate() const { memory.invalidate(); }
};

struct RknnTask {
  uint32_t regcmd = 0;        // the NPU address of the task's register-command list, 16-byte aligned
  uint32_t regcmd_words = 0;  // 64-bit words in it, the four tail words included
};

struct RknnJobDescription {
  RknnTask tasks[kMaxTasksPerJob];
  uint32_t task_count = 0;
  int32_t core = -1;          // the core to run on, or -1: an idle one, else the one with the shortest queue
};

struct RknnJobHandle {
  uint32_t core = 0;
  uint64_t fence = 0;         // on that core's timeline; 0: no job
};

enum class SubmitError : uint8_t {
  None,
  Stopped,       // the device is not started, is stopping or is suspended
  NoCore,        // the core asked for does not exist or was given up as broken; or no core works
  BadTask,       // no tasks, too many, or a list check_regcmd_list() refuses
  NotMapped,     // a list, or an address a list programs, is not mapped
  QueueFull,     // kJobQueueDepth jobs are already waiting on the core
};
const char* submit_error_name(SubmitError error);

struct RknnCoreStatistics {
  uint64_t jobs_done = 0, jobs_failed = 0, jobs_timed_out = 0;
  uint64_t tasks = 0;
  uint64_t resets = 0;
  uint64_t page_faults = 0, iommu_bus_errors = 0;   // the IOMMU's interrupts
  // Times the IOMMU did not follow its turn-on sequence (the job failed) or its turn-off sequence (the job had finished and keeps its result; the next
  // turn-on resets the IOMMU), and what it said the last time.
  uint64_t iommu_attach_failures = 0, iommu_detach_failures = 0;
  IommuStatus last_attach_failure = IommuStatus::Ok, last_detach_failure = IommuStatus::Ok;
  uint64_t bus_errors = 0;                          // tasks that ended with one of the core's DMA error bits
  uint64_t power_ups = 0, power_downs = 0;
  uint64_t busy_us = 0;
};

class RknnDevice {
 public:
  struct CoreSetup {
    RknnCore::Config core;        // (resources and time are filled in from the device's)
    bool has_interrupt = false;
    uint32_t interrupt = 0;       // the line the core shares with its IOMMU
    bool level = true, active_high = true;
  };
  struct Config {
    allocators::IAllocator* allocator = nullptr;
    driver::ITimeSource* time = nullptr;
    driver::IResourceControl* resources = nullptr;
    driver::IInterruptLines* interrupts = nullptr;   // may be null: every core is polled
    CoreSetup cores[kMaxCores];
    uint32_t core_count = 0;
  };
  enum class StartError : uint8_t { None, BadConfig, OutOfMemory, NoCore };

  RknnDevice() = default;
  ~RknnDevice() { stop(); }
  RknnDevice(const RknnDevice&) = delete;
  RknnDevice& operator=(const RknnDevice&) = delete;

  // 7.1 for every core: power up, read the version, power down again (the first job brings it back). A core that does not come up or does not answer is
  // left out (core_error() says why); NoCore when none is left.
  [[nodiscard]] StartError start(const Config& config);
  // Fails what is queued, quiets and powers down every core, gives the interrupts back. Buffers must have been destroyed before. Idempotent.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }

  uint32_t core_count() const { return core_count_; }                 // cores configured
  uint32_t working_cores() const;                                     // of those, the ones that take jobs
  CoreError core_error(uint32_t core) const;                          // why a core was left out at start (None: it works)
  // ... and for NoPower which step failed ("power domain", "aclk", ...) with what, for Iommu what the IOMMU said.
  const char* core_failed_step(uint32_t core) const { return core < kMaxCores ? cores_[core].failed_step : ""; }
  driver::ResourceStatus core_resource_status(uint32_t core) const { return core < kMaxCores ? cores_[core].resource_status : driver::ResourceStatus::Ok; }
  bool npu_clock_assumed() const { return npu_clock_assumed_; }       // some core's "npu" clock could not be switched and is taken to be running
  const RknnCore* core(uint32_t index) const { return index < core_count_ ? cores_[index].core.get() : nullptr; }
  uint32_t version(uint32_t core) const { return core < core_count_ ? cores_[core].version : 0; }   // PC_VERSION + (PC_VERSION_NUM & 0xFFFF), as Linux prints it
  bool interrupt_driven(uint32_t core) const { return core < core_count_ && cores_[core].line_attached; }
  bool threaded() const { return housekeeping_ != nullptr; }

  // --- memory
  // `bytes` (rounded up to 4 KiB) of zeroed device memory, mapped for the NPU. False: out of memory or out of address space.
  [[nodiscard]] bool create_buffer(uint64_t bytes, RknnBuffer* out);
  void destroy_buffer(RknnBuffer& buffer);
  RknnAddressSpace* address_space() { return space_.get(); }

  // --- jobs
  [[nodiscard]] SubmitError submit(const RknnJobDescription& job, RknnJobHandle* handle);
  // Waits for the job. TimedOut only if `timeout_us` runs out first (the job is still queued or running: wait again before touching its buffers).
  [[nodiscard]] driver::FenceStatus wait(const RknnJobHandle& handle, uint64_t timeout_us);
  // The bus error bits (reg::kInterruptDmaReadError / WriteError) of a finished job, for the last 16 failed jobs of each core; 0 otherwise.
  uint32_t job_errors(const RknnJobHandle& handle) const;
  // Completions, timeouts and idle power-down, done in the caller. Safe from any thread at any time.
  void poll();

  // --- power
  // System sleep: no new jobs, the running ones finish or time out, every core is powered down. False if a core would not go quiet in time.
  [[nodiscard]] bool suspend();
  // Jobs are taken again; a core gets its power back with its first job (nothing else is restored: every task programs all it uses, 7.3).
  void resume();
  bool core_powered(uint32_t core) const { return core < core_count_ && cores_[core].core && cores_[core].core->powered(); }

  RknnCoreStatistics statistics(uint32_t core) const;
  uint64_t busy_us() const;

 private:
  struct Job {
    uint64_t fence = 0;
    uint32_t task_count = 0;
    RknnTask tasks[kMaxTasksPerJob];
  };
  struct WorkContext {
    RknnDevice* device = nullptr;
    uint32_t core = 0;
  };
  struct FailedJob {
    uint64_t fence = 0;
    uint32_t errors = 0;
  };
  // One core and its queue. Each on lines of its own: the cores are worked by different threads.
  struct alignas(kCacheLineSeparation) CoreState {
    UniquePointer<RknnCore> core;
    driver::FenceTimeline timeline;
    driver::DeferredWork work;
    WorkContext work_context;
    // (the core's mutex guards the rest)
    Job queue[kJobQueueDepth];
    uint32_t head = 0, count = 0;
    bool running = false;          // queue[head] is on the hardware
    uint32_t task = 0;             // ... at this task
    uint64_t job_started_us = 0;
    uint64_t idle_since_us = 0;
    bool working = false;          // takes jobs
    bool line_attached = false;
    uint32_t interrupt = 0;
    CoreError error = CoreError::None;
    const char* failed_step = "";
    driver::ResourceStatus resource_status = driver::ResourceStatus::Ok;
    uint32_t version = 0;
    RknnCoreStatistics statistics;
    FailedJob failed[16];
    uint32_t failed_next = 0;
  };

  static void work_routine(void* context);
  static void housekeeping_main(void* context);
  // (the core's mutex held for these)
  void service(CoreState& state);                           // a completion: stop, then the next task or the end of the job
  void start_next(CoreState& state);                        // puts the job at the head on the hardware; failed jobs are dropped until one starts or none is left
  void finish_job(CoreState& state, bool failed, uint32_t errors);
  void check_timeout(CoreState& state);
  void detach(CoreState& state);                            // the core's IOMMU off after a job; a failure is counted
  uint32_t queued(uint32_t core);

  allocators::IAllocator* allocator_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  driver::IResourceControl* resources_ = nullptr;
  driver::IInterruptLines* interrupts_ = nullptr;
  UniquePointer<RknnAddressSpace> space_;
  CoreState cores_[kMaxCores];
  uint32_t core_count_ = 0;
  kernel::Mutex mutex_;
  kernel::Thread* housekeeping_ = nullptr;
  bool started_ = false;
  bool accepting_ = false;
  bool stopping_ = false;
  bool npu_clock_assumed_ = false;
  uint32_t next_core_ = 0;   // where the search for a core starts, so that equal cores take turns
};

}  // namespace hardware::rknn
