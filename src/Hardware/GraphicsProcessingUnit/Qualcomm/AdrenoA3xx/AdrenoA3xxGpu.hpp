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

// One running A3xx GPU (docs/Hardware/Qualcomm/AdrenoA3xx.md 10, 14, 15): the ring and memptrs, job submission with fences, the interrupt (or polling
// when the line cannot be attached), the hang check, recovery, power-down with the VBIF halt, the 66 ms runtime suspend, system suspend, the busy counter
// and the operating point, and the hang report with the register dump of 5.5.
//
// Threads: submit() and wait() from any thread; the interrupt routine only reads and clears RBBM_INT_0 and signals the deferred work, which retires jobs
// and runs recovery under the device lock. Without a deferred-work thread (or without an interrupt) the work runs from wait() and service().
//
// The hang check, the runtime suspend and the frequency choice run from tick(), which wait(), submit() and service() call: a caller that neither waits
// nor submits calls service() from its own timer (the status file says so).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxHang.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint32_t kMaxCmdsPerJob = 16;                  // this unit's limit on command buffers per job
inline constexpr uint32_t kMaxInflight = adreno_cs::kMaxInflightPerRing;   // 8 (10.4)
inline constexpr uint64_t kRuntimeSuspendUs = 66'000;           // 15.1
inline constexpr uint64_t kSystemSuspendWaitUs = 1'000'000;     // 15.1
inline constexpr uint64_t kHangCheckUs = 250'000;               // 15.4
inline constexpr uint64_t kSubmitWaitUs = 1'000'000;            // how long submit() waits for a free in-flight slot
inline constexpr uint64_t kPollUs = 100;                        // polling period without an interrupt
inline constexpr uint64_t kLoadPeriodUs = 50'000;               // frequency sampling period (this unit's choice)
inline constexpr uint32_t kLoadUpPercent = 90, kLoadDownPercent = 30;

// 5.5: the dump ranges (inclusive dword registers).
struct DumpRange {
  uint16_t first, last;
};
ArrayView<const DumpRange> dump_ranges();
// How many registers the ranges cover.
uint32_t dump_register_count();

// What the hang check or an error interrupt saw (15.4 diagnosis).
struct HangReport {
  bool valid = false;
  bool from_interrupt = false;   // an error bit of RBBM_INT_0 (14), not the hang check
  uint32_t int_status = 0;       // the error bits that started it
  uint32_t scratch[8] = {};      // CP_SCRATCH_REG0..7 (REG2: the sequence number of the last job started)
  uint32_t rbbm_status = 0, hw_fault = 0, protect_status = 0;
  uint32_t ib1_base = 0, ib1_size = 0, ib2_base = 0, ib2_size = 0;
  uint32_t fence = 0;            // memptrs.fence at the time
  uint64_t blamed_fence = 0;     // the job given up (0: none found)
};

struct GpuConfig {
  driver::IRegisterSpace* registers = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  driver::IInterruptLines* interrupts = nullptr;   // null or refusing: polled
  bool has_interrupt = false;
  uint32_t interrupt = 0;
  bool level = true, active_high = true;
  AdrenoA3xxPower* power = nullptr;
  ChipConfig chip;
  const AdrenoA3xxFirmware* firmware = nullptr;
  OperatingPoints points;            // at least one
  Optional<uint32_t> gmem_ocmem_offset;
};

class AdrenoA3xxGpu {
 public:
  enum class StartError : uint8_t { None, BadConfig, OutOfMemory, Power, Init };
  enum class SubmitStatus : uint8_t {
    Ok,
    BadArgument,   // no buffers, too many, a buffer empty, unaligned, above 4 GiB or longer than the IB size field
    Busy,          // 8 jobs stayed in flight for 1 s
    NotRunning,
    Power,         // the GPU could not be powered up again
    Ring,          // the ring did not drain (the CP is stuck; the hang check recovers it)
    OutOfMemory,
  };

  AdrenoA3xxGpu() = default;
  ~AdrenoA3xxGpu() { stop(); }
  AdrenoA3xxGpu(const AdrenoA3xxGpu&) = delete;
  AdrenoA3xxGpu& operator=(const AdrenoA3xxGpu&) = delete;

  // Allocates the ring and memptrs, powers up at the fastest operating point, runs the initialisation, attaches the interrupt (else polls) and starts the
  // deferred work. On failure everything is undone; `init_error()` / the power's failed_step() say why.
  [[nodiscard]] StartError start(const GpuConfig& config);
  // Gives up the jobs in flight (their fences fail), detaches, halts the VBIF and powers off.
  void stop();
  bool running() const { return running_; }

