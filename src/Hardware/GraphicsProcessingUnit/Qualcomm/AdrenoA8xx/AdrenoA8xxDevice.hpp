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

// One A8xx GPU (docs/Hardware/Qualcomm/AdrenoA8xx.md), the parts of the unit put together:
//
//   start()     section 7 "Probe" (the kernel address space on the GPU's context bank, the firmware files, the record sizes, the GPU buffers, the
//               SQE/AQE copies, the power-up list, the GMU memory and tables), then the first power-up: the GMU resume, the zap shader (once per
//               boot), hw_init steps 1-31, the submitter, the interrupt lines. A failure at any step undoes every earlier one.
//   submit()    section 10 on the kernel rings (AdrenoA8xxSubmitter), with the SMMU stall policy's re-arm (section 9).
//   wait()      a ring fence, pumping the interrupt half where there is no thread or no line.
//   service()   the thread half of the three lines: the GMU faults (watchdog bite, CM3 fault: the GMU hung), the RBBM interrupt in the order of
//               section 14 inside AdrenoGmu's keep-alive guard, the SMMU fault, the preemption watchdog and the submission timeout.
//   recover()   section 15 "Hang detection and recovery": the submitter stopped, the SQE halted while GX is on (step 1), the GPU state
//               captured (step 2, AdrenoA8xxSnapshot: over AHB while the SMMU holds a faulting transaction), the stalled SMMU transaction
//               terminated, the GMU stopped (forced off when it hung) and the CX GDSC collapsed (step 3, its report kept), every submission
//               in flight dropped with its fence failed, then the GMU resumed and hw_init run again (step 4).
//   capture_state()  the state capture on demand (section 15 "GPU state capture"); an SMMU fault whose transaction the stall policy holds for a
//               dump gets one too, before the transaction is terminated.
//   suspend()   the rings drained (1 s), then slumber (section 15 "IFPC and slumber"; forced off when the GPU did not drain or the GMU hung)
//               and the power-down; resume() powers up as start() does, without the probe part.
//
// The fast interrupt routines run in interrupt context on any core: they read a power gate (atomic) and, only while the GPU is powered, the
// device's status registers, then signal the deferred work. Without an attached line, poll() (called by wait() and by the owner) runs them.
//
// Locking. Lock order: `lock_` (power state: start, stop, suspend, resume, recovery and the thread half), then `fault_lock_` (the SMMU stall
// policy), then the submitter's mutex, then the aperture's, then a FenceTimeline's. submit() takes only the last four, so it never waits for a
// recovery to finish: a submission during recovery is refused (SubmitStatus::NotRunning).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxFault.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxSnapshot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxZap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPowerUpList.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a8xx {

// Section 15 "Hang detection": the generic submission timeout. The document names the watchdog without a value; 500 ms is Linux's hang-check
// period (a fact, not code). A ring whose memstore fence has not moved for this long while it has work in flight is hung.
inline constexpr uint64_t kSubmitTimeoutUs = 500'000;
// The drain before a suspend (section 15 "GPU idle test": the kernel's wait spins up to 1 s).
inline constexpr uint64_t kSuspendDrainUs = 1'000'000;
inline constexpr uint64_t kPollIntervalUs = 100;
// Waiting in a thread: the fence is waited for in slices of this much, with the housekeeping (watchdogs) between them.
inline constexpr uint64_t kWaitSliceUs = 10'000;

struct DeviceLines {
  bool has_gpu = false, has_hfi = false, has_gmu = false, has_smmu = false;
  uint32_t gpu = 0, hfi = 0, gmu = 0, smmu = 0;   // PlatformInterrupt::number (the GIC INTID on AArch64)
};

struct DeviceConfig {
  const ChipInfo* chip = nullptr;
  uint32_t chip_id = 0;                          // from the compatible (the slice nibble is added after the GMU boot on GEN2)
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  driver::IInterruptLines* interrupts = nullptr;   // optional: without it every line is polled
  driver::IFirmwareSource* firmware = nullptr;
  // The windows of section 4.
  driver::IRegisterSpace* gpu = nullptr;         // kgsl_3d0_reg_memory (RSCC at +0x50000 inside it)
  driver::IRegisterSpace* gmu = nullptr;         // the GMU region
  uint64_t gmu_offset = 0;                       // gmu base - gpu base
  driver::IRegisterSpace* cx_mem = nullptr;
  uint64_t cx_mem_offset = 0x9e000;              // cx_mem base - gpu base (section 4: 0x03d9e000 on all three SoCs)
  driver::IRegisterSpace* cx_dbgc = nullptr;     // optional `cx_dbgc` region (the state capture's CX debug bus)
  uint64_t cx_dbgc_offset = uint64_t{kCxDbgcFirstRegister} * 4;   // cx_dbgc base - gpu base
  driver::IRegisterSpace* smmu_bank = nullptr;   // the GPU's context bank in the Adreno SMMU (from the SMMU unit)
  DeviceLines lines;
  GmuSoc soc;
  UbwcPlatform ubwc;
  ZapNode zap;
  uint32_t rings = 4;                            // 1 to 4; more than one turns preemption on
  uint32_t ias = 48;                             // the kernel space's input size (not in the document: the SMMU's)
  bool coherent_walk = false;                    // the SMMU's walker sees the CPU caches (dma-coherent)
  PreemptConfig preempt;
  // Section 15 "GPU state capture": what a capture collects (kSnapshot* bits; 0: no capture at recovery and for SMMU faults) and its size cap.
  uint32_t snapshot_parts = kSnapshotAll;
  uint64_t snapshot_max_dwords = 4u << 20;
};

