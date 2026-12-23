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

// A Mali Valhall JM GPU as one device (docs/Hardware/Arm/MaliValhallJm.md sections 7.2, 7.6, 9, 10, 14, 15.2, 15.3, 15.5 and 16): GPU control, the
// MMU, the job manager and the TTRX_3485 workaround put together, the three interrupt lines with their deferred parts, polling where a line or a
// thread is missing, the full device reset of 7.6 (the job manager's IJobManagerHooks), runtime suspend and resume with the 50 ms autosuspend of
// 7.1 step 6, and the performance-counter session of 15.5.
//
//   MaliValhallJmDevice device(allocator);
//   DeviceSetup setup;  setup.registers = &window;  setup.time = &time;  setup.interrupts = lines;  setup.lines = gpu_lines;  ...
//   if (device.start(setup) != StartError::None) ...           // nothing is left enabled
//   uint64_t fence = 0;
//   if (device.submit(chain, &fence) == SubmitError::None) (void)device.wait(chain.slot, fence, 1'000'000);
//   device.stop();
//
// The platform's clocks, resets and supplies are not this class's: the registration switches them on before start() and off after stop()
// (MaliValhallJmPlatform.hpp). Runtime suspend powers the GPU's own domains down (7.5) and leaves the platform alone, as section 15.2 does for every
// v9 compatible (the runtime-PM clock variant belongs to non-v9 SoCs).
//
// Threads and locks. A housekeeping thread calls poll() every kHousekeepingUs (timeouts, the autosuspend, the lines that are polled); where no thread
// can start, poll() runs from wait() and from the caller. Lock order: mutex_ (start, stop, submit, runtime PM, counters) -> the job manager's mutex ->
// power_mutex_ (every reset and power sequence: the job manager's recovery reaches it through full_reset() with its own mutex held) -> the MMU's and
// GPU control's own locks. The interrupt routines take no lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDummyJob.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::driver {
class DriverRegistry;
}

namespace hardware::mali_valhall_jm {

// The unit's registration (MaliValhallJmRegistration.cpp): the compatibles of section 1 and the factory.
void register_mali_valhall_jm(driver::DriverRegistry& registry);

inline constexpr uint64_t kAutosuspendUs = 50'000;      // 7.1 step 6
inline constexpr uint64_t kHousekeepingUs = 10'000;     // the housekeeping thread's period
inline constexpr uint64_t kCounterDumpTimeoutUs = 1'000'000, kCounterPollUs = 10;   // 15.5 step 3
inline constexpr uint32_t kCountersPerBlock = 64;        // 15.5: blocks of 64 counters of 4 bytes
inline constexpr uint32_t kCounterBlockBytes = kCountersPerBlock * 4;
// PRFCNT_CONFIG (15.5 step 2): [3:0] mode (0 off, 1 manual), [7:4] address space, [9:8] counter set.
inline constexpr uint32_t kPrfcntModeOff = 0, kPrfcntModeManual = 1, kPrfcntAsShift = 4, kPrfcntSetShift = 8;

// Everything start() needs. `registers`, `time` and `allocator` (the constructor's) are required; the rest may be absent.
struct DeviceSetup {
  driver::IRegisterSpace* registers = nullptr;
  driver::ITimeSource* time = nullptr;
  uint64_t window_bytes = 0;                        // the size of the register window (4): 16 KiB, 128 KiB on G78AE
  driver::IInterruptLines* interrupts = nullptr;    // null: every line is polled
  Optional<GpuLines> lines;                         // empty: every line is polled
  driver::IFirmwareSource* firmware = nullptr;      // where the TTRX_3485 blob comes from
  DeviceTreeOptions options;                        // coherency, IDVS group size, the quirk overrides
  bool force_aarch64_page_tables = false;           // the MediaTek rule of section 16
  bool manual_stack_power = false;                  // 7.4 "Core stacks" (kbase corestack_driver_control)
  bool start_housekeeping = true;                   // false: no housekeeping thread (tests that drive poll() themselves)
};

enum class StartError : uint8_t {
  None,
  BadSetup,           // no registers, time, or a window smaller than 16 KiB
  ResetTimeout,       // neither the soft nor the hard reset completed (7.3)
  NotValhallJm,       // GPU_ID is not a v9 job-manager Mali of section 1
  WindowTooSmall,     // G78AE with a window below 128 KiB
  TooFewVaBits,       // MMU_FEATURES gives fewer than 33 VA bits (9.4) or more than 48
  NoWorkaround,       // TTRX_3485 part without the workaround blob (section 8: kbase refuses to probe)
  BadWorkaround,      // the blob is malformed or could not be mapped
  PowerOnFailed,      // 7.4
  OutOfMemory,
  AlreadyStarted,
};
const char* start_error_name(StartError error);

// What a counter dump reports (17 PERFCNT_DUMP state bits).
enum class CounterDump : uint8_t {
  Ok,
  NoSession,
  Interrupted,   // a GPU reset happened during the sample (15.5 step 5): the buffer holds no complete sample
  Timeout,       // PERFCNT_SAMPLE_COMPLETED (or the clean after it) did not come within 1 s
  ShortBuffer,   // the caller's view is smaller than sample_bytes()
  Suspended,     // the GPU is runtime-suspended
  ProtectedMode, // the GPU is (or went) in protected mode, where the counters are off (15.7)
};
enum class CounterStart : uint8_t { Ok, Busy, NoAddressSpace, OutOfMemory, Suspended, BadSet };

class MaliValhallJmDevice final : public IJobManagerHooks {
 public:
  explicit MaliValhallJmDevice(allocators::IAllocator& allocator);
  ~MaliValhallJmDevice() { stop(); }
  MaliValhallJmDevice(const MaliValhallJmDevice&) = delete;
  MaliValhallJmDevice& operator=(const MaliValhallJmDevice&) = delete;