  // Queues one job. `context` identifies the submitter (context-restore buffers run only when another context ran last). `*fence` is the job's fence.
  [[nodiscard]] SubmitStatus submit(ArrayView<const adreno_cs::SubmitCmd> cmds, uint32_t context, uint64_t* fence);
  // Waits for `fence` up to `timeout_us`, doing the deferred work and the checks meanwhile.
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us);
  driver::FenceTimeline& fences() { return fences_; }
  // Polls the interrupt (when not attached), runs the deferred work and tick().
  void service();
  // The hang check, the runtime suspend and the frequency choice, when they are due.
  void tick();

  // System suspend: waits up to 1 s for the jobs, then powers down. False (and still running) when work remains or the GPU does not idle or the VBIF
  // does not halt.
  [[nodiscard]] bool suspend();
  // After a system resume: the GPU powers up and is initialised again at the next submit.
  void resume();

  // MSM_PARAM_SYSPROF (17), counted over the open files: one file moves from level `from` to `to`. Level 1 keeps the performance counters (this
  // unit never resets them while powered, so it changes nothing else); level 2 also keeps the GPU powered while any file holds it (no runtime
  // suspend; powered up now). False, with nothing changed, when a level is above 2, `from` is not held by any file, or the GPU could not be powered.
  [[nodiscard]] bool change_sysprof(uint32_t from, uint32_t to);
  // Files at level 1 or 2, and at level 2.
  uint32_t sysprof_files() const { return sysprof_files_; }
  uint32_t sysprof_power_holds() const { return sysprof_power_; }

  bool interrupt_driven() const { return irq_attached_; }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  uint32_t inflight() const { return schedule_.inflight(0); }
  InitError init_error() const { return init_error_; }
  // Counters (MSM_PARAM_FAULTS, MSM_PARAM_SUSPENDS).
  uint32_t faults() const { return faults_; }
  uint32_t recoveries() const { return recoveries_; }
  uint32_t suspends() const { return suspends_; }
  uint32_t error_interrupts() const { return error_interrupts_; }
  uint32_t ignored_interrupts() const { return ignored_interrupts_; }   // bits 1 and 5: counted only (14)
  HangReport last_hang() const;
  // The 5.5 registers read at the last hang (in range order), empty when no hang happened or the copy could not be allocated.
  ArrayView<const uint32_t> crash_dump() const;

  // 15.2: RBBM_PERFCTR_RBBM_1, LO then HI. 0 while powered off.
  uint64_t busy_cycles();
  uint64_t current_hz() const { return points_.points[point_].hertz; }
  // Load over the last sampling period, 0-100.
  uint32_t last_load_percent() const { return load_percent_; }

  // The ring and memptrs (for the model in the tests and for dumps).
  const adreno_cs::Ring& ring() const { return ring_; }
  const adreno_cs::Memptrs& memptrs() const { return memptrs_; }

 private:
  struct Job {
    uint64_t fence = 0;      // 0: free
    uint32_t seqno = 0;
    uint32_t context = 0;
    uint32_t cmd_count = 0;
    adreno_cs::SubmitCmd cmds[kMaxCmdsPerJob];
  };
  class Recovery;
  friend class Recovery;

  static bool on_interrupt(void* context);
  static void on_deferred(void* context);
  void deferred_locked();
  void retire_locked();
  void recover_locked(bool from_interrupt, uint32_t bits);
  void capture_locked(HangReport& report);
  [[nodiscard]] bool reinitialize_locked();
  [[nodiscard]] bool power_up_locked();
  [[nodiscard]] bool power_down_locked(bool wait_idle);
  [[nodiscard]] SubmitStatus emit_job_locked(const Job& job, bool same_context, bool without_commands);
  Job* find_job(uint64_t fence);
  void tick_locked(uint64_t now);
  void sample_load_locked(uint64_t now);
  void fail_all_locked();

  GpuConfig config_;
  driver::IRegisterSpace* registers_ = nullptr;
  allocators::IAllocator* allocator_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  OperatingPoints points_;
  uint32_t point_ = 0;   // index into points_ (sorted slowest first)

  // Submitters, the deferred work and recovery: one lock for the ring, the jobs and the power state.
  mutable kernel::Mutex lock_;
  driver::DmaBuffer ring_memory_, memptrs_memory_;
  adreno_cs::Ring ring_;
  adreno_cs::Memptrs memptrs_;
  adreno_cs::AdrenoCsRingSchedule schedule_{1};
  AdrenoA3xxHangMonitor hang_check_;
  Job jobs_[kMaxInflight];
  driver::FenceTimeline fences_;
  driver::DeferredWork deferred_;
  HangReport hang_;
  UniquePointer<List<uint32_t>> crash_dump_;   // made at start
  uint64_t blamed_ = 0;

  uint64_t last_activity_us_ = 0, last_hang_check_us_ = 0, last_load_us_ = 0;
  uint64_t last_busy_ = 0;
  uint32_t load_percent_ = 0;
  uint32_t sysprof_files_ = 0, sysprof_power_ = 0;
  uint32_t faults_ = 0, recoveries_ = 0, suspends_ = 0, error_interrupts_ = 0, ignored_interrupts_ = 0;
  InitError init_error_ = InitError::None;

  // Written by the interrupt routine, read by the deferred work: their own line.
  alignas(kCacheLineBytes) uint32_t pending_bits_ = 0;
  bool powered_ = false;   // read by the interrupt routine
  bool irq_attached_ = false;
  bool running_ = false;
  bool in_recovery_ = false;
};

}  // namespace hardware::adreno_a3xx
