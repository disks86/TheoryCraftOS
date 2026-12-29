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

// One Mali CSF GPU as a whole (docs/Hardware/Arm/MaliValhallCsf.md 7.1, 14, 15.2..15.4, 17): the parts of the unit wired together.
//
//   - start(): the probe sequence of 7.1 (resources and clocks, GPU_ID and the feature registers, the coherency choice, a soft reset (the safer
//     choice the document recommends over panthor's none), the GPU / PWR / MMU interrupt bits, the L2, the MCU VM, the firmware, the MCU boot and
//     the global interface, the scheduler of 10.3) and the interrupt lines of 14; every failure undoes what came before (failed_step()).
//   - suspend() / resume(): runtime and system suspend of 15.2 in its order; service() suspends by itself after 50 ms of idle and every call that
//     needs the GPU (submit, wake) resumes it.
//   - service(): what the device does over time: the polled interrupt lines, the scheduler's ticks and job timeouts, the firmware watchdog (PING
//     every 12 s, 15.3), DVFS, the idle suspend, and the full reset of 15.4 when something asked for one (a missed PING or ack, an MMU command that
//     did not finish, a firmware fatal error, an AS0 fault, a CS_UNRECOVERABLE fault). A reset asked for while the device is suspended is deferred:
//     the next resume does a slow boot. When the firmware cannot be restarted the device becomes Unusable (its groups are terminated).
//   - the kernel side of the panthor objects of 17: user VMs (with their tiler heaps), groups (the ring buffers, sync objects and suspend buffers
//     allocated and mapped as 10.4 and 10.5 need them), submissions.
//
// Unit decisions:
//   - The JOB interrupt line is masked right after the scheduler suspended its groups (15.2 step 2), before the halt of step 3 rather than after it:
//     the halt and the stop are polled (MCU_STATUS, the GLB ack), and the JOB work must not run while the MCU is halted under the global lock. Events
//     raised in between are dropped, as the resume drops them (14).
//   - A resume that follows a failed suspend or a deferred reset soft-resets the GPU before the L2 comes up (15.4 step 4), then boots slowly.
//   - The user-visible LATEST_FLUSH mapping of 15.2 steps 1 and 7: the mapper (the render node, through IMaliCsfUserMmioListener) is told to take its
//     mappings down before the suspend, after the resume and when the device ends; a fault in between asks user_mmio_page(), which answers with the
//     dummy page while the GPU is suspended. A full reset (15.4) keeps the page: LATEST_FLUSH stays readable through it.
//   - DVFS stays Unsupported until the OPP table can be read (integration request R2); the clock is left as the firmware set it.
//
// Locking. Lock order: power_mutex_ (start, stop, suspend, resume, reset, service), then glb_mutex_ (every GLB request: PING, halt, restart, the
// JOB work, the counters), then the scheduler's, then a VM's heap mutex, the AS pool's, a VM's, the MMU's. The JOB work takes glb_mutex_ and the
// scheduler's; nothing that holds the scheduler's lock takes glb_mutex_ or power_mutex_ (the scheduler host callbacks only set flags or take locks
// further down). The VM table is read lock-free: a VM is only destroyed when no group uses it, so the scheduler never looks up a VM that goes away.
// objects_mutex_ (create / destroy of VMs and groups) is taken before the scheduler's and never with power_mutex_ held.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfAsPool.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCsg.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDvfs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfHeap.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfLoader.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMcu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPowerOps.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPwr.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::driver {
class DriverRegistry;
}

namespace hardware::mali_csf {

inline constexpr uint64_t kAutosuspendUs = 50'000;          // 7.1 step 11, 15.2
inline constexpr uint64_t kServiceIdleUs = 10'000;          // the longest the service thread sleeps without a deadline
inline constexpr uint32_t kMaxVms = 64;
inline constexpr uint32_t kMaxStaleBuffers = 64;          // retire_buffer(): buffers kept until the next reset
inline constexpr uint32_t kSyncObjectStride = 64;           // one sync object per line (written by the GPU, read by the CPU)
inline constexpr uint64_t kPointerPageBytes = 0x2000;       // the ring pointer page (10.2): input half, output half
inline constexpr uint32_t kMinUserRingBytes = 4096, kMaxUserRingBytes = 65536;   // 17 queue_create

struct MaliCsfDeviceConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* gpu = nullptr;               // the MMIO window (doorbells included)
  driver::ITimeSource* time = nullptr;
  driver::IInterruptLines* interrupts = nullptr;       // null: every line is polled from service()
  driver::IResourceControl* resources = nullptr;       // null: every resource is left as the firmware set it
  driver::IFirmwareSource* firmware = nullptr;         // where arm/mali/arch<major>.<minor>/mali_csffw.bin comes from
  const driver::PlatformDevice* device = nullptr;
  PlatformDescription platform;                        // describe_platform() of `device`
  uint64_t system_timer_hz = 0;                        // system_counter_hz(); 0: unknown
  uint64_t core_clock_hz = 0;                          // 0: unknown
  driver::IRegisterSpace* interface_window = nullptr;  // an uncached mapping of the interface section, if the platform makes one
  bool service_thread = false;                         // run service() in a thread of the device's own (the kernel); tests call service()
};

