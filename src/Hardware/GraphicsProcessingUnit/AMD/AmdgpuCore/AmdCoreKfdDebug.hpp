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

// The KFD debugger interface of one process (docs/Hardware/AMD/AmdgpuCore.md 17.2.7, AmdgpuCore.Kfd.md): RUNTIME_ENABLE, issued by
// the runtime inside the process, and DBG_TRAP, issued by a debugger on a ptrace-attached process (or by the process on itself).
//
// AmdCoreKfdDebug keeps the process's debug state: the runtime information (r_debug, runtime state, TTMP setup), whether a debug
// session is open with its event file and debugger, the exception codes the debugger subscribed to (per queue 1 to 31, per device 32
// to 36, per process 48 and 49; mask bit `code - 1`), the pending exception status of the process, of each GPU (with the saved VM
// fault data) and of each queue, the queues' suspended state, the wave-launch override and mode, the precise-operation flags and the
// address watch points (four per GPU, shared by every process on that GPU through AmdCoreKfdDebugDevice).
//
// The register programming (kfd2kgd: enable/disable_debug_trap, the trap override, the launch mode, the address watch registers),
// the hardware scheduler (run-list refresh, debug VMID, MES SET_SHADER_DEBUGGER, queue removal and re-adding, the CWSR workaround in
// the MQD, the wave state copied into the context save area) and the rest of the process (its events, the VM-fault eviction, its
// memory) belong to the GFX family units and to the KFD process; they are reached through IKfdDebugPlatform. The queue manager
// tells this object when a queue is created or destroyed (queue_created/queue_destroyed) and asks whether it is suspended.
//
// kfd_ioctl_dbg_trap is the /dev/kfd entry of DBG_TRAP: it finds the target process by pid through IKfdDebugTargets, checks the
// caller's right to debug it, and runs the operation on the target's AmdCoreKfdDebug. Every argument buffer is the kernel's copy
// (ioctl_prepare_argument of AmdCoreUapi.hpp); outputs are written back into it, and the plumbing copies it out whatever the result.
// SUSPEND_QUEUES and RESUME_QUEUES return the number of queues they suspended or resumed (not negative) as the ioctl's result.
//
// Locking: `lock_` is the process mutex (held across each ioctl, released while RUNTIME_ENABLE waits for the debugger), `event_lock_`
// the event mutex (the exception status, the subscription, the event file); `lock_` is taken before `event_lock_`. raise() and
// raise_from_interrupt() may be called from the KFD interrupt worker (thread context). The platform may not call back into this
// object.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdProcess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

inline constexpr uint32_t kKfdMaxWatchPoints = 4;                 // MAX_WATCH_ADDRESSES
inline constexpr uint32_t kKfdMaxDebugQueueIds = 1024;            // KFD_MAX_NUM_OF_QUEUES_PER_PROCESS
inline constexpr uint32_t kKfdDefaultGracePeriod = 0xFFFFFFFF;    // USE_DEFAULT_GRACE_PERIOD
inline constexpr uint32_t kKfdRuntimeInfoBytes = 16;              // struct kfd_runtime_info
inline constexpr uint32_t kKfdMaxExceptionDataBytes = 32;         // struct kfd_hsa_memory_exception_data
inline constexpr int kKfdEintr = -4;                              // a signal ended RUNTIME_ENABLE's wait for the debugger

struct KfdDebugCaller;
class IKfdDebugTargets;

// KFD_EC_MASK(code) = 1 << (code - 1) for the codes 1 to 64; 0 otherwise.
constexpr uint64_t kfd_ec_mask(uint32_t code) { return code - 1u < 64u ? 1ull << (code - 1u) : 0; }
// KFD_DBG_EC_TYPE_IS_QUEUE/DEVICE/PROCESS: a valid code (1 to 49) of that kind.
bool kfd_ec_is_queue(uint32_t code);
bool kfd_ec_is_device(uint32_t code);
bool kfd_ec_is_process(uint32_t code);

