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

// One open MSM render-node file of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md 17; the interface itself is
// docs/Hardware/Qualcomm/AdrenoCommandStream.md 17, whose checks the adreno_cs::uapi validators implement). It owns what Linux keeps in a
// struct msm_context: the file's GEM objects (handles, backing memory, the mapping in the file's address space, name, metadata, the last
// fences that used them), its submit queues with their per-queue fence numbers, its per-process address space (opened on first need, 9.1)
// and, in VM_BIND mode, the bindings that keep objects alive while mapped.
//
// Ioctls (ioctl(nr, args) dispatches by number; `args` is the argument structure the caller copied in from user space and copies back after
// the call for the read-write ones): GET_PARAM, SET_PARAM, GEM_NEW, GEM_INFO, GEM_CPU_PREP, GEM_CPU_FINI, GEM_SUBMIT, WAIT_FENCE,
// GEM_MADVISE, SUBMITQUEUE_NEW, SUBMITQUEUE_CLOSE, SUBMITQUEUE_QUERY, VM_BIND; GEM_CLOSE (a DRM core ioctl) is close_handle(). Pointers inside
// the structures are read and written through IAdrenoA6xxUserMemory (Fault when it refuses). PERFCNTR_CONFIG (0x0E) goes to the device's
// AdrenoA6xxPerfcntrs (AdrenoA6xxPerfStream.hpp: counter reservations and the global sample stream); its value (the ioctl's return) is the
// stream's file descriptor. GEM_SVM_NEW (0x09) is reserved and not implemented in Linux either (Inval).
//
// Differences from Linux that follow from this OS having no GPU scheduler in front of the ring (status file, "Open gaps"):
//   - a submit's in-fences (fence fd, syncobjs) are waited for in the ioctl, before the job is written to the ring; Linux returns at once and
//     the scheduler waits. The order the GPU sees is the same.
//   - VM_BIND operations run in the ioctl, after their in-fences, and the out fence is already signalled when it is handed back.
//   - queue priorities are accepted and mapped to ring p / 3 (one ring on A6xx), but there is no backlog for the scheduler priority to order.
// Implicit synchronisation needs no wait: every queue of the GPU feeds the one ring, which runs submits in order.
//
// CPU caches. RAM is mapped cacheable for the CPU and non-cacheable (or cached-coherent) for the GPU (AdrenoA6xxMemory.hpp), so the file
// cleans every object a submit uses (the bo list; in VM_BIND mode every bound object) before the job is written, invalidates an object on
// GEM_CPU_PREP and cleans it on GEM_CPU_FINI. Cached-coherent objects need none of it.
//
// Locking: one kernel::Mutex per file around the tables; never held while waiting for a fence (CPU_PREP, WAIT_FENCE, in-fences), so other
// threads of the process keep submitting. Objects are reference counted under it (handle, bindings, mmaps, a CPU_PREP in progress) and freed
// only once the file's last submit at their release has finished, so the GPU never reaches freed memory.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::uapi::Err;

// Linux errno values the MSM ioctls return that adreno_cs::uapi::Err does not name (integration request R6 asks for them there).
namespace msm_errno {
inline constexpr Err kIo = static_cast<Err>(5);          // EIO: the GPU was given up
inline constexpr Err kNoSpace = static_cast<Err>(28);    // ENOSPC: SET_IOVA over a range already mapped
inline constexpr Err kTimedOut = static_cast<Err>(110);  // ETIMEDOUT
inline constexpr Err kTooSmall = static_cast<Err>(525);  // ETOOSMALL: GET_NAME / GET_METADATA buffer too short
inline constexpr Err kMFile = static_cast<Err>(24);      // EMFILE: no file descriptor could be made (PERFCNTR_CONFIG stream)
}  // namespace msm_errno

// The DRM_MSM_* ioctl numbers (AdrenoCommandStream.md 17).
enum class MsmIoctl : uint32_t {
  GetParam = 0x00, SetParam = 0x01, GemNew = 0x02, GemInfo = 0x03, GemCpuPrep = 0x04, GemCpuFini = 0x05, GemSubmit = 0x06, WaitFence = 0x07,
  GemMadvise = 0x08, GemSvmNew = 0x09, SubmitqueueNew = 0x0A, SubmitqueueClose = 0x0B, SubmitqueueQuery = 0x0C, VmBind = 0x0D,
  PerfcntrConfig = 0x0E,
};
// Argument structure sizes (natural-alignment C layouts).
namespace msm_args {
inline constexpr uint64_t kParam = 24, kGemNew = 16, kGemInfo = 24, kCpuPrep = 24, kCpuFini = 4, kSubmit = 72, kWaitFence = 32, kMadvise = 12;
inline constexpr uint64_t kSubmitqueue = 12, kSubmitqueueClose = 4, kSubmitqueueQuery = 24, kVmBind = 88, kPerfcntrConfig = 32;
}  // namespace msm_args