enum class DeviceState : uint8_t { Off, Active, Suspended, Unusable };
const char* device_state_name(DeviceState state);

// Where start() stopped.
enum class StartStep : uint8_t {
  None, Config, Resources, Clocks, GpuId, Unsupported, GpuInfo, Coherency, OutOfMemory, SoftReset, L2, McuVm, NoFirmware, Firmware, Boot, Scheduler,
};
const char* start_step_name(StartStep step);

// A group (17 GROUP_CREATE) with its queues.
struct DeviceQueue {
  uint32_t priority = 0;        // CS priority 0..15
  uint32_t ring_bytes = 0;      // 4 KiB..64 KiB, a power of two
};
struct DeviceGroup {
  uint32_t vm = 0;
  GroupPriority priority = GroupPriority::Low;
  uint64_t compute_core_mask = 0, fragment_core_mask = 0, tiler_core_mask = 0;
  uint32_t max_compute_cores = 0, max_fragment_cores = 0, max_tiler_cores = 0;
  ArrayView<const DeviceQueue> queues;
};
// Where a queue's memory is, for the caller that fills the ring's command streams and reads the sync object.
struct DeviceQueueInfo {
  uint64_t ring_va = 0, sync_va = 0, pointers_va = 0;
  ByteView sync;                // the host's view of the 16-byte sync object
};

// The user MMIO page of 17 (CSF_GPU_LATEST_FLUSH_ID, 5.6) and its stand-in while the GPU is suspended (15.2 step 1).
inline constexpr uint32_t kLatestFlushOffset = 0x10000;
struct UserMmioPage {
  uint64_t physical = 0;
  bool device_memory = false;   // true: the GPU's register page (map uncached, device memory); false: the dummy page (normal memory, first word 1)
};
// Whoever maps the page into user processes (the render node). Called with the device's power lock held: it must only tear mappings down (the next
// user access faults and asks user_mmio_page() again), never call back into the device.
class IMaliCsfUserMmioListener {
 public:
  virtual void unmap_user_mmio() = 0;

 protected:
  constexpr IMaliCsfUserMmioListener() = default;
  ~IMaliCsfUserMmioListener() = default;
};

// DEV_QUERY TIMESTAMP_INFO (17): what to read from the GPU, and a hook run right after the GPU timestamp (the CPU clock is sampled there, so the
// two are as close together as the order of panthor's query allows).
struct TimeRequest {
  bool timestamp = false, offset = false, cycles = false;
  void (*between)(void* context) = nullptr;
  void* context = nullptr;
};
struct TimeSample {
  uint64_t timestamp = 0, offset = 0, cycles = 0;
};

struct DeviceCounters {
  uint32_t runtime_suspends = 0, resumes = 0, suspend_failures = 0, fast_resumes = 0, slow_resumes = 0, deferred_resets = 0;
  uint32_t resets = 0, failed_resets = 0, watchdog_pings = 0, watchdog_timeouts = 0, firmware_fatals = 0;
  uint32_t gpu_faults = 0, protected_faults = 0, pwr_command_errors = 0, mmu_faults = 0;
  uint32_t stale_groups = 0;   // groups whose memory was kept until the reset because an unmap found the MMU stuck
};

class MaliCsfDevice final : private IMaliCsfSchedulerHost {
 public:
  MaliCsfDevice() = default;
  ~MaliCsfDevice() { stop(); }
  MaliCsfDevice(const MaliCsfDevice&) = delete;
  MaliCsfDevice& operator=(const MaliCsfDevice&) = delete;

