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

// The A4xx GPU as one device (docs/Hardware/Qualcomm/AdrenoA4xx.md 7, 8, 9, 10, 14, 15, 17): the firmware kept for every power-up, the ring and its
// shared memory block, submission of command buffers with a fence each, completion from the CACHE_FLUSH_TS interrupt, error interrupts, the 500 ms hang
// check with recovery and replay, runtime suspend after 66 ms idle, system suspend and resume, and the GET_PARAM values.
//
//   AdrenoA4xxGpu gpu;
//   if (gpu.start(config) != GpuStartError::None) ...
//   GpuBuffer commands;
//   if (!gpu.create_buffer(4096, &commands)) ...
//   ... write PM4 packets into commands.view(), commands.clean() ...
//   GpuSubmit submit;
//   submit.buffers[0] = {commands.gpu, dwords, CommandBufferType::Buffer};
//   submit.count = 1;
//   uint64_t fence;
//   if (gpu.submit(submit, &fence) != GpuSubmitError::None) ...
//   if (gpu.wait(fence, 1'000'000) != driver::FenceStatus::Done) ...      // Failed: the GPU hung on it and was reset
//
// Memory: without an IOMMU (the node has no `iommus`) the GPU sees physical memory and every buffer comes from below 4 GiB, its GPU address being its
// bus address. With an IOMMU the start fails with GpuStartError::NoIommu: the SoC IOMMU drivers the GPU needs do not exist yet (status file, open gaps).
//
// Who does the work: the interrupt routine reads and acknowledges RBBM_INT_0_STATUS, keeps the bits and signals a driver::DeferredWork; its thread
// decodes the errors and retires finished submissions. A housekeeping thread calls poll() every 10 ms for the hang check and the runtime suspend. Where
// no thread can be started, or the interrupt line could not be attached, poll() does all of it, and wait() calls poll() while it waits.
//
// Lock order: the device mutex (everything but the interrupt routine) -> the fence timeline's mutex, the resource control's own lock. The interrupt
// routine takes no lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxCrashDump.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxPower.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/UniquePointer.hpp"

namespace kernel {
struct Thread;
}