  // 7.1 step 5 and 7.2: soft reset, identification, the TTRX_3485 blob, coherency, configuration, power on, MMU and job manager with their lines,
  // the `gpu` line. Not None: everything is undone (lines detached, GPU powered off, memory freed).
  [[nodiscard]] StartError start(const DeviceSetup& setup);
  // Fails every chain still queued, powers the GPU off, detaches the lines.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }

  // --- What start() found.
  const Identity& identity() const { return identity_; }
  const RawFeatures& raw_features() const { return raw_; }
  const GpuProperties& properties() const { return properties_; }
  const CoherencyChoice& coherency() const { return config_.coherency; }
  ResetResult first_reset() const { return first_reset_; }
  PowerResult power_result() const { return power_result_; }
  BlobError workaround_error() const { return workaround_error_; }
  bool workaround_loaded() const { return dummy_ && dummy_->loaded(); }
  PageTableKind page_tables() const { return mmu_settings_.kind; }
  // Which lines run on an interrupt (else polled), and whether the deferred parts and the housekeeping have threads.
  bool line_attached(uint32_t which) const { return which < 3 && attached_[which]; }   // 0 job, 1 mmu, 2 gpu
  bool threaded() const { return job_work_.threaded() && mmu_work_.threaded(); }

  // --- The parts (valid while started).
  MaliValhallJmGpuControl& gpu() { return *gpu_; }
  MaliValhallJmMmu& mmu() { return *mmu_; }
  MaliValhallJmJobManager& jobs() { return *jobs_; }
  allocators::IAllocator& allocator() { return allocator_; }