// Debug features by GC version: per-VMID debugging (GC 9.4.2, 9.4.3, 9.4.4, 9.5.0, 11 and later: the debug registers are per VMID and
// set through the run list or the MES, no debug VMID is reserved), RLC restore of the debug registers (all but GC 10.1.1 and 10.1.10,
// which keep GFXOFF off for the whole session), the CWSR workaround (GC 11.0.0 to 11.0.3: no GWS, no user CU masks while debugging),
// and GWS under the debugger (not on GC 9.0.1 with MEC2 firmware below 0x81B6, GC 9.1 to 9.2.2 and 9.4.0 below 0x1B6, 9.4.1 below
// 0x30, nor with the CWSR workaround).
bool kfd_dbg_per_vmid_supported(IpVersion gc);
bool kfd_dbg_rlc_restore_supported(IpVersion gc);
bool kfd_dbg_cwsr_workaround(IpVersion gc);
bool kfd_dbg_gws_supported(IpVersion gc, uint32_t mec2_fw_version);

// The address watch points of one GPU: four, shared by every process using the GPU (one owner each).
class AmdCoreKfdDebugDevice {
 public:
  AmdCoreKfdDebugDevice() = default;
  AmdCoreKfdDebugDevice(const AmdCoreKfdDebugDevice&) = delete;
  AmdCoreKfdDebugDevice& operator=(const AmdCoreKfdDebugDevice&) = delete;

  // The lowest free watch point, marked as the device's and in `owned` (the process's mask); empty when all four are in use.
  [[nodiscard]] Optional<uint32_t> allocate(uint32_t& owned);
  // Frees `id` when `owned` has it.
  void release(uint32_t id, uint32_t& owned);
  bool owns(uint32_t id, uint32_t owned);
  uint32_t allocated();

 private:
  kernel::Mutex lock_;
  uint32_t allocated_ = 0;
};

// One GPU of the process, as the debugger needs it.
struct KfdDebugGpuInfo {
  uint32_t gpu_id = 0;
  IpVersion gc;
  bool mes = false;                  // queues through the MES (else the HWS run list)
  uint32_t mec2_fw_version = 0;
  uint32_t last_vmid_kfd = 0;        // the debug VMID, and the VMID the register calls take
  uint32_t xcc_mask = 1;             // the GPU's XCC instances
  uint32_t capability = 0, capability2 = 0;   // the topology node's HSA_CAP/HSA_CAP2 bits (SET_FLAGS)
  AmdCoreKfdDebugDevice* device = nullptr;    // the GPU's watch points (non-null; a GPU without it is not kept)
};

// The fields of a queue snapshot entry the queue manager knows (the rest are this object's).
struct KfdDebugQueueProperties {
  uint64_t ring_base_address = 0, write_pointer_address = 0, read_pointer_address = 0, ctx_save_restore_address = 0;
  uint32_t ring_size = 0;
  uint32_t queue_type = 0;           // KFD_IOC_QUEUE_TYPE_* (0xFFFFFFFF for a type the interface does not name)
  uint32_t ctx_save_restore_area_size = 0;
};

// The fields of a device snapshot entry from the topology and the process's apertures.
struct KfdDebugDeviceInfo {
  uint64_t lds_base = 0, lds_limit = 0, scratch_base = 0, scratch_limit = 0, gpuvm_base = 0, gpuvm_limit = 0;
  uint32_t location_id = 0, vendor_id = 0, device_id = 0, revision_id = 0, subsystem_vendor_id = 0, subsystem_device_id = 0;
  uint32_t fw_version = 0, gfx_target_version = 0, simd_count = 0, max_waves_per_simd = 0, array_count = 0;
  uint32_t simd_arrays_per_engine = 0, capability = 0, debug_prop = 0, capability2 = 0;
};

// The MES SET_SHADER_DEBUGGER state of one GPU (kfd_dbg_set_mes_debug_mode).
struct KfdShaderDebugger {
  uint32_t spi_debug_control = 0;    // the trap override | the launch mode
  uint32_t watch_points[kKfdMaxWatchPoints] = {};
  uint32_t flags = 0;                // KFD_DBG_TRAP_FLAG_*
  bool sq_trap_enable = false;
  uint32_t first_xcc = 0;
};