namespace hardware::adreno_a4xx {

inline constexpr uint32_t kMaxCommandBuffers = 16;
inline constexpr uint32_t kMaxInflight = 64;              // submissions in the ring at once
inline constexpr uint32_t kMaxIbDwords = 0xFFFFF;         // the size dword of CP_INDIRECT_BUFFER_PFE
inline constexpr uint64_t kHousekeepingUs = 10'000;
inline constexpr uint32_t kResetRetries = 5;              // full power cycles after a failed soft reset (15)
inline constexpr uint64_t kResetRetryDelayUs = 20'000;
inline constexpr uint64_t kSuspendDrainUs = 1'000'000;    // how long suspend() waits for the ring to drain

// GPU-visible memory. Made and given back by the device (create_buffer / destroy_buffer); the device must outlive it.
struct GpuBuffer {
  driver::DmaBuffer memory;
  uint32_t gpu = 0;   // the GPU's address of view()[0]: 32 bits on A4xx (9)
  bool valid() const { return memory.valid(); }
  ByteView view() const { return memory.view(); }
  // After the CPU wrote what the GPU will read / before the CPU reads what the GPU wrote: the GPU is not coherent with the CPU caches (9).
  void clean() const { memory.clean(); }
  void invalidate() const { memory.invalidate(); }
};

// The command-buffer types of the msm interface (17).
enum class CommandBufferType : uint8_t {
  Buffer = 1,           // called from the ring
  IbTarget = 2,         // only called from other buffers: not emitted
  ContextRestore = 3,   // called only when the submitting context differs from the last one
};

struct CommandBuffer {
  uint32_t gpu = 0;      // 4-byte aligned
  uint32_t dwords = 0;   // 1 .. kMaxIbDwords
  CommandBufferType type = CommandBufferType::Buffer;
};

struct GpuSubmit {
  CommandBuffer buffers[kMaxCommandBuffers];
  uint32_t count = 0;
  uint32_t context = 0;   // the submitting context (for ContextRestore buffers)
};

enum class GpuStartError : uint8_t { None, BadConfig, NoChip, NoIommu, Firmware, OutOfMemory, Power, Init, Cp };
const char* gpu_start_error_name(GpuStartError error);

enum class GpuSubmitError : uint8_t {
  None,
  Stopped,     // not started, stopping, suspended, or given up after recovery failed
  BadBuffer,   // no buffer to call, too many, or one with a bad address or size
  QueueFull,   // kMaxInflight submissions are already in the ring
  NoPower,     // the GPU could not be powered up again (runtime resume)
  RingStuck,   // the CP did not free ring space within 1 s
  OutOfMemory,
};
const char* gpu_submit_error_name(GpuSubmitError error);

// GET_PARAM (17).
enum class GpuParam : uint32_t {
  GpuId = 0x01, GmemSize = 0x02, ChipId = 0x03, MaxFrequency = 0x04, Timestamp = 0x05, GmemBase = 0x06, Priorities = 0x07, PageTable = 0x08,
  Faults = 0x09, Suspends = 0x0a, VaStart = 0x0e, VaSize = 0x0f, HighestBankBit = 0x10, Raytracing = 0x11, UbwcSwizzle = 0x12, MacrotileMode = 0x13,
  UcheTrapBase = 0x14, HasPrr = 0x15, Aqe = 0x17,
};
enum class ParamStatus : uint8_t { Ok, Invalid /* EINVAL */, NotFound /* ENOENT */, NoPower };

struct GpuStatistics {
  uint64_t submits = 0, retired = 0, failed = 0;
  uint64_t interrupts = 0, polled_interrupts = 0;
  uint64_t hangs = 0, recoveries = 0, soft_resets = 0, power_cycles = 0, recovery_failures = 0;
  uint64_t hang_detect_interrupts = 0;      // MISC_HANG_DETECT
  uint64_t ahb_errors = 0, protect_faults = 0, hw_faults = 0, other_errors = 0;
  uint32_t last_ahb_error = 0;              // RBBM_AHB_ERROR_STATUS
  uint32_t last_protect_status = 0;         // CP_PROTECT_STATUS; the register is (value & 0xFFFFF) >> 2, bit 24 a write
  uint32_t last_hw_fault = 0;               // CP_HW_FAULT
  uint32_t last_error_bits = 0;
  uint32_t scratch[8] = {};                 // CP_SCRATCH_REG0..7 at the last hang (2: the sequence number started last)
  uint64_t crash_dumps = 0, crash_dump_failures = 0;   // dumps captured completely / cut short by memory
  uint64_t power_ups = 0, power_downs = 0;
  uint64_t microcode_loads[3] = {};         // successful CP starts by MicrocodeLoad: registers, bootstrap, warm start
  uint64_t frequency_changes = 0;           // level changes made while powered (the clock or operating point and the bandwidth votes set)
  uint64_t frequency_failures = 0;          // level changes the platform refused (the level stayed)
};

// The GPU-side input of frequency scaling (15): busy cycles of RBBM_PERFCTR_RBBM_1 (counted at the core clock rate), summed over power cycles and
// soft resets, the always-on counter, and when they were read. A governor compares two samples (busy_permille) and picks an operating point.
struct GpuBusySample {
  uint64_t busy_cycles = 0;
  uint64_t always_on = 0;      // RBBM_ALWAYSON_COUNTER (raw; the last value read while powered)
  uint64_t time_us = 0;
  uint64_t core_rate_hz = 0;   // the rate the busy counter counts at
  bool powered = false;
};
// Busy share of the interval between two samples in 1/1000 (0..1000): busy cycles / (core rate x elapsed time). 0 for an empty or reversed interval.
uint32_t busy_permille(const GpuBusySample& before, const GpuBusySample& after);

class AdrenoA4xxGpu {
 public:
  struct Config {
    allocators::IAllocator* allocator = nullptr;
    driver::ITimeSource* time = nullptr;
    driver::IRegisterSpace* registers = nullptr;
    driver::IResourceControl* resources = nullptr;
    driver::IFirmwareSource* firmware = nullptr;
    driver::IInterruptLines* interrupts = nullptr;   // may be null: polled
    const driver::PlatformDevice* device = nullptr;
    const ChipInfo* chip = nullptr;
    bool has_interrupt = false;
    uint32_t interrupt = 0;
    bool level = true, active_high = true;
    bool iommu = false;                 // the node names an IOMMU (refused: see the header comment)
    uint32_t gmem_base = 0;             // RB_GMEM_BASE_ADDR source (the OCMEM offset)
    bool threads = true;                // start the housekeeping thread (tests that drive poll() themselves turn it off)
    driver::IRegisterSpace* shader_memory = nullptr;   // the 64 KiB shader-memory window for crash dumps (15), or null
    bool crash_dumps = true;            // capture a CrashDump at every hang, before recovery resets the GPU
    bool sptp_hardware_collapse = false;   // A430/A418: let the hardware collapse SP/TP when idle (KGSL SPTP_PC, off by default: 15)
    OppTable opps;                      // the node's operating points (build_opp_table); empty: the part's section 4 points
    bool frequency_scaling = true;      // the governor of AdrenoA4xxFrequency.hpp, run from poll() every 50 ms while powered
  };