// The DRM mmap offsets begin at 4 GiB (DRM_FILE_PAGE_OFFSET_START pages of 4 KiB).
inline constexpr uint64_t kMmapOffsetBase = 0x1'0000'0000ull;
inline constexpr uint32_t kMsmSubmitqueueParamFaults = 0;
inline constexpr uint32_t kSyncobjReset = 1;
// The largest bo, command or op array a submit or bind copies in (Linux fails such a count with ENOMEM when kmalloc refuses it).
inline constexpr uint64_t kMaxUserArrayBytes = 16ull << 20;

// The process's memory, for the pointers inside the argument structures (copy_from_user / copy_to_user).
class IAdrenoA6xxUserMemory {
 public:
  [[nodiscard]] virtual bool read(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool write(uint64_t address, ConstByteView in) = 0;

 protected:
  ~IAdrenoA6xxUserMemory() = default;
};

// The process's sync files and DRM sync objects, owned by the render-node layer that holds the process's file descriptors. A file opened
// without one refuses every fence-fd and syncobj flag with Inval (as Linux answers a descriptor that is not a sync file).
class IAdrenoA6xxSync {
 public:
  // Blocks until the fence behind sync file `fd` signalled. Inval when `fd` is no sync file.
  [[nodiscard]] virtual Err wait_fence_fd(int32_t fd) = 0;
  // Blocks until the fence of syncobj `handle` (at timeline `point`, 0 for a binary syncobj) signalled. NoEnt: no such syncobj; Inval: it has no
  // fence (DRM refuses wait-before-submit here).
  [[nodiscard]] virtual Err wait_syncobj(uint32_t handle, uint64_t point) = 0;
  // Whether syncobj `handle` exists (out syncobjs are checked before the job is written). NoEnt otherwise.
  [[nodiscard]] virtual Err find_syncobj(uint32_t handle) = 0;
  // MSM_SYNCOBJ_RESET: drops the syncobj's fence after the submit took it as a dependency.
  virtual void reset_syncobj(uint32_t handle) = 0;
  // A new sync file for device fence `fence` of `timeline` (signalled when the timeline reaches it; fence 0 is already signalled).
  [[nodiscard]] virtual Err export_fence(driver::FenceTimeline& timeline, uint64_t fence, int32_t* fd) = 0;
  // Attaches device fence `fence` to syncobj `handle` (as timeline point `point`, or replacing the fence of a binary syncobj when 0).
  [[nodiscard]] virtual Err signal_syncobj(uint32_t handle, uint64_t point, driver::FenceTimeline& timeline, uint64_t fence) = 0;
  // PERFCNTR_CONFIG with STREAM: a new descriptor ("[msm_perfcntrs]", close-on-exec) whose read, poll and release go to `owner`'s stream_read,
  // stream_readable and stream_release with `stream`. The errno of a descriptor table that is full otherwise (EMFILE).
  [[nodiscard]] virtual Err open_perf_stream(AdrenoA6xxPerfcntrs& owner, uint64_t stream, int32_t* fd) = 0;

 protected:
  ~IAdrenoA6xxSync() = default;
};

// What a file needs of the device. AdrenoA6xxInstance implements it over its AdrenoA6xxGpu; the tests use a model.
class IAdrenoA6xxFileHost {
 public:
  struct Properties {
    adreno_cs::Generation generation = adreno_cs::Generation::A6xx;
    uint32_t rings = 1;
    bool io_coherent = false;          // HAS_CACHED_COHERENT (MSM_BO_CACHED_COHERENT allowed)
    bool has_prr = false;              // MAP_NULL (9.6)
    bool preemption_disabled = true;   // one ring: the ALLOW_PREEMPT flag is accepted and has no effect
  };
  virtual Properties properties() const = 0;
  [[nodiscard]] virtual Err get_param(const adreno_cs::uapi::ParamArgs& args, const adreno_cs::uapi::FileState& file, uint64_t* value) = 0;
  [[nodiscard]] virtual adreno_cs::VmStatus open_process_space(adreno_cs::uapi::FileState& file, UniquePointer<adreno_cs::AdrenoCsAddressSpace>* out) = 0;
  virtual void close_process_space(UniquePointer<adreno_cs::AdrenoCsAddressSpace>& space) = 0;
  [[nodiscard]] virtual GpuStatus submit(const AdrenoA6xxSubmission& job, uint64_t* fence) = 0;
  // Waits for a device fence (pumping the device); 0 only looks.
  [[nodiscard]] virtual driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us) = 0;
  virtual driver::FenceTimeline& timeline() = 0;
  // CLOCK_MONOTONIC in nanoseconds (the timeouts of CPU_PREP and WAIT_FENCE are absolute on it).
  virtual uint64_t monotonic_ns() = 0;
  // SYSPROF 2: the device must not suspend while any file holds it.
  virtual void hold_awake(bool hold) = 0;
  // The device's performance-counter state (PERFCNTR_CONFIG); null when the device has none (ENXIO).
  virtual AdrenoA6xxPerfcntrs* perfcntrs() = 0;

