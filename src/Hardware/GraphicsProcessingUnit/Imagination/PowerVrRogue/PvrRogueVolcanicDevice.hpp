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

// One PowerVR Volcanic core with its firmware running (docs/Hardware/Imagination/PowerVrRogue.Volcanic.md sections 7, 8, 14 and 15, checklist of
// section 18), the Volcanic counterpart of PvrRogueDevice:
//
//   start()     the probe of section 7: power up, CORE_ID read and looked up in the DDK tables with the register window the core needs (checklist steps
//               1 and 2), the firmware file by the DDK's names (rgx.fw.B.V.N.C, rgx.fw.B.Vp.N.C, rgx.fw) checked against the driver's build, the
//               firmware heap at 0xE1C0000000 with the image in its sub-heaps (step 4), the DDK-layout init structures (step 5), RGXStart (step 6), the
//               5 s wait for bFirmwareStarted with SCRATCH14's boot stage kept on a timeout (step 7), the compatibility block (probe step 4), then the
//               pending interrupt acknowledged and the line attached (step 8), the deferred work and the housekeeping thread. A failure at any step undoes
//               everything before it.
//   interrupts  section 14: the fast routine acknowledges IRQ_OS0_EVENT_STATUS and samples the host safety events; the deferred work runs only when a
//               firmware thread's interrupt count changed or a safety event waits. It handles the safety events (RGXSafetyEventHandler: the reason is
//               kept as last_reset_reason(), "the last device error") and drains the firmware CCB.
//   power       runtime PM as on Rogue (section 15): acquire() powers the core up (power-on, RGXStart, boot wait, watchdog queued), release() lets it go;
//               it autosuspends after 50 ms when nobody holds it, the firmware reports IDLE and the kernel CCB is empty. A power-off is POW
//               FORCED_IDLE_REQ / FORCE_IDLE (FORCED_IDLE wanted, a refusal retried for 1 s, a power-sync word that never turns non-zero followed by
//               FORCED_IDLE_REQ / HOST_TIMEOUT), then POW OFF_REQ forced (OFF wanted), then the line off, RGXStop, power off. The firmware objects keep
//               their contents across the power cycle. change_spu_mask() is RGXPowUnitsChange (section 15): stored while the core is off, sent between
//               a forced idle and its cancellation while it runs.
//   recovery    "firmware-driven as on Rogue" (section 15): a FWCCB REQUEST_GPU_RESTART asks for a soft reset (POW forced idle and off, RGXStop, the
//               HWR_FW_FAULT and HWR_RESTART_REQUESTED flags of SYSDATA cleared, RGXStart and the boot wait), escalated to a hard reset when a step
//               fails. The 500 ms watchdog of the main document's section 15 runs as there: a stalled kernel CCB twice in a row is a hard reset (RGXStop
//               without POW, power off, every object but the trace buffers zeroed and initialised again, the image copied in again, power on, RGXStart,
//               boot wait); an idle one gets HEALTH_CHECK. A failed hard reset loses the device (line off, power off, every later request fails).
//   mmu         flush_mmu(): MMUCACHE with the Volcanic flags; a flush that does not complete is followed by a hard reset and one more try.
//
// What is not here: job submission. The geometry, fragment, compute, transfer and ray command payloads the firmware consumes are not public (section 10
// and section 19, "Per-job command payloads"), and no user-mode driver exists for Volcanic (section 17), so the device offers identification
// (PvrRogueVolcanicGpuProbe) and the firmware's life cycle only.
//
// Locking: as PvrRogueDevice. mutex_ serialises start, stop, power transitions, resets and the housekeeping; the fast routine touches registers, the
// OSDATA counters and atomics only; the deferred work drains the firmware CCB under the runtime's FWCCB lock and only records what needs mutex_ (a
// restart request), which poll() then does.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwServices.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::pvr_rogue {

