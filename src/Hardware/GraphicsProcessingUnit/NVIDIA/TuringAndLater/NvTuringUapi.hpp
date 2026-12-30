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

// The kernel-to-user interface of 17 (docs/Hardware/Nvidia/TuringAndLater.md, and MemoryAndFifo.md 17 for the structures and rules) for
// one DRM file (one client) on the non-GSP host (NvTuringHost: TU10x, TU11x, GA102 to GA107), as NVK (VM_BIND/EXEC) and the older nvc0
// Gallium driver (ABI16, GEM_PUSHBUF) use it. MemoryAndFifo owns the ioctl table, the structure layouts and every check; this file keeps
// the client's state and does the work on this unit's host:
//
//   - the client's address space: VER2 page tables in VRAM (the host's instance memory), 47 bits (17.4); VM_BIND runs MemoryAndFifo's
//     NvMemFifoUapiVm on it and invalidates the TLB of its page directory (9.5) after every change;
//   - GEM_NEW / GEM_INFO / GEM_CPU_PREP / GEM_CPU_FINI and closing a handle: buffers in VRAM (contiguous blocks of the host's instance
//     memory, cleared by the copy engine before user space sees them) or in system memory (GART, CPU: zeroed DMA memory, 4 KiB pages);
//     a buffer allowed in both goes to VRAM and to system memory only when VRAM is full. A legacy client gets each buffer mapped in its
//     space at a kernel-chosen address (GEM_INFO offset); a VM_BIND client maps them itself. mmap reaches system memory directly and
//     VRAM through a BAR1 mapping made at the first map_target();
//   - CHANNEL_ALLOC / CHANNEL_FREE: copy channels (tt_ctxdma_handle 0x30) on the first copy engine with a runlist of its own, in the
//     client's space, with the 4 KiB GART notifier buffer of 17.3 mapped in it; graphics (0x01) answers EINVAL on this path (no golden
//     context without GSP-RM: status file B8), NVDEC (0x300) too (video channels need GSP-RM, 13);
//   - EXEC: MemoryAndFifo's checks and GPFIFO entries, the wait syncs waited for, the entries and the kernel's fence submitted in one
//     reservation (NvTuringHost::submit_entries), the signal syncs given that fence;
//   - GEM_PUSHBUF (legacy clients): MemoryAndFifo's checks, placement (the buffer's fixed place and address), relocations and GPFIFO
//     entries, then the fence; SYNC waits for it;
//   - VM_INIT, GETPARAM (PCI IDs, VRAM and GART, the GR topology of 7.3 for GRAPH_UNITS, PTIMER through USERMODE, BAR1).
//
// Not offered, with the error Linux gives for them: GET_ZCULL_INFO answers ENODEV (its values come from GSP-RM or the GR firmware, 17.5,
// and neither runs graphics on this path); SVM_INIT and SVM_BIND answer ENOSYS (shared virtual memory needs the CPU page-table
// mirroring the kernel's memory manager does not have); SETPARAM, NVIF and the deprecated ioctls EINVAL (MemoryAndFifo's table).
//
// Fences. A submission's fence is {channel, generation, sequence}; fence_status() and wait_fence() answer from the channel's fence slot.
// A fence of a channel that was freed counts as done (CHANNEL_FREE waits for the channel's last fence first), one of a channel recovery
// killed as failed. The DRM layer keeps fences only as long as the client lives (it closes the syncobjs' fences with the file).
//
// When the host stops (suspend, unbind) the client is told first (INvTuringHostUser): its channels, mappings and VRAM go, and every
// ioctl afterwards answers ENODEV; the file must be opened again (channels surviving a suspend: status file K2).
//
// Threads: every call takes the client's lock; host_stopping() too. The host must outlive the client.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapiPushbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapiVm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringHost.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_turing {

using NvTuringErrno = nv_memfifo::NvMemFifoErrno;

