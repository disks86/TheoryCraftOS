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

// The running Adreno A6xx: ring 0, submission, completion, hang detection, recovery, suspend and resume (docs/Hardware/Qualcomm/AdrenoA6xx.md
// 6.2, 7.1 steps 4-6, 10.1-10.5, 14.2, 15.1, 15.2, 15.5, 15.6 and 18 items 4, 6-11).
//
//   start()            ring memory (AdrenoA6xxRingMemory), power up (IAdrenoA6xxPower: the GMU or the wrapper clocks and the system cache), hw_init
//   submit()           10.2 through adreno_cs::emit_submit with the A6xx registers (RBBM_PERFCTR_CP(0), CP_SCRATCH(2)), the page-table switch of
//                      10.4 when the context changes, the WPTR kick through the fenced doorbell (6.2) on GMU parts; one FenceTimeline fence per
//                      submit, in sequence-number order
//   interrupts         interrupt_routine() is the fast routine (AdrenoA6xxInterrupts: status latched and cleared); service() is the deferred half:
//                      14.2 steps 3-8, CP_CACHE_FLUSH_TS retires every submit up to memptrs.fence (10.3), RBBM_HANG_DETECT and the software hang
//                      check start recovery
//   hang check         every 250 ms while submits are in flight (AdrenoA6xxHangMonitor over adreno_cs::AdrenoCsHangCheck with the IB1/IB2 progress snapshot and 3 extra
//                      periods, 10.3); run from poll(), which every wait loop and service() call
//   recovery           15.6 through adreno_cs::recover (run_recovery): the hung submit's fence fails, SQE halted (GX on), wrapper and RGMU parts halt the bus and
//                      pulse the software reset (not on A610), the GPU is forced off and powered up again, hw_init runs, the submits after the
//                      hung one are written to the ring again
//   suspend / resume   idle wait (10.5), power down (15.1, 15.2), read-pointer shadow zeroed; resume powers up and runs hw_init
//   counters           PERFCNTR_CONFIG's state (perfcntrs(), AdrenoA6xxPerfStream.hpp): every power-up writes the stream's select programming to
//                      the ring after hw_init, every power-down ends the sample sequence, and while a stream is open the page-table switch keeps
//                      the counters; samples are read under the device lock while powered
//
// Locking. `mutex_` (a kernel::Mutex) serializes everything that touches the ring, the schedule's admission, the in-flight records and the
// power state: submit, service, the hang check, recovery, suspend, resume and stop. It is never held while waiting on a fence. The fast routine
// takes no lock: it reads `powered_` and the registers, and ORs the status into `pending_` (atomics only). Lock order: `mutex_`, then the
// memory's, then the address space's and the schedule's own locks.
//
// Without an interrupt line (interrupt_attached() false) poll() calls the fast routine itself; without a thread (DeferredWork::start failed, as
// with tests/KernelStubs.cpp) poll() runs the deferred half. So the device works polled, single-threaded, and with interrupts and a thread.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxHang.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPerfStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxSnapshot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCrashDumper.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuGpuInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::adreno_a6xx {

// The power side of the device (7.1 steps 4-5, 15.1, 15.2, 15.6 step 3): the GMU power cycle on GMU parts, the wrapper clocks and domains on
// GMU-wrapper parts, the RGMU on the A612, each with the system cache. Implemented by the unit's power classes; tests use a fake.
class IAdrenoA6xxPower {
 public:
  // Powers the GPU up so that hw_init can run (GMU parts: the GMU is booted and the OOB object usable). On failure nothing stays on.
  [[nodiscard]] virtual bool power_up() = 0;
  // The orderly power-down of suspend: system cache off, bus halt with GX, clocks, domains and votes released.
  virtual void power_down() = 0;
  // Recovery (15.6 step 3): takes the GPU down whatever state it is in, so that the CX domain collapses (waiting up to 1 s for it). power_up()
  // follows.
  virtual void force_off() = 0;
  // Called with the device's lock held while the GPU is powered (the deferred half and every poll()): true when the power side saw a fault that
  // needs the recovery of 15.6 (the A612 RGMU's firmware error, 15.2). The power side has already done its own part of the fault handling (the
  // RGMU fault halt). Parts whose power side reports no faults keep the default.
  [[nodiscard]] virtual bool poll_fault() { return false; }
  // The A630-family GMU: the firmware start of the last power_up() left the BOOT_SLUMBER request set, which hw_init's step 38 clears
  // (AdrenoGmu.md 7.4). Every other part keeps the default.
  [[nodiscard]] virtual bool boot_slumber_held() const { return false; }
  // hw_init ran to its end in this power cycle (step 38 released the OOB votes it took).
  virtual void gpu_initialized() {}

 protected:
  IAdrenoA6xxPower() = default;
  ~IAdrenoA6xxPower() = default;
};

