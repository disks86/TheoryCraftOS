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

// One PowerVR Rogue core with its firmware running (docs/Hardware/Imagination/PowerVrRogue.md sections 7, 9, 14 and 15):
//
//   start()     the probe of section 7: power up, read and check the BVNC, load and validate the firmware file, choose the processor, set up the
//               firmware heap, the image objects and the init structures, start the firmware and wait 5 s for it, clear the pending interrupts and
//               only then attach the line, start the deferred work and the housekeeping thread. A failure at any step undoes everything before it.
//   power       runtime PM (section 15): acquire() powers the core up (power-on, firmware start, 5 s boot wait, watchdog queued), release() lets it go; it
//               autosuspends when nobody holds it for 50 ms, the firmware reports pow_state IDLE and the kernel CCB is empty. A power-off is POW
//               FORCED_IDLE_REQ / FORCE_IDLE (pow_state must become FORCED_IDLE: a refusal is retried for 1 s; a power-sync word that never turns
//               non-zero is followed by FORCED_IDLE_REQ / HOST_TIMEOUT), then POW OFF_REQ forced (pow_state must become OFF), each with the power-sync
//               handshake; then the line is detached, the firmware stopped and the power cut. A refused OFF is answered with CANCEL_FORCED_IDLE and the
//               core stays on. suspend() and resume() are the system's: suspend powers off, resume powers up again only if someone holds the core.
//   watchdog    every 500 ms while the firmware runs: kccb_cmds_executed unchanged with commands waiting counts a stall (two make a hard reset);
//               unchanged with the kernel CCB empty sends HEALTH_CHECK (the DDK's rule); changed clears the count.
//   recovery    a firmware CCB REQUEST_GPU_RESTART asks for a soft reset (POW idle and off, stop, hwr_state_flags FW_FAULT and RESTART_REQUESTED
//               cleared, firmware interrupt cleared, start, 5 s boot wait); a failed soft reset becomes a hard reset (stop without POW, power off, every
//               firmware object but the trace buffers zeroed and initialised again, the image copied in again, power on, start); a failed hard reset
//               loses the device (line detached, power off, every later request fails). A failed MMU flush makes a hard reset and a second flush.
//
// objects     contexts, free lists and HWRT data sets are created through the device, which knows them all (PvrRogueObjects): a hard reset writes
//             them again (step 4) and restarts the queues (step 8), a lost device fails every fence. Destroying one queues it for CLEANUP, sent by the
//             housekeeping once no job holds it (CLEANUP_BUSY: tried again on the next run; the core is powered for it if it is off).
//   jobs        submit() powers the core, gives each job a job ID, submits them (PvrRogueJob.hpp) and keeps each job's objects until its sequence number
//             signals; while any job is in flight the core does not autosuspend. The deferred work (after the FWCCB) and the housekeeping read the
//             timelines and let the finished jobs go.
//
// Who does the work: the fast routine (registers and atomics) acknowledges the interrupt and signals a driver::DeferredWork, whose routine drains the
// firmware CCB. A housekeeping thread calls poll() every 10 ms (watchdog, autosuspend, restart requests). Where no thread can be started or the line
// could not be attached, poll() and every wait of the firmware protocol run the fast routine and pump the deferred work themselves.
//
// services    (PowerVrRogue.FirmwareServices.md) partial-render buffers: created through the device, their firmware requests (FWCCB ZSBUFFER_BACKING /
//             UNBACKING) recorded by the deferred work and answered by the housekeeping (back or unback, MMU flush, the *_UPDATE reply), CLEANUP type
//             ZSBUFFER on destruction; SLCFLUSHINVAL of a context or a range, waited for, POLL_FAILURE an error; the register-configuration lists
//             (REGCONFIG ADD / CLEAR / ENABLE / DISABLE under the DDK's rules, replayed after a hard reset has zeroed them); time correlation (an entry
//             after every firmware boot and every kTimeCorrPeriodUs while powered); a core clock change in the DDK's order (force idle, closing entry,
//             the SoC clock, runtime_cfg, new entry, CORECLKSPEEDCHANGE with the power-sync handshake, cancel idle); and the multicore registers read
//             at start on GPU_MULTICORE_SUPPORT cores.
//
// Lock order: mutex_ (start, stop, power, resets, poll) -> the runtime's KCCB mutex or FWCCB mutex. The deferred routine takes only the FWCCB mutex, so
// it may run from a wait inside mutex_. The fast routine takes no lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFreeListRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwServices.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePower.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::pvr_rogue {