 protected:
  ~IAdrenoA6xxFileHost() = default;
};

class AdrenoA6xxFile final : private adreno_cs::uapi::IGemObjects {
 public:
  struct OpenInfo {
    uint32_t context_id = 0;       // unique per file, never 0 (10.4: the page-table switch is skipped when the same context ran last)
    bool perfmon_capable = false;  // CAP_PERFMON (SYSPROF)
    bool privileged = false;       // CAP_SYS_RAWIO (MSM_SUBMIT_SUDO)
  };

  AdrenoA6xxFile(allocators::IAllocator& allocator, IAdrenoA6xxFileHost& host, IAdrenoA6xxUserMemory& user, IAdrenoA6xxSync* sync, const OpenInfo& info);
  AdrenoA6xxFile(const AdrenoA6xxFile&) = delete;
  AdrenoA6xxFile& operator=(const AdrenoA6xxFile&) = delete;
  // Waits for the file's submits, frees every object and gives the address space back (postclose).
  ~AdrenoA6xxFile();

  // Creates the default queue (id 0, priority default_priority(rings)). False: out of memory.
  [[nodiscard]] bool open();

  // `value` (may be null) gets the ioctl's non-negative return: PERFCNTR_CONFIG's stream descriptor, 0 for everything else.
  [[nodiscard]] Err ioctl(uint32_t nr, ByteView args, int32_t* value);
  [[nodiscard]] Err ioctl(uint32_t nr, ByteView args) { return ioctl(nr, args, nullptr); }
  [[nodiscard]] Err get_param(ByteView args);
  [[nodiscard]] Err set_param(ByteView args);
  [[nodiscard]] Err gem_new(ByteView args);
  [[nodiscard]] Err gem_info(ByteView args);
  [[nodiscard]] Err gem_cpu_prep(ByteView args);
  [[nodiscard]] Err gem_cpu_fini(ByteView args);
  [[nodiscard]] Err gem_submit(ByteView args);
  [[nodiscard]] Err wait_fence(ByteView args);
  [[nodiscard]] Err gem_madvise(ByteView args);
  [[nodiscard]] Err submitqueue_new(ByteView args);
  [[nodiscard]] Err submitqueue_close(ByteView args);
  [[nodiscard]] Err submitqueue_query(ByteView args);
  [[nodiscard]] Err vm_bind(ByteView args);
  [[nodiscard]] Err perfcntr_config(ByteView args, int32_t* value);
  // DRM_IOCTL_GEM_CLOSE. Inval for a handle that is not open.
  [[nodiscard]] Err close_handle(uint32_t handle);

  // mmap() of an offset GEM_INFO MMAP_OFFSET handed out: the object's memory from `offset` for `bytes` (whole object range only), held until
  // mmap_release(). False when no object has that offset or the range is outside it.
  [[nodiscard]] bool mmap_acquire(uint64_t offset, uint64_t bytes, ByteView* out);
  void mmap_release(uint64_t offset);

  // State, for the integrator and the tests.
  const adreno_cs::uapi::FileState& state() const { return file_; }
  bool vm_unusable() const { return vm_unusable_; }
  uint32_t live_objects() const;
  uint32_t queues() const;
  const String& comm() const { return comm_; }
  const String& cmdline() const { return cmdline_; }
  // The GPU address of an object in the file's space (0 when not mapped), for the tests.
  uint64_t iova_of(uint32_t handle) const;