// User memory of the calling process, for the arrays the ioctls point at. False when the range is not mapped readable (writable).
class INvTuringUserMemory {
 public:
  [[nodiscard]] virtual bool copy_in(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool copy_out(uint64_t address, ConstByteView in) = 0;

 protected:
  constexpr INvTuringUserMemory() = default;
  ~INvTuringUserMemory() = default;
};

// The fence of one submission (EXEC, GEM_PUSHBUF) or of an operation already complete (VM_BIND: channel kNvTuringUapiNoChannel).
inline constexpr uint32_t kNvTuringUapiNoChannel = 0xffffffffu;
struct NvTuringUapiFence {
  uint32_t channel = kNvTuringUapiNoChannel;   // the client's channel slot
  uint32_t generation = 0;
  uint32_t sequence = 0;
};

// The DRM syncobjs of the calling file (17.4 drm_nouveau_sync). Handles are the file's.
class INvTuringUapiSyncs {
 public:
  // Whether `handle` names a syncobj of the file (checked for every sync before anything is submitted).
  virtual bool exists(uint32_t handle) = 0;
  // Waits until the syncobj (a timeline one at point `value`) has a fence and it is signalled. Enoent for an unknown handle, Einval for
  // a timeline point that never gets a fence (the DRM rules), Ebusy when the wait gave up.
  [[nodiscard]] virtual NvTuringErrno wait(nv_memfifo::NvMemFifoSyncType type, uint32_t handle, uint64_t value) = 0;
  // Puts `fence` into the syncobj (binary: replaces its fence; timeline: adds it as point `value`). Called after the submission.
  virtual void signal(nv_memfifo::NvMemFifoSyncType type, uint32_t handle, uint64_t value, const NvTuringUapiFence& fence) = 0;

 protected:
  constexpr INvTuringUapiSyncs() = default;
  ~INvTuringUapiSyncs() = default;
};

// What GETPARAM reports that the host does not know.
struct NvTuringUapiDeviceInfo {
  uint16_t pci_vendor = 0x10de;
  uint16_t pci_device = 0;
  uint64_t gart_bytes = 0;   // system memory available to buffers (AGP_SIZE)
};

// What an mmap of a GEM map_handle reaches.
struct NvTuringMapTarget {
  uint32_t handle = 0;
  uint64_t bytes = 0;
  bool vram = false;
  uint64_t bar1_offset = 0;   // VRAM: the buffer's offset in BAR1
  ByteView pages;             // system memory: the CPU's view; valid while the handle or a mapping holds the buffer
};

inline constexpr uint32_t kNvTuringUapiChannels = 8;            // per client
inline constexpr uint64_t kNvTuringUapiCpuPrepWaitUs = 30'000'000;   // GEM_CPU_PREP gives up (EBUSY) after 30 s, as nouveau does
inline constexpr uint64_t kNvTuringUapiChannelIdleUs = 2'000'000;    // CHANNEL_FREE waits this long for the last fence
inline constexpr uint32_t kNvTuringUapiMaxSyncs = 256;          // per EXEC / VM_BIND and direction; more is refused (EINVAL)
inline constexpr uint32_t kNvTuringNotifierBytes = 4096;
inline constexpr uint64_t kNvTuringUapiMapHandleBase = uint64_t{1} << 32;   // map_handle = base + (object id << 12)
inline constexpr uint64_t kNvTuringLegacyVaStart = 0x100000;    // a legacy client's kernel-managed space: [1 MiB, 2^40)
inline constexpr uint64_t kNvTuringLegacyVaEnd = uint64_t{1} << 40;

class NvTuringUapiClient final : private INvTuringHostUser {
 public:
  NvTuringUapiClient(NvTuringHost& host, allocators::IAllocator& allocator, const NvTuringUapiDeviceInfo& info);
  ~NvTuringUapiClient();
  NvTuringUapiClient(const NvTuringUapiClient&) = delete;
  NvTuringUapiClient& operator=(const NvTuringUapiClient&) = delete;