// Section 3, "Multi-core", on GPU_MULTICORE_SUPPORT cores (rgxmulticore.c): GPU_COUNT from MULTICORE_DOMAIN (bits 3:0); MULTICORE's ID (bits 2:0) names
// the primary; core i of the first GPU_COUNT belongs to the domain when its 3-bit field of PRIMARY_CORE_ID (bits 3i+5:3i+3) holds that ID, and is reported
// with i, PRIMARY for the primary, and COMPUTE, GEOMETRY and FRAGMENT (all cores of a domain are treated as identical). Without the feature: one core,
// nothing read. TooManyCores: a GPU_COUNT of 0 or above 8. (A core outside the domain is reported with readable = false; the DDK does not number the
// domain's cores again.)
[[nodiscard]] MulticoreError read_volcanic_multicore(driver::IRegisterSpace& registers, const PvrRogueVolcanicInfo& info, MulticoreInfo* out);
// Section 3 step 4: the SLC size in KiB, from SLC_STATUS2.SLC_SIZE_IN_KB (bits 63:48) on SLC_SIZE_ADJUSTMENT cores, else the table's SLC_SIZE_IN_KILOBYTES.
uint32_t volcanic_slc_size_kib(driver::IRegisterSpace& registers, const PvrRogueVolcanicInfo& info);

struct PvrRogueVolcanicDeviceConfig {
  driver::IRegisterSpace* registers = nullptr;      // the whole window (64 KiB, 1 MiB for HSV > 1, 2 MiB with 16 OS IDs: section 4)
  driver::ITimeSource* time = nullptr;
  PvrRoguePower* power = nullptr;                   // configured by start()
  driver::IFirmwareSource* firmware = nullptr;
  driver::IInterruptLines* interrupts = nullptr;    // null, or attach() false: polled
  bool has_interrupt = false;
  uint32_t interrupt = 0;
  bool level = true, active_high = true;
  uint64_t core_clock_hz = 0;                       // 0: PvrRoguePower::core_clock_rate()
  uint32_t soc_clock_hz = 0;                        // SYSINIT ui32InitialSOCClockSpeed ("from the platform"; 0: not known)
  uint32_t active_pm_latency_ms = 0;                // ui32InitialActivePMLatencyms
  uint32_t available_spu_mask = ~0u;                // the AvailablePowUnitsMask hint (section 15 step 1)
  uint32_t log_type = 0;                            // RGXFWIF_TRACEBUF ui32LogType (0: tracing off)
  VolcanicDriverBuild build;                        // what the driver is built as (the firmware file and the compatibility block are checked against it)
  bool meta_slave_boot = false;                     // META: start thread 0 through the slave port instead of META_BOOT
};

struct PvrRogueVolcanicDeviceStatistics {
  uint32_t soft_resets = 0;
  uint32_t hard_resets = 0;
  uint32_t health_checks = 0;
  uint32_t stalls = 0;
  uint32_t autosuspends = 0;
  uint32_t power_ons = 0;
  uint32_t power_refusals = 0;       // POW answers other than the one asked for
  uint32_t restart_requests = 0;     // FWCCB REQUEST_GPU_RESTART
  uint32_t context_resets = 0;       // FWCCB CONTEXT_RESET_NOTIFICATION
  uint32_t page_faults = 0;          // FWCCB CONTEXT_FW_PF_NOTIFICATION
  uint32_t fwccb_other = 0;          // every other FWCCB command (statistics, debug dumps, clock changes, ZS-buffer and free-list requests: no such object
                                     // exists without job submission)
  uint32_t safety_events = 0;        // deferred safety-event runs that found a reason
  uint32_t mmu_flush_failures = 0;
  uint32_t spu_changes = 0;          // NUM_UNITS_CHANGE completed or stored
};

class PvrRogueVolcanicDevice final : private IVolcanicFwccbHandler {
 public:
  explicit PvrRogueVolcanicDevice(allocators::IAllocator& allocator) : allocator_(allocator), heap_(allocator), objects_(allocator), image_(allocator) {}
  ~PvrRogueVolcanicDevice() { stop(); }
  PvrRogueVolcanicDevice(const PvrRogueVolcanicDevice&) = delete;
  PvrRogueVolcanicDevice& operator=(const PvrRogueVolcanicDevice&) = delete;