struct AdrenoA6xxGpuConfig {
  adreno_gmu::AdrenoGmuRegisterMap* map = nullptr;        // bound to the GPU block and the GMU (or wrapper) window
  driver::IRegisterSpace* gmu_space = nullptr;           // the `gmu` window itself (the doorbell's AHB fence status register); GMU parts
  ChipInfo chip;
  adreno_gmu::PowerControl power = adreno_gmu::PowerControl::Gmu;   // from the probe
  adreno_gmu::AdrenoGmuOob* oob = nullptr;               // GMU parts
  const UbwcProgram* ubwc = nullptr;
  AdrenoA6xxGpuMemory* memory = nullptr;
  const adreno_gmu::AdrenoGmuSqe* sqe = nullptr;         // loaded (load_sqe)
  adreno_cs::ZapResult zap = adreno_cs::ZapResult::NoNode;
  adreno_gmu::IAdrenoGmuSecureWorld* secure = nullptr;   // may be null
  IAdrenoA6xxPower* power_ops = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  driver::IRegisterSpace* cx_dbgc = nullptr;              // the `cx_dbgc` window (CX debug bus, 6.6); may be null
  bool capture_on_fault = true;                          // 15.6 step 1: capture the state (6.4-6.6) before the recovery halts the CP
};

// One submit's command buffers and the address space it runs in (10.2, 10.4).
struct AdrenoA6xxSubmission {
  ArrayView<const adreno_cs::SubmitCmd> cmds;
  uint32_t context_id = 0;          // the submitting context (never 0: 0 means "none ran yet" in the schedule)
  bool has_pagetable = false;       // the context has its own TTBR0 table (per-process address space)
  uint64_t ttbr0 = 0;
  uint16_t asid = 0;
  bool sysprof = false;             // MSM_PARAM_SYSPROF: keep performance counters (no SRAM re-initialisation)
};

enum class GpuStatus : uint8_t {
  Ok,
  BadConfig,      // a required part of the configuration is missing
  BadArgument,    // a submit with no command buffer, context 0, or a command buffer the emitter refuses
  OutOfMemory,
  PowerUp,        // IAdrenoA6xxPower::power_up failed
  HwInit,         // hw_init failed (the report says where)
  NotRunning,     // not started, stopped or suspended
  QueueFull,      // 8 submits stayed in flight for the whole wait (1 s)
  RingFull,       // the CP did not free ring space within 1 s
  Busy,           // suspend: the GPU did not go idle within 1 s
  Lost,           // recovery failed: the device is given up; every in-flight fence failed
};
const char* gpu_status_name(GpuStatus status);

class AdrenoA6xxGpu final : public adreno_cs::uapi::IParamSource, private IAdrenoA6xxPerfDevice {
 public:
  static constexpr uint32_t kRing = 0;
  static constexpr uint64_t kQueueWaitUs = 1'000'000;
  static constexpr uint64_t kPollIntervalUs = 100;

  explicit AdrenoA6xxGpu(const AdrenoA6xxGpuConfig& config);
  AdrenoA6xxGpu(const AdrenoA6xxGpu&) = delete;
  AdrenoA6xxGpu& operator=(const AdrenoA6xxGpu&) = delete;
  ~AdrenoA6xxGpu() { stop(); }

  // 18 items 3-6. False leaves the GPU powered down and nothing allocated; `last_init()` says why hw_init failed.
  [[nodiscard]] GpuStatus start();
  // Waits up to 1 s for idle, powers down, fails what is still in flight, frees the ring.
  void stop();
  [[nodiscard]] GpuStatus suspend();
  [[nodiscard]] GpuStatus resume();

