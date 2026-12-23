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

// A Bifrost GPU as one device (docs/Hardware/Arm/MaliBifrost.md sections 7, 9, 10, 14 and 15): bring-up, contexts with their address spaces and
// buffers, chains submitted to the two job slots Linux uses with a fence timeline per slot, completion through the "job" interrupt (or polling), MMU
// faults with heap growth, the 500 ms chain timeout with the reset procedure, runtime power management (50 ms autosuspend, a full reset on resume) and
// system suspend.
//
//   MaliBifrostDevice device;
//   if (device.start(config) != DeviceStartError::None) ...
//   MaliBifrostContext* context = device.create_context();
//   MaliBifrostBuffer* jobs = nullptr;
//   if (device.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) != VmError::None) ...
//   ... write_write_value_job(jobs->view(), ...); jobs->memory.clean(); ...
//   JobHandle handle;
//   if (device.submit(*context, {jobs->gpu_va, false, false}, &handle) != SubmitError::None) ...
//   if (device.wait(handle, 1'000'000) != driver::FenceStatus::Done) -> device.chain_error(handle) says why
//
// Who does the work: the "job" and "mmu" fast routines mask their line and signal a driver::DeferredWork; the work takes the device's lock, runs the
// completion loop or the fault handler, unmasks, and starts what is queued. A housekeeping thread calls poll() every 10 ms for the chain timeouts and
// the autosuspend. Where no thread can be started, or a line could not be attached, poll() does all of it, and wait() calls poll() while it waits.
//
// Lock order: the device's mutex (every register sequence, the queues, the contexts, the address spaces) -> a fence timeline's mutex. The fast routines
// take no lock. DeferredWork routines take the device's mutex, so pump() is never called with it held.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostAddressSpaces.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostCrashDump.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostJobSlots.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostJobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostProperties.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostVm.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kSubmitSlots = 2;            // JS0 (fragment) and JS1 (everything else), as Linux and Mesa use them
inline constexpr uint32_t kSlotQueueDepth = 32;        // chains waiting for a slot, per slot
inline constexpr uint64_t kChainTimeoutUs = 500'000;   // section 10 "Timeouts"
inline constexpr uint64_t kAutosuspendUs = 50'000;     // section 15 "Runtime PM"
inline constexpr uint64_t kHousekeepingUs = 10'000;
inline constexpr uint32_t kMaxContexts = 64;           // JM contexts per device (section 17 allows 64 per open file)

// The platform part of power management (clocks, resets, supplies of the SoC), handed to the device by the unit's instance. Null: nothing to switch.
class IMaliBifrostPlatformPower {
 public:
  // Runtime suspend after the GPU's own domains are off (Renesas, Allwinner: clocks off, reset asserted). Resume before the GPU is touched again.
  virtual void runtime_suspend() = 0;
  [[nodiscard]] virtual bool runtime_resume() = 0;
  // System suspend after the runtime suspend (MediaTek: clocks off, OPP dropped); resume before the runtime resume.
  virtual void system_suspend() = 0;
  [[nodiscard]] virtual bool system_resume() = 0;

 protected:
  IMaliBifrostPlatformPower() = default;
  ~IMaliBifrostPlatformPower() = default;
};

struct LineSetup {
  bool present = false;
  uint32_t number = 0;
  bool level = true, active_high = true;
};

struct DeviceConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* registers = nullptr;   // the window, at least reg::kWindowBytes
  driver::ITimeSource* time = nullptr;
  driver::IInterruptLines* interrupts = nullptr; // may be null: everything is polled
  LineSetup job, mmu, gpu;                       // the three named lines (section 4); a missing one is polled
  IMaliBifrostPlatformPower* power = nullptr;
  bool dma_coherent = false;                     // the device tree's `dma-coherent`
  bool force_aarch64 = false;                    // the SoC forces the AArch64 page-table format (MT8188, MT8192, MT8370)
  ConfigOverrides overrides;                     // kbase device-tree values and the Amlogic power override
  Reading reading = Reading::Linux;
};

enum class DeviceStartError : uint8_t {
  None,
  BadConfig,        // a service is missing or the window is too small
  ResetFailed,      // neither the soft nor the hard reset completed, or protected mode stayed on
  NotBifrost,       // GPU_ID names no part of this unit
  Unusable,         // the feature registers leave nothing to run on (no cores, slots, address spaces, tiler or L2)
  NoAarch64Mmu,     // the SoC forces the AArch64 format and the part does not have it
  OutOfMemory,
};
const char* device_start_error_name(DeviceStartError error);