  AdrenoA4xxGpu() = default;
  ~AdrenoA4xxGpu() { stop(); }
  AdrenoA4xxGpu(const AdrenoA4xxGpu&) = delete;
  AdrenoA4xxGpu& operator=(const AdrenoA4xxGpu&) = delete;

  // Loads the firmware, makes the ring, powers the GPU up and runs the start sequence once (so that a broken GPU fails here), then lets it suspend.
  // On failure nothing is left on, allocated or attached.
  [[nodiscard]] GpuStartError start(const Config& config);
  // Fails every outstanding submission, powers the GPU down, gives everything back.
  void stop();
  // Waits up to 1 s for the ring to drain, then powers down. False (and still running) when work did not finish.
  [[nodiscard]] bool suspend();
  void resume();

  [[nodiscard]] bool create_buffer(uint64_t bytes, GpuBuffer* out);
  void destroy_buffer(GpuBuffer* buffer);

  [[nodiscard]] GpuSubmitError submit(const GpuSubmit& submit, uint64_t* fence);
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us);
  // The work of the housekeeping thread: interrupts in polling mode, the deferred work without a thread, the hang check, runtime suspend.
  void poll();

  [[nodiscard]] ParamStatus get_param(GpuParam param, uint64_t* value);

  GpuStatistics statistics();
  // The dump of the last hang (null when there was none since the last call, or it could not be allocated). The caller owns it.
  UniquePointer<CrashDump> take_crash_dump();
  // The busy counters now (reads the GPU when it is powered; a powered-down GPU adds no busy cycles).
  GpuBusySample busy_sample();

  // Frequency scaling (4, 15). Level 0 is the fastest operating point. The level survives power-down: the GPU powers up at it again.
  OppTable operating_points();
  uint32_t frequency_level();
  // Off: the GPU goes to the fastest level the cooling state allows and stays there. False when the platform refused that change.
  [[nodiscard]] bool set_frequency_scaling(bool on);
  // Thermal cooling device (#cooling-cells = 2): state N forbids the N fastest levels (0 .. slowest level; more is clamped). A level that is now too
  // fast is left at once. False when the platform refused that change (the state is kept and the governor tries again at its next sample).
  [[nodiscard]] bool set_cooling_state(uint32_t state);
  uint32_t cooling_state();
  uint32_t max_cooling_state();
  // A boost (MSM_PREP_BOOST): the fastest level the cooling state allows at once, without waiting for the governor's next sample, which then decides
  // again from a new interval. Nothing while scaling is off (the GPU is already there). False when the platform refused the change.
  [[nodiscard]] bool boost_frequency();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  bool interrupt_driven() const { return attached_; }
  bool broken() const { return __atomic_load_n(&broken_, __ATOMIC_ACQUIRE); }
  const ChipInfo* chip() const { return config_.chip; }
  PowerStep last_power_failure() const { return power_failure_; }
  InitError last_init_failure() const { return init_failure_; }
  MicrocodeLoad last_microcode_load() const { return last_load_; }
  uint32_t pending() const { return __atomic_load_n(&pending_count_, __ATOMIC_ACQUIRE); }

