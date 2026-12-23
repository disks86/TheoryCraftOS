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

// One VIP NPU core as a device (VipNpu.md sections 7, 9, 10.2, 14, 15, 16.3), over the GC unit's core (viv_gc::VivGcGpu, which drives the
// host interface, the reset and initialisation, MMUv2, the kernel ring, the events and fences, the hang check and its recovery, and runtime
// power for every Vivante core). What this class adds is what makes the core an NPU:
//
//   start()     reads the identity registers with the core powered just long enough (7.1 step 3), looks the chip up in the NPU database
//               (VivVipChips) and refuses a core that is not an NPU this unit drives (no NN cores, not in the database, NN v6) with the
//               core powered down again and nothing else touched; then starts the GC core and allocates the flop-reset buffer.
//   buffers     DMA memory mapped into the core's address space at 64-byte aligned (page-aligned) addresses this class chooses, outside
//               the VIP SRAM window [4 MiB, 4 MiB + VIP_SRAM_SIZE) that galcore reserves (3, 9.1: whether a descriptor access there
//               reaches the SRAM is a hardware test, so the range is never given out). Each buffer carries an owner tag, so that a fault
//               address can be traced to its buffer (14).
//   run()       emits a compiled VivVipOperation into its buffer, cleans the caches, submits the stream on the 3D pipe (17.3), waits for the
//               fence and then for HI_IDLE_STATE to show the NN (bit 17) and TP (bit 18) engines idle, as galcore does after its own jobs
//               (3: no source says the FE waits for a job), and invalidates the buffer for the CPU. The report says how a job ended:
//               an MMU exception (codes and addresses of section 14, the buffer that owns the address), an AXI bus error seen while it
//               ran (the GC core only logs those, 14 step 2; this class does not trust the output then), a hang recovered by the GC core
//               (15.3: the job's fence fails), or a timeout.
//   power       suspend() refuses while a run is in progress or the GC core has jobs in flight, then suspends the core; resume() powers it
//               up again. Runtime power (autosuspend after 200 ms, 15.2) is the GC core's.
//   flop reset  (option, VivVipFlopReset) the vendor's NN and TP jobs after every hardware initialisation on the chips galcore has them for:
//               after start() and resume(), and before the next run once the GC core reports a recovery or a runtime resume (this unit
//               has no hook inside the GC core's initialisation: integration request R1), each job followed by a wait for
//               HI_IDLE_STATE = 0x7FFFFFFF (16.3).
//
// Not done here (integration requests in the status file): galcore's register 0x090 bit 6, PM_MODULE_CONTROLS bit 22 and its pulse-eater
// bits (7.3: Linux, and the GC core, do neither); a longer hang limit while the NN or TP engine is busy (15.3, R2).
//
// Thread-safe: any number of threads may run operations (each in its own buffer) at once; the GC core keeps up to kMaxJobsInFlight on the
// ring. Lock order: flop_mutex_ -> mutex_ -> the GC core's locks. No lock of this class is held while a run waits.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCompile.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipStream.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::viv_vip {

// HI_IDLE_STATE bits of the NPU engines (5.1).
inline constexpr uint32_t kIdleNn = 1u << 17, kIdleTp = 1u << 18;
// How often the idle bits are polled after a fence (galcore: every 10 us).
inline constexpr uint64_t kIdlePollUs = 10;
// The longest a run waits for its job in all: galcore's hang limit (15.3, gcdGPU_TIMEOUT). The GC core's own hang check (500 ms without
// progress) ends a stuck job long before.
inline constexpr uint64_t kRunLimitUs = 30'000'000;
// GPU addresses this class gives out: from the end of the SRAM window to the top of the MMUv2 range.
inline constexpr uint64_t kBufferAlignment = 4096;

enum class DeviceStart : uint8_t {
  Done,
  BadConfig,       // no allocator, time source or register window
  PowerFailed,     // the identification power-up failed (the GC core's power steps)
  NoCore,          // the model register read 0
  NotInDatabase,   // no NPU entry for the five-tuple (1.2)
  NotAnNpu,        // the entry has no NN cores: a GPU, for the GC unit
  NnV6,            // NN v6 (status file, open gaps)
  GpuFailed,       // the GC core did not start (gpu_start_status() says why)
  NoAddressSpace,  // the address space cannot hold the SRAM window and a buffer
  OutOfMemory,
};
const char* device_start_name(DeviceStart status);