// Memory of a process (the caller's or the target's). False when the range is not accessible.
class IKfdUserMemory {
 public:
  [[nodiscard]] virtual bool copy_from_user(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool copy_to_user(uint64_t address, ConstByteView in) = 0;

 protected:
  constexpr IKfdUserMemory() = default;
  ~IKfdUserMemory() = default;
};

// The target process's side: its memory and events, the GPUs' debug registers and the queue scheduler. Every errno is negative.
class IKfdDebugPlatform {
 public:
  virtual IKfdUserMemory& memory() = 0;
  // The debug event file: a reference dropped at the end of the session, and the one-byte write that wakes the debugger (`deferred`:
  // from the interrupt worker, through a work item).
  virtual void put_file(uint64_t file) = 0;
  virtual void notify(uint64_t file, bool deferred) = 0;
  // down_interruptible: 0 once the semaphore was taken, kKfdEintr when a signal ended the wait.
  [[nodiscard]] virtual int wait_interruptible(kernel::Semaphore& semaphore) = 0;
  // The session holds a reference on the process and counts in the debugger's process (debugged_process_count).
  virtual void session_started(uint64_t debugger) = 0;
  virtual void session_ended(uint64_t debugger) = 0;
  // The KFD process's view: GWS slots held on a GPU and the debugger flag of ALLOC_QUEUE_GWS (AmdCoreKfdProcess).
  virtual uint32_t gws_held(uint32_t gpu_id) = 0;
  virtual void set_debug_trap_enabled(bool enabled) = 0;
  virtual void set_event(uint32_t event_id) = 0;
  // kfd_evict_process_device and kfd_signal_vm_fault_event with the saved fault data (empty when there is none).
  virtual void evict_and_signal_vm_fault(uint32_t gpu_id, ConstByteView exception_data) = 0;
  virtual void drain_interrupts(uint32_t gpu_id) = 0;

  // GFX registers (kfd2kgd), with GFXOFF control around them (`allow` false keeps the GFX block powered).
  virtual void gfx_off(uint32_t gpu_id, bool allow) = 0;
  // Returns the new SPI debug override value.
  virtual uint32_t enable_debug_trap(uint32_t gpu_id, bool restore_registers, uint32_t vmid) = 0;
  virtual uint32_t disable_debug_trap(uint32_t gpu_id, bool keep_trap_enabled, uint32_t vmid) = 0;
  // Narrows `supported` to the trap mask bits the GPU can override with `override_mode`; errno for a mode it refuses.
  [[nodiscard]] virtual int validate_trap_override(uint32_t gpu_id, uint32_t override_mode, uint32_t* supported) = 0;
  // Returns the new SPI debug override; `previous` gets the mask bits it replaced.
  virtual uint32_t set_trap_override(uint32_t gpu_id, uint32_t vmid, uint32_t override_mode, uint32_t mask_bits,
                                     uint32_t mask_request, uint32_t* previous, uint32_t spi_override) = 0;
  // Returns the SPI launch-mode value.
  virtual uint32_t set_wave_launch_mode(uint32_t gpu_id, uint32_t mode, uint32_t vmid) = 0;
  // Returns the watch point's register value (for the MES).
  virtual uint32_t set_address_watch(uint32_t gpu_id, uint64_t address, uint32_t mask, uint32_t id, uint32_t mode, uint32_t vmid,
                                     uint32_t xcc) = 0;
  virtual uint32_t clear_address_watch(uint32_t gpu_id, uint32_t id) = 0;
  // The trap handler's debug flag in the TMA (kfd_process_set_trap_debug_flag).
  virtual void set_trap_debug_flag(uint32_t gpu_id, bool enabled) = 0;