inline constexpr uint64_t kAutosuspendUs = 50'000;      // section 15: runtime PM autosuspend delay
inline constexpr uint64_t kWatchdogPeriodUs = 500'000;  // section 15
inline constexpr uint32_t kWatchdogStallLimit = 2;
inline constexpr uint64_t kHousekeepingUs = 10'000;
inline constexpr uint64_t kMinRegisterBytes = 0x10000;
// FirmwareServices section 5: the DDK adds a time-correlation entry "periodically" without a period in the document; once a second here.
inline constexpr uint64_t kTimeCorrPeriodUs = 1'000'000;  // every register this driver touches lies below 64 KiB (the smallest window, MT8173)

enum class DeviceError : uint8_t {
  None,
  BadConfig,          // a missing service, a register window too small, a core clock rate that does not fit
  NoPower,            // the clocks, reset or power domains could not be switched (PvrRoguePower says which)
  UnsupportedCore,    // a BVNC outside the supported list (without experimental support)
  NoFirmware,         // the firmware file is not there (or there is no firmware source)
  BadFirmware,        // the file broke a rule of section 8
  NoClockRate,        // the `core` clock's rate is not known
  OutOfMemory,        // a firmware object, a table or a copy could not be allocated (memory_error() says how)
  StartFailed,        // the start sequence of section 7 failed (start_stop_error() says where)
  BootTimeout,        // firmware_started did not turn non-zero in 5 s
  PowerRefused,       // the firmware refused a POW request (pow_state not FORCED_IDLE or OFF)
  PowerTimeout,       // the power-sync word did not turn non-zero in 1 s
  StopFailed,         // the stop sequence of section 7 timed out
  Lost,               // the device was declared lost
  NotStarted,
  Suspended,          // the system has suspended the device
  VolcanicCore,       // the BVNC is a Volcanic core's (PowerVrRogue.Volcanic.md section 1): PvrRogueVolcanicDevice drives it
  Incompatible,       // Volcanic: the compatibility block the firmware filled does not match the driver or the core (section 8)
};
const char* device_error_name(DeviceError error);

struct PvrRogueDeviceConfig {
  driver::IRegisterSpace* registers = nullptr;
  uint64_t register_physical = 0;           // MIPS boot data reg_base
  driver::ITimeSource* time = nullptr;
  PvrRoguePower* power = nullptr;           // configured by start() (it may take the core as powered by the firmware)
  driver::IFirmwareSource* firmware = nullptr;
  driver::IInterruptLines* interrupts = nullptr;   // null, or attach() false: polled
  bool has_interrupt = false;
  uint32_t interrupt = 0;
  bool level = true, active_high = true;
  uint64_t core_clock_hz = 0;               // 0: PvrRoguePower::core_clock_rate()
  bool experimental = false;                // exp_hw_support: any BVNC is tried
  bool vendor_additions = true;             // the DDK's additions to the start and stop sequences (PvrRogueStartStop.hpp)
  uint32_t trace_groups = 0;
};

struct PvrRogueDeviceStatistics {
  uint32_t soft_resets = 0;
  uint32_t hard_resets = 0;
  uint32_t health_checks = 0;
  uint32_t stalls = 0;
  uint32_t autosuspends = 0;
  uint32_t power_ons = 0;
  uint32_t power_refusals = 0;          // POW answers other than the one asked for
  uint32_t restart_requests = 0;        // FWCCB REQUEST_GPU_RESTART
  uint32_t context_resets = 0;          // FWCCB CONTEXT_RESET_NOTIFICATION (logged, as Linux does)
  uint32_t fwccb_other = 0;             // every other FWCCB command (stats, PDVFS clock changes, page-fault notifications, debug dumps)
  uint32_t free_list_failures = 0;      // FREELIST_GROW for an unknown ID, or a free-list reply the KCCB would not take
  uint32_t mmu_flush_failures = 0;
  uint32_t jobs_submitted = 0;
  uint32_t zs_requests = 0;             // FWCCB ZSBUFFER_BACKING / UNBACKING answered
  uint32_t zs_failures = 0;             // ... for an unknown ID, beyond the queue, a backing that failed, or a reply the KCCB would not take
  uint32_t time_correlations = 0;       // entries written
  uint32_t clock_changes = 0;
  uint32_t reg_config_replays = 0;      // register-configuration lists sent again after a hard reset (a failed one counts in reg_config_failures)
  uint32_t reg_config_failures = 0;
};

