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

// The kernel-to-user interface of docs/Hardware/Broadcom/VideoCoreVIandVII.md section 17 as an in-kernel API: the ioctl structures with their
// exact layout, and the per-client object a DRM front end puts its render-node file on (integration request R2).
//
//   Vc6V3dDrm drm(allocator, device);                      // one per started device
//   UniquePointer<Vc6V3dFile> file = drm.open(true);       // one per open of the render node
//   int32_t r = file->ioctl(uapi::kIoctlCreateBo, argument_bytes, user_memory);   // 0 or a negated Linux errno
//
// What the front end does (DRM core, outside this unit): copies the ioctl argument in and out (`ioctl` takes and gives back the bytes, the size
// the caller's ioctl number encodes, zero-extended or truncated as DRM does), reads the user pointers inside the structures through
// IVc6V3dUserMemory, maps a buffer for MMAP_BO's offset (`mmap_lookup`), and carries the DRM core's GEM and syncobj ioctls
// (GEM_CLOSE, PRIME import/export, SYNCOBJ_CREATE/DESTROY/RESET/SIGNAL/WAIT and sync-file import/export) onto the calls below.
//
// Objects: buffers (`Vc6V3dBufferObject`) are shared between files (PRIME) and between the file and the jobs that use them, so a buffer stays
// mapped in the GPU address space until the last job using it has finished. Each buffer keeps the last fence of every queue that used it (its
// reservation: there is no read-only distinction, 17.4); a job with implicit dependencies (render, TFU, CSD, CPU) waits for them. Syncobjs are
// per file and binary: a syncobj holds nothing, a signalled stub, or one fence of this device (Linux ignores the timeline `point` of
// `drm_v3d_sem` for both waits and signals). Performance monitors are per file in Linux; here the ids are the device's, and a file reaches only
// its own (another file's id is "unknown").
//
// Lifetime: every file, and every buffer a front end holds (PRIME export), must be gone before Vc6V3dDevice::stop; closing a file waits for
// its jobs to finish (the hang check ends a stuck one) before its buffers go.
//
// Locks: the file's mutex, then a buffer's reservation mutex, then the device's (Vc6V3dDevice's lock order follows). WAIT_BO and syncobj waits
// are made without the file's mutex held; a submission that meets a full queue (or a device in system sleep) holds the file while it waits for
// room, so the file's other calls wait with it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::vc6_v3d {