 private:
  struct GemObject {
    explicit GemObject(allocators::IAllocator& allocator) : metadata(allocator) {}
    driver::DmaBuffer memory;
    uint64_t bytes = 0;
    uint32_t flags = 0;            // MSM_BO_* as created
    uint32_t map_flags = 0;        // adreno_cs kMap*
    bool coherent = false;
    uint64_t iova = 0;             // kernel-managed mapping in the file's space (0: none)
    uint64_t mmap_offset = 0;      // 0 until MMAP_OFFSET
    uint32_t refs = 0;             // handle + bindings + mmaps + waits in progress
    uint32_t mmaps = 0;
    uint32_t madv = 0;
    uint64_t last_read = 0, last_write = 0;   // device fences of the last submits that read / wrote it
    char name[adreno_cs::uapi::kGemNameMax + 1] = {};
    ByteBuffer metadata;
    uint64_t release_fence = 0;    // the file's last fence when the last reference went
    bool tlb_stale = false;        // its unmap's TLB flush timed out: never freed before the file
  };
  struct Binding {                 // VM_BIND: [iova, iova + bytes) maps `object` from `object_offset`
    uint64_t iova = 0, bytes = 0, object_offset = 0;
    GemObject* object = nullptr;
  };
  struct QueueFence {
    uint32_t id = 0;
    uint64_t fence = 0;            // device fence (0: retired at submission)
  };
  struct Queue {
    explicit Queue(allocators::IAllocator& allocator) : fences(allocator) {}
    uint32_t id = 0;
    adreno_cs::uapi::QueueConfig config;
    uint32_t last_fence = 0;
    uint32_t cyclic = 0;           // the last kernel-chosen fence number
    bool any_fence = false;
    uint32_t faults = 0;
    List<QueueFence> fences;       // issued and not yet seen retired
  };

  // adreno_cs::uapi::IGemObjects (VM_BIND op checks and execution, mutex_ held).
  [[nodiscard]] bool lookup(uint32_t handle, uint64_t* bytes, uint32_t* map_flags) override;
  [[nodiscard]] bool physical_run(uint32_t handle, uint64_t offset, uint64_t* physical, uint64_t* run_bytes) override;

  GemObject* object_locked(uint32_t handle) const;
  Queue* queue_locked(uint32_t id) const;
  [[nodiscard]] Err ensure_vm_locked();
  [[nodiscard]] Err map_object_locked(GemObject& object);
  void unref_locked(GemObject* object);
  void reap_locked(bool wait);
  void prune_queue_locked(Queue& queue);
  [[nodiscard]] Err unbind_range_locked(uint64_t iova, uint64_t bytes);
  [[nodiscard]] Err trim_bindings_locked(uint64_t iova, uint64_t bytes);
  [[nodiscard]] Err read_array(uint64_t address, uint64_t count, uint64_t stride, ByteBuffer& out);
  [[nodiscard]] Err wait_in_syncobjs(ConstByteView entries, uint32_t count, uint32_t stride, List<uint32_t>& reset);
  [[nodiscard]] Err check_out_syncobjs(ConstByteView entries, uint32_t count, uint32_t stride);
  void signal_out_syncobjs(ConstByteView entries, uint32_t count, uint32_t stride, uint64_t fence);
  [[nodiscard]] Err wait_device_fence(uint64_t fence, uint64_t deadline_ns, bool no_block);
  static Err gpu_error(GpuStatus status);

  allocators::IAllocator& allocator_;
  IAdrenoA6xxFileHost& host_;
  IAdrenoA6xxUserMemory& user_;
  IAdrenoA6xxSync* sync_;
  OpenInfo info_;
  IAdrenoA6xxFileHost::Properties properties_;
  mutable kernel::Mutex mutex_;
  adreno_cs::uapi::FileState file_;
  UniquePointer<adreno_cs::AdrenoCsAddressSpace> space_;
  List<UniquePointer<GemObject>> objects_;   // every live object (handles, bindings and mmaps point at these)
  List<GemObject*> handles_;                 // handle h is handles_[h - 1]; null: free
  List<GemObject*> zombies_;                 // no references left, waiting for release_fence
  List<Binding> bindings_;
  List<UniquePointer<Queue>> queues_;
  uint32_t next_queue_id_ = 0;
  uint64_t next_mmap_ = kMmapOffsetBase;
  uint64_t last_fence_ = 0;                  // the file's last device fence
  bool vm_unusable_ = false;
  bool holding_awake_ = false;
  String comm_, cmdline_;
};

}  // namespace hardware::adreno_a6xx
