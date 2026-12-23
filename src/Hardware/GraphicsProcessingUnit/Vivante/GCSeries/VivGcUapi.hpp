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

// The kernel-to-user interface of GCSeries.md section 17 (the etnaviv render node) as an in-kernel API over the running cores: the
// parameters, buffer objects with their flags, CPU access (CPU_PREP / CPU_FINI), the submission with every documented check (sizes, flags,
// exec state, buffers, softpin, relocations, performance-monitor requests), WAIT_FENCE, GEM_WAIT and the performance-counter queries.
// Each call returns the error the reference returns (UapiError, uapi_errno() gives the Linux errno), so a syscall layer only copies the
// structures in and out.
//
//   VivGcDevice device(allocator, time);                    // over viv_gc_core(): pipes 0..3 in bind order
//   uint32_t handle = 0;
//   device.gem_new(4096, uapi::kBoWc, &handle);
//   uapi::SubmitArgs args;  args.pipe = 0;  args.stream = bytes;  args.bos = bos;  args.relocs = relocs;
//   uint64_t fence = 0;
//   device.gem_submit(args, &fence);
//   device.wait_fence(0, fence, 0, time.now_us() + 1'000'000);
//
// Differences from the Linux structures, all because the interface is in the kernel:
//   - Timeouts are absolute deadlines on the ITimeSource's clock in microseconds (the reference: an absolute CLOCK_MONOTONIC timespec).
//   - Fences are the core's 64-bit numbers (the reference returns the low 32 bits; a syscall layer extends them with the core's last fence).
//   - GEM_INFO gives the buffer's CPU view instead of an mmap offset.
//   - FENCE_FD_IN / FENCE_FD_OUT need sync-file objects, which this OS does not have: such a submission is refused with Invalid (EINVAL,
//     the reference's answer to a bad fence fd). The status file lists it.
//
// Buffers: memory from the allocator's device zone, zeroed, the size rounded up to 4 KiB. A buffer is mapped into a core's address space
// the first time a submission on that core names it (softpin: at the address the submission gives, at or above SOFTPIN_START_ADDR), and
// stays mapped there. Each buffer remembers the newest fence per pipe that reads it and that writes it; CPU_PREP, GEM_WAIT and implicit
// synchronisation wait for those. gem_close() takes the handle away at once and frees the buffer when it is idle on every core.
//
// Threads: every call may come from any thread. The device's mutex protects the buffer table. It is not held while CPU_PREP, WAIT_FENCE or
// GEM_WAIT wait; a submission's implicit synchronisation waits for the other cores' jobs with it held (at most kSubmitWaitUs each), so
// that no buffer the submission names can be closed and freed meanwhile.
// Lock order: the device's mutex -> a core's mutex (map, submit).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPerf.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::viv_gc {