namespace uapi {

// Linux errno values; the calls return them negated.
inline constexpr int32_t kEnoent = 2, kEintr = 4, kEagain = 11, kEnomem = 12, kEacces = 13, kEfault = 14, kEbusy = 16, kEnodev = 19,
                         kEinval = 22, kEnospc = 28, kEtime = 62, kEopnotsupp = 95;

// 17.1: DRM_COMMAND_BASE + these.
enum : uint32_t {
  kIoctlSubmitCl = 0x00,
  kIoctlWaitBo = 0x01,
  kIoctlCreateBo = 0x02,
  kIoctlMmapBo = 0x03,
  kIoctlGetParam = 0x04,
  kIoctlGetBoOffset = 0x05,
  kIoctlSubmitTfu = 0x06,
  kIoctlSubmitCsd = 0x07,
  kIoctlPerfmonCreate = 0x08,
  kIoctlPerfmonDestroy = 0x09,
  kIoctlPerfmonGetValues = 0x0a,
  kIoctlSubmitCpu = 0x0b,
  kIoctlPerfmonGetCounter = 0x0c,
  kIoctlPerfmonSetGlobal = 0x0d,
  kIoctlCount = 0x0e,
};

// 17.3
enum : uint32_t {
  kParamUifcfg = 0,
  kParamHubIdent1 = 1,
  kParamHubIdent2 = 2,
  kParamHubIdent3 = 3,
  kParamCoreIdent0 = 4,
  kParamCoreIdent1 = 5,
  kParamCoreIdent2 = 6,
  kParamSupportsTfu = 7,
  kParamSupportsCsd = 8,
  kParamSupportsCacheFlush = 9,
  kParamSupportsPerfmon = 10,
  kParamSupportsMultisyncExt = 11,
  kParamSupportsCpuQueue = 12,
  kParamMaxPerfCounters = 13,
  kParamSupportsSuperPages = 14,
  kParamGlobalResetCounter = 15,
  kParamContextResetCounter = 16,
};

inline constexpr uint32_t kSubmitClFlushCache = 0x01;
inline constexpr uint32_t kSubmitExtension = 0x02;
inline constexpr uint32_t kPerfmonClearGlobal = 0x01;
inline constexpr uint32_t kMaxPerfCounters = 32;

// Extension ids (17.2).
enum : uint32_t {
  kExtMultiSync = 1,
  kExtCpuIndirectCsd = 2,
  kExtCpuTimestampQuery = 3,
  kExtCpuResetTimestampQuery = 4,
  kExtCpuCopyTimestampQuery = 5,
  kExtCpuResetPerformanceQuery = 6,
  kExtCpuCopyPerformanceQuery = 7,
};

// The structures of 17.2, field for field (u64 user pointers; natural alignment with the padding the Linux header has).
struct Extension {
  uint64_t next;
  uint32_t id;
  uint32_t flags;
};
struct Sem {
  uint32_t handle;
  uint32_t flags;
  uint64_t point;
  uint64_t mbz[2];
};
struct MultiSync {
  Extension base;
  uint64_t in_syncs;
  uint64_t out_syncs;
  uint32_t in_sync_count;
  uint32_t out_sync_count;
  uint32_t wait_stage;
  uint32_t pad;
};
struct SubmitCl {
  uint32_t bcl_start, bcl_end, rcl_start, rcl_end;
  uint32_t in_sync_bcl, in_sync_rcl, out_sync;
  uint32_t qma, qms, qts;
  uint64_t bo_handles;
  uint32_t bo_handle_count;
  uint32_t flags;
  uint32_t perfmon_id;
  uint32_t pad;
  uint64_t extensions;
};
struct WaitBo {
  uint32_t handle;
  uint32_t pad;
  uint64_t timeout_ns;
};
struct CreateBo {
  uint32_t size;
  uint32_t flags;
  uint32_t handle;
  uint32_t offset;
};
struct MmapBo {
  uint32_t handle;
  uint32_t flags;
  uint64_t offset;
};
struct GetParam {
  uint32_t param;
  uint32_t pad;
  uint64_t value;
};
struct GetBoOffset {
  uint32_t handle;
  uint32_t offset;
};
struct SubmitTfu {
  uint32_t icfg, iia, iis, ica, iua, ioa, ios;
  uint32_t coef[4];
  uint32_t bo_handles[4];
  uint32_t in_sync;
  uint32_t out_sync;
  uint32_t flags;
  uint64_t extensions;
  struct {
    uint32_t ioc;
    uint32_t pad;
  } v71;
};
struct SubmitCsd {
  uint32_t cfg[7];
  uint32_t coef[4];
  uint64_t bo_handles;
  uint32_t bo_handle_count;
  uint32_t in_sync;
  uint32_t out_sync;
  uint32_t perfmon_id;
  uint64_t extensions;
  uint32_t flags;
  uint32_t pad;
};
struct IndirectCsd {
  Extension base;
  SubmitCsd submit;
  uint32_t indirect;
  uint32_t offset;
  uint32_t wg_size;
  uint32_t wg_uniform_offsets[3];
};
struct TimestampQuery {
  Extension base;
  uint64_t offsets;
  uint64_t syncs;
  uint32_t count;
  uint32_t pad;
};
struct ResetTimestampQuery {
  Extension base;
  uint64_t syncs;
  uint32_t offset;
  uint32_t count;
};
struct CopyTimestampQuery {
  Extension base;
  uint8_t do_64bit, do_partial, availability_bit, pad;
  uint32_t offset;
  uint32_t stride;
  uint32_t count;
  uint64_t offsets;
  uint64_t syncs;
};
struct ResetPerformanceQuery {
  Extension base;
  uint64_t syncs;
  uint32_t count;
  uint32_t nperfmons;
  uint64_t kperfmon_ids;
};
struct CopyPerformanceQuery {
  Extension base;
  uint8_t do_64bit, do_partial, availability_bit, pad;
  uint32_t offset;
  uint32_t stride;
  uint32_t nperfmons;
  uint32_t ncounters;
  uint32_t count;
  uint64_t syncs;
  uint64_t kperfmon_ids;
};
struct SubmitCpu {
  uint64_t bo_handles;
  uint32_t bo_handle_count;
  uint32_t flags;
  uint64_t extensions;
};
struct PerfmonCreate {
  uint32_t id;
  uint32_t ncounters;
  uint8_t counters[kMaxPerfCounters];
};
struct PerfmonDestroy {
  uint32_t id;
};
struct PerfmonGetValues {
  uint32_t id;
  uint32_t pad;
  uint64_t values_ptr;
};
struct PerfmonGetCounter {
  uint8_t counter;
  char name[64];
  char category[32];
  char description[256];
  uint8_t reserved[7];
};
struct PerfmonSetGlobal {
  uint32_t flags;
  uint32_t id;
};

// The layout is the ABI: the sizes and the offsets a mistake would move.
static_assert(sizeof(Extension) == 16 && sizeof(Sem) == 32 && sizeof(MultiSync) == 48);
static_assert(sizeof(SubmitCl) == 72 && __builtin_offsetof(SubmitCl, bo_handles) == 40 && __builtin_offsetof(SubmitCl, extensions) == 64);
static_assert(sizeof(WaitBo) == 16 && sizeof(CreateBo) == 16 && sizeof(MmapBo) == 16 && sizeof(GetParam) == 16 && sizeof(GetBoOffset) == 8);
static_assert(sizeof(SubmitTfu) == 88 && __builtin_offsetof(SubmitTfu, extensions) == 72 && __builtin_offsetof(SubmitTfu, v71) == 80);
static_assert(sizeof(SubmitCsd) == 88 && __builtin_offsetof(SubmitCsd, bo_handles) == 48 && __builtin_offsetof(SubmitCsd, extensions) == 72);
static_assert(sizeof(IndirectCsd) == 128 && __builtin_offsetof(IndirectCsd, indirect) == 104);
static_assert(sizeof(TimestampQuery) == 40 && sizeof(ResetTimestampQuery) == 32 && sizeof(CopyTimestampQuery) == 48);
static_assert(sizeof(ResetPerformanceQuery) == 40 && sizeof(CopyPerformanceQuery) == 56 && __builtin_offsetof(CopyPerformanceQuery, syncs) == 40);
static_assert(sizeof(SubmitCpu) == 24 && sizeof(PerfmonCreate) == 40 && sizeof(PerfmonDestroy) == 4 && sizeof(PerfmonGetValues) == 16);
static_assert(sizeof(PerfmonGetCounter) == 360 && sizeof(PerfmonSetGlobal) == 8);

// MMAP_BO's offsets lie in DRM's fake-offset range (from page 0x100000 on 64-bit kernels); a buffer's offset follows from its GPU address.
inline constexpr uint64_t kMmapOffsetBase = 0x100000ull << 12;

}  // namespace uapi