  // 7.1. Ok: Active. Otherwise the status of the step failed_step() names, with nothing left on, allocated or attached. Busy when started.
  [[nodiscard]] Status start(const MaliCsfDeviceConfig& config);
  // 7.6 and the reverse of start(): groups and VMs destroyed, the MCU halted and stopped, the L2 off, the lines detached, the clocks and supplies off.
  void stop();

  // Groups whose memory is kept until the next reset (an unmap found the MMU stuck, 9.4).
  uint32_t stale_group_count() const {
    kernel::ScopedMutex guard(stale_mutex_);
    return stale_count_;
  }
  // Takes `buffer` (it is left empty) and keeps it until the soft reset of the next full reset (15.4) or the teardown: the caller's unmap of it found
  // the MMU stuck (9.4), so the GPU's TLB may still reach it. Busy when kMaxStaleBuffers are kept already (the caller keeps it); InvalidArgument
  // for an empty buffer.
  [[nodiscard]] Status retire_buffer(driver::DmaBuffer& buffer);
  uint32_t stale_buffer_count() const {
    kernel::ScopedMutex guard(stale_mutex_);
    return stale_buffer_count_;
  }
  DeviceState state() const { return static_cast<DeviceState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  StartStep failed_step() const { return failed_step_; }
  Status failed_status() const { return failed_status_; }
  FirmwareError firmware_error() const { return firmware_error_; }
  const FirmwareName& firmware_name() const { return firmware_name_; }
  const MaliCsfResources* resources() const { return resources_.get(); }

  // 15.2. suspend(): Ok when every step went cleanly; another status when one failed (the device is Suspended all the same, and the next resume does
  // a slow boot). Busy unless Active (Ok when Suspended already). resume(): Ok and Active; NoPower when the clocks could not be switched on (still
  // Suspended); another status when the GPU or the firmware did not come back (Unusable). Ok when Active already.
  [[nodiscard]] Status suspend();
  [[nodiscard]] Status resume();
  // Resumes a suspended device and restarts the idle timer. InvalidArgument when Off; Lost when Unusable.
  [[nodiscard]] Status wake();
  void set_autosuspend(bool enabled) { __atomic_store_n(&autosuspend_, enabled, __ATOMIC_RELEASE); }

  // Everything that is due (see above). Not with a lock of the device or of the scheduler held.
  void service();
  // When service() has something to do next (0: nothing scheduled).
  uint64_t next_service_us();
  // 15.3: asks for a full reset (service() runs it). Also the scheduler's request (IMaliCsfSchedulerHost).
  void request_reset() override;
  bool reset_pending() const { return __atomic_load_n(&reset_pending_, __ATOMIC_ACQUIRE); }

  // --- 17 (kernel side).
  // VM_CREATE: a user VM (9.3) with `user_va` (0: the default split). InvalidArgument, Busy (kMaxVms VMs), OutOfMemory, Lost (Unusable).
  [[nodiscard]] Status create_vm(uint64_t user_va, uint32_t* id);
  // VM_DESTROY: Busy while a group uses it; NotFound.
  [[nodiscard]] Status destroy_vm(uint32_t id);
  MaliCsfVm* vm(uint32_t id) const;
  // TILER_HEAP_CREATE / TILER_HEAP_DESTROY on a VM's heap pool.
  [[nodiscard]] Status create_heap(uint32_t vm, const HeapCreate& request, HeapInfo* out);
  [[nodiscard]] Status destroy_heap(uint32_t vm, uint32_t heap);
  // GROUP_CREATE (the checks of 17: core masks within SHADER_PRESENT / TILER_PRESENT with enough cores, queue count within stream_num, ring sizes),
  // the memory of every queue, the suspend buffer. InvalidArgument, NotFound (no such VM), OutOfMemory, the scheduler's status.
  [[nodiscard]] Status create_group(const DeviceGroup& group, uint32_t* handle);
  [[nodiscard]] Status destroy_group(uint32_t handle);
  [[nodiscard]] Status queue_info(uint32_t handle, uint32_t queue, DeviceQueueInfo* out) const;
  // GROUP_SUBMIT of one job: wakes the GPU, then the scheduler's submit (10.8).
  [[nodiscard]] Status submit(uint32_t handle, uint32_t queue, const SubmitRequest& request, SubmitResult* result);
  // VM_GET_STATE (17): a VM marked unusable (a failed asynchronous bind) or with an unhandled MMU fault (9.5). Every job of a group on an unusable
  // VM fails (the scheduler sees it through vm_faulty()). NotFound for an unknown VM.
  [[nodiscard]] Status mark_vm_unusable(uint32_t id);
  bool vm_unusable(uint32_t id) const;
  // The user MMIO page as it is to be mapped now: the LATEST_FLUSH page while Active, the dummy page while Suspended (15.2 step 1). Lost when
  // Unusable, InvalidArgument when Off, Unsupported when the MMIO window does not reach the page.
  [[nodiscard]] Status user_mmio_page(UserMmioPage* out);
  // Told at 15.2 step 1 (before the suspend), at step 7 (after the resume) and when the device becomes Unusable or stops. May be null.
  void set_user_mmio_listener(IMaliCsfUserMmioListener* listener);
  // TIMESTAMP_INFO's GPU half (wakes the GPU; the reads run with the power lock held, so the GPU cannot suspend in between).
  [[nodiscard]] Status sample_time(const TimeRequest& request, TimeSample* out);
  uint64_t system_timer_hz() const { return config_.system_timer_hz; }
  bool coherent() const { return coherent_; }
  allocators::IAllocator* allocator() const { return config_.allocator; }
  driver::ITimeSource* time() const { return config_.time; }

  // --- For the instance, the probe and tests.
  const GpuId& id() const { return id_; }
  const GpuInfo& info() const { return info_; }
  const char* name() const;
  DeviceCounters counters() const;
  GpuFault last_gpu_fault() const;
  MmuFault last_mmu_fault() const;
  McuFatal last_fatal() const;
  MaliCsfScheduler* scheduler() { return scheduler_.get(); }
  MaliCsfMcu* mcu() { return mcu_.get(); }
  MaliCsfMmu* mmu() { return mmu_.get(); }
  MaliCsfFirmwareLoader* firmware() { return firmware_.get(); }
  MaliCsfInterrupts* interrupts() { return interrupts_.get(); }
  MaliCsfDvfs* dvfs() { return dvfs_.get(); }
  bool idle() const { return __atomic_load_n(&idle_, __ATOMIC_ACQUIRE); }
  bool service_threaded() const { return service_thread_ != nullptr; }

 private:
  struct UserVm {
    UserVm(allocators::IAllocator& allocator, bool coherent, uint32_t l2_line) : vm(allocator, coherent), heaps(allocator, vm, l2_line) {}
    MaliCsfVm vm;
    MaliCsfHeapPool heaps;
    kernel::Mutex heap_mutex;   // the heap pool: the user's heap calls and the scheduler's OOM work
    uint32_t groups = 0;        // under objects_mutex_
    bool unusable = false;      // (atomic) mark_vm_unusable()
  };
  struct QueueMemory {
    driver::DmaBuffer ring, pointers;
    uint64_t ring_va = 0, pointers_va = 0;
    MaliCsfInterfaceWindow window;
  };
  struct GroupMemory {
    uint32_t vm = 0, queue_count = 0;
    UniquePointer<QueueMemory> queues[kMaxCsSlots];
    driver::DmaBuffer syncs, suspend;
    uint64_t syncs_va = 0, suspend_va = 0;
  };

  // IMaliCsfSchedulerHost (under the scheduler's lock).
  Status acquire_as(uint32_t vm, uint32_t* as) override;
  void release_as(uint32_t vm) override;
  bool vm_faulty(uint32_t vm) override;
  Status flush_caches() override;
  bool read_sync_seqno(uint32_t vm, uint64_t va, bool wide, uint64_t* seqno) override;
  Status tiler_oom(MaliCsfCsgSlots& slots, uint32_t vm, uint32_t slot, uint32_t cs) override;
  void report_idle(bool idle) override;

  // The interrupt handlers (14), in the interrupt work.
  static void on_gpu(void* context, uint32_t bits);
  static void on_pwr(void* context, uint32_t bits);
  static void on_mmu(void* context, uint32_t bits);
  static void on_job(void* context, uint32_t bits);
  static uint32_t mmu_mask(void* context);
  // 15.2 step 4 (and the GPU mask of step 5), between the MCU stop and the L2 power-off.
  static Status suspend_mmu_step(void* context);

  [[nodiscard]] Status fail_start(StartStep step, Status status);
  [[nodiscard]] Status bring_up();
  void teardown();
  void stop_service_thread();
  void set_state(DeviceState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  [[nodiscard]] Status suspend_locked();
  [[nodiscard]] Status resume_locked();
  [[nodiscard]] Status reset_locked();
  void make_unusable();
  void power_down_after_failure();
  // Unmaps a group's buffers. True when an unmap found the MMU stuck: the memory must then be kept until the reset (retire_group()).
  [[nodiscard]] bool free_group(GroupMemory& memory);
  // Frees `memory`, or keeps it with the stale groups when free_group() said so (under objects_mutex_).
  void retire_group(UniquePointer<GroupMemory>&& memory, bool stale);
  // Frees the stale groups once a soft reset has emptied the GPU's TLBs (15.4), and at the teardown.
  void release_stale_groups();
  uint32_t live_group_count() const;   // (under objects_mutex_)
  UserVm* user_vm(uint32_t id) const;
  void count(uint32_t DeviceCounters::*field);
  void notify_user_mmio();
  static void service_main(void* context);

  MaliCsfDeviceConfig config_;
  uint8_t state_ = 0;   // a DeviceState (read lock-free; written under power_mutex_)
  StartStep failed_step_ = StartStep::None;
  Status failed_status_ = Status::Ok;
  FirmwareError firmware_error_ = FirmwareError::None;
  FirmwareName firmware_name_;
  GpuId id_;
  GpuInfo info_;
  bool coherent_ = false, l2_on_ = false;

  UniquePointer<MaliCsfResources> resources_;
  UniquePointer<MaliCsfGpuControl> control_;
  UniquePointer<MaliCsfPwr> pwr_;
  UniquePointer<MaliCsfPowerOps> power_;
  UniquePointer<MaliCsfMmu> mmu_;
  UniquePointer<MaliCsfVm> mcu_vm_;
  UniquePointer<MaliCsfFirmwareLoader> firmware_;
  UniquePointer<MaliCsfMcu> mcu_;
  UniquePointer<MaliCsfAsPool> as_pool_;
  UniquePointer<MaliCsfCsgSlots> slots_;
  RingEncoding encoding_;
  UniquePointer<MaliCsfScheduler> scheduler_;
  UniquePointer<MaliCsfCounters> counters_unit_;
  UniquePointer<MaliCsfDvfs> dvfs_;
  UniquePointer<MaliCsfInterrupts> interrupts_;

  UniquePointer<UserVm> vms_[kMaxVms];          // written under objects_mutex_, read lock-free (see Locking)
  UniquePointer<GroupMemory> groups_[kMaxGroups];
  // Group memory whose unmap found the MMU stuck (9.4): the TLB may still reach it until the reset. create_group keeps live + stale groups at
  // kMaxGroups at most, so retire_group always finds a slot. Under stale_mutex_ (a leaf: taken under objects_mutex_ or power_mutex_).
  UniquePointer<GroupMemory> stale_groups_[kMaxGroups];
  uint32_t stale_count_ = 0;
  // Buffers of the device's kernel clients (MaliCsfContext) kept the same way (retire_buffer()). Under stale_mutex_.
  driver::DmaBuffer stale_buffers_[kMaxStaleBuffers];
  uint32_t stale_buffer_count_ = 0;
  mutable kernel::Mutex stale_mutex_;

  bool reset_pending_ = false, reset_on_resume_ = false, autosuspend_ = true, idle_ = true;
  uint64_t idle_since_ = 0;   // (atomic: the scheduler's idle report writes it under the scheduler's lock)
  GpuFault last_gpu_fault_;
  MmuFault last_mmu_fault_;
  McuFatal last_fatal_;
  DeviceCounters counters_;
  mutable kernel::Mutex counters_mutex_;

  driver::DmaBuffer dummy_flush_page_;                  // 15.2 step 1: the page user space sees while suspended (first word 1)
  IMaliCsfUserMmioListener* user_mmio_listener_ = nullptr;   // under power_mutex_

  kernel::Thread* service_thread_ = nullptr;
  bool service_stop_ = false;
  kernel::Mutex power_mutex_, glb_mutex_;
  mutable kernel::Mutex objects_mutex_;
};

// The unit's registration (Driver.unit `register`, MaliCsfRegistration.cpp): the compatibles of section 1.
void register_mali_csf(driver::DriverRegistry& registry);

}  // namespace hardware::mali_csf