namespace uapi {

// GET_PARAM (section 17).
enum Param : uint32_t {
  kParamGpuModel = 0x01, kParamGpuRevision = 0x02, kParamFeatures0 = 0x03,   // 0x04..0x0F: FEATURES_1..12 (chipMinorFeatures0..11)
  kParamFeatures12 = 0x0F, kParamStreamCount = 0x10, kParamRegisterMax = 0x11, kParamThreadCount = 0x12, kParamVertexCacheSize = 0x13,
  kParamShaderCoreCount = 0x14, kParamPixelPipes = 0x15, kParamVertexOutputBufferSize = 0x16, kParamBufferSize = 0x17,
  kParamInstructionCount = 0x18, kParamNumConstants = 0x19, kParamNumVaryings = 0x1A, kParamSoftpinStartAddr = 0x1B,
  kParamProductId = 0x1C, kParamCustomerId = 0x1D, kParamEcoId = 0x1E,
};

// GEM_NEW flags.
inline constexpr uint32_t kBoCached = 0x00010000, kBoWc = 0x00020000, kBoUncached = 0x00040000, kBoCacheMask = 0x000F0000;
inline constexpr uint32_t kBoForceMmu = 0x00100000;
// CPU_PREP ops.
inline constexpr uint32_t kPrepRead = 1, kPrepWrite = 2, kPrepNoSync = 4;
// Submission: buffer flags, submission flags, exec states, limits.
inline constexpr uint32_t kSubmitBoRead = 1, kSubmitBoWrite = 2;
inline constexpr uint32_t kSubmitNoImplicit = 0x1, kSubmitFenceFdIn = 0x2, kSubmitFenceFdOut = 0x4, kSubmitSoftpin = 0x8;
inline constexpr uint32_t kSubmitFlags = kSubmitNoImplicit | kSubmitFenceFdIn | kSubmitFenceFdOut | kSubmitSoftpin;
inline constexpr uint32_t kPipe3d = 0, kPipe2d = 1, kPipeVg = 2;
inline constexpr uint32_t kMaxStreamBytes = 128 * 1024;
inline constexpr uint32_t kMaxSubmitBos = 128 * 1024, kMaxSubmitRelocs = 128 * 1024, kMaxSubmitPmrs = 128;
// GEM_USERPTR flags (at least one).
inline constexpr uint32_t kUserptrRead = 1, kUserptrWrite = 2;
// WAIT_FENCE / GEM_WAIT.
inline constexpr uint32_t kWaitNonblock = 1;
inline constexpr uint64_t kPageBytes = 4096;

struct SubmitBo {
  uint32_t flags = 0;      // kSubmitBoRead | kSubmitBoWrite
  uint32_t handle = 0;
  uint64_t presumed = 0;   // with kSubmitSoftpin: the GPU address the buffer must have
};
struct SubmitReloc {
  uint32_t submit_offset = 0;   // byte offset of the address word in the stream: 4-aligned, increasing
  uint32_t reloc_idx = 0;       // index into bos
  uint64_t reloc_offset = 0;    // added to the buffer's GPU address; inside the buffer
  uint32_t flags = 0;           // 0
};
struct SubmitPmr {
  uint32_t flags = 0;           // kPerfPre or kPerfPost
  uint8_t domain = 0;
  uint16_t signal = 0;
  uint32_t sequence = 0;
  uint32_t read_offset = 0;     // word index in buffer read_idx; not 0, inside the buffer
  uint32_t read_idx = 0;        // index into bos
};
}  // namespace uapi

// The owner of pinned user memory handed to GEM_USERPTR (the syscall layer, which pins the pages): told exactly once, when the device no
// longer needs them (the handle closed and no core uses the buffer any more, or the device destroyed). Not told when gem_userptr() fails.
class IVivGcUserPages {
 public:
  virtual void release() = 0;

 protected:
  ~IVivGcUserPages() = default;
};

namespace uapi {

// GEM_USERPTR (in-kernel form): the caller has pinned the memory (READ: for reading, WRITE: also for writing) and gives the kernel's view
// of it and the bus address of each 4 KiB page in order.
struct UserptrArgs {
  ByteView cpu;                       // page-aligned start, a non-zero multiple of 4 KiB long
  ArrayView<const uint64_t> pages;    // cpu.size() / 4 KiB entries, each page-aligned
  uint32_t flags = 0;                 // kUserptrRead | kUserptrWrite, at least one
  IVivGcUserPages* owner = nullptr;   // told when the pages are no longer needed; may be null
};

struct SubmitArgs {
  uint32_t pipe = 0;
  uint32_t exec_state = kPipe3d;
  uint32_t flags = 0;
  ConstByteView stream;         // stream_size bytes: a multiple of 4, at most kMaxStreamBytes
  ArrayView<const SubmitBo> bos;
  ArrayView<const SubmitReloc> relocs;
  ArrayView<const SubmitPmr> pmrs;
};

}  // namespace uapi