  // The client's address space and its registration with the host. Enodev when the host is not running, Enomem for no table memory or
  // a full user table.
  [[nodiscard]] NvTuringErrno open();
  bool lost() const { return lost_; }

  // One ioctl: `args` is the structure as copied in (its size must be the one the code names); the results are written back into it.
  // `syncs` may be null for a file without syncobjs (then any sync is refused with ENOENT).
  [[nodiscard]] NvTuringErrno ioctl(uint32_t code, ByteView args, INvTuringUserMemory& user, INvTuringUapiSyncs* syncs);

  [[nodiscard]] NvTuringErrno getparam(nv_memfifo::NvMemFifoUapiGetParam& args);
  [[nodiscard]] NvTuringErrno channel_alloc(nv_memfifo::NvMemFifoUapiChannelAlloc& args);
  [[nodiscard]] NvTuringErrno channel_free(const nv_memfifo::NvMemFifoUapiChannelFree& args);
  [[nodiscard]] NvTuringErrno gem_new(nv_memfifo::NvMemFifoUapiGemNew& args);
  [[nodiscard]] NvTuringErrno gem_info(nv_memfifo::NvMemFifoUapiGemInfo& args);
  [[nodiscard]] NvTuringErrno gem_cpu_prep(const nv_memfifo::NvMemFifoUapiCpuPrep& args);
  [[nodiscard]] NvTuringErrno gem_cpu_fini(const nv_memfifo::NvMemFifoUapiCpuFini& args);
  [[nodiscard]] NvTuringErrno vm_init(const nv_memfifo::NvMemFifoUapiVmInit& args);
  [[nodiscard]] NvTuringErrno vm_bind(const nv_memfifo::NvMemFifoUapiVmBind& args, ArrayView<const nv_memfifo::NvMemFifoUapiVmBindOp> ops,
                                      ArrayView<const nv_memfifo::NvMemFifoUapiSync> waits,
                                      ArrayView<const nv_memfifo::NvMemFifoUapiSync> signals, INvTuringUapiSyncs* syncs);
  [[nodiscard]] NvTuringErrno exec(const nv_memfifo::NvMemFifoUapiExec& args, ArrayView<const nv_memfifo::NvMemFifoUapiExecPush> pushes,
                                   ArrayView<const nv_memfifo::NvMemFifoUapiSync> waits, ArrayView<const nv_memfifo::NvMemFifoUapiSync> signals,
                                   INvTuringUapiSyncs* syncs, NvTuringUapiFence* fence = nullptr);
  // `bos` is updated in place (presumed placements); the caller copies it back when presumed_updated() is non-zero.
  [[nodiscard]] NvTuringErrno gem_pushbuf(nv_memfifo::NvMemFifoUapiGemPushbuf& args, ArrayView<nv_memfifo::NvMemFifoUapiPushbufBo> bos,
                                          ArrayView<const nv_memfifo::NvMemFifoUapiPushbufReloc> relocs,
                                          ArrayView<const nv_memfifo::NvMemFifoUapiPushbufPush> pushes, NvTuringUapiFence* fence = nullptr);
  // DRM GEM_CLOSE: the handle goes at once; the memory when no mapping and no unfinished submission uses it. Enoent for an unknown
  // handle.
  [[nodiscard]] NvTuringErrno gem_close(uint32_t handle);
  // What mmap of `map_handle` reaches (a VRAM buffer is mapped through BAR1 here). Empty for an unknown handle or no BAR1 room.
  [[nodiscard]] Optional<NvTuringMapTarget> map_target(uint64_t map_handle);

  [[nodiscard]] driver::FenceStatus fence_status(const NvTuringUapiFence& fence);
  [[nodiscard]] driver::FenceStatus wait_fence(const NvTuringUapiFence& fence, uint64_t timeout_us);