 private:
  struct Pending {
    uint64_t fence = 0;
    GpuSubmit submit;
  };

  static bool interrupt_routine(void* context);
  static void work_routine(void* context);
  static void housekeeping_main(void* context);

  // (mutex_ held for all below)
  [[nodiscard]] bool power_on_locked();
  void power_off_locked();
  [[nodiscard]] bool hardware_start_locked(bool rams_kept = false);
  [[nodiscard]] bool build_fixup();
  [[nodiscard]] GpuSubmitError write_submission_locked(const Pending& pending);
  void service_locked();
  void retire_locked();
  void handle_errors_locked(uint32_t bits);
  void recover_locked();
  void fail_all_locked();
  void release_all();
  void bank_busy_counter_locked();
  GpuBusySample busy_sample_locked();
  void frequency_tick_locked(uint64_t now);
  [[nodiscard]] bool set_level_locked(uint32_t level);
  [[nodiscard]] bool gpu_idle_locked();

  Config config_;
  PowerPlan plan_;
  adreno_cs::FirmwareImage pm4_, pfp_;
  driver::DmaBuffer ring_memory_, memptrs_memory_;
  driver::DmaBuffer fixup_memory_;    // the power-on fixup buffer (A405, A420), built once (15)
  uint32_t fixup_dwords_ = 0;
  bool fixup_pending_ = false;        // the next submission calls it first
  adreno_cs::Ring ring_;
  adreno_cs::Memptrs memptrs_;
  driver::FenceTimeline timeline_;
  driver::DeferredWork work_;
  kernel::Mutex mutex_;
  kernel::Thread* housekeeping_ = nullptr;
  UniquePointer<ByteBuffer> pm4_bytes_, pfp_bytes_;
  struct Queue {
    Pending entries[kMaxInflight];
  };
  UniquePointer<Queue> queue_;        // the submissions in the ring, oldest at head_
  uint32_t head_ = 0, pending_count_ = 0;
  uint32_t last_context_ = 0;
  bool have_context_ = false;
  uint32_t interrupt_mask_ = kInterruptMask;
  uint64_t last_progress_us_ = 0, idle_since_us_ = 0;
  uint32_t last_seen_fence_ = 0;
  GpuStatistics stats_;
  UniquePointer<CrashDump> crash_dump_;
  uint64_t busy_base_ = 0;            // busy cycles counted before the last power-down or soft reset
  uint64_t last_always_on_ = 0;
  OppTable opps_;
  uint32_t level_ = 0, cooling_ = 0;
  bool scaling_ = true;
  bool have_sample_ = false;          // the governor's interval start: cleared at power-down (scaling stops with the power)
  GpuBusySample last_sample_;
  PowerStep power_failure_ = PowerStep::None;
  InitError init_failure_ = InitError::None;
  MicrocodeLoad last_load_ = MicrocodeLoad::Registers;
  bool attached_ = false;
  bool started_ = false;
  bool accepting_ = false;
  bool suspended_ = false;
  bool stopping_ = false;
  bool broken_ = false;
  bool powered_ = false;
  // Written by the interrupt routine, read by the deferred work: on its own line.
  alignas(kCacheLineBytes) uint32_t irq_bits_ = 0;
  uint32_t in_interrupt_ = 0;   // interrupt routines running (power-off waits for them before the clocks stop)
};

}  // namespace hardware::adreno_a4xx