  // The scheduler of one GPU: run-list refresh (HWS), the queues unmapped around a register change, the debug VMID of GPUs without
  // per-VMID debugging, MES SET_SHADER_DEBUGGER.
  [[nodiscard]] virtual int refresh_runlist(uint32_t gpu_id) = 0;
  [[nodiscard]] virtual int lock_and_unmap(uint32_t gpu_id) = 0;
  [[nodiscard]] virtual int map_and_unlock(uint32_t gpu_id) = 0;
  [[nodiscard]] virtual int reserve_debug_vmid(uint32_t gpu_id) = 0;
  [[nodiscard]] virtual int release_debug_vmid(uint32_t gpu_id) = 0;
  [[nodiscard]] virtual int set_shader_debugger(uint32_t gpu_id, const KfdShaderDebugger& state) = 0;
  // The queues: suspend (off the hardware when active; EBUSY while it is being destroyed, nothing changed), resume (back on the
  // hardware when active), the run list executed again with a grace period (HWS), the waiters of a queue destruction woken, the MES
  // suspension's memory fence and heavyweight TLB flush, the HDP flush, the wave state copied to the context save area of a compute
  // queue, the CWSR workaround in a queue's MQD (EBUSY to enable it on a queue with a user CU mask).
  [[nodiscard]] virtual int suspend_queue(uint32_t gpu_id, uint32_t queue_id) = 0;
  [[nodiscard]] virtual int resume_queue(uint32_t gpu_id, uint32_t queue_id) = 0;
  [[nodiscard]] virtual int execute_queues(uint32_t gpu_id, uint32_t grace_period) = 0;
  virtual void wake_destroy_waiters(uint32_t gpu_id) = 0;
  virtual void fence_after_mes_suspend(uint32_t gpu_id) = 0;
  virtual void flush_hdp(uint32_t gpu_id) = 0;
  virtual void copy_wave_state(uint32_t gpu_id, uint32_t queue_id) = 0;
  [[nodiscard]] virtual int set_queue_workaround(uint32_t gpu_id, uint32_t queue_id, bool enable) = 0;
  [[nodiscard]] virtual bool queue_properties(uint32_t queue_id, KfdDebugQueueProperties* out) = 0;
  // False when the topology has no node for the GPU.
  [[nodiscard]] virtual bool device_info(uint32_t gpu_id, KfdDebugDeviceInfo* out) = 0;

 protected:
  constexpr IKfdDebugPlatform() = default;
  ~IKfdDebugPlatform() = default;
};

// The process's runtime information (struct kfd_runtime_info).
struct KfdRuntimeInfo {
  uint64_t r_debug = 0;
  uint32_t runtime_state = 0;        // DEBUG_RUNTIME_STATE_*
  bool ttmp_setup = false;
};

class AmdCoreKfdDebug {
 public:
  // `gpus` in the process's device order (at most kKfdMaxProcessGpus are kept); `process_id` identifies the process to the debugger.
  AmdCoreKfdDebug(allocators::IAllocator& allocator, IKfdDebugPlatform& platform, ArrayView<const KfdDebugGpuInfo> gpus,
                  uint64_t process_id);
  AmdCoreKfdDebug(const AmdCoreKfdDebug&) = delete;
  AmdCoreKfdDebug& operator=(const AmdCoreKfdDebug&) = delete;

  // RUNTIME_ENABLE (issued by the process itself): 0 or a negative errno; EINVAL when the buffer is short.
  [[nodiscard]] int ioctl_runtime_enable(ByteView args);

  // The queue manager's notices: a new queue (EC_QUEUE_NEW raised; `compute`: a compute queue, whose wave state is saved after a
  // suspension), a destroyed one (EC_DEVICE_QUEUE_DELETE raised on its GPU). False when the record could not be kept (no memory).
  [[nodiscard]] bool queue_created(uint32_t gpu_id, uint32_t queue_id, uint32_t doorbell_id, bool compute);
  void queue_destroyed(uint32_t gpu_id, uint32_t queue_id);
  bool queue_suspended(uint32_t queue_id) const;

  // kfd_dbg_ev_raise: records `event_mask` on the device (device codes), the process (process codes) or the queue on `gpu_id` whose
  // queue ID (EC_QUEUE_NEW) or doorbell ID (other queue codes) is `source_id`, saves the first VM fault's data, and wakes the debugger
  // when it subscribed to the event. True when it did (false without a session or without the subscription).
  bool raise(uint64_t event_mask, uint32_t gpu_id, uint32_t source_id, bool deferred, ConstByteView exception_data = {});
  // kfd_set_dbg_ev_from_interrupt: raise, or without a debugger hand the queue exception to the runtime (runtime enabled) or evict
  // the GPU's queues and signal the VM fault (memory violation). True when the debugger or the runtime was told.
  bool raise_from_interrupt(uint32_t gpu_id, uint32_t doorbell_id, uint64_t trap_mask, ConstByteView exception_data);