// The user memory of the process that made the call (copy_from_user / copy_to_user): false for an address the process cannot reach (-EFAULT).
class IVc6V3dUserMemory {
 public:
  [[nodiscard]] virtual bool read(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool write(uint64_t address, ConstByteView in) = 0;

 protected:
  IVc6V3dUserMemory() = default;
  ~IVc6V3dUserMemory() = default;
};

// A GEM buffer object (9.4, 17.4 CREATE_BO): device memory with its GPU address, unmapped and freed with the last reference.
class Vc6V3dBufferObject {
 public:
  Vc6V3dBufferObject(Vc6V3dDevice& device, Vc6V3dBuffer&& buffer) : device_(device), buffer_(static_cast<Vc6V3dBuffer&&>(buffer)) {}
  ~Vc6V3dBufferObject() { device_.destroy_buffer(buffer_); }
  Vc6V3dBufferObject(const Vc6V3dBufferObject&) = delete;
  Vc6V3dBufferObject& operator=(const Vc6V3dBufferObject&) = delete;

  const Vc6V3dBuffer& buffer() const { return buffer_; }
  uint32_t gpu_address() const { return buffer_.gpu_address; }
  uint64_t size() const { return buffer_.size; }
  // MMAP_BO: unique for the buffer, aligned to the CPU page, [offset, offset + size) overlapping no other buffer's.
  uint64_t mmap_offset() const { return uapi::kMmapOffsetBase + uint64_t{buffer_.gpu_address / kPageBytes} * device_.cpu_page_bytes(); }

  // The reservation: the last fence of each queue that used the buffer.
  void fences(Vc6V3dFence out[kQueueCount]);
  void add_fence(const Vc6V3dFence& fence);