  [[nodiscard]] DeviceError start(const PvrRogueVolcanicDeviceConfig& config);
  void stop();
  // System suspend: a forced power-off (false: the firmware did not go idle; the core stays as it was). resume() powers up again when a user holds it.
  [[nodiscard]] bool suspend();
  [[nodiscard]] DeviceError resume();

  // Runtime PM: hold the core powered (and the firmware running) / let it go (it autosuspends after 50 ms).
  [[nodiscard]] DeviceError acquire();
  void release();

  // The housekeeping (every 10 ms from its thread, or by hand where there is none): polled interrupts, the restart request, the watchdog, autosuspend.
  void poll();

  [[nodiscard]] FwStatus flush_mmu(uint32_t flags);
  [[nodiscard]] DeviceError soft_reset();
  [[nodiscard]] DeviceError hard_reset();
  // Section 15, RGXPowUnitsChange. Done / Stored as the runtime reports them; BadMask, NotIdle (the firmware refused the forced idle), Failed.
  [[nodiscard]] PvrRogueVolcanicFwRuntime::SpuChange change_spu_mask(uint32_t mask);

  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  bool lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }
  // The last attach of the line worked: interrupts while powered (the line is detached while the core is off, which does not make it polled).
  bool interrupt_driven() const { return __atomic_load_n(&line_works_, __ATOMIC_ACQUIRE); }
  bool line_attached() const { return __atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE); }
  bool watchdog_armed() const { return watchdog_armed_; }
  const Bvnc& bvnc() const { return bvnc_; }
  const PvrRogueVolcanicInfo& info() const { return info_; }
  FirmwareProcessor processor() const { return info_.processor(); }
  const VolcanicFirmwareHeader& firmware_header() const { return header_; }
  uint32_t firmware_warnings() const { return firmware_warnings_; }
  // The file name that was read, or (when none was there) the first one asked for.
  const FirmwareName& firmware_name() const { return firmware_name_; }
  uint32_t core_clock_hz() const { return core_clock_hz_; }
  uint32_t spu_mask() const { return objects_.created() ? objects_.spu_state() : 0; }
  const MulticoreInfo& multicore() const { return multicore_; }
  MulticoreError multicore_error() const { return multicore_error_; }
  uint32_t slc_size_kib() const { return slc_kib_; }
  PvrRogueVolcanicDeviceStatistics statistics() const;

  VolcanicError volcanic_error() const { return volcanic_error_; }        // identification, RGXStart or RGXStop
  VolcanicFirmwareError firmware_error() const { return firmware_error_; }
  FwMemoryError memory_error() const { return memory_error_; }
  VolcanicInitError init_error() const { return init_error_; }
  VolcanicCompat compat() const { return compat_; }
  PowerError power_error() const { return power_error_; }
  uint32_t boot_stage() const { return boot_stage_; }   // SCRATCH14 at the end of the last boot wait
  VolcanicResetReason last_reset_reason() const { return runtime_ ? runtime_->last_reset_reason() : VolcanicResetReason::None; }

  PvrRogueVolcanicFwRuntime* runtime() { return runtime_.get(); }
  PvrRogueFirmwareHeap& heap() { return heap_; }
  const PvrRogueVolcanicFwInit& objects() const { return objects_; }
  const PvrRogueVolcanicFwImage& image() const { return image_; }
  IVolcanicFwccbHandler& fwccb_handler() { return *this; }

 private:
  void on_fwccb(const VolcanicCommand& command) override;

  static bool interrupt_routine(void* context);
  static void work_routine(void* context);
  static void poll_hook(void* context);
  static void housekeeping_main(void* context);
  void service_interrupts();

  DeviceError fail_start(DeviceError error);
  void teardown();
  [[nodiscard]] DeviceError setup_firmware();
  [[nodiscard]] DeviceError read_firmware_file();
  [[nodiscard]] DeviceError boot_firmware();
  void stop_core();
  void attach_line();
  void detach_line();
  void arm_watchdog();
  [[nodiscard]] DeviceError power_on_locked();
  [[nodiscard]] DeviceError power_off_locked();
  [[nodiscard]] DeviceError force_idle();
  void cancel_forced_idle();
  [[nodiscard]] DeviceError soft_reset_locked();
  [[nodiscard]] DeviceError hard_reset_locked();
  void declare_lost();
  void watchdog_locked();
  void autosuspend_locked();
  [[nodiscard]] FwStatus flush_mmu_locked(uint32_t flags);

  allocators::IAllocator& allocator_;
  PvrRogueVolcanicDeviceConfig config_;
  kernel::Mutex mutex_;
  UniquePointer<ByteBuffer> file_bytes_;   // the firmware file while the image is built
  PvrRogueFirmwareHeap heap_;
  PvrRogueVolcanicFwInit objects_;
  PvrRogueVolcanicFwImage image_;
  UniquePointer<PvrRogueVolcanicFwRuntime> runtime_;
  driver::DeferredWork work_;
  kernel::Thread* housekeeping_ = nullptr;

  Bvnc bvnc_;
  PvrRogueVolcanicInfo info_;
  VolcanicFirmwareHeader header_;
  uint32_t firmware_warnings_ = 0;
  FirmwareName firmware_name_;
  uint32_t core_clock_hz_ = 0;
  uint32_t boot_stage_ = 0;
  MulticoreInfo multicore_;
  MulticoreError multicore_error_ = MulticoreError::None;
  uint32_t slc_kib_ = 0;

  VolcanicError volcanic_error_ = VolcanicError::None;
  VolcanicFirmwareError firmware_error_ = VolcanicFirmwareError::None;
  FwMemoryError memory_error_ = FwMemoryError::None;
  VolcanicInitError init_error_ = VolcanicInitError::None;
  VolcanicCompat compat_ = VolcanicCompat::Ok;
  PowerError power_error_ = PowerError::None;

  bool started_ = false;
  bool powered_ = false;          // power on and the firmware running
  bool lost_ = false;
  bool irq_attached_ = false;
  bool work_running_ = false;
  bool restart_requested_ = false;
  bool stopping_ = false;
  bool fw_ready_ = false;         // the firmware objects may be read by the deferred routine

  bool suspended_ = false;
  uint32_t users_ = 0;
  uint64_t idle_since_us_ = 0;
  bool watchdog_armed_ = false;
  bool line_works_ = false;
  uint64_t next_watchdog_us_ = 0;
  uint32_t last_executed_ = 0;
  uint32_t stall_count_ = 0;
  PvrRogueVolcanicDeviceStatistics stats_;
  uint32_t restart_requests_ = 0, context_resets_ = 0, page_faults_ = 0, fwccb_other_ = 0, safety_events_ = 0;   // (counted by the deferred work)
};

// The IGpuProbe of a Volcanic device (DriverArchitecture.md section 4.1): "PowerVR BXM-8-256 (35.3.408.101)" for the two cores Mesa names, else
// "PowerVR Volcanic (B.V.N.C)" (no public source names the others, section 1); no video memory of its own, no temperature.
class PvrRogueVolcanicGpuProbe final : public IGpuProbe {
 public:
  explicit PvrRogueVolcanicGpuProbe(PvrRogueVolcanicDevice& device) : device_(device) {}

  const char* name() const override { return name_.empty() ? "PowerVR Volcanic" : name_.c_str(); }
  const char* status() const override;
  [[nodiscard]] bool start() override;
  [[nodiscard]] bool resume() override { return device_.started() && !device_.lost(); }
  uint64_t vram_bytes() const override { return 0; }
  int32_t temperature_millicelsius() override { return -1; }

 private:
  PvrRogueVolcanicDevice& device_;
  FixedString<64> name_;
};

// The Mesa name of a Volcanic core ("AXM-8-256" for 30.V.408.101, "BXM-8-256" for 35.V.408.101), or null.
const char* volcanic_core_model_name(const Bvnc& bvnc);

}  // namespace hardware::pvr_rogue