  // The DBG_TRAP operations, called by kfd_ioctl_dbg_trap with the target's lock held (see below); `caller` is the debugger's memory.
  bool debug_trap_enabled() const;
  KfdRuntimeInfo runtime_info() const;
  uint64_t process_id() const { return process_id_; }
  uint64_t debugger() const;
  uint64_t exception_enable_mask() const;
  uint64_t process_exception_status() const;
  [[nodiscard]] Optional<uint64_t> gpu_exception_status(uint32_t gpu_id) const;
  [[nodiscard]] Optional<uint64_t> queue_exception_status(uint32_t queue_id) const;
  uint32_t debug_flags() const;
  [[nodiscard]] Optional<uint32_t> watch_points_owned(uint32_t gpu_id) const;

 private:
  friend int kfd_ioctl_dbg_trap(ByteView args, const KfdDebugCaller& caller, IKfdDebugTargets& targets);

  struct Gpu {
    KfdDebugGpuInfo info;
    uint64_t exception_status = 0;
    uint8_t fault_data[kKfdMaxExceptionDataBytes] = {};
    uint32_t fault_data_size = 0;
    bool fault_data_saved = false;
    uint32_t spi_override = 0, spi_launch_mode = 0;
    uint32_t watch_owned = 0;
    uint32_t watch_points[kKfdMaxWatchPoints] = {};
  };
  struct Queue {
    uint32_t gpu_id = 0, queue_id = 0, doorbell_id = 0;
    bool compute = false, suspended = false;
    uint64_t exception_status = 0;
  };

  Gpu* gpu(uint32_t gpu_id);
  const Gpu* gpu(uint32_t gpu_id) const;
  Queue* queue(uint32_t queue_id);
  const Queue* queue(uint32_t queue_id) const;
  // MES SET_SHADER_DEBUGGER with the GPU's state (0 on a GPU without per-VMID debugging).
  [[nodiscard]] int set_mes_debug_mode(Gpu& g, bool sq_trap_enable);
  // The run list (HWS) or the MES after a change of the debug state.
  [[nodiscard]] int refresh(Gpu& g, bool sq_trap_enable);
  [[nodiscard]] int set_workaround(bool enable);
  void activate();
  void deactivate(bool unwind, uint32_t unwind_count);
  void clean_exception_status();
  [[nodiscard]] int send_exception_to_runtime(uint32_t gpu_id, uint32_t queue_id, uint64_t reason);
  void send_queue_exception(uint32_t queue_id, uint64_t reason);
  [[nodiscard]] int runtime_enable(uint64_t r_debug, bool ttmp_setup);
  [[nodiscard]] int runtime_disable();
  // Waits for the debugger's EC_PROCESS_RUNTIME answer with `lock_` released (the caller holds it).
  [[nodiscard]] int wait_for_debugger();

  // ENABLE with the event file already taken from the caller (`file`); `rinfo_size` in: the caller's room, out: 16.
  [[nodiscard]] int trap_enable(IKfdUserMemory& caller, uint64_t file, uint64_t rinfo, uint32_t* rinfo_size);
  // The checks of ENABLE before the event file is taken (EALREADY, ENODEV, EBUSY).
  [[nodiscard]] int trap_enable_checks();
  [[nodiscard]] int trap_disable();
  [[nodiscard]] int set_wave_launch_override(uint32_t mode, uint32_t mask_bits, uint32_t request, uint32_t* previous,
                                             uint32_t* supported);
  [[nodiscard]] int set_wave_launch_mode(uint32_t mode);
  // The caller's queue-ID array (EINVAL, EFAULT, ENOMEM); `present` false for a null pointer.
  [[nodiscard]] int queue_ids(IKfdUserMemory& caller, uint64_t address, uint32_t count, ByteBuffer& out, bool* present);
  [[nodiscard]] int suspend_queues(IKfdUserMemory& caller, uint32_t count, uint32_t grace_period, uint64_t clear_mask,
                                   uint64_t address);
  [[nodiscard]] int resume_queues(IKfdUserMemory* caller, uint32_t count, uint64_t address);
  [[nodiscard]] int set_address_watch(Gpu& g, uint64_t address, uint32_t mask, uint32_t mode, uint32_t* id);
  [[nodiscard]] int clear_address_watch(Gpu& g, uint32_t id);
  [[nodiscard]] int set_flags(uint32_t* flags);
  [[nodiscard]] int query_debug_event(uint64_t clear_mask, uint32_t* queue_id, uint32_t* gpu_id, uint64_t* status);
  [[nodiscard]] int query_exception_info(IKfdUserMemory& caller, uint32_t source_id, uint32_t code, bool clear, uint64_t info,
                                         uint32_t* info_size);
  [[nodiscard]] int queue_snapshot(IKfdUserMemory& caller, uint64_t clear_mask, uint64_t buffer, uint32_t* count,
                                   uint32_t* entry_size);
  [[nodiscard]] int device_snapshot(IKfdUserMemory& caller, uint64_t clear_mask, uint64_t buffer, uint32_t* count,
                                    uint32_t* entry_size);
  void set_exceptions_enabled(uint64_t mask);