// A GPU context: one virtual address space and the chains submitted in it.
struct MaliBifrostContext {
  MaliBifrostContext(allocators::IAllocator& allocator, const VmConfig& config) : vm(allocator, config) {}
  MaliBifrostVm vm;
  uint32_t chains = 0;          // queued or running
  bool dying = false;
};

struct Submission {
  uint64_t head = 0;            // the GPU address of the first job (64-byte aligned)
  bool fragment = false;        // slot 0 (the FS requirement of section 17), else slot 1
  bool cycle_counter = false;   // keep the cycle counter running while the chain runs
};

struct JobHandle {
  uint32_t slot = 0;
  uint64_t fence = 0;           // on that slot's timeline; 0: none
};

enum class SubmitError : uint8_t {
  None,
  Stopped,       // not started, stopping or suspended for the system
  Lost,          // a reset failed: the device takes no more work
  BadContext,    // not a context of this device, or one being destroyed
  BadChain,      // the head is 0, not 64-byte aligned, or not mapped in the context
  QueueFull,     // kSlotQueueDepth chains already wait for the slot
  PowerFailed,   // the GPU did not come back from runtime suspend
};
const char* submit_error_name(SubmitError error);

// Why a chain's fence failed.
enum class ChainError : uint8_t {
  None,
  Fault,         // the chain ended with a fault code (code())
  Terminated,    // hard-stopped
  TimedOut,      // still running after 500 ms: the GPU was reset
  Cancelled,     // its context was destroyed
  Lost,          // the device stopped or a reset failed
};
const char* chain_error_name(ChainError error);

struct ChainFailure {
  ChainError error = ChainError::None;
  uint32_t status = 0;          // JS_STATUS of a failed chain
};

// Why a performance-counter call was refused (section 15 "Performance counters"; the PERFCNT_ENABLE / PERFCNT_DUMP semantics of section 17).
enum class CounterError : uint8_t {
  None,
  Stopped,         // not started, stopping or suspended for the system
  Lost,            // a reset failed: the device takes no more work
  BadContext,      // not a context of this device, or one being destroyed
  BadArgument,     // a counter set other than 0 or 1
  Busy,            // a session is already open (by any context): -EBUSY
  NotOwner,        // no session, or one another context opened: -EINVAL
  BufferTooSmall,  // the dump does not fit the caller's buffer
  OutOfMemory,     // the dump buffer could not be allocated or mapped
  NoAddressSpace,  // every address space is held by running chains
  PowerFailed,     // the GPU did not come back from runtime suspend
  TimedOut,        // the sample (or the cache clean after it) did not complete within 1 s: -ETIMEDOUT
  Hung,            // an MMU command did not finish while the dump buffer was bound (the GPU was reset)
};
const char* counter_error_name(CounterError error);

struct DeviceStatistics {
  uint64_t chains_done = 0, chains_failed = 0, chains_timed_out = 0, chains_resubmitted = 0, chains_stopped = 0;
  uint64_t resets = 0, failed_resets = 0;
  uint64_t heap_growths = 0, fatal_faults = 0, bus_errors = 0;
  uint64_t runtime_suspends = 0, runtime_resumes = 0;
  uint64_t job_interrupts = 0, mmu_interrupts = 0;
  uint64_t power_timeouts = 0;
  uint64_t counter_samples = 0, counter_reenables = 0, counter_timeouts = 0;
  uint64_t crash_dumps = 0, crash_dumps_failed = 0;
};

class MaliBifrostDevice final : private IChainSink {
 public:
  MaliBifrostDevice() = default;
  ~MaliBifrostDevice() { stop(); }
  MaliBifrostDevice(const MaliBifrostDevice&) = delete;
  MaliBifrostDevice& operator=(const MaliBifrostDevice&) = delete;

