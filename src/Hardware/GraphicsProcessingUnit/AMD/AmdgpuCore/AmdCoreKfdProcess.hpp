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

// One KFD process (docs/Hardware/AMD/AmdgpuCore.md 17.2.1, 17.2.3, 17.2.4): its per-GPU data (the render-node VM taken over by
// ACQUIRE_VM, the binding of the process to the GPU, the VRAM it uses, the trap handler, the scratch backing address, the GWS) and
// its memory-object handles (gpu_id << 32 | the lowest free index of that GPU), and the /dev/kfd ioctls that work on them:
// ACQUIRE_VM, ALLOC/FREE_MEMORY_OF_GPU, MAP/UNMAP_MEMORY_TO/FROM_GPU (with n_success to resume after an error), AVAILABLE_MEMORY,
// SET_MEMORY_POLICY, SET_SCRATCH_BACKING_VA, GET_TILE_CONFIG, SET_TRAP_HANDLER, GET_CLOCK_COUNTERS, and the queue ioctls
// DESTROY_QUEUE, UPDATE_QUEUE, SET_CU_MASK, GET_QUEUE_WAVE_STATE and ALLOC_QUEUE_GWS.
//
// Each ioctl takes the kernel's argument buffer (ioctl_prepare_argument of AmdCoreUapi.hpp) and writes its outputs back into it;
// the plumbing copies the buffer out whatever the result, as the reference does, so n_success reaches the caller after an error.
// The buffer objects, page tables, TLB flushes and the clock and tile registers are the memory manager's and the GFX family units',
// reached through IKfdProcessPlatform; the queues (MQDs and the HWS) through IKfdQueues.
//
// Locking: one kernel::Mutex (the process mutex) is held across each ioctl, with the platform and queue calls inside it, as the
// reference holds the process mutex there; neither interface may call back into this object.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfd.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

inline constexpr uint32_t kKfdMaxProcessGpus = 64;            // MAX_GPU_INSTANCE
inline constexpr uint32_t kKfdMaxCuMaskBits = 1024;           // SET_CU_MASK keeps the first 1024 bits
inline constexpr uint64_t kKfdVramAvailabilityAlign = 1u << 21;
inline constexpr uint64_t kKfdSystemClockFrequency = 1000000000;   // the CPU counters are in nanoseconds
inline constexpr uint32_t kKfdMaxHandleIndex = 0x7FFFFFFF;    // the handle index is a non-negative int

// Whether UNMAP_MEMORY_FROM_GPU waits for the page-table update and flushes the TLBs: GC 9.4.2 and later, GC 9.4.1 with SDMA
// firmware 18 or later, and GC 9.4.0.
bool kfd_flush_tlb_after_unmap(IpVersion gc, uint32_t sdma_fw_version);
// Whether GWS needs a memory object in the process (amdgpu_amdkfd_add_gws_to_process): not on GC 9.4.3, 9.4.4 and 9.5.0 nor with
// the MES, where GWS is only a formality of cooperative groups.
bool kfd_gws_needs_memory(IpVersion gc, bool mes);

// One GPU (KFD node) of the process: what the ioctls need to know about it.
struct KfdProcessGpuInfo {
  uint32_t gpu_id = 0;
  IpVersion gc;
  uint32_t sdma_fw_version = 0;
  bool mes = false;
  bool no_hws = false;                 // queues scheduled without the hardware scheduler
  bool apu_prefer_gtt = false;         // AVAILABLE_MEMORY aligned to pages, not 2 MiB
  bool large_bar = true;               // all VRAM CPU-visible (PUBLIC VRAM allowed)
  uint32_t gws_size = 0;               // GWS slots of the GPU; 0 when it has none
  bool debugger_keeps_gws = true;      // with debugging on, GWS still works (GWS support and no CWSR workaround)
  uint64_t doorbell_slice_bytes = 0;   // 17.2.4
  uint64_t mmio_remap_bus_address = 0; // the HDP flush page (6.9); 0 when there is none
};

// The cache policy of SET_MEMORY_POLICY (KFD_IOC_CACHE_POLICY_*: coherent 0, non-coherent 1), APE1, and misc_process_flag.
struct KfdCachePolicy {
  uint32_t default_policy = 0, alternate_policy = 0;
  uint64_t alternate_aperture_base = 0, alternate_aperture_size = 0;
  uint32_t misc_process_flag = 0;
};

// GET_TILE_CONFIG: the device's tables (GFX 7/8 GB_TILE_MODE and GB_MACROTILE_MODE) and address configuration.
struct KfdTileConfig {
  ArrayView<const uint32_t> tile_config;
  ArrayView<const uint32_t> macro_tile_config;
  uint32_t gb_addr_config = 0, num_banks = 0, num_ranks = 0;
};

// A memory allocation request after the rules of ALLOC_MEMORY_OF_GPU (17.2.3): the caller's arguments, and for DOORBELL the
// process doorbell offset and for MMIO_REMAP the remap page's bus address in `offset` (otherwise the caller's mmap_offset: the
// USERPTR CPU address).
struct KfdMemoryRequest {
  uint32_t gpu_id = 0, flags = 0;
  uint64_t va_addr = 0, size = 0, offset = 0;
};
struct KfdMemoryCreated {
  uint64_t memory = 0;        // the memory manager's object
  uint64_t mmap_offset = 0;   // the render-node mmap offset it returns
};