 private:
  Vc6V3dDevice& device_;
  Vc6V3dBuffer buffer_;
  kernel::Mutex lock_;
  uint64_t fences_[kQueueCount] = {};
};

// What a syncobj holds.
struct Vc6V3dSyncState {
  enum class Kind : uint8_t { Empty, Signaled, Fence };
  Kind kind = Kind::Empty;
  Vc6V3dFence fence;
};

class Vc6V3dDrm;

// One open of the render node (a drm_file).
class Vc6V3dFile {
 public:
  ~Vc6V3dFile();
  Vc6V3dFile(const Vc6V3dFile&) = delete;
  Vc6V3dFile& operator=(const Vc6V3dFile&) = delete;

  // Section 17.1: `nr` (without DRM_COMMAND_BASE) on the argument bytes as the caller's ioctl sized them; the result goes back into them for the
  // ioctls that return something (DRM_IOWR). SUBMIT_* need an authenticated or render-node client (-EACCES). Unknown numbers: -EINVAL.
  [[nodiscard]] int32_t ioctl(uint32_t nr, ByteView argument, IVc6V3dUserMemory& user);

  // The ioctls one by one (17.3, 17.4): 0 or a negated errno.
  [[nodiscard]] int32_t get_param(uapi::GetParam& argument);
  [[nodiscard]] int32_t create_bo(uapi::CreateBo& argument);
  [[nodiscard]] int32_t mmap_bo(uapi::MmapBo& argument);
  [[nodiscard]] int32_t get_bo_offset(uapi::GetBoOffset& argument);
  [[nodiscard]] int32_t wait_bo(uapi::WaitBo& argument);
  [[nodiscard]] int32_t submit_cl(const uapi::SubmitCl& argument, IVc6V3dUserMemory& user);
  [[nodiscard]] int32_t submit_tfu(const uapi::SubmitTfu& argument, IVc6V3dUserMemory& user);
  [[nodiscard]] int32_t submit_csd(const uapi::SubmitCsd& argument, IVc6V3dUserMemory& user);
  [[nodiscard]] int32_t submit_cpu(const uapi::SubmitCpu& argument, IVc6V3dUserMemory& user);
  [[nodiscard]] int32_t perfmon_create(uapi::PerfmonCreate& argument);
  [[nodiscard]] int32_t perfmon_destroy(const uapi::PerfmonDestroy& argument);
  [[nodiscard]] int32_t perfmon_get_values(const uapi::PerfmonGetValues& argument, IVc6V3dUserMemory& user);
  [[nodiscard]] int32_t perfmon_get_counter(uapi::PerfmonGetCounter& argument);
  [[nodiscard]] int32_t perfmon_set_global(const uapi::PerfmonSetGlobal& argument);

  // GEM (DRM core): GEM_CLOSE (-EINVAL for an unknown handle), PRIME export (null if unknown) and import (the handle the file already has for
  // the buffer, or a new one).
  [[nodiscard]] int32_t close_handle(uint32_t handle);
  SharedPointer<Vc6V3dBufferObject> lookup(uint32_t handle);
  [[nodiscard]] int32_t import_buffer(const SharedPointer<Vc6V3dBufferObject>& buffer, uint32_t* handle);
  // mmap on the file: the buffer of this file whose MMAP_BO offset range holds [offset, offset + bytes), and where in it (null: -EINVAL).
  SharedPointer<Vc6V3dBufferObject> mmap_lookup(uint64_t offset, uint64_t bytes, uint64_t* offset_in_buffer);

  // Syncobjs (DRM core): flags bit 0 creates it signalled (-EINVAL for other bits); destroy, reset and signal take -EINVAL for an unknown handle,
  // as do state and replace (sync-file export and import).
  static constexpr uint32_t kSyncobjCreateSignaled = 1;
  [[nodiscard]] int32_t syncobj_create(uint32_t flags, uint32_t* handle);
  [[nodiscard]] int32_t syncobj_destroy(uint32_t handle);
  [[nodiscard]] int32_t syncobj_reset(uint32_t handle);
  [[nodiscard]] int32_t syncobj_signal(uint32_t handle);
  [[nodiscard]] int32_t syncobj_state(uint32_t handle, Vc6V3dSyncState* out);
  [[nodiscard]] int32_t syncobj_replace(uint32_t handle, const Vc6V3dSyncState& state);
  // Waits until the syncobj's fence has signalled (0), -ETIME when `timeout_ns` runs out, -EINVAL when it holds no fence (no WAIT_FOR_SUBMIT).
  [[nodiscard]] int32_t syncobj_wait(uint32_t handle, uint64_t timeout_ns);