  uint32_t presumed_updated() const { return presumed_updated_; }
  uint64_t buffers() const { return handles_.count(); }
  uint64_t objects() const { return objects_.count(); }   // buffers whose memory is still held (closed ones waiting for the GPU too)
  uint32_t channels() const;
  const nv_memfifo::NvMemFifoUapiClient& client() const { return client_; }
  const nv_memfifo::NvMemFifoAddressSpace* space() const { return space_.has_value() ? &space_.value() : nullptr; }
  // The host's channel behind a CHANNEL_ALLOC id (for the tests and the error reports); null for an unknown one.
  const NvTuringHostChannel* host_channel(uint32_t channel) const;

 private:
  struct Use {
    uint32_t generation = 0;   // the channel slot's generation when recorded (0: none)
    uint32_t read = 0, write = 0;   // the last fence of a submission that read / wrote the buffer
    bool has_read = false, has_write = false;
  };
  struct Object {
    explicit Object(uint64_t object_id) : id(object_id) {}
    uint64_t id = 0;
    nv_memfifo::NvMemFifoUapiBufferLayout layout{};
    uint32_t domain = 0;                 // kNvmfDomainVram or kNvmfDomainGart: where it is
    NvTuringVramObject vram;
    driver::DmaBuffer system;
    uint64_t legacy_va = 0;              // a legacy client's mapping (0: none)
    uint64_t bar1 = 0;                   // the BAR1 offset of a VRAM buffer once mapped for the CPU (0: not mapped)
    bool bar1_mapped = false;
    uint32_t vm_refs = 0;                // VM_BIND mappings holding it
    uint32_t handle = 0;                 // 0 once closed
    bool notifier = false;               // a channel's notifier buffer (freed with the channel)
    Use uses[kNvTuringUapiChannels];
  };
  struct Channel {
    NvTuringHostChannel* host = nullptr;
    uint64_t va = 0;                     // its block in the client's kernel range
    uint32_t generation = 0;
    uint32_t notifier = 0;               // the notifier buffer's GEM handle
    Object* notifier_object = nullptr;
    uint64_t notifier_va = 0;
    bool used = false;
  };
  // The interfaces MemoryAndFifo's helpers call back through (two of them name a lookup(handle) of different types, hence one object
  // each). They run with the client's lock held.
  class VmBuffers final : public nv_memfifo::INvMemFifoUapiVmBuffers {
   public:
    explicit VmBuffers(NvTuringUapiClient& client) : client_(client) {}
    Optional<nv_memfifo::NvMemFifoUapiVmBuffer> lookup(uint32_t handle) override;
    Optional<nv_memfifo::NvMemFifoUapiVmBuffer> object(uint64_t object) override;
    void reference(uint64_t object) override;
    void release(uint64_t object) override;

   private:
    NvTuringUapiClient& client_;
  };
  class PushbufBuffers final : public nv_memfifo::INvMemFifoUapiPushbufBuffers {
   public:
    explicit PushbufBuffers(NvTuringUapiClient& client) : client_(client) {}
    Optional<nv_memfifo::NvMemFifoUapiPushbufBuffer> lookup(uint32_t handle) override;
    [[nodiscard]] NvTuringErrno place(uint32_t handle, uint32_t domains, nv_memfifo::NvMemFifoUapiPlacement* out) override;
    ByteView cpu_view(uint32_t handle) override;

   private:
    NvTuringUapiClient& client_;
  };
  class Device final : public nv_memfifo::INvMemFifoUapiDevice {
   public:
    explicit Device(NvTuringUapiClient& client) : client_(client) {}
    uint16_t pci_vendor() const override { return client_.info_.pci_vendor; }
    uint16_t pci_device() const override { return client_.info_.pci_device; }
    nv_memfifo::NvMemFifoBusType bus_type() const override { return nv_memfifo::NvMemFifoBusType::Pcie; }
    uint64_t vram_for_buffers() const override;
    uint64_t gart_for_buffers() const override { return client_.info_.gart_bytes; }
    uint64_t bar1_bytes() const override { return client_.host_.bar1_size(); }
    uint64_t vram_in_use() const override;
    uint64_t gpu_time_ns() override;
    Optional<uint64_t> graph_units() override { return client_.graph_units_; }