enum class DeviceStep : uint8_t {
  None,
  Input,          // a required part of the configuration is missing or out of range
  OutOfMemory,    // an object of the device could not be allocated
  AddressSpace,   // the kernel address space could not be built
  SmmuBank,       // the context bank did not take the kernel table (TLB sync timeout)
  Firmware,       // a firmware file is missing or damaged (firmware_status())
  Buffers,        // the GPU buffers could not be allocated
  Microcode,      // the SQE/AQE images could not be copied
  PowerUpList,    // the power-up list could not be allocated
  Gmu,            // the GMU memory or tables (gmu_prepare())
  Ubwc,           // the platform's UBWC values are out of range
  Resume,         // the GMU did not come up (gmu_resume())
  ZapRetry,       // the secure world is not up yet: try start() again later
  HwInit,         // hw_init failed (cp_start())
  Submitter,      // the submitter refused the buffers
  Lost,           // a recovery could not bring the GPU back: the device is off and refuses work
};
const char* device_step_name(DeviceStep step);

enum class DeviceState : uint8_t { Off, Running, Suspended, Lost };

class AdrenoA8xxDevice {
 public:
  AdrenoA8xxDevice() = default;
  ~AdrenoA8xxDevice() { stop(); }
  AdrenoA8xxDevice(const AdrenoA8xxDevice&) = delete;
  AdrenoA8xxDevice& operator=(const AdrenoA8xxDevice&) = delete;

  // The probe and the first power-up. DeviceStep::None: running. Anything else: nothing is left on, mapped, attached or allocated.
  [[nodiscard]] DeviceStep start(const DeviceConfig& config);
  // Everything off and freed; in-flight submissions fail. Safe to call at any time.
  void stop();
  // False: the rings did not drain (the GPU was taken down as hung, its submissions failed) or the device is not running. Either way it is off.
  [[nodiscard]] bool suspend();
  // False: it did not come back (failed_step() says where); the device is then Lost.
  [[nodiscard]] bool resume();

  [[nodiscard]] SubmitResult submit(const SubmitRequest& request);
  // Waits for `fence` of `ring` (`timeout_us` of the device clock without a thread, real time slices with one).
  [[nodiscard]] driver::FenceStatus wait(uint32_t ring, uint64_t fence, uint64_t timeout_us);
  // Runs the fast routines of the lines that are not attached, the thread half when it has no thread, and the watchdogs.
  void poll();
  // Section 15 "GPU state capture" on demand (the device must be running). The result stays readable through snapshot() until the next capture.
  [[nodiscard]] SnapshotReport capture_state();
  ArrayView<const uint32_t> snapshot() const { return snapshot_ ? snapshot_->data() : ArrayView<const uint32_t>(); }
  const SnapshotReport& last_snapshot() const { return last_snapshot_; }
  uint32_t snapshots() const { return snapshot_ ? snapshot_->captures() : 0; }
  // Recovery step 3 of the last recovery (the GMU stop and the CX GDSC collapse) and how many collapses failed (not Unsupported: timed out or
  // refused; the restart is tried all the same and a GPU that does not come back is Lost).
  const adreno_gmu::AdrenoGmuPowerCycle::RecoveryReport& last_recovery() const { return last_recovery_; }
  uint32_t cx_collapse_failures() const { return cx_collapse_failures_; }
  // Section 15 "Frequency scaling": the operating point closest to `hz` through GX_BW_PERF_VOTE.
  [[nodiscard]] adreno_gmu::DcvsStatus set_frequency(uint64_t hz);