enum class UapiError : uint8_t {
  None,
  Invalid,       // EINVAL
  NoDevice,      // ENXIO: no core has that pipe number
  NoEntry,       // ENOENT: unknown handle
  TimedOut,      // ETIMEDOUT
  Busy,          // EBUSY: NONBLOCK / NOSYNC and the GPU still uses it, or the core had no room in time
  OutOfMemory,   // ENOMEM
  NoSpace,       // ENOSPC: no GPU address range left for the buffer
  Io,            // EIO: the core is lost or could not be powered
};
const char* uapi_error_name(UapiError error);
// The Linux errno value of an error (0 for None).
int uapi_errno(UapiError error);

class VivGcDevice {
 public:
  using CoreSource = VivGcGpu* (*)(uint32_t pipe);
  static constexpr uint64_t kCloseWaitUs = 10'000'000;   // destruction waits this long for a busy buffer

  VivGcDevice(allocators::IAllocator& allocator, driver::ITimeSource& time, CoreSource cores = &viv_gc_core)
      : allocator_(allocator), time_(time), cores_(cores), bos_(allocator), handles_(allocator), pending_(allocator) {}
  // Waits (at most kCloseWaitUs each) for every buffer to go idle, then unmaps and frees them all.
  ~VivGcDevice();
  VivGcDevice(const VivGcDevice&) = delete;
  VivGcDevice& operator=(const VivGcDevice&) = delete;

  // GET_PARAM: Invalid for pipe >= 4 or an unknown parameter, NoDevice for a pipe no core has.
  [[nodiscard]] UapiError get_param(uint32_t pipe, uint32_t param, uint64_t* value) const;

  // GEM_NEW: one cache mode (CACHED, WC or UNCACHED) plus optionally FORCE_MMU; size rounded up to pages, not 0.
  [[nodiscard]] UapiError gem_new(uint64_t size, uint32_t flags, uint32_t* handle);
  // GEM_USERPTR: a buffer over pinned user memory. Invalid for bad flags, an unaligned or empty view, or a page list that does not
  // match it. The pages are mapped through the MMU (never the MMUv1 linear window), writeable for the GPU only with kUserptrWrite. The
  // buffer is cached memory: CPU_PREP / CPU_FINI keep it coherent, as for a GEM_NEW buffer with kBoCached.
  [[nodiscard]] UapiError gem_userptr(const uapi::UserptrArgs& args, uint32_t* handle);
  // GEM_INFO (in-kernel form): the buffer's CPU view.
  [[nodiscard]] UapiError gem_info(uint32_t handle, ByteView* cpu);
  // GEM handle close: the handle is gone at once; the memory once the GPU no longer uses it.
  [[nodiscard]] UapiError gem_close(uint32_t handle);
  // CPU_PREP: op READ and/or WRITE, optionally NOSYNC. Waits until no core writes the buffer (READ) or uses it at all (WRITE), or answers Busy
  // at once with NOSYNC; TimedOut after `deadline_us`. Then the CPU's caches are made coherent with what the GPU wrote.
  [[nodiscard]] UapiError gem_cpu_prep(uint32_t handle, uint32_t op, uint64_t deadline_us);
  // CPU_FINI: flags must be 0; writes the CPU's view back for the GPU.
  [[nodiscard]] UapiError gem_cpu_fini(uint32_t handle, uint32_t flags);
  // GEM_SUBMIT: the checks of section 17, the buffers mapped, the relocations applied, the performance-monitor requests turned into the
  // core's, implicit synchronisation with the other cores (unless NO_IMPLICIT), then the core's submission. `fence` gets the job's fence.
  [[nodiscard]] UapiError gem_submit(const uapi::SubmitArgs& args, uint64_t* fence);
  // WAIT_FENCE: Invalid for flags other than NONBLOCK or a fence the core never issued; Busy (NONBLOCK) or TimedOut while not done.
  [[nodiscard]] UapiError wait_fence(uint32_t pipe, uint64_t fence, uint32_t flags, uint64_t deadline_us);
  // GEM_WAIT: until the buffer is idle on that pipe.
  [[nodiscard]] UapiError gem_wait(uint32_t pipe, uint32_t handle, uint32_t flags, uint64_t deadline_us);
  // PM_QUERY_DOM / PM_QUERY_SIG on a core's lists (VivGcPerf.hpp).
  [[nodiscard]] UapiError pm_query_domain(uint32_t pipe, uint32_t iter, PerfDomainInfo* out) const;
  [[nodiscard]] UapiError pm_query_signal(uint32_t pipe, uint32_t domain, uint32_t iter, PerfSignalInfo* out) const;