  // Section 7 steps 6 to 15. On failure everything is undone: lines detached, the GPU's domains off, nothing allocated.
  [[nodiscard]] DeviceStartError start(const DeviceConfig& config);
  // Fails every queued and running chain (Lost), destroys every context, powers the GPU's domains off and gives the lines back. Idempotent.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }
  bool lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }

  const Properties& properties() const { return properties_; }
  uint32_t coherency() const { return coherency_.protocol; }
  bool coherency_warning() const { return coherency_.warning; }
  PageFormat page_format() const { return page_format_; }
  ResetResult first_reset() const { return first_reset_; }
  bool interrupt_driven(uint32_t which) const;   // 0 job, 1 mmu, 2 gpu
  bool threaded() const { return __atomic_load_n(&housekeeping_, __ATOMIC_ACQUIRE) != nullptr; }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  DeviceStatistics statistics() const;
  MaliBifrostGpuControl& gpu_control() { return *gpu_; }

  // --- contexts and memory
  MaliBifrostContext* create_context();
  // Hard-stops its running chains (conditionally, section 10), fails its queued ones (Cancelled), waits for its chains to end, gives back its address
  // space and frees its buffers.
  void destroy_context(MaliBifrostContext* context);
  [[nodiscard]] VmError create_buffer(MaliBifrostContext& context, uint64_t bytes, uint32_t flags, MaliBifrostBuffer** out);
  void destroy_buffer(MaliBifrostContext& context, MaliBifrostBuffer* buffer);

  // --- chains
  [[nodiscard]] SubmitError submit(MaliBifrostContext& context, const Submission& submission, JobHandle* handle);
  // Waits for the chain. TimedOut only if `timeout_us` runs out first (the chain may still run: wait again before touching its buffers).
  [[nodiscard]] driver::FenceStatus wait(const JobHandle& handle, uint64_t timeout_us);
  // Why a failed chain failed (the last 32 failures of each slot); None otherwise.
  ChainFailure chain_failure(const JobHandle& handle) const;
  // Soft-stops the chain running on `slot` (section 10): it ends STOPPED and is resubmitted from JS_TAIL. For the tests of the stop path.
  void soft_stop(uint32_t slot);
  // Completions, faults, timeouts and autosuspend, done in the caller. Safe from any thread.
  void poll();

  // --- performance counters (section 15 steps 1 to 5). One session per device, opened by one context; its dump buffer lives in that context's address
  // space, which stays bound (and the cycle counter running, so the GPU does not autosuspend) until the session ends. A GPU reset re-runs the register
  // part of the enable; the next dump then carries perfcnt::kStateInterrupted. Destroying the owning context ends the session.
  [[nodiscard]] CounterError counters_enable(MaliBifrostContext& context, uint32_t counter_set);
  [[nodiscard]] CounterError counters_disable(MaliBifrostContext& context);
  // Samples into the session's buffer and copies the dump (counter_layout().bytes()) to the front of `out`. `state` gets perfcnt::kState* flags: with
  // kStateDead nothing was sampled (the re-enable after a reset failed: disable the session).
  [[nodiscard]] CounterError counters_dump(MaliBifrostContext& context, ByteView out, uint32_t* state);
  bool counters_enabled() const;
  CounterLayout counter_layout() const { return counter_layout_; }

  // --- crash dumps (section 15 "Crash dumps"): taken before the reset of a chain timeout and after a fatal MMU fault, in the panfrost device-coredump
  // format (MaliBifrostCrashDump.hpp) with the registers of every block and the buffers of the context concerned. The device keeps the last one.
  // Copies it into `out` (cleared first); false if there is none or memory ran out.
  [[nodiscard]] bool copy_crash_dump(ByteBuffer& out) const;

  // --- power
  [[nodiscard]] bool suspend();   // system sleep: no new chains, the running ones finish (or time out), then the runtime suspend
  [[nodiscard]] bool resume();    // false: the GPU did not come back (the device is lost)

 private:
  struct Pending {
    MaliBifrostContext* context = nullptr;
    uint64_t head = 0;
    uint64_t fence = 0;
    uint32_t flush_id = 0;
    bool cycle_counter = false;
    bool resubmitted = false;
  };
  // Every chain of a slot from submission until its fence is signalled, in fence order: chains may end out of order (a soft-stopped chain resumes
  // after the one queued behind it), but a timeline is signalled in order, so entries leave from the front only.
  enum class OrderState : uint8_t { Running, Done, Failed };
  struct Outstanding {
    uint64_t fence = 0;
    OrderState state = OrderState::Running;
    ChainFailure failure;
  };
  struct SlotQueue {   // (touched under the device lock only)
    driver::FenceTimeline timeline;
    Pending queue[kSlotQueueDepth];             // waiting for the slot (a ring)
    uint32_t head = 0, count = 0;
    Outstanding order[kSlotQueueDepth];         // a ring, fence order
    uint32_t order_head = 0, outstanding = 0;
    Pending requeue[kMaxChainsPerSlot * 2];     // chains collected during a reset that run again after it
    uint32_t requeue_count = 0;
    bool stopping = false;                      // a soft stop is in progress: nothing new starts on the slot
    ChainFailure failures[driver::FenceTimeline::kRememberedFailures];
    uint64_t failure_fences[driver::FenceTimeline::kRememberedFailures] = {};
    uint32_t failure_next = 0;
  };

  void chain_ended(uint32_t slot, const Chain& chain, const ChainResult& result) override;

  static void job_work_routine(void* context);
  static void mmu_work_routine(void* context);
  static void housekeeping_main(void* context);
  static bool job_line(void* context);
  static bool mmu_line(void* context);

  // (the device's mutex held for these)
  [[nodiscard]] bool hardware_init(bool reset);   // (reset,) coherency, configuration, power on, MMU and job interrupts
  void hardware_quiet();                          // lines masked and ignored
  void runtime_suspend_locked();
  [[nodiscard]] bool runtime_resume_locked();
  void kick(uint32_t slot);                       // starts queued chains while the slot has room
  // Section 15 "Reset and recovery". `guilty_slot`/`guilty_fence`: the chain that timed out (kSubmitSlots/0: none, an MMU command hung).
  void recover(uint32_t guilty_slot, uint64_t guilty_fence);
  void lose_device();                             // fail everything; no more work
  void fail_everything(ChainError error);
  void fail_chain(uint32_t slot, uint64_t fence, ChainError error, uint32_t status);
  void finish_chain(uint32_t slot, uint64_t fence);
  Outstanding* order_entry(uint32_t slot, uint64_t fence);
  void retire_in_order(uint32_t slot);
  void check_timeouts();
  void service_jobs_locked();
  void service_faults_locked();
  [[nodiscard]] bool push_front(uint32_t slot, const Pending& pending);
  uint32_t busy_chains() const;
  void flush_or_recover(MaliBifrostContext& context, VmRange range);
  // The counter session: after a reset (the register part of the enable again), and its end (`registers`: the GPU is powered and may be written).
  void counters_after_reset();
  void capture_crash(MaliBifrostContext* context, uint64_t job_chain);
  void counters_release(bool registers);

  struct CounterSession {
    MaliBifrostContext* owner = nullptr;
    MaliBifrostBuffer* buffer = nullptr;
    uint32_t counter_set = 0;
    uint32_t as = 0;
    bool bound = false;          // holds a reference on `as`
    bool cycle_counter = false;  // holds a cycle-counter user
    bool interrupted = false;    // a reset since the last dump
    bool dead = false;           // the re-enable after a reset failed
  };

  allocators::IAllocator* allocator_ = nullptr;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  driver::IInterruptLines* interrupts_ = nullptr;
  IMaliBifrostPlatformPower* power_ = nullptr;
  DeviceConfig config_;
  UniquePointer<MaliBifrostGpuControl> gpu_;
  UniquePointer<MaliBifrostAddressSpaces> spaces_;
  UniquePointer<MaliBifrostJobSlots> slots_;
  UniquePointer<Hive<MaliBifrostContext>> contexts_;
  Properties properties_;
  CoherencyChoice coherency_;
  ConfigValues config_values_;
  PageFormat page_format_ = PageFormat::MaliLpae;
  ResetResult first_reset_ = ResetResult::Failed;
  SlotQueue queues_[kSubmitSlots];
  driver::DeferredWork job_work_;
  driver::DeferredWork mmu_work_;
  bool attached_[3] = {};
  mutable kernel::Mutex mutex_;
  kernel::Thread* housekeeping_ = nullptr;
  DeviceStatistics statistics_;
  CounterSession counters_;
  CounterLayout counter_layout_;
  UniquePointer<ByteBuffer> crash_dump_;
  uint64_t idle_since_us_ = 0;
  bool started_ = false;
  bool lost_ = false;
  bool accepting_ = false;
  bool stopping_ = false;
  bool powered_ = false;            // the GPU is reset, powered and programmed
  bool system_suspended_ = false;
  bool in_recovery_ = false;
  uint32_t guilty_slot_ = kSubmitSlots;
  uint64_t guilty_fence_ = 0;
  uint32_t recoveries_in_row_ = 0;
  uint64_t job_interrupts_ = 0, mmu_interrupts_ = 0;   // (counted by the fast routines)
};

}  // namespace hardware::mali_bifrost