  allocators::IAllocator& allocator_;
  IKfdDebugPlatform& platform_;
  uint64_t process_id_;
  Gpu gpus_[kKfdMaxProcessGpus];
  uint32_t gpu_count_ = 0;
  List<Queue> queues_;                 // in creation order; walked newest first, as the queue manager's lists are

  // Under lock_:
  KfdRuntimeInfo runtime_;
  bool runtime_retry_ = false;         // a signal ended the last wait for the debugger
  uint64_t debugger_ = 0;              // the debugging process (0: the process itself or none)
  uint32_t flags_ = 0;
  // Under event_lock_ as well (written with both held):
  bool enabled_ = false;
  uint64_t file_ = 0;
  uint64_t enable_mask_ = 0;
  uint64_t exception_status_ = 0;

  kernel::Semaphore runtime_sema_;
  mutable kernel::Mutex lock_;
  mutable kernel::Mutex event_lock_;
};

// The caller's file descriptors: a counted reference to the file behind `fd` (fget); empty when it is not open.
class IKfdDebugFiles {
 public:
  [[nodiscard]] virtual Optional<uint64_t> get_file(uint32_t fd) = 0;

 protected:
  constexpr IKfdDebugFiles() = default;
  ~IKfdDebugFiles() = default;
};

// The process issuing DBG_TRAP.
struct KfdDebugCaller {
  uint64_t process_id = 0;
  bool primary = true;               // the process of open(), not a context of CREATE_PROCESS
  bool no_hws = false;               // the KFD runs without the hardware scheduler (sched_policy NO_HWS)
  IKfdUserMemory& memory;
  IKfdDebugFiles& files;
};

// The thread of a pid as the caller sees it.
struct KfdDebugTask {
  bool is_caller = false;            // the thread is the caller itself
  bool ptraced_by_caller = false;    // the caller is its ptrace parent
};
// A KFD process found for DBG_TRAP, with a reference held until put_target.
struct KfdDebugTarget {
  AmdCoreKfdDebug* debug = nullptr;
  bool primary = true;
  bool lead_ptraced_by_caller = false;   // the caller is the ptrace parent of the process's lead thread
};

class IKfdDebugTargets {
 public:
  // The pid's thread and address space; false when the pid, its thread or its address space is gone (ESRCH).
  [[nodiscard]] virtual bool find_task(uint32_t pid, KfdDebugTask* out) = 0;
  // The pid's KFD process, created first when `create` (the caller ptrace-attached a process that has not opened /dev/kfd); 0 or
  // errno (ESRCH when there is none).
  [[nodiscard]] virtual int get_target(uint32_t pid, bool create, KfdDebugTarget* out) = 0;
  virtual void put_target(const KfdDebugTarget& target) = 0;

 protected:
  constexpr IKfdDebugTargets() = default;
  ~IKfdDebugTargets() = default;
};

// DBG_TRAP: 0, the queue count of SUSPEND/RESUME_QUEUES, or a negative errno.
[[nodiscard]] int kfd_ioctl_dbg_trap(ByteView args, const KfdDebugCaller& caller, IKfdDebugTargets& targets);

}  // namespace hardware::amd_core