enum class JobStatus : uint8_t {
  Done,
  NotStarted,      // the device is not started (or stopping)
  Suspended,       // system suspend: no work until resume()
  BadBuffer,       // the buffer is not this session's, or smaller than the operation's layout
  NotCompiled,     // the operation failed to emit (its compile error is in the report)
  OutOfMemory,
  NoAddressSpace,
  SubmitFailed,    // the GC core refused the stream (report.submit says why)
  MmuFault,        // an MMU exception ended the job; the core was reset
  AxiError,        // the job completed but an AXI bus error was raised while it ran: its output is not trusted
  Hang,            // the GC core found no progress and reset the core; the job's fence failed
  Failed,          // the fence failed for another reason (the core stopped or was lost)
  TimedOut,        // the fence, or the NN/TP idle bits after it, did not come within the time given
};
const char* job_status_name(JobStatus status);

struct VivVipDeviceConfig {
  viv_gc::VivGcGpuConfig gpu;           // the core (allocator, time, registers, power, interrupt)
  bool vendor_flop_reset = false;       // 16.3: run the vendor's NN/TP flop reset on the chips that have it
  JobForm form = JobForm::Mesa;         // the job starts of 10.4
  bool mesa_nn_config = false;          // GL_NN_CONFIG = 0x10 (Mesa) instead of the vendor generator's rule (10.4, status file)
};

// A buffer in the core's address space.
struct VivVipBuffer {
  driver::DmaBuffer memory;
  uint32_t gpu_address = 0;
  uint64_t mapped_bytes = 0;
  uint64_t session = 0;                 // the device session it was mapped in (a buffer of an earlier start() is gone)
  uint64_t last_fence = 0;              // the last job that used it
  const void* owner = nullptr;
  bool valid() const { return memory.valid() && mapped_bytes != 0; }
  ByteView view() const { return memory.view(); }
};

struct VivVipJobReport {
  JobStatus status = JobStatus::Done;
  uint64_t fence = 0;
  viv_gc::SubmitStatus submit = viv_gc::SubmitStatus::Done;
  CompileError compile = CompileError::None;
  viv_gc::VivGcMmuFault fault;          // MmuFault: the decoded exception (section 14)
  const void* fault_owner = nullptr;    // the owner of the buffer the first faulting address lies in (null: none of this device's)
  viv_gc::VivGcAxiError axi;            // AxiError: HI_AXI_STATUS decoded
};

struct VivVipDeviceStatistics {
  uint64_t runs = 0, runs_done = 0, mmu_faults = 0, axi_errors = 0, hangs = 0, timeouts = 0, failures = 0;
  uint64_t flop_resets = 0, flop_reset_failures = 0, flop_reset_mismatches = 0;
  uint64_t busy_us = 0;                 // time from submission to the engines' idle, summed over runs
};

class VivVipDevice {
 public:
  explicit VivVipDevice(allocators::IAllocator& allocator) : allocator_(allocator), owners_(allocator) {}
  ~VivVipDevice() { stop(); }
  VivVipDevice(const VivVipDevice&) = delete;
  VivVipDevice& operator=(const VivVipDevice&) = delete;

  [[nodiscard]] DeviceStart start(const VivVipDeviceConfig& config);
  // Waits for the runs in progress, fails what the GC core still has, frees the flop-reset buffer and stops the core. Buffers the caller
  // still holds must be given to destroy_buffer() (which then only frees their memory). Idempotent.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }
  const VivVipChip& chip() const { return chip_; }
  viv_gc::VivGcGpu& gpu() { return gpu_; }
  const viv_gc::VivGcGpu& gpu() const { return gpu_; }
  viv_gc::StartStatus gpu_start_status() const { return gpu_status_; }
  uint64_t session() const { return __atomic_load_n(&session_, __ATOMIC_ACQUIRE); }
  // The job form and GL_NN_CONFIG the runs use.
  const JobOptions& job_options() const { return options_; }

