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

// One Adreno A7xx GPU as a whole (docs/Hardware/Qualcomm/AdrenoA7xx.md section 18.2, the bring-up order):
//
//   prepare()    the one-time probe of section 7.1: the register map over the windows of 4.1, the GPU address spaces on the GPU stream's context
//                bank (9.1, 9.2), the GMU's on the GMU stream's bank (9.3), the SQE image (8.1), the zap-shader decision (8.4), the GMU probe
//                (frequency, bandwidth and ACD tables, GMU image, HFI queues, RSCC/PDC once: AdrenoA7xxGmu::probe) and the kernel buffers (four
//                rings on chips with preemption, else one).
//   power_on()   section 7.2 (AdrenoA7xxGmu::power_up), 7.3 steps 1-31 (run_hw_init) and 32-42 (run_cp_start) under the OOB GPU_SET vote, then
//                submission restarts. The interrupt lines are attached by start(); every fast routine answers false while the GPU is off.
//   start()      prepare() + power_on() + the interrupt lines and the deferred work. On a failure everything is undone (nothing powered,
//                attached, mapped or allocated) and the error says which step failed.
//   suspend()    section 15.7: the rings drained (a ring that does not drain within kDrainTimeoutUs is a hang: recovered, and the suspend
//                refused), steps 1-9 (AdrenoA7xxGmu::power_down), then step 10 (each ring's read-pointer shadow zeroed, the preemption records
//                reset). resume() is power_on().
//   recover()    section 15.9: the GMU half (AdrenoA7xxGmu::recover: SQE halt, forced off, CX collapse; the A702's halt and reset pulse), the
//                submission the hang is blamed on (the oldest one in flight on the ring the CP was running) completed as failed, power_on(),
//                and every other submission still in flight written to its ring again in order. A power-up that fails after a recovery loses
//                the device: every fence in flight fails and later submits are refused.
//   submit() / wait()   section 10.3 through AdrenoA7xxSubmitter, one driver::FenceTimeline per ring; a submit is kept (its commands copied) until
//                it retires, for the replay.
//
// Interrupts (section 14): the GPU line's fast routine runs the handler of 14.1 (keep-alive, the fence-allow poll, read and clear, the bits in
// the document's order, keep-alive off) with a time source that never sleeps (the 1 us poll interval is a short spin). What it finds is
// recorded in atomics and handed to the deferred work: retirement and the preemption trigger check (CP_CACHE_FLUSH_TS), the preemption
// completion (CP_SW), recovery (HANG_DETECT, CP_HW_ERROR, a fatal software-fuse violation). The GMU lines (14.4) run AdrenoA7xxGmu's fast
// routines; their faults (watchdog, CM3 fault) lead to recovery. Without interrupt lines (attach() false) or without a thread, poll() runs
// the fast routines and the deferred work, and wait() calls it while it waits.
//
// Hang detection (15.9): the hardware HANG_DETECT interrupt, the preemption watchdog (10.6), and a software check every kHangCheckUs that
// compares the CP position (CP_IB1_BASE, CP_IB1_REM_SIZE, CP_IB2_BASE, CP_IB2_REM_SIZE, CP_ROQ_AVAIL_RB.REM) and the current ring's fence with
// the previous sample while work is in flight. The software check is skipped on chips with IFPC (GX may be off). It runs from poll() and from
// wait() (there is no timer thread of its own).
//
// Locking: `control_` (a kernel::Mutex) serializes everything that changes the power state or the GMU (start, stop, suspend, resume, the
// deferred work, recovery, the hang check, poll); submit() takes it too, so a submit never meets a GPU that is being powered down or
// recovered. The fast routines take no lock: they read `powered_` (an atomic) and touch only registers and atomics. wait() takes no lock
// except while it polls. Lock order: control_, then the submitter's, then the ring schedule's, then the memory objects'.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxGmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuGpuInit.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a7xx {

inline constexpr uint64_t kHangCheckUs = 500'000;     // the software hang-check period (the document gives none: gap in the status file)
inline constexpr uint64_t kDrainTimeoutUs = 1'000'000; // suspend: how long the rings may take to drain (the idle wait of 15.6)
inline constexpr uint64_t kPollIntervalUs = 100;      // wait() without a thread or an interrupt line
inline constexpr uint64_t kWaitSliceUs = 10'000;      // wait() with a thread: the slice between hang checks