class PvrRogueDevice final : public IMmuFlusher, private IFwccbHandler, private IKccbSender {
 public:
  explicit PvrRogueDevice(allocators::IAllocator& allocator)
      : allocator_(allocator), heap_(allocator), objects_(allocator), image_(allocator), free_lists_(allocator), zs_buffers_(allocator),
        reg_config_(allocator), gpu_objects_(allocator), locked_flusher_(*this) {}
  ~PvrRogueDevice() { stop(); }
  PvrRogueDevice(const PvrRogueDevice&) = delete;
  PvrRogueDevice& operator=(const PvrRogueDevice&) = delete;

  [[nodiscard]] DeviceError start(const PvrRogueDeviceConfig& config);
  // Powers the core off (through POW when the firmware runs, a plain stop otherwise), detaches the line, frees everything.
  void stop();
  [[nodiscard]] bool suspend();
  [[nodiscard]] DeviceError resume();

  // Runtime PM: the core stays powered (and its firmware running) between acquire() and release().
  [[nodiscard]] DeviceError acquire();
  void release();

  // Housekeeping: interrupts when polled, the deferred work, restart requests, the watchdog, autosuspend.
  void poll();

  // Section 9: the MMUCACHE command; a failure makes a hard reset and a second flush, whose failure loses the device.
  [[nodiscard]] FwStatus flush_mmu(uint32_t flags) override;
  // The recoveries of section 15 (the watchdog and REQUEST_GPU_RESTART call them; public for the device's other users and the tests).
  [[nodiscard]] DeviceError soft_reset();
  [[nodiscard]] DeviceError hard_reset();