  DeviceState state() const { return static_cast<DeviceState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  DeviceStep failed_step() const { return failed_; }
  FirmwareStatus firmware_status() const { return firmware_status_; }
  const GmuPrepareReport& gmu_prepare() const { return gmu_prepare_; }
  const GmuResumeReport& gmu_resume() const { return gmu_resume_; }
  const CpStartReport& cp_start() const { return cp_start_; }
  const ChipInfo* chip() const { return config_.chip; }
  uint32_t chip_id() const { return chip_id_; }   // with the slice count on GEN2
  uint32_t slice_mask() const { return slice_mask_; }
  uint32_t gmem_bytes() const;
  bool ray_tracing() const { return ray_tracing_; }
  uint32_t rings() const { return config_.rings; }
  uint32_t recoveries() const { return __atomic_load_n(&recoveries_, __ATOMIC_RELAXED); }
  uint32_t gmu_faults() const { return __atomic_load_n(&gmu_faults_, __ATOMIC_RELAXED); }
  uint64_t smmu_faults() const;
  const InterruptReport& last_interrupt() const { return last_interrupt_; }
  bool threaded() const { return work_.threaded(); }
  bool line_attached(uint32_t which) const { return (attached_ & (1u << which)) != 0; }   // 0 gpu, 1 hfi, 2 gmu, 3 smmu
  driver::FenceTimeline* timeline(uint32_t ring);
  // The GPU address of the kernel space and the global TTBR0 (for the submission tests and the snapshot).
  adreno_cs::AdrenoCsAddressSpace* kernel_space() { return space_.get(); }
  AdrenoA8xxGpuMemory* gpu_memory() { return memory_.get(); }
  // For an address space of another context on this GPU (the 3D device's): the input size and walk coherence of the kernel space, and the
  // context bank's TLB flush (null while the device is off).
  uint32_t ias() const { return config_.ias; }
  bool coherent_walk() const { return config_.coherent_walk; }
  adreno_cs::ITlbFlush* tlb() { return bank_.get(); }
  // Runs the thread half once in the caller (also what the deferred work runs).
  void service();

 private:
  static bool on_gpu_line(void* context);
  static bool on_hfi_line(void* context);
  static bool on_gmu_line(void* context);
  static bool on_smmu_line(void* context);
  static void on_work(void* context);

  [[nodiscard]] DeviceStep probe();
  [[nodiscard]] DeviceStep power_up_locked();
  void power_down_locked(bool gpu_hung, bool gmu_hung);
  void recover_locked(bool gmu_hung);
  // Step 2 / an SMMU dump: the capture under the device lock. `smmu_stalled`: no crash dumper.
  void capture_locked(bool smmu_stalled);
  void service_locked();
  void housekeeping_locked();
  void attach_lines();
  void detach_lines();
  void set_state(DeviceState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  void set_powered(bool on) { __atomic_store_n(&powered_, on, __ATOMIC_RELEASE); }
  void release_all();

  DeviceConfig config_{};
  mutable kernel::Mutex lock_;
  kernel::Mutex fault_lock_;
  driver::DeferredWork work_;

  // (Declaration order is destruction order in reverse: the users after what they use.)
  UniquePointer<FirmwareFiles> files_;
  UniquePointer<adreno_cs::AdrenoCsAddressSpace> space_;
  UniquePointer<adreno_cs::AdrenoCsContextBank> bank_;
  UniquePointer<AdrenoA8xxGpuMemory> memory_;
  UniquePointer<AdrenoA8xxBuffers> buffers_;
  UniquePointer<adreno_gmu::AdrenoGmuPowerUpList> power_up_list_;
  UniquePointer<adreno_gmu::AdrenoGmuRegisterMap> map_;
  UniquePointer<AdrenoA8xxAperture> aperture_;
  UniquePointer<AdrenoA8xxGmu> gmu_;
  UniquePointer<AdrenoA8xxCp> cp_;
  UniquePointer<AdrenoA8xxSubmitter> submitter_;
  UniquePointer<AdrenoA8xxInterrupts> interrupts_;
  UniquePointer<AdrenoA8xxFaultHandler> fault_;
  UniquePointer<AdrenoA8xxSnapshot> snapshot_;
  AdrenoA8xxZap zap_;
  HwInitRegisters values_{};

  DeviceStep failed_ = DeviceStep::None;
  FirmwareStatus firmware_status_ = FirmwareStatus::Ok;
  GmuPrepareReport gmu_prepare_{};
  GmuResumeReport gmu_resume_{};
  CpStartReport cp_start_{};
  InterruptReport last_interrupt_{};
  SnapshotReport last_snapshot_{};
  adreno_gmu::AdrenoGmuPowerCycle::RecoveryReport last_recovery_{};
  uint32_t cx_collapse_failures_ = 0;
  uint64_t aqe_record_bytes_ = 0;   // the AQE part at the end of each preemption record (0 without AQE)
  uint32_t chip_id_ = 0, slice_mask_ = 0;
  bool ray_tracing_ = false;
  bool gpu_initialized_ = false;   // hw_init ran since the last GMU resume (slumber step 1)
  uint8_t state_ = static_cast<uint8_t>(DeviceState::Off);
  bool powered_ = false;           // the GPU and GMU registers answer (the fast routines' gate)
  uint32_t attached_ = 0;
  bool recovery_requested_ = false;   // submit() saw a stuck CP (atomic)
  uint32_t recoveries_ = 0, gmu_faults_ = 0;
  // The submission timeout: per ring the last memstore fence seen and when it last moved.
  uint32_t progress_fence_[kMaxRings] = {};
  uint64_t progress_at_us_[kMaxRings] = {};
};

}  // namespace hardware::adreno_a8xx