// Everything the device is built from. The windows and banks must outlive the device; any optional service may be null.
struct DeviceConfig {
  const ChipConfig* chip = nullptr;
  const adreno_gmu::ChipInfo* gmu_chip = nullptr;
  BoardResources board{};                      // read_board()'s result
  uint32_t speed_bin_fuse = 0;                 // the raw fuse value (section 1.2), 0 without a cell
  uint32_t supported_hw = 0;                   // the speed bin's OPP mask, 0: no filtering
  // Section 4.1. The GMU-node windows are null on the A702.
  driver::IRegisterSpace* gpu = nullptr;
  driver::IRegisterSpace* gmu = nullptr;
  uint64_t gmu_offset = 0;                     // gmu window start - gpu window start (bytes)
  driver::IRegisterSpace* rscc = nullptr;
  driver::IRegisterSpace* pdc = nullptr;
  driver::IRegisterSpace* cx_mem = nullptr;
  // Section 4.3 / 9.2 / 9.3: the context banks the system SMMU set up for the GPU and GMU streams (integration request R1). The GMU bank is
  // needed only on GMU chips.
  driver::IRegisterSpace* gpu_bank = nullptr;
  driver::IRegisterSpace* gmu_bank = nullptr;
  GpuSmmuConfig smmu{};
  // Services.
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  driver::IResourceControl* resources = nullptr;
  driver::IFirmwareSource* firmware = nullptr;
  driver::IInterruptLines* interrupts = nullptr;     // null: polled
  const driver::PlatformDevice* gpu_device = nullptr;
  adreno_gmu::IAdrenoGmuCommandDb* command_db = nullptr;   // integration request R3; required on GMU chips
  adreno_gmu::IAdrenoGmuAoss* aoss = nullptr;              // R2
  adreno_gmu::IAdrenoGmuLlcc* llcc = nullptr;              // R4
  adreno_gmu::IAdrenoGmuSecureWorld* secure = nullptr;     // R4
  adreno_gmu::IAdrenoGmuDomains* domains = nullptr;        // R4
  uint32_t rings = 0;                          // 0: four with the PREEMPTION quirk, else one (section 10.1)
};

enum class DeviceError : uint8_t {
  None,
  BadConfig,        // a required window or service is missing, or the chip and its AdrenoGmu entry disagree
  NoContextBank,    // no context bank for the GPU (or, on a GMU chip, the GMU) stream: the system SMMU driver is missing (R1)
  RegisterMap,      // the windows do not cover the chip's registers (AdrenoGmuRegisterMap::bind)
  GpuMemory,        // the GPU address spaces could not be set up (`memory` says why)
  GmuMemory,        // the GMU address space could not be set up
  NoSqe,            // the SQE image is not installed
  BadSqe,           // the SQE image did not validate or could not be uploaded (`sqe`)
  Zap,              // the zap-shader decision failed or was deferred (`zap`)
  GmuProbe,         // AdrenoA7xxGmu::probe failed (`gmu_probe`)
  Buffers,          // the kernel buffers could not be allocated
  PowerUp,          // section 7.2 failed (`power`)
  GxTimeout,        // the OOB GPU_SET for the hardware init was not acknowledged
  HwInit,           // section 7.3 steps 1-31 refused its input
  CpStart,          // steps 32-42 failed (`cp`)
  NotPrepared,      // power_on() before prepare(), or after the device was lost
  Lost,             // a recovery could not bring the GPU back
};
const char* device_error_name(DeviceError error);

struct DeviceReport {
  DeviceError error = DeviceError::NotPrepared;
  MemoryStatus memory = MemoryStatus::Ok;
  adreno_gmu::AdrenoGmuSqe::Status sqe = adreno_gmu::AdrenoGmuSqe::Status::Ok;
  adreno_gmu::AdrenoGmuZap::Result zap = adreno_gmu::AdrenoGmuZap::Result::Ready;
  GmuProbeReport gmu_probe{};
  GmuPowerUpReport power{};
  HwInitReport hw_init{};
  CpStartReport cp{};
  bool ok() const { return error == DeviceError::None; }
};

// Why a recovery ran (section 15.9's list).
enum class RecoveryCause : uint8_t {
  HangInterrupt, CpError, FuseViolation, Preemption, SoftwareHang, GmuFault, DrainTimeout, Doorbell, RingFull, Explicit,
};
const char* recovery_cause_name(RecoveryCause cause);

