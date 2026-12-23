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

// The kernel-to-user interface of Gen2/Gen3 (docs/Hardware/Intel/Gen3.md 17): the buffer objects and the services of the i915 GEM set
// that a Gen3 user-mode driver uses, with the argument rules and error codes of MemoryAndSubmission.IoctlSemantics.md 1 and
// MemoryAndSubmission.md 17 (execbuffer), as one in-kernel object. A DRM file layer (the Linux personality) maps the ioctls onto these
// calls one to one; the 3D device of this unit (IntelGen3GraphicsDevice) uses them directly, as section 17 describes for a kernel that
// contains the 3D driver: a batch builder, and a submission layer that pins buffers, assigns fences, patches addresses and emits the
// request of 10.3.
//
// Objects. An object is created without pages; they are acquired (DMA memory the chip can reach, 7 step 2) on first use and kept. Each
// object is bound in the GGTT when the GPU first uses it and stays bound until the space or the memory is needed; a tiled object on
// Gen2/915/945, or one with a fence, is bound with its fence size and alignment in the mappable part (9.3). Under memory pressure, idle
// objects marked DONTNEED are purged, then idle objects' pages are saved to ordinary memory and given back (9.5: bit 17 of each page is
// recorded, and when the pages are acquired again the two 64-byte halves of every 128-byte span are swapped in the pages whose bit 17
// changed). An unknown swizzle never meets a tiled object: set_tiling turns the request into linear (IoctlSemantics 1.10).
//
// The GGTT below 256 KiB is never handed out (9.3: batches with relocations live at 256 KiB or above; keeping every object there keeps
// the rule for all of them).
//
// Errors are negative Linux errno values (GemStatus). Thread-safe: one mutex serializes every call. The device's fence stealing calls
// back into revoke_fence() from inside these calls only.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Device.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

// Linux errno values, negated.
enum class GemStatus : int32_t {
  Ok = 0,
  Perm = -1,          // EPERM
  NoEntry = -2,       // ENOENT
  Io = -5,            // EIO: the device was lost
  NoDeviceAddress = -6,   // ENXIO
  TooBig = -7,        // E2BIG
  Again = -11,        // EAGAIN
  NoMemory = -12,     // ENOMEM
  Fault = -14,        // EFAULT
  Busy = -16,         // EBUSY
  NoDevice = -19,     // ENODEV
  Invalid = -22,      // EINVAL
  NoSpace = -28,      // ENOSPC
  Deadlock = -35,     // EDEADLK: no fence register could be had now; call again
  Time = -62,         // ETIME
  NotSupported = -95, // EOPNOTSUPP
};
const char* gem_status_name(GemStatus status);

namespace gem {
// GETPARAM numbers (MemoryAndSubmission.UapiI915.md).
inline constexpr uint32_t kParamChipsetId = 4, kParamNumFencesAvail = 6, kParamRevision = 32;
// Domains (I915_GEM_DOMAIN_*).
inline constexpr uint32_t kDomainCpu = 0x1, kDomainRender = 0x2, kDomainSampler = 0x4, kDomainCommand = 0x8, kDomainInstruction = 0x10,
                          kDomainVertex = 0x20, kDomainGtt = 0x40, kDomainWc = 0x80;
inline constexpr uint32_t kGpuDomains = kDomainRender | kDomainSampler | kDomainCommand | kDomainInstruction | kDomainVertex;
// Execbuffer object flags (EXEC_OBJECT_*).
inline constexpr uint64_t kObjectNeedsFence = 1u << 0, kObjectNeedsGtt = 1u << 1, kObjectWrite = 1u << 2, kObjectAbove4G = 1u << 3,
                          kObjectPinned = 1u << 4, kObjectPadToSize = 1u << 5, kObjectAsync = 1u << 6, kObjectCapture = 1u << 7;
// Execbuffer flags (I915_EXEC_*).
inline constexpr uint64_t kExecRingMask = 0x3f, kExecDefault = 0, kExecRender = 1, kExecConstantsMask = 3u << 6, kExecGen7SolReset = 1u << 8,
                          kExecSecure = 1u << 9, kExecIsPinned = 1u << 10, kExecNoReloc = 1u << 11, kExecHandleLut = 1u << 12,
                          kExecResourceStreamer = 1u << 15, kExecFenceIn = 1u << 16, kExecFenceOut = 1u << 17, kExecBatchFirst = 1u << 18,
                          kExecFenceArray = 1u << 19, kExecFenceSubmit = 1u << 20, kExecUseExtensions = 1u << 21;
// Madvise.
inline constexpr uint32_t kWillNeed = 0, kDontNeed = 1;
// Tiling modes (17: 0 none, 1 X, 2 Y).
inline constexpr uint32_t kTilingNone = 0, kTilingX = 1, kTilingY = 2;
// Busy: bit 16 + class for a reader, class + 1 for the writer; the render class is 0.
inline constexpr uint32_t kBusyRenderReader = 1u << 16, kBusyRenderWriter = 1;
// The batch size the reference allocates (17).
inline constexpr uint64_t kReferenceBatchBytes = 4096;
// Throttle waits for the last request older than this (the reference's DRM_I915_THROTTLE_JIFFIES).
inline constexpr uint64_t kThrottleUs = 20'000;
// The GGTT kept free below this (9.3: batches with relocations at or above 256 KiB).
inline constexpr uint64_t kLowReserve = 256 * 1024;
}  // namespace gem