// The memory manager, the GPU and the system clocks as one process sees them. Every errno is negative.
class IKfdProcessPlatform {
 public:
  [[nodiscard]] virtual bool copy_from_user(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool copy_to_user(uint64_t address, ConstByteView in) = 0;
  // ACQUIRE_VM: a counted reference to the file behind `fd` (empty when the descriptor is not open), and its release.
  [[nodiscard]] virtual Optional<uint64_t> get_file(uint32_t fd) = 0;
  virtual void put_file(uint64_t file) = 0;
  // Makes the render-node file's VM the process's compute VM on the GPU (kfd_process_device_init_vm). 0 or errno.
  [[nodiscard]] virtual int init_vm(uint32_t gpu_id, uint64_t file) = 0;
  // Runtime power management: keeps the GPU awake from the first binding until the process ends. 0 or errno.
  [[nodiscard]] virtual int runtime_get(uint32_t gpu_id) = 0;
  // The process's doorbell page offset on the GPU (kfd_get_process_doorbells); 0 when none could be had.
  virtual uint64_t process_doorbells(uint32_t gpu_id) = 0;
  [[nodiscard]] virtual int create_memory(const KfdMemoryRequest& request, KfdMemoryCreated* out) = 0;
  // Frees the object; `vram_freed` the VRAM bytes it gave back (also on failure, when part of it was released).
  [[nodiscard]] virtual int free_memory(uint32_t gpu_id, uint64_t memory, uint64_t* vram_freed) = 0;
  [[nodiscard]] virtual int map_memory(uint32_t gpu_id, uint64_t memory) = 0;
  [[nodiscard]] virtual int unmap_memory(uint32_t gpu_id, uint64_t memory) = 0;
  // Waits for the object's page-table updates (interrupted by a signal: errno).
  [[nodiscard]] virtual int sync_memory(uint32_t owner_gpu_id, uint64_t memory) = 0;
  virtual void flush_tlb(uint32_t gpu_id) = 0;
  // Removes the DMA mapping of an unmapped object on the GPU (after the TLB flush).
  [[nodiscard]] virtual int dma_unmap(uint32_t gpu_id, uint64_t memory) = 0;
  // Waits until a GPU reset in progress has finished (queues it could not stop may still use a buffer).
  virtual void wait_reset_complete() = 0;
  virtual uint64_t available_memory(uint32_t gpu_id) = 0;
  // SET_MEMORY_POLICY on the GPU's generation (SH_MEM_CONFIG and APE1 on CIK/VI, the precision mode on GC 9.5.0). False: refused.
  [[nodiscard]] virtual bool set_cache_policy(uint32_t gpu_id, const KfdCachePolicy& policy) = 0;
  // The scratch backing address, programmed at once when the GPU runs without the HWS and the process has a VMID.
  virtual void set_scratch_backing(uint32_t gpu_id, uint64_t va) = 0;
  virtual void set_trap_handler(uint32_t gpu_id, uint64_t tba, uint64_t tma) = 0;
  virtual void tile_config(uint32_t gpu_id, KfdTileConfig* out) = 0;
  virtual uint64_t gpu_clock_counter(uint32_t gpu_id) = 0;
  virtual uint64_t raw_monotonic_ns() = 0;
  virtual uint64_t boot_time_ns() = 0;
  // GWS as a memory object of the process (kfd_gws_needs_memory). 0 or errno.
  [[nodiscard]] virtual int add_gws(uint32_t gpu_id, uint64_t* gws_memory) = 0;
  [[nodiscard]] virtual int remove_gws(uint32_t gpu_id, uint64_t gws_memory) = 0;

 protected:
  constexpr IKfdProcessPlatform() = default;
  ~IKfdProcessPlatform() = default;
};

// UPDATE_QUEUE after its argument rules: the new ring, its size (at least 1024), percentage, target XCC and priority.
struct KfdQueueUpdate {
  uint64_t ring_address = 0;
  uint32_t ring_size = 0, percentage = 0, target_xcc = 0, priority = 0;
};

// The process queue manager (MQDs and the HWS). Every errno is negative.
class IKfdQueues {
 public:
  // The gpu_id of the queue's GPU; empty for an unknown queue.
  [[nodiscard]] virtual Optional<uint32_t> queue_gpu(uint32_t queue_id) = 0;
  [[nodiscard]] virtual int destroy(uint32_t queue_id) = 0;
  [[nodiscard]] virtual int update(uint32_t queue_id, const KfdQueueUpdate& update) = 0;
  // `mask`: the CU mask words, `bits` of them used (a multiple of 32, at most 1024).
  [[nodiscard]] virtual int set_cu_mask(uint32_t queue_id, ArrayView<const uint32_t> mask, uint32_t bits) = 0;
  // Copies the control stack of a suspended compute queue to `ctl_stack_address` and returns the used sizes.
  [[nodiscard]] virtual int wave_state(uint32_t queue_id, uint64_t ctl_stack_address, uint32_t* ctl_stack_used,
                                       uint32_t* save_area_used) = 0;
  // Attaches (`gws` true, with the memory object when there is one) or detaches GWS and updates the queue's MQD.
  [[nodiscard]] virtual int set_gws(uint32_t queue_id, bool gws, uint64_t gws_memory) = 0;