   private:
    NvTuringUapiClient& client_;
  };
  friend class VmBuffers;
  friend class PushbufBuffers;
  friend class Device;

  [[nodiscard]] NvTuringErrno dispatch(nv_memfifo::NvMemFifoIoctl ioctl, ByteView args, INvTuringUserMemory& user, INvTuringUapiSyncs* syncs);
  [[nodiscard]] NvTuringErrno vm_bind_from_user(ByteView args, INvTuringUserMemory& user, INvTuringUapiSyncs* syncs);
  [[nodiscard]] NvTuringErrno exec_from_user(ByteView args, INvTuringUserMemory& user, INvTuringUapiSyncs* syncs);
  [[nodiscard]] NvTuringErrno pushbuf_from_user(ByteView args, INvTuringUserMemory& user);

  // With the lock held.
  [[nodiscard]] NvTuringErrno channel_alloc_locked(nv_memfifo::NvMemFifoUapiChannelAlloc& args);
  [[nodiscard]] NvTuringErrno new_object(const nv_memfifo::NvMemFifoUapiBufferLayout& layout, bool notifier, Object** out);
  [[nodiscard]] bool map_object(Object& object, uint64_t va);
  void free_object(Object* object);
  void free_channel(uint32_t slot, bool wait);
  void retire();
  [[nodiscard]] bool busy(const Object& object, bool for_write);
  [[nodiscard]] bool channel_pending(uint32_t slot);
  [[nodiscard]] NvTuringErrno check_syncs(ArrayView<const nv_memfifo::NvMemFifoUapiSync> syncs, INvTuringUapiSyncs* table);
  [[nodiscard]] NvTuringErrno wait_syncs(ArrayView<const nv_memfifo::NvMemFifoUapiSync> syncs, INvTuringUapiSyncs* table);
  void signal_syncs(ArrayView<const nv_memfifo::NvMemFifoUapiSync> syncs, INvTuringUapiSyncs* table, const NvTuringUapiFence& fence);
  [[nodiscard]] driver::FenceStatus fence_locked(const NvTuringUapiFence& fence);
  Object* by_handle(uint32_t handle);
  Object* by_id(uint64_t id);
  int32_t slot_of(uint32_t hardware_channel) const;
  void release_all();
  [[nodiscard]] bool usable() const { return opened_ && !lost_; }
  void host_stopping() override;

  NvTuringHost& host_;
  allocators::IAllocator& allocator_;
  NvTuringUapiDeviceInfo info_;
  NvTuringChip chip_{};
  nv_memfifo::NvMemFifoChip mchip_{};
  nv_memfifo::NvMemFifoUapiClient client_;
  VmBuffers vm_buffers_{*this};
  PushbufBuffers pushbuf_buffers_{*this};
  Device device_{*this};
  Optional<nv_memfifo::NvMemFifoAddressSpace> space_;
  Optional<nv_memfifo::NvMemFifoUapiVm> vm_;
  Hive<Object> objects_;
  Dictionary<uint32_t, Object*> handles_;
  Dictionary<uint64_t, Object*> ids_;
  RangeAllocator<4096> kernel_va_;     // legacy: buffers and channels in [1 MiB, 2^40); VM_BIND: channels and notifiers in the kernel range
  Channel channels_[kNvTuringUapiChannels];
  Optional<uint64_t> graph_units_;
  kernel::Mutex lock_;
  uint64_t next_object_ = 1;
  uint32_t next_handle_ = 1;
  uint32_t presumed_updated_ = 0;
  bool opened_ = false;
  bool registered_ = false;
  bool va_ready_ = false;              // kernel_va_ covers the range of the client's mode
  bool lost_ = false;
};

}  // namespace hardware::nv_turing