struct GemRelocation {
  uint32_t target_handle = 0;   // (with kExecHandleLut: an index into the object list)
  uint32_t delta = 0;
  uint64_t offset = 0;          // in the object that holds the relocation
  uint64_t presumed_offset = 0; // the target's address the batch was written with; the write is skipped when it is current
  uint32_t read_domains = 0, write_domain = 0;
};

struct GemExecObject {
  uint32_t handle = 0;
  ArrayView<GemRelocation> relocations;   // presumed_offset is updated
  uint64_t alignment = 0;
  uint64_t offset = 0;                    // out: the GGTT address (also on failure, for objects that moved)
  uint64_t flags = 0;
  uint64_t pad_to_size = 0;
};

struct GemExecParams {
  uint64_t flags = 0;
  uint32_t batch_start_offset = 0, batch_len = 0;   // multiples of 8; length 0: to the end of the object
  uint32_t context = 0;                             // 0: the default context, the only one Gen2/Gen3 has
  uint32_t dr1 = 0, dr4 = 0, num_cliprects = 0;     // legacy, 0 (dr4 0xffffffff is taken as 0)
  bool privileged = false;                          // the caller may run a secure batch (gen 2 to 5: a DRM master with CAP_SYS_ADMIN)
};

struct GemTiling {
  uint32_t mode = gem::kTilingNone;
  uint32_t stride = 0;
  uint32_t swizzle = 0;        // the reported mode (9.5 codes; 9_17 as 9, 9_10_17 as 9_10, unknown as none)
  uint32_t phys_swizzle = 0;   // get_tiling: unknown (5) on parts that swizzle by bit 17, else the reported mode
};

class IntelGen3Gem final : private IIntelGen3FenceOwner {
 public:
  explicit IntelGen3Gem(IntelGen3Device& device);
  ~IntelGen3Gem();
  IntelGen3Gem(const IntelGen3Gem&) = delete;
  IntelGen3Gem& operator=(const IntelGen3Gem&) = delete;

  // Reserves the low range of the GGTT. False when it is taken (the device's own buffers are placed above the firmware's framebuffer).
  [[nodiscard]] bool initialize();

  // GETPARAM.
  [[nodiscard]] GemStatus get_param(uint32_t param, int32_t* value);
  // GEM_GET_APERTURE: the whole GGTT, and what is neither reserved nor pinned.
  [[nodiscard]] GemStatus get_aperture(uint64_t* size, uint64_t* available);
  // GEM_CREATE: rounded up to 4 KiB.
  [[nodiscard]] GemStatus create(uint64_t size, uint32_t* handle);
  // GEM_CLOSE: the handle goes at once, the object when the GPU is done with it.
  [[nodiscard]] GemStatus close(uint32_t handle);
  // GEM_MMAP: a CPU view of [offset, offset + size) of the object's pages (cached). `flags` other than WC (bit 0) is EINVAL; WC is ENODEV
  // (the driver layer's DMA memory has one caching type).
  [[nodiscard]] GemStatus mmap(uint32_t handle, uint64_t offset, uint64_t size, uint64_t flags, ByteView* out);
  // GEM_MMAP_GTT / GEM_MMAP_OFFSET of type GTT: ENODEV (see the status file: no aperture mapping is offered).
  [[nodiscard]] GemStatus mmap_gtt(uint32_t handle, uint64_t* offset);
  // GEM_PREAD, GEM_PWRITE (with the bit-17 correction of 9.5 for tiled objects).
  [[nodiscard]] GemStatus pread(uint32_t handle, uint64_t offset, ByteView out);
  [[nodiscard]] GemStatus pwrite(uint32_t handle, uint64_t offset, ConstByteView data);
  // GEM_SET_DOMAIN, GEM_SW_FINISH.
  [[nodiscard]] GemStatus set_domain(uint32_t handle, uint32_t read_domains, uint32_t write_domain);
  [[nodiscard]] GemStatus sw_finish(uint32_t handle);
  // GEM_SET_TILING (in: mode and stride; out: what was set and the swizzle), GEM_GET_TILING.
  [[nodiscard]] GemStatus set_tiling(uint32_t handle, GemTiling* tiling);
  [[nodiscard]] GemStatus get_tiling(uint32_t handle, GemTiling* tiling);
  // GEM_EXECBUFFER2.
  [[nodiscard]] GemStatus execbuffer(ArrayView<GemExecObject> objects, const GemExecParams& params);
  // GEM_BUSY, GEM_WAIT (negative timeout: forever; 0: poll; the time left is written back only for a positive one), GEM_THROTTLE.
  [[nodiscard]] GemStatus busy(uint32_t handle, uint32_t* result);
  [[nodiscard]] GemStatus wait(uint32_t handle, uint32_t flags, int64_t* timeout_ns);
  [[nodiscard]] GemStatus throttle();
  // GEM_MADVISE.
  [[nodiscard]] GemStatus madvise(uint32_t handle, uint32_t advice, uint32_t* retained);