  // Buffers that exist (handles open, or closed and still in use by a core).
  uint64_t buffer_count() const;
  // The GPU address of a buffer on a pipe, 0 when not mapped there (for tests and the dump).
  uint32_t gpu_address(uint32_t handle, uint32_t pipe) const;

 private:
  struct Mapping {
    VivGcGpu* core = nullptr;
    uint64_t session = 0;
    uint32_t gpu = 0;
  };
  struct Buffer {
    explicit Buffer(allocators::IAllocator& allocator) : pages(allocator) {}
    uint64_t bytes() const { return user_memory ? user.size() : memory.size(); }
    ByteView cpu() const { return user_memory ? user : memory.view(); }
    void clean() const { driver::dma_clean(cpu()); }
    void invalidate() const { driver::dma_invalidate(cpu()); }

    uint32_t handle = 0;
    uint32_t flags = 0;
    bool closed = false;
    bool user_memory = false;   // GEM_USERPTR: `user` and `pages`, released through `owner`; else `memory`
    bool gpu_writeable = true;
    driver::DmaBuffer memory;
    ByteView user;
    List<uint64_t> pages;
    IVivGcUserPages* owner = nullptr;
    Mapping mappings[kMaxPipes];
    uint64_t read_fence[kMaxPipes] = {};
    uint64_t write_fence[kMaxPipes] = {};
  };
  // A submission's performance requests, kept until its fence is signalled (the core reads them at the sync points).
  struct Pending {
    explicit Pending(allocators::IAllocator& allocator) : requests(allocator) {}
    VivGcGpu* core = nullptr;
    uint64_t session = 0;
    uint64_t fence = 0;
    List<VivGcPerfRequest> requests;
  };
  // What a wait needs, copied out under the lock.
  struct WaitTarget {
    VivGcGpu* core = nullptr;
    uint64_t fence = 0;
  };

  VivGcGpu* core(uint32_t pipe) const;
  Buffer* find_locked(uint32_t handle);
  const Buffer* find_locked(uint32_t handle) const;
  bool mapping_live(const Mapping& mapping) const;
  // The fences of a buffer that a wait must cover: writers only, or readers and writers too, on one pipe or every pipe.
  uint32_t wait_targets_locked(const Buffer& buffer, bool writers_only, int32_t only_pipe, WaitTarget (&out)[2 * kMaxPipes]) const;
  [[nodiscard]] UapiError wait_all(const WaitTarget* targets, uint32_t count, bool nonblock, uint64_t deadline_us);
  [[nodiscard]] UapiError map_locked(Buffer& buffer, uint32_t pipe, VivGcGpu& gpu, bool softpin, uint64_t presumed);
  bool idle_locked(const Buffer& buffer) const;
  // A new handle for a buffer that is ready (OutOfMemory if the table cannot grow; nothing changed then).
  [[nodiscard]] UapiError publish_locked(Buffer* buffer, uint32_t flags, uint32_t* handle);
  // Unmaps the buffer from every live core, takes its handle away and frees its memory; free_locked() also erases it.
  void release_locked(Buffer* buffer);
  void free_locked(Buffer* buffer);
  // Frees closed buffers that went idle and the pending requests of finished submissions.
  void reap_locked();

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  CoreSource cores_;
  mutable kernel::Mutex mutex_;
  Hive<Buffer> bos_;
  ::Dictionary<uint32_t, Buffer*> handles_;
  Hive<Pending> pending_;
  uint32_t next_handle_ = 1;
};

}  // namespace hardware::viv_gc