struct DeviceRecovery {
  RecoveryCause cause = RecoveryCause::Explicit;
  GmuRecoveryReport gmu{};
  bool blamed = false;            // a submission was failed for the hang
  uint32_t blamed_ring = 0;
  uint32_t blamed_seqno = 0;
  uint32_t replayed = 0;          // submissions written to the rings again
  DeviceError power = DeviceError::None;   // power_on() after the reset; not None: the device is lost
};

// One submission from user space (section 10.3): the command buffers are copied, so the view need not outlive the call.
struct DeviceSubmit {
  uint32_t ring = 0;
  ArrayView<const adreno_cs::SubmitCmd> cmds;
  uint64_t ttbr0 = 0;
  uint16_t asid = 0;
  uint32_t context_seqno = 0;
  bool sysprof = false;
  bool allow_preempt = false;
};

class AdrenoA7xxDevice {
 public:
  explicit AdrenoA7xxDevice(const DeviceConfig& config);
  ~AdrenoA7xxDevice();
  AdrenoA7xxDevice(const AdrenoA7xxDevice&) = delete;
  AdrenoA7xxDevice& operator=(const AdrenoA7xxDevice&) = delete;

  [[nodiscard]] DeviceError prepare();
  [[nodiscard]] DeviceError power_on();
  [[nodiscard]] DeviceError start();
  // Drains, powers down, detaches the lines, releases everything prepare() set up. The device may be started again.
  void stop();
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();

  [[nodiscard]] SubmitStatus submit(const DeviceSubmit& request, uint64_t* fence);
  // FenceStatus::Failed for a submission abandoned by a recovery or a lost device.
  [[nodiscard]] driver::FenceStatus wait(uint32_t ring, uint64_t fence, uint64_t timeout_us);
  // The fast routines when the lines are not attached, the deferred work when there is no thread, and the hang check.
  void poll();
  // Section 15.9 on request (also what the deferred work runs).
  DeviceRecovery recover(RecoveryCause cause);
  // One software hang-check tick (normally from poll()/wait()): true when it found a hang (and recovered).
  [[nodiscard]] bool hang_check();

  // A per-process address space (section 9.1).
  [[nodiscard]] MemoryStatus create_process_space(bool user_managed, UniquePointer<adreno_cs::AdrenoCsAddressSpace>* out);
  [[nodiscard]] ParamStatus query_param(Param param, uint64_t* value);

  // Performance counters (PerfCounters companion; section 10.5 for the power-up list). select: programs `countable` into counter `counter`
  // of group `group` (an index of tables::kPerfGroups) with the pipe's aperture, and adds it to the dynamic part of the power-up list so that
  // the CP restores it across IFPC and preemption; the device also keeps it and programs it again after every power-up (slumber, resume,
  // recovery). release: drops it from both. read: the 64-bit count (high, low, high). All need the GPU powered and take GX for the access.
  [[nodiscard]] PerfStatus select_perf_counter(uint32_t group, uint32_t counter, uint32_t countable);
  [[nodiscard]] PerfStatus release_perf_counter(uint32_t group, uint32_t counter);
  [[nodiscard]] PerfStatus read_perf_counter(uint32_t group, uint32_t counter, uint64_t* value);
  uint32_t perf_selections() const { return perf_count_; }
  // Selections that could not be programmed again at the last power-up (the list was locked or full): they no longer count.
  uint32_t perf_restore_failures() const { return perf_restore_failures_; }

  const DeviceReport& report() const { return report_; }
  const DeviceRecovery& last_recovery() const { return last_recovery_; }
  bool prepared() const { return prepared_; }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  bool lost() const { return lost_; }
  bool lines_attached() const { return gpu_line_attached_; }
  bool threaded() const { return work_.threaded(); }
  uint32_t rings() const { return buffers_.rings(); }
  uint64_t faults() const { return faults_; }
  uint32_t bus_errors() const { return __atomic_load_n(&bus_errors_, __ATOMIC_ACQUIRE); }
  uint32_t fuse_violations() const { return __atomic_load_n(&fuse_violations_, __ATOMIC_ACQUIRE); }
  uint32_t fence_timeouts() const { return __atomic_load_n(&fence_timeouts_, __ATOMIC_ACQUIRE); }
  const CpError& last_cp_error() const { return last_cp_error_; }
  const ChipConfig& chip() const { return *config_.chip; }
  const AdrenoA7xxGmu& gmu() const { return gmu_; }
  const AdrenoA7xxGpuMemory& gpu_memory() const { return gpu_memory_; }
  // The 3D device's buffers come from here (AdrenoA7xxDeviceQueue).
  AdrenoA7xxGpuMemory& gpu_memory() { return gpu_memory_; }
  AdrenoA7xxKernelBuffers& kernel_buffers() { return buffers_; }
  AdrenoA7xxSubmitter& submitter() { return submitter_; }
  adreno_gmu::AdrenoGmuRegisterMap& map() { return map_; }
  uint32_t inflight(uint32_t ring);