  // --- Work. submit() wakes a runtime-suspended GPU first.
  [[nodiscard]] SubmitError submit(const ChainSubmission& chain, uint64_t* fence);
  // Waits for a fence of `slot`, running poll() while it waits when there is no thread or no line.
  [[nodiscard]] driver::FenceStatus wait(uint32_t slot, uint64_t fence, uint64_t timeout_us);
  // The lines that are polled (their fast routines by hand), the deferred parts, the job timeouts, the autosuspend. Any thread, any time.
  void poll();
  bool device_lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE) || (jobs_ && jobs_->device_lost()); }

  // --- Runtime power management (15.2).
  // False (and nothing changed) while a chain is queued or running. Masks the three lines, then powers the GPU off (7.5).
  [[nodiscard]] bool runtime_suspend();
  // Full device reset with the interrupts enabled (7.6), queued chains put on the hardware. False: the GPU did not come back (device lost).
  [[nodiscard]] bool runtime_resume();
  bool runtime_suspended() const { return __atomic_load_n(&suspended_, __ATOMIC_ACQUIRE); }
  uint32_t runtime_suspends() const { return __atomic_load_n(&suspends_, __ATOMIC_ACQUIRE); }
  uint32_t full_resets() const { return __atomic_load_n(&full_resets_, __ATOMIC_ACQUIRE); }

  // --- Performance counters (15.5), one session at a time. The dump buffer lives in the session's own GPU context.
  // The size of one sample: (L2 slices + core ID range + 2) blocks of 64 counters x 4 bytes.
  uint64_t sample_bytes() const;
  [[nodiscard]] CounterStart counters_start(uint32_t counter_set);
  // A sample copied into `out` (at least sample_bytes()).
  [[nodiscard]] CounterDump counters_dump(ByteView out);
  void counters_stop();
  bool counters_active() const { return __atomic_load_n(&counters_active_, __ATOMIC_ACQUIRE); }

  // IJobManagerHooks. full_reset() is 7.6 (soft reset, configuration, power on, the cycle counter, MMU reset, job interrupts, the counters); while
  // runtime-suspended it changes nothing and answers true, since the resume performs the same reset.
  [[nodiscard]] bool full_reset() override;
  void cycle_counter_get() override { gpu_->cycle_counter_get(); }
  void cycle_counter_put() override { gpu_->cycle_counter_put(); }
  // 15.7, from the job manager with every slot empty. Entry: counters off, then the GPU control sequence; when it fails part-way the GPU is reset
  // back to normal operation (7.6). Exit: L2 off, then the full reset with the configuration, coherency and counters restored; GPU_STATUS bit 7
  // must then read 0 (a GPU that still says protected counts in protected_exit_warnings(), as kbase warns).
  [[nodiscard]] bool enter_protected_mode() override;
  [[nodiscard]] bool exit_protected_mode() override;
  ProtectedResult last_protected_result() const { return static_cast<ProtectedResult>(__atomic_load_n(&protected_result_, __ATOMIC_ACQUIRE)); }
  uint32_t protected_exit_warnings() const { return __atomic_load_n(&protected_exit_warnings_, __ATOMIC_ACQUIRE); }

 private:
  static constexpr uint32_t kJobLine = 0, kMmuLine = 1, kGpuLine = 2;
  [[nodiscard]] StartError bring_up(const DeviceSetup& setup);
  void tear_down();
  void attach_lines(const DeviceSetup& setup);
  void detach_lines();
  // 7.6 steps 1 to 3 and 5 with power_mutex_ held (step 4 is the caller's: the job manager's reset_interrupts()).
  [[nodiscard]] bool reset_and_power_locked();
  [[nodiscard]] bool runtime_resume_locked();
  [[nodiscard]] bool runtime_suspend_locked();
  void counters_program_locked();
  void counters_release_locked();
  static void mmu_work_routine(void* context) { static_cast<MaliValhallJmDevice*>(context)->mmu_->process_faults(); }
  static void housekeeping_main(void* context);

  allocators::IAllocator& allocator_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  driver::IInterruptLines* interrupts_ = nullptr;
  GpuLines lines_;
  bool attached_[3] = {};
  RawFeatures raw_;
  GpuProperties properties_;
  Identity identity_;
  GpuConfig config_;
  MmuSettings mmu_settings_;
  ResetResult first_reset_ = ResetResult::Soft;
  PowerResult power_result_ = PowerResult::Ok;
  BlobError workaround_error_ = BlobError::None;

  // (Destroyed in reverse: the work and the job manager before the workaround's VM, the VMs before the MMU, the MMU before GPU control.)
  UniquePointer<MaliValhallJmGpuControl> gpu_;
  UniquePointer<MaliValhallJmMmu> mmu_;
  UniquePointer<MaliValhallJmDummyJob> dummy_;
  UniquePointer<MaliValhallJmVm> counter_vm_;
  UniquePointer<MaliValhallJmJobManager> jobs_;
  driver::DeferredWork job_work_;
  driver::DeferredWork mmu_work_;
  kernel::Thread* housekeeping_ = nullptr;

  kernel::Mutex mutex_;
  kernel::Mutex power_mutex_;
  uint64_t last_busy_us_ = 0;      // atomic: when the GPU last had work (the autosuspend counts from there)

  // The counter session (mutex_; counters_program_locked() also under power_mutex_ from the reset).
  driver::DmaBuffer counter_buffer_;
  uint64_t counter_va_ = 0;
  uint32_t counter_as_ = 0;
  uint32_t counter_set_ = 0;

  bool started_ = false;
  bool suspended_ = false;
  bool lost_ = false;
  bool stopping_ = false;
  bool counters_active_ = false;
  uint32_t suspends_ = 0;
  uint32_t full_resets_ = 0;
  uint8_t protected_result_ = 0;           // ProtectedResult of the last entry
  uint32_t protected_exit_warnings_ = 0;
};

}  // namespace hardware::mali_valhall_jm