  uint32_t client() const { return client_; }
  // Resets caused by this file's jobs (GET_PARAM 16).
  uint64_t context_resets();

  // Made by Vc6V3dDrm::open.
  Vc6V3dFile(Vc6V3dDrm& drm, uint32_t client, bool authenticated);

 private:
  friend class Vc6V3dDrm;

  struct BufferRef {
    uint32_t handle = 0;   // 0: free slot
    SharedPointer<Vc6V3dBufferObject> object;
  };
  struct Syncobj {
    uint32_t handle = 0;   // 0: free slot
    Vc6V3dSyncState state;
  };
  using Buffers = List<SharedPointer<Vc6V3dBufferObject>>;
  // A submission still running: its jobs' fences, and the buffers it keeps alive.
  struct InFlight {
    explicit InFlight(allocators::IAllocator& allocator) : fences(allocator), buffers(allocator), kept(allocator) {}
    List<Vc6V3dFence> fences;   // every job of the submission
    Vc6V3dFence last;           // the submission's fence
    Buffers buffers;            // fenced with `last` (17.4)
    Buffers kept;               // only kept alive (the indirect CSD's uniform buffer)
  };
  struct SubmitExtensions;

  [[nodiscard]] int32_t parse_extensions(uint64_t address, SubmitExtensions& out, bool cpu, IVc6V3dUserMemory& user);
  [[nodiscard]] int32_t parse_cpu_extension(uint64_t address, uint32_t id, SubmitExtensions& out, IVc6V3dUserMemory& user);
  [[nodiscard]] int32_t add_in_syncs(Queue queue, uint32_t in_sync, const SubmitExtensions& ext, Vc6V3dWaits& waits, IVc6V3dUserMemory& user);
  [[nodiscard]] int32_t add_syncobj_wait(uint32_t handle, Vc6V3dWaits& waits);
  [[nodiscard]] int32_t lookup_buffers(uint64_t address, uint32_t count, Buffers& out, IVc6V3dUserMemory& user);
  [[nodiscard]] int32_t check_perfmon(uint32_t id);
  [[nodiscard]] int32_t check_cpu_bounds(const SubmitExtensions& ext, const Buffers& buffers) const;
  [[nodiscard]] int32_t submit_cpu_parts(const SubmitExtensions& ext, const Vc6V3dWaits& waits, InFlight& flight, IVc6V3dUserMemory& user);
  void note_jobs(const Vc6V3dSubmitted& done, InFlight& flight);
  void finish_submission(UniquePointer<InFlight>&& flight, uint32_t out_sync, const SubmitExtensions& ext);
  void add_buffer_waits(const Buffers& buffers, Vc6V3dWaits& waits);
  Syncobj* find_syncobj(uint32_t handle);
  BufferRef* find_buffer(uint32_t handle);
  bool owns_perfmon(uint32_t id) const;
  void reap();
  void forget_perfmon(uint32_t id);
  template <class Submit>
  [[nodiscard]] int32_t device_submit(const Submit& job, Vc6V3dSubmitted* out);

  Vc6V3dDevice& device_;
  allocators::IAllocator& allocator_;
  uint32_t client_;
  bool authenticated_;
  kernel::Mutex mutex_;
  List<BufferRef> buffers_;
  List<Syncobj> syncobjs_;
  List<uint32_t> perfmons_;
  List<UniquePointer<InFlight>> in_flight_;
  uint64_t context_resets_ = 0;
};

// The device's DRM driver ("v3d", 17.5).
class Vc6V3dDrm {
 public:
  static constexpr const char* kDriverName = "v3d";
  Vc6V3dDrm(allocators::IAllocator& allocator, Vc6V3dDevice& device) : allocator_(allocator), device_(device) {}
  // A new file; `authenticated`: a render node, or a primary node whose client is authenticated (SUBMIT_* need it). Null when out of memory.
  UniquePointer<Vc6V3dFile> open(bool authenticated);
  Vc6V3dDevice& device() { return device_; }
  allocators::IAllocator& allocator() { return allocator_; }

 private:
  allocators::IAllocator& allocator_;
  Vc6V3dDevice& device_;
  uint32_t next_client_ = 1;
};

}  // namespace hardware::vc6_v3d
