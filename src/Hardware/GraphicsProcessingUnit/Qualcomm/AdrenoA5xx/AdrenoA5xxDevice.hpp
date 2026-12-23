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

// One A5xx GPU as a running device (docs/Hardware/Qualcomm/AdrenoA5xx.md 7, 10, 14, 15): the probe steps after identification (firmware, rings), the
// power-on and the full hardware init (static init, CP start with the GPMU and the zap shader), the interrupt (fast routine, deferred work, polling
// when the line cannot be attached), submission and waiting, the 500 ms hang check, the preemption watchdog, recovery (scratch registers, blame,
// soft reset, power cycle, full init, retire, resubmit), runtime suspend after the chip's idle delay with resume before use, and system suspend
// and resume.
//
//   AdrenoA5xxDevice device(config);
//   if (device.start() != DeviceStatus::Ok) ...                  // status_text() names the step
//   uint64_t fence = 0;
//   if (device.submit(submission, &fence) != SubmitStatus::Ok) ...
//   if (device.wait(submission.ring, fence, 1'000'000) != driver::FenceStatus::Done) ...
//
// Who runs what: the fast interrupt routine (on_interrupt) runs section 14's handler over the registers and leaves what it found in atomic bits, then
// signals a driver::DeferredWork whose routine retires fences, completes preemptions and recovers. poll() is the housekeeping (hang check,
// watchdog, runtime suspend); the owner calls it every 10 ms or so, and wait() calls it while it waits. Without an interrupt line poll() calls the
// fast routine itself; without a thread it pumps the deferred work.
//
// Lock order: the device mutex (every register sequence, the scheduler, power) -> a fence timeline's mutex, the address space's, the resource
// control's. The fast routine takes no lock: it only touches registers while `powered_` is set, and power-down waits until no core is inside it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxHang.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRings.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxZap.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint64_t kWaitSliceUs = 1000;
inline constexpr uint64_t kSuspendDrainUs = 1'000'000;

struct A5xxDeviceConfig {
  const ChipInfo* chip = nullptr;
  uint8_t highest_bank_bit = 0;
  OperatingPoint fast;                       // the fast rate (A4, filtered by the speed bin)
  ArrayView<const OperatingPoint> opps;      // the OPP table for frequency scaling (K3); empty or one enabled point: the GPU stays at `fast`
  uint32_t bin_mask = 0x80;                  // speed_bin_mask() of the fuse
  driver::IRegisterSpace* gpu = nullptr;     // the GPU's register window
  driver::IResourceControl* resources = nullptr;
  const driver::PlatformDevice* device = nullptr;   // the GPU node (resource names)
  driver::IFirmwareSource* firmware = nullptr;
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  IAdrenoA5xxGpuMap* map = nullptr;          // the GPU address space (AdrenoA5xxAddressSpace on the machine)
  driver::IInterruptLines* interrupts = nullptr;   // null or a refused attach: polled
  uint32_t interrupt = 0;
  IAdrenoA5xxSecureWorld* secure = nullptr;  // null: no PAS (a zap-shader node then defers the start)
  ZapNode zap;
  bool suppress_errors = false;              // the debug mode of section 14
};

enum class DeviceStatus : uint8_t {
  Ok,
  BadConfig,       // a service the device needs is missing
  Firmware,        // a CP or GPMU file is missing or malformed (firmware().missing() names it)
  OutOfMemory,
  Power,           // a resource of the power-on sequence failed
  Resume,          // the GPMU RB/CCU or SP domain did not come up
  Init,            // static init refused (highest bank bit)
  Cp,              // the CP did not start (cp_status())
  ZapRetry,        // the secure monitor is not up yet: start again later
  Lost,            // recovery failed: the device is unusable until stop()
  Busy,            // suspend: work did not drain within 1 s
  NotStarted,
};
const char* device_status_name(DeviceStatus status);

class AdrenoA5xxDevice final : private IAdrenoA5xxZapStep {
 public:
  // Every pointer of the config but `firmware`, `interrupts` and `secure` must be set.
  static bool config_valid(const A5xxDeviceConfig& config);
  // Null when the config is not valid or memory ran out.
  static UniquePointer<AdrenoA5xxDevice> create(const A5xxDeviceConfig& config);
  // Only with a config_valid() config (create() checks).
  explicit AdrenoA5xxDevice(const A5xxDeviceConfig& config);
  ~AdrenoA5xxDevice();
  AdrenoA5xxDevice(const AdrenoA5xxDevice&) = delete;
  AdrenoA5xxDevice& operator=(const AdrenoA5xxDevice&) = delete;

  // Probe steps 6 and 5 (firmware, then the rings, since the ring count depends on CP_WHERE_AM_I), the interrupt, power on and the hardware init.
  // On failure nothing is left on, attached or allocated.
  [[nodiscard]] DeviceStatus start();
  void stop();
  // System suspend: waits up to 1 s for the work in flight, then powers down. Busy (and still running) when work remains.
  [[nodiscard]] DeviceStatus suspend();
  [[nodiscard]] DeviceStatus resume();