  // --- buffers
  // At least `bytes` of zeroed device memory, mapped; `owner` is the caller's tag (owner_of()).
  [[nodiscard]] JobStatus create_buffer(uint64_t bytes, const void* owner, VivVipBuffer* out);
  // Waits until its last job has ended, unmaps it (if it is of this session) and frees it. Safe on an empty buffer.
  void destroy_buffer(VivVipBuffer& buffer);
  // The owner tag of the buffer that `gpu_address` lies in, or null.
  const void* owner_of(uint32_t gpu_address) const;

  // --- jobs
  // Emits `operation` into `buffer` (the caller has put the input in its input part) and runs it; on Done the output part holds the result.
  // Waits at most `timeout_us` (bounded by kRunLimitUs).
  [[nodiscard]] JobStatus run(VivVipOperation& operation, VivVipBuffer& buffer, uint64_t timeout_us, VivVipJobReport* report = nullptr);
  // A stream of NPU job starts (whole 64-bit slots) that the caller built against buffers of this device, run the same way.
  [[nodiscard]] JobStatus run_stream(ArrayView<const uint32_t> stream, uint64_t timeout_us, VivVipJobReport* report = nullptr);
  // Runs the flop reset now (when the option and the chip have it). False: a job of it failed (counted; the device stays usable).
  [[nodiscard]] bool flop_reset();
  bool has_flop_reset() const { return __atomic_load_n(&flop_enabled_, __ATOMIC_ACQUIRE); }
  // The owner tag of the flop-reset buffer (owner_of() answers it for the addresses in that buffer).
  const void* flop_owner() const { return &flop_buffer_; }

  // --- power
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();

  VivVipDeviceStatistics statistics() const;
  uint64_t busy_us() const { return __atomic_load_n(&statistics_.busy_us, __ATOMIC_RELAXED); }
  const char* status() const { return status_; }

 private:
  struct Owner {
    uint32_t gpu_address = 0;
    uint64_t bytes = 0;
    const void* owner = nullptr;
  };
  struct Counters {
    uint64_t mmu_faults = 0, hangs = 0, axi_errors = 0, recoveries = 0;
  };
  static Counters counters(const viv_gc::VivGcStatistics& s) { return {s.mmu_faults, s.hangs, s.axi_errors, s.recoveries}; }

  [[nodiscard]] DeviceStart identify(const VivVipDeviceConfig& config);
  [[nodiscard]] JobStatus submit_and_wait(ArrayView<const uint32_t> stream, uint64_t timeout_us, uint32_t idle_mask, uint32_t idle_value,
                                          VivVipJobReport& report);
  // Polls HI_IDLE_STATE until (value & mask) == want, or the deadline. False: the deadline passed.
  [[nodiscard]] bool wait_idle(uint32_t mask, uint32_t want, uint64_t deadline_us);
  // The count of initialisations the GC core has done since start (recoveries, runtime and system resumes): the flop reset is due when it
  // moved.
  uint64_t initialisations() const;
  void flop_reset_if_due();
  [[nodiscard]] bool flop_reset_locked();
  void count(uint64_t VivVipDeviceStatistics::*field, uint64_t by = 1) { __atomic_fetch_add(&(statistics_.*field), by, __ATOMIC_RELAXED); }

  allocators::IAllocator& allocator_;
  viv_gc::VivGcGpu gpu_;
  viv_gc::StartStatus gpu_status_ = viv_gc::StartStatus::Done;
  driver::ITimeSource* time_ = nullptr;
  driver::IRegisterSpace* registers_ = nullptr;
  VivVipChip chip_;
  JobOptions options_;

  mutable kernel::Mutex mutex_;          // addresses_, owners_
  RangeAllocator<1024> addresses_;
  List<Owner> owners_;

  kernel::Mutex flop_mutex_;             // the flop-reset buffer and its bookkeeping
  bool flop_enabled_ = false;
  VivVipBuffer flop_buffer_;
  uint64_t flop_done_at_ = 0;            // initialisations() when the flop reset last ran

  uint32_t active_runs_ = 0;             // (atomic) runs between their start and their end: suspend() refuses, stop() waits
  bool started_ = false;
  bool stopping_ = false;
  bool suspended_ = false;
  uint64_t session_ = 0;
  const char* status_ = "not started";
  VivVipDeviceStatistics statistics_;
};

}  // namespace hardware::viv_vip