 protected:
  constexpr IKfdQueues() = default;
  ~IKfdQueues() = default;
};

// The process's state on one GPU, for the debugger and the tests.
struct KfdProcessGpuState {
  bool vm_acquired = false;
  uint64_t drm_file = 0;
  bool runtime_inuse = false;
  uint64_t vram_usage = 0;
  uint64_t scratch_backing_va = 0;
  uint64_t tba = 0, tma = 0;
  uint32_t num_gws = 0;
  uint32_t gws_queue = 0;
};

class AmdCoreKfdProcess {
 public:
  // `gpus`: every GPU of the system (at most kKfdMaxProcessGpus are kept). `primary`: the process of open(), not a context of
  // CREATE_PROCESS (which may not allocate USERPTR memory). `page_bytes`: the CPU page size.
  AmdCoreKfdProcess(allocators::IAllocator& allocator, IKfdProcessPlatform& platform, IKfdQueues& queues,
                    ArrayView<const KfdProcessGpuInfo> gpus, bool primary = true, uint32_t page_bytes = 4096);
  AmdCoreKfdProcess(const AmdCoreKfdProcess&) = delete;
  AmdCoreKfdProcess& operator=(const AmdCoreKfdProcess&) = delete;

  // Every ioctl: 0 or a negative errno; EINVAL when the buffer is shorter than the structure.
  [[nodiscard]] int ioctl_acquire_vm(ByteView args);
  [[nodiscard]] int ioctl_alloc_memory(ByteView args, IKfdSvmRanges& svm);
  [[nodiscard]] int ioctl_free_memory(ByteView args);
  [[nodiscard]] int ioctl_map_memory(ByteView args);
  [[nodiscard]] int ioctl_unmap_memory(ByteView args);
  [[nodiscard]] int ioctl_available_memory(ByteView args);
  [[nodiscard]] int ioctl_set_memory_policy(ByteView args);
  [[nodiscard]] int ioctl_set_scratch_backing_va(ByteView args);
  [[nodiscard]] int ioctl_get_tile_config(ByteView args);
  [[nodiscard]] int ioctl_set_trap_handler(ByteView args);
  [[nodiscard]] int ioctl_get_clock_counters(ByteView args);
  [[nodiscard]] int ioctl_destroy_queue(ByteView args);
  // `user_limit`: the end of the caller's address space (the ring address must be reachable for 8 bytes).
  [[nodiscard]] int ioctl_update_queue(ByteView args, uint64_t user_limit);
  [[nodiscard]] int ioctl_set_cu_mask(ByteView args);
  [[nodiscard]] int ioctl_get_queue_wave_state(ByteView args);
  [[nodiscard]] int ioctl_alloc_queue_gws(ByteView args);

  // The signal page's allocation (the first CREATE_EVENT with a page): FREE_MEMORY_OF_GPU refuses it with EPERM.
  void set_signal_handle(uint64_t handle);
  // DBG_TRAP enable/disable (17.2.7): ALLOC_QUEUE_GWS is refused with EBUSY on a GPU that loses GWS under the debugger.
  void set_debug_trap_enabled(bool enabled);

  // The memory manager's object of a handle (empty when unknown).
  [[nodiscard]] Optional<uint64_t> memory_of(uint64_t handle) const;
  uint64_t memory_count() const;
  [[nodiscard]] Optional<KfdProcessGpuState> gpu_state(uint32_t gpu_id) const;

 private:
  struct Gpu {
    KfdProcessGpuInfo info;
    KfdProcessGpuState state;
    uint32_t free_hint = 0;   // no index below it is free
    uint64_t gws_memory = 0;  // the GWS object of the holding queue (kfd_gws_needs_memory)
  };
  Gpu* gpu(uint32_t gpu_id);
  const Gpu* gpu(uint32_t gpu_id) const;
  [[nodiscard]] int bind(Gpu& gpu);
  [[nodiscard]] Optional<uint32_t> new_index(Gpu& gpu) const;
  // The caller's 32-bit array at `address` (EFAULT, ENOMEM).
  [[nodiscard]] int copy_words(uint64_t address, uint32_t count, ByteBuffer& out);

  allocators::IAllocator& allocator_;
  IKfdProcessPlatform& platform_;
  IKfdQueues& queues_;
  Gpu gpus_[kKfdMaxProcessGpus];
  uint32_t gpu_count_ = 0;
  bool primary_;
  uint32_t page_bytes_;
  uint64_t signal_handle_ = 0;
  bool debug_trap_enabled_ = false;
  mutable kernel::Mutex lock_;
  Dictionary<uint64_t, uint64_t> memory_;   // handle -> the memory manager's object
};

}  // namespace hardware::amd_core