  // The fast routines (interrupt context).
  static bool on_gpu_line(void* context);
  static bool on_gmu_line(void* context);
  static bool on_hfi_line(void* context);

 private:
  // What the GPU fast routine hands to the deferred work.
  enum Event : uint32_t {
    kEventRetire = 1u << 0,
    kEventPreempt = 1u << 1,
    kEventHang = 1u << 2,
    kEventCpError = 1u << 3,
    kEventFuseFatal = 1u << 4,
    kEventGmu = 1u << 5,
    kEventFenceTimeout = 1u << 6,
  };
  class Sink;
  class SpinTime;
  struct Pending {
    explicit Pending(allocators::IAllocator& allocator) : cmds(allocator) {}
    List<adreno_cs::SubmitCmd> cmds;
    SubmitRequest request{};
    uint64_t fence = 0;
    uint32_t seqno = 0;
  };
  struct HangSample {
    bool valid = false;
    uint64_t taken_us = 0;
    uint32_t ring = 0, fence = 0;
    uint64_t ib1_base = 0, ib2_base = 0;
    uint32_t ib1_rem = 0, ib2_rem = 0, roq_rem = 0;
  };

  struct PerfSelection {
    uint8_t group = 0, counter = 0;
    uint32_t countable = 0;
  };
  static constexpr uint32_t kMaxPerfSelections = 64;

  [[nodiscard]] PerfStatus program_perf_locked(const PerfRegisters& r, uint32_t countable);
  void restore_perf_locked();
  [[nodiscard]] DeviceError prepare_locked();
  void unprepare_locked();
  [[nodiscard]] DeviceError power_on_locked();
  void power_off_locked(bool hung);
  void attach_lines();
  void detach_lines();
  static void on_work(void* context);
  void work_locked();
  void retire_locked();
  DeviceRecovery recover_locked(RecoveryCause cause);
  [[nodiscard]] bool hang_check_locked();
  void fail_all_locked();
  [[nodiscard]] bool drain_locked();
  Pending* find_pending_locked(uint32_t ring, uint64_t fence);
  void quiesce();
  void post(uint32_t events) {
    __atomic_fetch_or(&events_, events, __ATOMIC_ACQ_REL);
    work_.signal();
  }

  DeviceConfig config_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  adreno_gmu::AdrenoGmuRegisterMap map_;
  AdrenoA7xxGpuMemory gpu_memory_;
  AdrenoA7xxGmuMemory gmu_memory_;
  UniquePointer<adreno_cs::AdrenoCsContextBank> gpu_bank_;
  adreno_gmu::AdrenoGmuSqe sqe_;
  adreno_gmu::AdrenoGmuZap zap_;
  AdrenoA7xxGmu gmu_;
  AdrenoA7xxKernelBuffers buffers_;
  AdrenoA7xxSubmitter submitter_;
  UbwcValues ubwc_{};
  driver::FenceTimeline timelines_[kMaxRings];
  Hive<Pending> pending_;            // the submissions in flight (control_ held)
  driver::DeferredWork work_;
  mutable kernel::Mutex control_;
  DeviceReport report_{};
  DeviceRecovery last_recovery_{};
  HangSample sample_{};
  CpError last_cp_error_{};
  uint64_t faults_ = 0;
  uint32_t ring_count_ = 0;
  bool prepared_ = false, lost_ = false, started_ = false;
  bool gpu_line_attached_ = false, gmu_lines_attached_ = false;
  // Shared with the fast routines.
  bool powered_ = false;
  uint32_t events_ = 0;
  uint32_t cp_error_slot_ = 0;       // 0 free, 1 being written by the fast routine, 2 irq_cp_error_ holds an error for the deferred work
  CpError irq_cp_error_{};
  uint32_t in_irq_ = 0;              // fast routines running now (power-down waits for 0)
  uint32_t bus_errors_ = 0, fuse_violations_ = 0, fence_timeouts_ = 0;
  PerfSelection perf_[kMaxPerfSelections]{};
  uint32_t perf_count_ = 0, perf_restore_failures_ = 0;
};

}  // namespace hardware::adreno_a7xx