  // Submits (powering the GPU up first after a runtime suspend). Hung and NotIdle are recovered from before this returns; the submit's fence then
  // completes after resubmission.
  [[nodiscard]] SubmitStatus submit(const A5xxSubmission& submission, uint64_t* fence);
  // Waits for `fence` of `ring`, calling poll() in slices of 1 ms.
  [[nodiscard]] driver::FenceStatus wait(uint32_t ring, uint64_t fence, uint64_t timeout_us);
  // Housekeeping: interrupts when polled, the deferred work when there is no thread, the preemption watchdog, frequency scaling every 50 ms, the
  // hang check, runtime suspend.
  void poll();
  // The Linux debugfs reset: drops the microcode so that the next init reads the files again, then recovers.
  [[nodiscard]] DeviceStatus debug_reset();
  // MSM_PARAM_TIMESTAMP (17): the 19.2 MHz always-on counter (RBBM_ALWAYSON_COUNTER_LO/HI), powering the GPU up first after a runtime suspend.
  // False when the device does not run or cannot be powered.
  [[nodiscard]] bool read_always_on(uint64_t* value);
  // SYSPROF 2 (17): no runtime suspend while set; the GPU is powered up at once when it is idle and off. False when the device does not run or
  // could not be powered.
  [[nodiscard]] bool set_keep_powered(bool keep);
  bool keep_powered() const { return keep_powered_; }

  // The fast interrupt routine (also called by poll() without a line). True when the interrupt was this GPU's.
  static bool on_interrupt(void* context);

  DeviceStatus status() const { return status_; }
  const char* status_text() const;
  bool running() const { return started_ && status_ != DeviceStatus::Lost; }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  // Read without the device mutex by poll() and wait(), written by start() and stop().
  bool interrupt_attached() const { return __atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE); }
  uint32_t ring_count() const { return rings_.count(); }
  // (Counted under the device mutex, read without it.)
  uint32_t recoveries() const { return __atomic_load_n(&recoveries_, __ATOMIC_RELAXED); }
  uint32_t runtime_suspends() const { return __atomic_load_n(&runtime_suspends_, __ATOMIC_RELAXED); }
  // Frequency scaling (15): the rate the GPU runs at (the fast rate after every power-up), the changes made, the ones the platform refused.
  uint64_t current_hz() const { return level_.hz; }
  uint32_t frequency_changes() const { return freq_.changes(); }
  uint32_t frequency_failures() const { return frequency_failures_; }
  uint32_t error_interrupts() const { return __atomic_load_n(&error_interrupts_, __ATOMIC_RELAXED); }
  CpStatus cp_status() const { return cp_status_; }
  const uint32_t (&last_scratch() const)[kScratchRegisters] { return scratch_; }
  const AdrenoA5xxFirmware& firmware() const { return firmware_; }
  const AdrenoA5xxZapShader& zap() const { return zap_; }
  AdrenoA5xxScheduler& scheduler() { return sched_; }

 private:
  static constexpr uint32_t kPendingFence = 1u << 0, kPendingPreempt = 1u << 1, kPendingHang = 1u << 2;
  static void on_work(void* context);
  void work_locked();
  adreno_cs::ZapResult zap_step() override;
  [[nodiscard]] DeviceStatus power_up_locked();
  void power_down_locked();
  [[nodiscard]] DeviceStatus hardware_init_locked();
  [[nodiscard]] DeviceStatus ensure_powered_locked();
  void recover_locked();
  void scale_locked(uint64_t now);
  [[nodiscard]] DeviceStatus start_locked();
  void detach_interrupt();

  A5xxDeviceConfig config_;
  const ChipInfo& chip_;
  driver::IRegisterSpace& gpu_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  AdrenoA5xxPower power_;
  AdrenoA5xxIdleTimer idle_;
  AdrenoA5xxFirmware firmware_;
  AdrenoA5xxRings rings_;
  AdrenoA5xxCp cp_;
  AdrenoA5xxScheduler sched_;
  AdrenoA5xxZapShader zap_;
  AdrenoA5xxHangCheck hang_;
  AdrenoA5xxFrequency freq_;
  OperatingPoint level_;
  uint32_t frequency_failures_ = 0;
  driver::DeferredWork work_;
  kernel::Mutex mutex_;
  DeviceStatus status_ = DeviceStatus::NotStarted;
  CpStatus cp_status_ = CpStatus::Ok;
  bool started_ = false;
  bool irq_attached_ = false;
  bool suspended_ = false;
  bool keep_powered_ = false;
  uint32_t recoveries_ = 0, runtime_suspends_ = 0;
  uint32_t scratch_[kScratchRegisters] = {};
  // Shared with the fast routine.
  alignas(kCacheLineBytes) bool powered_ = false;
  uint32_t in_routine_ = 0;
  uint32_t pending_ = 0;
  uint32_t error_interrupts_ = 0;
};

}  // namespace hardware::adreno_a5xx