  // --- State.
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  bool lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }
  bool interrupt_driven() const { return __atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE); }
  bool watchdog_armed() const { return watchdog_armed_; }
  const Bvnc& bvnc() const { return bvnc_; }
  const PvrRogueDeviceInfo& info() const { return info_; }
  FirmwareProcessor processor() const { return processor_; }
  const FirmwareHeader& firmware_header() const { return header_; }
  const FirmwareName& firmware_name() const { return firmware_name_; }
  uint32_t core_clock_hz() const { return core_clock_hz_; }
  PvrRogueDeviceStatistics statistics() const;

  // Why the last failing call failed, below DeviceError.
  FirmwareError firmware_error() const { return firmware_error_; }
  FwMemoryError memory_error() const { return memory_error_; }
  StartStopError start_stop_error() const { return start_stop_error_; }
  PowerError power_error() const { return power_error_; }

  // The firmware protocol, for the device's other parts (contexts, VM contexts, submission). Valid while started().
  PvrRogueFwRuntime* runtime() { return runtime_.get(); }
  PvrRogueFirmwareHeap& heap() { return heap_; }
  const PvrRogueFwInit& objects() const { return objects_; }
  const PvrRogueFwImage& image() const { return image_; }
  // The free lists by ID (section 10): FREELIST_GROW and FREELISTS_RECONSTRUCTION are answered from here, and a hard reset writes them again.
  PvrRogueFreeListRegistry& free_lists() { return free_lists_; }
  // --- Objects and jobs (section 17). Invalid before start(), Lost once the device is lost.
  // CREATE_CONTEXT: the server_common_context_id is chosen here.
  [[nodiscard]] GpuStatus create_context(ContextArgs args, SharedPointer<PvrRogueContext>* out);
  // CREATE_FREE_LIST: the freelist_id is chosen here; the list joins the registry the firmware's requests are answered from.
  [[nodiscard]] GpuStatus create_free_list(PvrRogueVmContext& vm, FreeListArgs args, SharedPointer<PvrRogueFreeList>* out);
  [[nodiscard]] GpuStatus create_hwrt(const HwrtArgs& args, SharedPointer<PvrRogueHwrtSet>* out);
  // DESTROY_*: off the device's list; the CLEANUP follows from the housekeeping once nothing holds the object (the caller drops its pointer).
  [[nodiscard]] GpuStatus destroy_context(const PvrRogueContext* context) { return gpu_objects_.destroy_context(context); }
  [[nodiscard]] GpuStatus destroy_free_list(const PvrRogueFreeList* list) { return gpu_objects_.destroy_free_list(list); }
  [[nodiscard]] GpuStatus destroy_hwrt(const PvrRogueHwrtSet* set) { return gpu_objects_.destroy_hwrt(set); }
  // Partial-render buffers (FirmwareServices section 2): the buffer_id is chosen here; DESTROY as for the other objects (CLEANUP type ZSBUFFER, then the
  // pages unbacked and freed).
  [[nodiscard]] GpuStatus create_zs_buffer(const SharedPointer<PvrRogueVmContext>& vm, ZsBufferArgs args, SharedPointer<PvrRogueZsBuffer>* out);
  [[nodiscard]] GpuStatus destroy_zs_buffer(const PvrRogueZsBuffer* buffer) { return gpu_objects_.destroy_zs_buffer(buffer); }
  PvrRogueZsBufferRegistry& zs_buffers() { return zs_buffers_; }
  // SLCFLUSHINVAL (FirmwareServices section 3): the SLC lines of a data-master context (its queue's common context), or of a range; `invalidate` also
  // invalidates them. The core is powered for it; waited for 1 s. Faulted when the firmware reports a poll failure, TimedOut, Lost, Invalid.
  [[nodiscard]] GpuStatus flush_slc_context(PvrRogueContext& context, QueueKind queue, bool invalidate);
  [[nodiscard]] GpuStatus flush_slc_range(uint64_t address, uint64_t size, bool invalidate);
  // REGCONFIG (FirmwareServices section 4). A broken rule: Busy (the lists are enabled), NoMemory (512 records), Invalid (out of order, a bad type);
  // reg_config_error() says which. The host keeps the records, so a hard reset (which zeroes the firmware's lists) sends them again.
  [[nodiscard]] GpuStatus reg_config_add(RegConfigType type, const RegConfigRecord& record);
  [[nodiscard]] GpuStatus reg_config_clear();
  [[nodiscard]] GpuStatus reg_config_enable(bool enable);
  RegConfigError reg_config_error() const { return reg_config_error_; }
  const PvrRogueRegConfigLists& reg_config() const { return reg_config_; }
  // Changes the `core` clock (FirmwareServices section 5). NoPower: the SoC would not switch it (power_error() and the power object's step() say why);
  // BadConfig: 0 or above 32 bits; PowerRefused / PowerTimeout: the firmware would not go idle or did not answer CORECLKSPEEDCHANGE (the clock is then
  // already changed and written to runtime_cfg).
  [[nodiscard]] DeviceError set_core_clock(uint64_t hertz);
  // Multicore registers (FirmwareServices section 6), read at start.
  const MulticoreInfo& multicore() const { return multicore_; }
  MulticoreError multicore_error() const { return multicore_error_; }

  // SUBMIT_JOBS: see submit_jobs() (PvrRogueJob.hpp) for the statuses; Busy also while the system has the device suspended. The job IDs are this
  // device's (the descriptions' job_id is not used).
  [[nodiscard]] GpuStatus submit(ArrayView<const JobDesc> jobs, ArrayView<SubmittedJob> out, uint32_t* submitted);
  PvrRogueObjects& gpu_objects() { return gpu_objects_; }

  // The FWCCB handler, for a free list's CLEANUP retry (PvrRogueFreeList::cleanup drains the FWCCB through it).
  IFwccbHandler& fwccb_handler() { return *this; }

 private:
  // --- IFwccbHandler (the deferred work).
  void on_fwccb(const FwCommand& command) override;
  // --- IKccbSender (the free-list replies).
  FwStatus send_kccb(const FwCommand& command) override;

  static bool interrupt_routine(void* context);
  static void work_routine(void* context);
  static void poll_hook(void* context);
  static void housekeeping_main(void* context);
  void service_interrupts();

  DeviceError fail_start(DeviceError error);
  void teardown();
  [[nodiscard]] DeviceError setup_firmware();
  [[nodiscard]] DeviceError boot_firmware();
  void stop_core();
  void attach_line();
  void detach_line();
  void arm_watchdog();
  [[nodiscard]] DeviceError power_on_locked();
  [[nodiscard]] DeviceError power_off_locked();
  [[nodiscard]] DeviceError force_idle();
  void cancel_forced_idle();
  [[nodiscard]] FwStatus power_request(const FwCommand& command);
  [[nodiscard]] DeviceError soft_reset_locked();
  [[nodiscard]] DeviceError hard_reset_locked();
  void declare_lost();
  void watchdog_locked();
  void autosuspend_locked();
  void retire_jobs();
  void collect_locked();
  // Services.
  [[nodiscard]] FwStatus flush_mmu_locked(uint32_t flags);
  void answer_zs_requests_locked();
  void add_time_correlation_locked();
  void replay_reg_config_locked();
  [[nodiscard]] GpuStatus send_service_locked(const FwCommand& command);
  // The MMU flusher of work done under mutex_ (the housekeeping's ZS buffer requests and cleanups).
  class LockedFlusher final : public IMmuFlusher {
   public:
    explicit LockedFlusher(PvrRogueDevice& device) : device_(device) {}
    FwStatus flush_mmu(uint32_t flags) override { return device_.flush_mmu_locked(flags); }

   private:
    PvrRogueDevice& device_;
  };

  allocators::IAllocator& allocator_;
  PvrRogueDeviceConfig config_;
  kernel::Mutex mutex_;
  UniquePointer<ByteBuffer> file_bytes_;   // the firmware file while it is processed (a pointer: a ByteBuffer frees its storage only when destroyed)
  PvrRogueFirmwareHeap heap_;
  PvrRogueFwInit objects_;
  PvrRogueFwImage image_;
  UniquePointer<PvrRogueFwRuntime> runtime_;
  PvrRogueFreeListRegistry free_lists_;
  PvrRogueZsBufferRegistry zs_buffers_;
  PvrRogueRegConfigLists reg_config_;
  PvrRogueObjects gpu_objects_;
  LockedFlusher locked_flusher_;
  driver::DeferredWork work_;
  kernel::Thread* housekeeping_ = nullptr;

  Bvnc bvnc_;
  PvrRogueDeviceInfo info_;
  FirmwareHeader header_;
  FirmwareName firmware_name_;
  FirmwareProcessor processor_ = FirmwareProcessor::None;
  uint32_t core_clock_hz_ = 0;
  MulticoreInfo multicore_;
  MulticoreError multicore_error_ = MulticoreError::None;
  RegConfigError reg_config_error_ = RegConfigError::None;
  uint64_t next_time_corr_us_ = 0;

  // Shared with the fast routine, the deferred routine and the housekeeping thread (atomics).
  bool started_ = false;
  bool powered_ = false;          // power on and the firmware running
  bool lost_ = false;
  bool irq_attached_ = false;
  bool work_running_ = false;
  bool restart_requested_ = false;
  bool stopping_ = false;
  bool fw_ready_ = false;         // the firmware objects may be read by the deferred routine
  uint64_t jobs_idle_since_us_ = 0;   // when the last job in flight finished

  // Under mutex_.
  bool suspended_ = false;
  uint32_t users_ = 0;
  uint64_t idle_since_us_ = 0;
  bool watchdog_armed_ = false;
  uint64_t next_watchdog_us_ = 0;
  uint32_t last_executed_ = 0;
  uint32_t stall_count_ = 0;
  PvrRogueDeviceStatistics stats_;
  uint32_t next_job_id_ = 1;
  uint32_t restart_requests_ = 0, context_resets_ = 0, fwccb_other_ = 0, free_list_failures_ = 0, zs_queue_failures_ = 0;  // (atomics: the deferred routine counts them)

  FirmwareError firmware_error_ = FirmwareError::None;
  FwMemoryError memory_error_ = FwMemoryError::None;
  StartStopError start_stop_error_ = StartStopError::None;
  PowerError power_error_ = PowerError::None;
};

}  // namespace hardware::pvr_rogue
