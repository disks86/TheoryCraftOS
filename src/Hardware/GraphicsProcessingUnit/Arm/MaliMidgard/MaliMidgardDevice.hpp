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

// A Mali Midgard GPU as one device (docs/Hardware/Arm/MaliMidgard.md 4, 7, 14, 15): the platform resources, the bring-up with the
// interrupt-wiring check, the three interrupt lines ("job", "mmu", "gpu") and their thread half, the job manager and the address-space
// manager, the full reset of 15.5, runtime suspend 50 ms after the last chain and resume on the next submission (15.3), system suspend, and
// frequency scaling over the platform's operating points (15.4).
//
//   MaliMidgardDevice device;
//   MaliMidgardDevice::Config config;  config.allocator = ...;  config.registers = window;  config.device = &node;  ...
//   if (device.start(config) != MaliMidgardDevice::StartError::kNone) ...   // device.status() says why
//   MaliMidgardAddressSpace space(allocator);  (void)space.initialize(device.coherent(), device.features().pa_bits);
//   space.set_flush(device.mmu());
//   Submission s;
//   if (device.submit(request, &s) == JobStatus::kOk) (void)device.wait(s, 500'000);
//   device.destroy_context(context, space);                                  // its chains stopped, its AS freed
//
// Who does the work: the fast routines of the three lines take their block's interrupt (MaliMidgardGpuInterrupt, MaliMidgardMmuManager,
// MaliMidgardJobManager top halves) and signal one driver::DeferredWork, whose routine runs the three bottom halves and a reset when one is
// due. A housekeeping thread calls poll() every kHousekeepingUs: the job manager's tick (watchdog, 10883, 8316), the resets, runtime
// suspend and frequency scaling. Without a line (attach refused, or the wiring check found it does not reach the CPU) poll() calls the fast
// routines itself; without threads (early boot, single-threaded tests, Config::threads false) wait() calls poll().
//
// Lock order: the device mutex (start, stop, submit, suspend, the thread half, poll) -> the job lock -> the MMU lock, the cache lock, the
// fence mutexes -> the cycle lock. The fast routines take no lock; they count themselves in and out, so a suspend waits until none is inside
// before the GPU loses power (15.3 step 2).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDvfs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardGpuInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMmuManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::mali_midgard {

class MaliMidgardDevice final : public IMaliMidgardCycleSource, public IGpuInterruptWitness {
 public:
  static constexpr uint64_t kAutosuspendUs = 50'000;     // 15.3: suspend 50 ms after the last chain
  static constexpr uint64_t kHousekeepingUs = 5'000;     // the 8316 UNLOCK period; also the watchdog's resolution
  static constexpr uint64_t kSuspendIdleLimitUs = 500'000;   // system suspend waits this long for the slots to empty

  enum Line : uint32_t { kJobLine, kMmuLine, kGpuLine, kLines };

  struct LineSetup {
    bool present = false;
    uint32_t number = 0;
    bool level = true, active_high = true;
  };
  struct Config {
    allocators::IAllocator* allocator = nullptr;
    driver::ITimeSource* time = nullptr;
    driver::IRegisterSpace* registers = nullptr;           // the GPU's window (at least 16 KiB, section 4)
    const driver::PlatformDevice* device = nullptr;        // the devicetree node (its resources)
    driver::IResourceControl* resources = nullptr;         // may be null: everything as the firmware left it
    driver::IInterruptLines* interrupts = nullptr;         // may be null: polled
    LineSetup lines[kLines];                               // "job", "mmu", "gpu"
    MaliMidgardControl::Config control;                    // dma-coherent, the Meson GXM integration
    bool runtime_pm = true;
    bool threads = true;                                   // false: no thread is started (the caller polls)
    ArrayView<const OperatingPoint> operating_points;      // may be empty: no frequency scaling
  };
  enum class StartError : uint8_t {
    kNone,
    kBadConfig,       // no allocator, time source, register window or node
    kOutOfMemory,
    kPlatform,        // a platform resource failed (status() names it); nothing is left on
    kWiring,          // the wiring check's resets did not complete: the device is unusable
    kControl,         // the bring-up failed (control_status() says how); nothing is left on
  };

  MaliMidgardDevice() = default;
  ~MaliMidgardDevice() { stop(); }
  MaliMidgardDevice(const MaliMidgardDevice&) = delete;
  MaliMidgardDevice& operator=(const MaliMidgardDevice&) = delete;

  // Section 7: platform resources, the lines, the wiring check (gpu line attached), the bring-up, the managers, the first operating point
  // (the highest), the threads. On a failure everything is undone and status() says why.
  [[nodiscard]] StartError start(const Config& config);
  // Every chain fails, interrupts masked and detached, GPU and platform powered down. Idempotent.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }
  const char* status() const { return status_; }
  ControlStatus control_status() const { return control_status_; }