  // --- In-kernel use (the 3D device of this unit).
  // Binds the object (mappable if asked) and keeps it there until unpin(): an execbuffer with the object then needs no relocation for it.
  [[nodiscard]] GemStatus pin(uint32_t handle, bool mappable, uint64_t* address);
  void unpin(uint32_t handle);
  // Gives back the pages of every idle object the GPU does not need now (purging DONTNEED objects first); the memory pressure path.
  uint64_t shrink(uint64_t wanted_bytes);
  // Bus address of page `index` of an object with pages (0 otherwise), for tests of the bit-17 handling.
  uint64_t page_bus(uint32_t handle, uint64_t index);
  uint32_t object_count();
  // Called by the device's fence code when it steals the fence of `owner` (an object id): waits for the object to be
  // idle. There are no CPU mappings through the aperture to remove (mmap_gtt is not offered).
  [[nodiscard]] bool revoke_fence(uint32_t owner) override;

  IntelGen3Device& device() { return device_; }

 private:
  enum class Madv : uint8_t { WillNeed, DontNeed, Purged };
  struct Object {
    explicit Object(allocators::IAllocator& allocator) : saved(allocator), bit17(allocator) {}
    uint32_t handle = 0;
    uint32_t id = 0;            // the fence owner (never reused, unlike handles)
    uint64_t size = 0;
    driver::DmaBuffer pages;
    List<uint8_t> saved;        // the contents while the pages were given back
    bool swapped = false;
    List<uint64_t> bit17;       // bit 17 of each page's bus address at release
    uint64_t ggtt = 0, bound_bytes = 0;
    bool bound = false, bound_mappable = false;
    Tiling tiling = Tiling::None;
    uint32_t stride = 0;
    uint32_t read_seqno = 0, write_seqno = 0;
    bool reading = false, writing = false;
    uint32_t read_domains = gem::kDomainCpu, write_domain = gem::kDomainCpu;
    Madv madv = Madv::WillNeed;
    uint32_t pins = 0;          // pin() and executions being set up
    bool closed = false;
    uint64_t used = 0;          // LRU clock of the last execution
  };
  struct FencePin {
    uint32_t index = 0;
    uint32_t seqno = 0;
  };
  struct Request {
    uint32_t seqno = 0;
    uint64_t time_us = 0;
  };
  static constexpr uint32_t kRequestsKept = 64;

  Object* lookup(uint32_t handle);
  void retire();
  [[nodiscard]] bool idle_seqno(uint32_t seqno);
  [[nodiscard]] bool object_idle(Object& o, bool writes_only);
  [[nodiscard]] GemStatus wait_object(Object& o, bool writes_only, uint64_t timeout_us);
  [[nodiscard]] GemStatus acquire_pages(Object& o);
  void release_pages(Object& o, bool keep_contents);
  [[nodiscard]] GemStatus unbind_object(Object& o);
  [[nodiscard]] GemStatus bind_object(Object& o, uint64_t bytes, uint64_t alignment, bool mappable);
  [[nodiscard]] GemStatus place(Object& o, uint64_t alignment, uint64_t pad, bool fence, bool mappable);
  [[nodiscard]] GemStatus take_fence(Object& o, List<uint32_t>& taken);
  uint64_t shrink_locked(uint64_t wanted_bytes);
  [[nodiscard]] GemStatus allocate_dma(driver::DmaBuffer& buffer, uint64_t bytes);
  bool evict_one(bool mappable);
  void destroy(Object& o);
  bool needs_bit17(const Object& o) const;
  uint64_t fence_bytes_for(const Object& o) const;
  void flush_cpu_writes(Object& o);
  template <typename F>
  void for_each_piece(const Object& o, uint64_t offset, uint64_t size, F&& f) const;
  void invalidate_range(Object& o, uint64_t offset, uint64_t size);
  void retire_fence_pins();

  IntelGen3Device& device_;
  allocators::IAllocator& allocator_;
  Chip chip_;
  Hive<Object> objects_;
  List<Object*> handles_;     // handle h is handles_[h - 1]; null when free
  List<FencePin> fence_pins_;
  Request requests_[kRequestsKept] = {};
  uint32_t request_count_ = 0;
  uint64_t clock_ = 0;
  uint32_t next_id_ = 0;
  bool reserved_low_ = false;
  kernel::Mutex mutex_;
};

}  // namespace hardware::intel_gen3