  // 10.2. `fence` gets the job's fence on the timeline (also on Lost/NotRunning failures it is left 0).
  [[nodiscard]] GpuStatus submit(const AdrenoA6xxSubmission& job, uint64_t* fence);
  // Waits for a fence, pumping the device (poll()) every 100 us of the time source.
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us);
  driver::FenceTimeline& timeline() { return timeline_; }

  // --- interrupts ---
  // The fast routine for IInterruptLines::attach (context: this object).
  static bool interrupt_routine(void* context);
  // For the power side's own interrupt lines (the RGMU's `kgsl_oob` / `kgsl_rgmu`, context: this object): schedules the deferred half, which
  // asks IAdrenoA6xxPower::poll_fault(). Any context; touches only the deferred-work signal.
  static void power_fault_routine(void* context);
  // Power-side faults that started a recovery (poll_fault()).
  uint32_t power_faults() const { return power_faults_; }
  // The instance attached the routine to the GPU's line; without it poll() polls the status.
  void set_interrupt_attached(bool attached) { irq_attached_ = attached; }
  bool interrupt_attached() const { return irq_attached_; }
  // Interrupt handling, retiring and the hang check, from wherever the device is pumped (wait loops, the instance's own loops).
  void poll();
  // The deferred half (the DeferredWork routine, or called by poll() without a thread).
  void service();

  // --- state ---
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  bool lost() const { return lost_; }
  bool suspended() const { return suspended_; }
  const HwInitReport& last_init() const { return last_init_; }
  const InterruptReport& last_interrupt() const { return last_interrupt_; }
  uint32_t recoveries() const { return recoveries_; }
  uint32_t inflight() const { return schedule_.inflight(kRing); }
  uint32_t last_issued() const { return schedule_.last_issued(kRing); }
  AdrenoA6xxRingMemory& ring_memory() { return ring_memory_; }
  const adreno_cs::RptrPolicy& rptr_policy_in_use() const { return policy_; }
  // Error interrupts seen (the bits of kReportedErrors, CP_HW_ERROR) since start.
  uint32_t error_interrupts() const { return error_interrupts_; }
  // What the last recovery did.
  const AdrenoA6xxRecoveryResult& last_recovery() const { return last_recovery_; }
  // The state captured by the last recovery (15.6 step 1, 6.4-6.6) and how the capture went. Read only while no recovery runs (the device's
  // lock is not taken: a debugger or the fault log reads it after recovery returned).
  const AdrenoA6xxSnapshot& last_snapshot() const { return snapshot_; }
  const CaptureReport& last_capture() const { return last_capture_; }

  // adreno_cs::uapi::IParamSource (17: TIMESTAMP, FAULTS, SUSPENDS).
  [[nodiscard]] bool read_always_on(uint64_t* value) override;
  uint64_t global_faults() override { return faults_; }
  uint64_t suspends() override { return suspends_; }

  // PERFCNTR_CONFIG (AdrenoCommandStream.md 17.6): the counter reservations and the sample stream of this GPU.
  AdrenoA6xxPerfcntrs& perfcntrs() { return perfcntrs_; }

 private:
  // One in-flight submit, kept for re-submission after recovery (15.6 step 4). Indexed by seqno % 8.
  struct Inflight {
    bool used = false;
    uint64_t fence = 0;
    uint32_t seqno = 0;
    uint32_t context_id = 0;
    bool has_pagetable = false, sysprof = false;
    uint64_t ttbr0 = 0;
    uint16_t asid = 0;
  };
  class Recovery;
  friend class Recovery;

  static void work_routine(void* context);
  [[nodiscard]] GpuStatus power_up_and_init_locked();
  // Builds and writes one submit (`seqno` already admitted) to the ring and rings the doorbell.
  [[nodiscard]] GpuStatus emit_locked(uint32_t slot, ArrayView<const adreno_cs::SubmitCmd> cmds);
  [[nodiscard]] bool build_stream_locked(uint32_t slot, ArrayView<const adreno_cs::SubmitCmd> cmds, List<uint32_t>& stream, bool* where_am_i);
  void retire_locked();
  void hang_check_locked();
  void recover_locked();
  void fail_inflight_locked();
  void release_slot_locked(uint32_t slot);
  bool gmu_part() const { return host_has_gmu(config_.chip, config_.power); }
  // IAdrenoA6xxPerfDevice.
  void perf_reprogram() override;
  void perf_sample() override;
  driver::ITimeSource& perf_time() override { return *config_.time; }
  // Writes the stream's select programming (if one is open) to the ring as kernel packets, outside any submit.
  void emit_perf_selects_locked();

  AdrenoA6xxGpuConfig config_;
  mutable kernel::Mutex mutex_;
  adreno_cs::RptrPolicy policy_{};
  AdrenoA6xxRingMemory ring_memory_;
  adreno_cs::AdrenoCsRingSchedule schedule_{1};
  AdrenoA6xxHangMonitor hang_check_;
  driver::FenceTimeline timeline_;
  driver::DeferredWork work_;
  Inflight inflight_[adreno_cs::kMaxInflightPerRing];
  List<adreno_cs::SubmitCmd> cmds_[adreno_cs::kMaxInflightPerRing];
  HwInitReport last_init_{};
  adreno_gmu::AdrenoGmuCrashDumper dumper_;   // allocated at the first capture, released by stop()
  AdrenoA6xxSnapshot snapshot_;
  CaptureReport last_capture_{};
  InterruptReport last_interrupt_{};
  AdrenoA6xxRecoveryResult last_recovery_{};
  uint64_t next_hang_check_us_ = 0;
  uint32_t recoveries_ = 0;
  uint32_t error_interrupts_ = 0;
  uint32_t power_faults_ = 0;
  uint64_t faults_ = 0, suspends_ = 0;
  bool irq_attached_ = false;
  bool work_threaded_ = false;
  bool started_ = false;
  bool lost_ = false;
  bool suspended_ = false;
  bool recovery_requested_ = false;
  // Read by the fast routine: atomics only, on their own line (the routine writes pending_ from any core).
  alignas(kCacheLineBytes) bool running_ = false;
  bool powered_ = false;
  uint32_t pending_ = 0;
  // Last, so that it goes first: its sampling thread calls perf_sample() until it is joined.
  alignas(kCacheLineBytes) AdrenoA6xxPerfcntrs perfcntrs_;
};

}  // namespace hardware::adreno_a6xx