  // --- Work.
  // Wakes the GPU from runtime suspend if needed, then queues the chain (MaliMidgardJobManager::submit).
  [[nodiscard]] JobStatus submit(const ChainRequest& request, Submission* out);
  [[nodiscard]] driver::FenceStatus wait(const Submission& submission, uint64_t timeout_us);
  // A context goes away: its chains are stopped (kill_context), waited for (up to the watchdog time), and its AS is freed. False: a chain of
  // it did not complete in time (the space must not be destroyed yet; the next reset ends it).
  [[nodiscard]] bool destroy_context(uint32_t context, MaliMidgardAddressSpace& space);
  // Housekeeping (any thread, any time): see above.
  void poll();

  // --- Power.
  // System sleep: refused (false) while chains still run after kSuspendIdleLimitUs; otherwise 15.3 steps 1 to 3 and every platform resource
  // off.
  [[nodiscard]] bool suspend();
  // Platform resources and the full reset sequence again (15.3 "Resume"). False: the GPU did not come back (it is lost: status()).
  [[nodiscard]] bool resume();
  bool runtime_suspended() const { return __atomic_load_n(&runtime_suspended_, __ATOMIC_ACQUIRE); }
  bool lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }

  // --- What it found and what it did.
  const Identity& identity() const;
  const Features& features() const;
  bool coherent() const { return config_.control.dma_coherent; }
  bool line_attached(Line line) const { return line < kLines && attached_[line]; }
  bool polled() const { return !attached_[kJobLine] || !attached_[kMmuLine] || !attached_[kGpuLine]; }
  WiringStatus wiring() const { return wiring_; }
  bool threaded() const { return housekeeping_ != nullptr; }
  uint32_t resets() const { return __atomic_load_n(&resets_, __ATOMIC_ACQUIRE); }
  uint32_t runtime_suspends() const { return __atomic_load_n(&runtime_suspends_, __ATOMIC_ACQUIRE); }
  uint32_t operating_point() const { return dvfs_.current(); }
  bool scaling() const { return dvfs_enabled_; }
  MaliMidgardMmuManager* mmu();
  MaliMidgardJobManager* jobs();
  MaliMidgardPerfCounters* counters();
  MaliMidgardGpuInterrupt* gpu_interrupt();
  MaliMidgardControl* control();

  // IMaliMidgardCycleSource (the 6367 drain; any thread).
  void cycle_counter_get() override;
  void cycle_counter_put() override;
  uint64_t read_cycle_count() override;
  // IGpuInterruptWitness (the wiring check).
  bool fired() override { return __atomic_load_n(&wiring_fired_, __ATOMIC_ACQUIRE); }

 private:
  struct Parts {
    // (members in this order: the job manager binds through `mmu` and cleans through `gpu`)
    Parts(driver::IResourceControl* resources, const driver::PlatformDevice& device, driver::IRegisterSpace& registers, driver::ITimeSource& time);
    MaliMidgardPlatform platform;
    MaliMidgardControl control;
    MaliMidgardMmuManager mmu;
    MaliMidgardGpuInterrupt gpu;
    MaliMidgardJobManager jobs;
    MaliMidgardPerfCounters counters;
  };

  static bool job_routine(void* context);
  static bool mmu_routine(void* context);
  static bool gpu_routine(void* context);
  static void work_main(void* context);
  static void housekeeping_main(void* context);
  bool enter_routine();
  void defer() {
    __atomic_store_n(&work_pending_, true, __ATOMIC_RELEASE);
    work_.signal();
  }
  void leave_routine() { __atomic_sub_fetch(&inside_, 1u, __ATOMIC_ACQ_REL); }
  void set_active(bool active);
  void service_locked();
  void reset_if_needed_locked();
  [[nodiscard]] bool full_reset_locked(uint32_t guilty_slots);
  void lose_locked(const char* why);
  void housekeeping_locked();
  void runtime_suspend_locked();
  [[nodiscard]] bool wake_locked();
  void scale_locked(uint64_t now);
  void attach_lines();
  void detach_lines();
  void undo_start();
  void poll_lines();

  Config config_;
  UniquePointer<Parts> parts_;
  kernel::Mutex lock_;
  kernel::Mutex cycle_lock_;
  driver::DeferredWork work_;
  kernel::Thread* housekeeping_ = nullptr;
  MaliMidgardDvfs dvfs_;
  const char* status_ = "not started";
  ControlStatus control_status_ = ControlStatus::kNotInitialized;
  WiringStatus wiring_ = WiringStatus::kNotReachingCpu;
  uint64_t last_sample_us_ = 0, awake_since_us_ = 0;
  uint32_t gpu_faults_handled_ = 0;
  uint32_t resets_ = 0, runtime_suspends_ = 0;
  uint32_t inside_ = 0;            // fast routines running
  bool work_pending_ = false;      // the thread half is due (read by poll() when there is no thread)
  bool active_ = false;            // the fast routines may touch the GPU
  bool wiring_mode_ = false, wiring_fired_ = false;
  bool attached_[kLines] = {};
  bool started_ = false, stopping_ = false, lost_ = false, runtime_suspended_ = false, system_suspended_ = false;
  bool dvfs_enabled_ = false;
};

}  // namespace hardware::mali_midgard
