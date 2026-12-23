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

// i915 GEM buffer objects (docs/Hardware/Intel/MemoryAndSubmission.md 17.1, IoctlSemantics 1.3 to 1.11): GEM_CREATE and GEM_CREATE_EXT
// with the memory-region, protected-content and PAT extensions, GEM_MMAP, GEM_MMAP_GTT and GEM_MMAP_OFFSET with the fake-offset space the
// DRM file's mmap() resolves, GEM_PREAD / GEM_PWRITE, GEM_SET_DOMAIN with the CPU / GTT / WC domain tracking, GEM_SET_TILING /
// GEM_GET_TILING with the stride rules and swizzle reporting, GEM_SET_CACHING / GEM_GET_CACHING, GEM_MADVISE with purging,
// GEM_USERPTR, GEM_BUSY, GEM_WAIT and GEM_GET_APERTURE; and the generic DRM handle calls (GEM_CLOSE, adding a handle for flink / PRIME)
// the DRM layer forwards.
//
// Model:
//  - IntelMemI915Gem is the device's object manager: the objects of every file (shared through SharedPointer: handles in several
//    files, the execbuffer path, display), the mmap offset space and the shrinker. One mutex guards every object's state; it is never
//    held while waiting for a fence or while user memory is accessed through a pread / pwrite copy.
//  - IntelMemI915GemFile is one open DRM file's handle table (handles from 1, the lowest free one reused, as the DRM core's idr does).
//  - The backing storage is the backend's (IIntelMemI915GemBackend: the kernel's page allocator and shmem-like files, local memory, user
//    pages); this class keeps the rules: placements, sizes, page lifetime (pages are taken at first use and kept until purged or the
//    object is freed), madvise and purging, domains and the cache flushes they imply, tiling, cache levels and coherency, and the
//    implicit-synchronisation fences each object carries (its reservation: the fences of the requests that read or write it).
//  - Request fences are added by the execbuffer path (add_fence); GEM_BUSY, GEM_WAIT, SET_DOMAIN, SET_CACHING and PREAD / PWRITE wait
//    for them through IIntelMemFenceWaiter.
//  - Lifetime: the IntelMemI915Gem outlives every file and every reference to its objects (the DRM device is torn down last).
//  - Locks: a file's mutex may be taken before the device's mutex, never the other way round; the last reference to an object is
//    dropped without the device's mutex (freeing it takes that mutex).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_mem {

// How an object is backed. Shmem: system memory of an integrated part (pages from a shmem-like file: struct pages, mappable by the
// CPU). Ttm: any object of a discrete part (system or local memory, managed with its own mmap offset). Userptr: the caller's anonymous
// memory (GEM_USERPTR). Imported: another driver's dma-buf. Userptr and imported objects are "proxies": they do not control their
// backing storage.
enum class I915ObjectKind : uint8_t { Shmem, Ttm, Userptr, Imported };
enum class I915CacheLevel : uint8_t { None, Llc, L3Llc, Wt };
enum class I915Madvise : uint8_t { WillNeed = 0, DontNeed = 1, Purged = 2 };
enum class I915MmapType : uint8_t { Gtt = 0, Wc = 1, Wb = 2, Uc = 3, Fixed = 4 };
inline constexpr uint32_t kI915MmapTypes = 5;

// The region ids the reference sizes its placement arrays with (system, four local, two stolen): the memory-regions extension accepts at
// most this many entries.
inline constexpr uint32_t kI915RegionIds = 7;
inline constexpr uint8_t kI915ImplicitSystem = 0xff;   // a placement in system memory on a part whose facts list no regions
inline constexpr uint32_t kI915GpuDomains = 0x3e;        // RENDER | SAMPLER | COMMAND | INSTRUCTION | VERTEX
inline constexpr uint64_t kI915MmapOffsetStartPage = 0x100000;              // DRM_FILE_PAGE_OFFSET_START (64-bit)
inline constexpr uint64_t kI915MmapOffsetPages = uint64_t{0xfffff} * 256;   // DRM_FILE_PAGE_OFFSET_SIZE
inline constexpr uint64_t kI915PageSize = 4096;

// Coherency of the CPU caches with GPU access for an object's cache level (cache_coherent): reads, writes.
inline constexpr uint8_t kI915CoherentForRead = 1, kI915CoherentForWrite = 2;

// What the family unit knows about the device beyond I915DeviceFacts.
struct I915GemConfig {
  bool has_snoop = false;          // the GPU can snoop CPU caches (I915_CACHING_CACHED without LLC)
  bool cpu_pat = true;             // the CPU has PAT (WC and UC mappings)
  bool has_aperture = false;       // a mappable aperture (BAR 2): GTT mappings
  bool pxp_available = false;      // protected content (the PXP unit is up)
  SwizzleModes swizzle;            // detect_swizzle's result (9.4)
  uint32_t lmem_min_page = 4096;   // the minimum page of local memory: 64 KiB on parts that need it
};

// The highest PAT index user space may give GEM_CREATE_EXT's set-PAT extension (12.70 to 12.74: entries 0 to 4 of 9.5).
uint32_t i915_max_pat_index(const IntelMemDevice& device);
// The bit-17 / unknown swizzle quirk (9.4): tiled objects' pages must stay where they are.
bool i915_swizzle_quirk(const SwizzleModes& swizzle);

class IntelMemI915Gem;

class IntelMemI915Object {
 public:
  static constexpr uint32_t kMaxPlacements = kI915RegionIds;

  IntelMemI915Object(IntelMemI915Gem& gem, allocators::IAllocator& allocator);
  ~IntelMemI915Object();
  IntelMemI915Object(const IntelMemI915Object&) = delete;
  IntelMemI915Object& operator=(const IntelMemI915Object&) = delete;

  // Fixed at creation.
  uint64_t id = 0;                 // device-wide, never reused
  uint64_t size = 0;               // bytes, a multiple of the largest minimum page of its placements
  I915ObjectKind kind = I915ObjectKind::Shmem;
  uint8_t placements[kMaxPlacements] = {};   // indices into I915DeviceFacts::regions (or kI915ImplicitSystem), in preference order
  uint8_t placement_count = 0;
  bool gpu_only = false;           // may be placed outside the CPU-visible part of local memory (I915_BO_ALLOC_GPU_ONLY)
  bool protected_content = false;
  bool pat_set_by_user = false;
  uint8_t pat_index = 0;           // with pat_set_by_user
  bool read_only = false;          // a read-only userptr
  uint64_t user_address = 0;       // userptr: the first byte
  uint64_t backend_token = 0;      // the backend's handle on the storage

  // State (under the GEM device's mutex).
  I915CacheLevel cache_level = I915CacheLevel::None;
  uint8_t cache_coherent = 0;      // kI915CoherentFor*
  bool cache_dirty = false;        // CPU cache lines may hold data the GPU cannot see
  uint32_t read_domains = 0;       // I915_GEM_DOMAIN_*
  uint32_t write_domain = 0;
  Tiling tiling = Tiling::None;
  uint32_t stride = 0;
  I915Madvise madv = I915Madvise::WillNeed;
  bool has_pages = false;
  bool pages_dirty = false;        // written since the pages were taken: kept on put unless purged
  bool quirk_pinned = false;       // the swizzle quirk holds the pages (tiled, WILLNEED)
  uint32_t pages_pins = 0;         // users that need the pages to stay (bindings, display, the quirk)
  uint32_t framebuffer_refs = 0;   // used as a framebuffer: tiling cannot change

 private:
  friend class IntelMemI915Gem;
  friend class IntelMemI915GemFile;
  struct Activity {
    SharedPointer<IntelMemDmaFence> fence;
    bool write = false;
  };
  struct FileRef {
    const void* file = nullptr;
    uint32_t handles = 0;
    uint32_t handle = 0;     // one of them
  };
  struct MmapAllow {
    const void* file = nullptr;
    uint8_t type = 0;
  };
  IntelMemI915Gem& gem_;
  bool initialized_ = false;   // the backend set up its storage
  bool registered_ = false;    // in the device's object table
  List<Activity> fences_;
  List<FileRef> files_;                       // files holding handles to it (the object's own vma node allowance)
  uint64_t mmap_page_[kI915MmapTypes] = {};   // first page of each type's fake offset (0: none)
  List<MmapAllow> mmap_allowed_;              // files that asked for an offset (revoked when they close a handle)
};

// Told when an object is about to be freed (before its pages go), so that whoever bound it somewhere can drop that binding. Called
// without the GEM device's mutex; it may call back into IntelMemI915Gem (but not for this object's fences or handles).
//
// release_idle_bindings: the shrinker wants the pages of a DONTNEED object that bindings still pin. Every binding of it that no call is
// using and whose last request has finished is dropped; the return value is the number of page pins those bindings held, which the
// GEM device then gives up itself. Called with the GEM device's mutex held: it must not call back into IntelMemI915Gem.
class IIntelMemI915ObjectObserver {
 public:
  virtual void object_released(IntelMemI915Object& object) = 0;
  [[nodiscard]] virtual uint32_t release_idle_bindings(IntelMemI915Object& object) = 0;

 protected:
  ~IIntelMemI915ObjectObserver() = default;
};

// The storage, mapping and cache operations the object manager needs from the kernel. Every call is made with the GEM device's mutex
// held except read_object / write_object / map_shmem (which touch user memory and may fault) and user_range_ok / userptr_probe; none
// may call back into the GEM classes.
class IIntelMemI915GemBackend {
 public:
  // Sets up the storage of a new object (a shmem file, a TTM buffer, a userptr range): 0 with object.backend_token set, or E2BIG
  // (larger than the storage can describe), ENOMEM, ENOSPC.
  [[nodiscard]] virtual int32_t init_object(IntelMemI915Object& object) = 0;
  // The object is being freed (its pages were put first).
  virtual void release_object(IntelMemI915Object& object) = 0;
  // Brings in (allocates, swaps in, pins the user pages of) the object's pages: 0 or a negated errno (ENOMEM, EFAULT for a userptr
  // range that is no longer mapped, ENOSPC for local memory that is full).
  [[nodiscard]] virtual int32_t get_pages(IntelMemI915Object& object) = 0;
  // Gives the pages back. `discard`: their contents are dropped (purging, truncation); else they are kept (written to the shmem file).
  virtual void put_pages(IntelMemI915Object& object, bool discard) = 0;
  // Copies between the object's pages (which are present) and kernel memory.
  [[nodiscard]] virtual int32_t read_object(IntelMemI915Object& object, uint64_t offset, ByteView out) = 0;
  [[nodiscard]] virtual int32_t write_object(IntelMemI915Object& object, uint64_t offset, ConstByteView in) = 0;
  // Writes back and invalidates the CPU cache lines of the object's pages (clflush).
  virtual void clflush(IntelMemI915Object& object) = 0;
  // Makes CPU writes through the aperture visible (the posting read of 9.2) before the GTT write domain is left.
  virtual void flush_ggtt_writes() = 0;
  // The GGTT's size and the bytes not available to new bindings (reserved ranges plus pinned bindings).
  virtual void aperture(uint64_t* total, uint64_t* unavailable) = 0;
  // Tiling or cache level changed: the family unit revalidates the object's GGTT bindings and fence (9.4); 0 or the error that
  // preparing the fence gave (passed to user space).
  [[nodiscard]] virtual int32_t tiling_changed(IntelMemI915Object& object) = 0;
  [[nodiscard]] virtual int32_t cache_level_changed(IntelMemI915Object& object) = 0;
  // GEM_MMAP: maps `size` bytes of the object's shmem file from `offset` into the calling process (write-combined with `wc`); 0 with
  // the user address, or a negated errno.
  [[nodiscard]] virtual int32_t map_shmem(IntelMemI915Object& object, uint64_t offset, uint64_t size, bool wc, uint64_t* address) = 0;
  // GEM_USERPTR: the range lies in the user half of the caller's address space (access_ok).
  virtual bool user_range_ok(uint64_t address, uint64_t size) = 0;
  // GEM_USERPTR's PROBE: every page of the range is mapped by an ordinary mapping (no hole, no PFN or mixed map): 0 or EFAULT.
  [[nodiscard]] virtual int32_t userptr_probe(uint64_t address, uint64_t size) = 0;
  // The address spaces can map pages read-only (READ_ONLY userptr).
  virtual bool can_map_read_only() = 0;
  // The kernel tracks changes to user mappings (MMU notifiers), which userptr objects need.
  virtual bool has_mmu_notifier() = 0;

 protected:
  ~IIntelMemI915GemBackend() = default;
};

class IntelMemI915Gem {
 public:
  IntelMemI915Gem(const I915DeviceFacts& facts, const I915GemConfig& config, IIntelMemI915GemBackend& backend,
                  IIntelMemFenceWaiter& waiter, allocators::IAllocator& allocator);
  ~IntelMemI915Gem();
  IntelMemI915Gem(const IntelMemI915Gem&) = delete;
  IntelMemI915Gem& operator=(const IntelMemI915Gem&) = delete;

  const I915DeviceFacts& facts() const { return facts_; }
  const I915GemConfig& config() const { return config_; }
  bool discrete() const;

  // The execbuffer path: a request that reads (or writes) the object. Signalled fences are dropped first. False when out of memory.
  [[nodiscard]] bool add_fence(IntelMemI915Object& object, const SharedPointer<IntelMemDmaFence>& fence, bool write);
  // The fences of the object still pending (all, or only the writers): for waits outside this class.
  [[nodiscard]] bool pending_fences(IntelMemI915Object& object, bool all, List<SharedPointer<IntelMemDmaFence>>* out);
  // Room for `count` more add_fence calls that then cannot fail. False when out of memory.
  [[nodiscard]] bool reserve_fences(IntelMemI915Object& object, uint32_t count);
  // Waits for the object's fences: all, or only its writers. `timeout_ns` kForeverNs or a bound; 0 only looks. 0, ETIME, ERESTARTSYS.
  [[nodiscard]] int32_t wait_object(IntelMemI915Object& object, bool all, uint64_t timeout_ns);
  // Takes the object's pages if it has none: 0, EFAULT for an object that is not WILLNEED, or the backend's error.
  [[nodiscard]] int32_t pin_pages(IntelMemI915Object& object);
  void unpin_pages(IntelMemI915Object& object);
  // The same for an object known only by its id (a binding dropped while its object may be going away): nothing when it is gone.
  void unpin_pages_id(uint64_t id);

  // The execbuffer path (pages pinned by the caller).
  //   prepare_for_gpu: CPU writes the GPU cannot see are made visible (a GTT or WC write domain flushed; dirty CPU cache lines of an
  //     object that is not coherent for GPU reads written back). True when cache lines had to be written back (the call then does not
  //     honour the object's asynchronous flag).
  //   move_to_active: `fence` reads (or writes) the object: it joins the object's fences and the domains become the GPU's.
  //   read_kernel / write_kernel: copies between the pages and kernel memory (the command parser's copy, relocation values). A CPU
  //     write to an object not coherent for writes leaves its cache lines dirty (written back by prepare_for_gpu).
  [[nodiscard]] bool prepare_for_gpu(IntelMemI915Object& object);
  [[nodiscard]] bool move_to_active(IntelMemI915Object& object, const SharedPointer<IntelMemDmaFence>& fence, bool write);
  [[nodiscard]] int32_t read_kernel(IntelMemI915Object& object, uint64_t offset, ByteView out);
  [[nodiscard]] int32_t write_kernel(IntelMemI915Object& object, uint64_t offset, ConstByteView in);
  // The objects' observer (one; the execbuffer's address spaces). Set before any object is made.
  void set_observer(IIntelMemI915ObjectObserver* observer) { observer_ = observer; }
  bool can_map_read_only() { return backend_.can_map_read_only(); }
  // Display: the object is (no longer) scanned out.
  void set_framebuffer(IntelMemI915Object& object, bool used);
  // The shrinker: gives up the pages of every idle, unpinned DONTNEED object (purging it); idle bindings that pin such an object are
  // dropped first through the observer. Bytes freed.
  uint64_t shrink();
  uint64_t object_count();

  // PRIME import of another driver's dma-buf: an imported (proxy) object of `size` bytes on the backend's `token`, its CPU caches
  // coherent (the exporter's business). ENOMEM.
  [[nodiscard]] int32_t make_imported(uint64_t size, uint64_t token, SharedPointer<IntelMemI915Object>* out);
  // A kernel-owned object of `size` bytes (rounded up to pages) in system memory, with no handle: the command parser's shadow.
  // `read_only`: the GPU maps it read-only (the gen 9 shadow in the PPGTT). ENOMEM, the backend's error (ENOSPC), or EINVAL for size 0.
  [[nodiscard]] int32_t make_internal(uint64_t size, bool read_only, SharedPointer<IntelMemI915Object>* out);
  // A userptr object's user range changed (the MMU notifier): its pages are given back once the GPU is done with them, and taken again
  // (revalidated) at next use. 0 or ERESTARTSYS.
  [[nodiscard]] int32_t invalidate_userptr(IntelMemI915Object& object);

 private:
  friend class IntelMemI915Object;
  friend class IntelMemI915GemFile;
  struct MmapNode {
    uint64_t start_page = 0;
    uint64_t pages = 0;
    IntelMemI915Object* object = nullptr;   // removed before the object is freed
    uint8_t type = 0;
  };

  void object_destroyed(IntelMemI915Object& object);
  void set_cache_coherency(IntelMemI915Object& object, I915CacheLevel level);
  int32_t pin_pages_locked(IntelMemI915Object& object);
  void put_pages_locked(IntelMemI915Object& object, bool discard);
  void truncate_locked(IntelMemI915Object& object);
  void update_quirk_locked(IntelMemI915Object& object);
  void flush_write_domain_locked(IntelMemI915Object& object, uint32_t flush_domains);
  void clflush_locked(IntelMemI915Object& object, bool force);
  void prune_fences_locked(IntelMemI915Object& object);
  int32_t assign_mmap_locked(IntelMemI915Object& object, I915MmapType type, const void* file, uint64_t* offset);
  void remove_mmap_nodes_locked(IntelMemI915Object& object);
  void file_handle_added_locked(IntelMemI915Object& object, const void* file, uint32_t handle);
  // Returns true when the file still holds handles to the object but the one recorded was `handle` (the caller picks another).
  bool file_handle_removed_locked(IntelMemI915Object& object, const void* file, uint32_t handle);
  uint64_t find_node_locked(uint64_t page) const;   // index into nodes_ of the node containing `page`, or nodes_.count()

  const I915DeviceFacts& facts_;
  I915GemConfig config_;
  IIntelMemI915GemBackend& backend_;
  IIntelMemFenceWaiter& waiter_;
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  uint64_t next_id_ = 1;
  Dictionary<uint64_t, IntelMemI915Object*> objects_;
  List<MmapNode> nodes_;   // sorted by start_page, never overlapping
  IIntelMemI915ObjectObserver* observer_ = nullptr;
};

// An object's fences as the dma-buf reservation the dma-buf sync-file ioctls work on (an object this driver exported).
class IntelMemI915Reservation final : public IIntelMemReservation {
 public:
  IntelMemI915Reservation(IntelMemI915Gem& gem, IntelMemI915Object& object) : gem_(gem), object_(object) {}
  [[nodiscard]] bool pending_fences(bool all, List<SharedPointer<IntelMemDmaFence>>* out) override {
    return gem_.pending_fences(object_, all, out);
  }
  [[nodiscard]] bool reserve_fences(uint32_t count) override { return gem_.reserve_fences(object_, count); }
  [[nodiscard]] bool add_fence(const SharedPointer<IntelMemDmaFence>& fence, bool write) override {
    return gem_.add_fence(object_, fence, write);
  }

 private:
  IntelMemI915Gem& gem_;
  IntelMemI915Object& object_;
};

class IntelMemI915GemFile {
 public:
  IntelMemI915GemFile(IntelMemI915Gem& gem, allocators::IAllocator& allocator);
  ~IntelMemI915GemFile();   // closes every handle
  IntelMemI915GemFile(const IntelMemI915GemFile&) = delete;
  IntelMemI915GemFile& operator=(const IntelMemI915GemFile&) = delete;

  [[nodiscard]] int32_t create(uapi_i915::I915GemCreate* arg);
  [[nodiscard]] int32_t create_ext(uapi_i915::I915GemCreateExt* arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t mmap(uapi_i915::I915GemMmap* arg);
  [[nodiscard]] int32_t mmap_gtt(uapi_i915::I915GemMmapGtt* arg);
  [[nodiscard]] int32_t mmap_offset(uapi_i915::I915GemMmapOffset* arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t pread(const uapi_i915::I915GemPread& arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t pwrite(const uapi_i915::I915GemPwrite& arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t set_domain(const uapi_i915::I915GemSetDomain& arg);
  [[nodiscard]] int32_t set_tiling(uapi_i915::I915GemSetTiling* arg);
  [[nodiscard]] int32_t get_tiling(uapi_i915::I915GemGetTiling* arg);
  [[nodiscard]] int32_t set_caching(const uapi_i915::I915GemCaching& arg);
  [[nodiscard]] int32_t get_caching(uapi_i915::I915GemCaching* arg);
  [[nodiscard]] int32_t madvise(uapi_i915::I915GemMadvise* arg);
  [[nodiscard]] int32_t userptr(uapi_i915::I915GemUserptr* arg);
  [[nodiscard]] int32_t busy(uapi_i915::I915GemBusy* arg);
  [[nodiscard]] int32_t wait(uapi_i915::I915GemWait* arg);
  [[nodiscard]] int32_t get_aperture(uapi_i915::I915GemGetAperture* arg);

  // The DRM core's calls: GEM_CLOSE (ENOENT for an unknown handle), a new handle for an object (flink open, PRIME import: ENOMEM, or
  // ENOSPC when every handle is taken), and the object behind a handle (ENOENT).
  [[nodiscard]] int32_t close(uint32_t handle);
  [[nodiscard]] int32_t add_handle(const SharedPointer<IntelMemI915Object>& object, uint32_t* handle);
  [[nodiscard]] int32_t lookup(uint32_t handle, SharedPointer<IntelMemI915Object>* out);
  // The DRM file's mmap(): the object and mapping type behind the fake offset `offset` (bytes) for `size` bytes, and the byte offset
  // into the object where the mapping starts. EINVAL when no node covers the range (or the offset is not page aligned); EACCES when this
  // file was not given that offset (or, for FIXED, holds no handle to the object); EINVAL for a writable mapping of a read-only object.
  [[nodiscard]] int32_t mmap_lookup(uint64_t offset, uint64_t size, bool writable, SharedPointer<IntelMemI915Object>* out,
                                    I915MmapType* type, uint64_t* object_offset);
  uint32_t handle_count();

 private:
  struct CreateExt;
  int32_t create_object(uint64_t size, const uint8_t* placements, uint32_t count, bool gpu_only, bool protected_content, bool pat_set,
                        uint32_t pat_index, uint64_t* size_out, uint32_t* handle);
  int32_t create_extension(CreateExt& ext, uint32_t name, uint64_t address, IIntelMemUserMemory& user);
  int32_t assign_mmap_offset(uint32_t handle, I915MmapType type, uint64_t* offset);
  int32_t move_to_domain_locked(IntelMemI915Object& object, uint32_t read, uint32_t write);
  int32_t copy_user(IntelMemI915Object& object, uint64_t offset, uint64_t size, uint64_t user_address, IIntelMemUserMemory& user,
                    bool to_user);

  IntelMemI915Gem& gem_;
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  Dictionary<uint32_t, SharedPointer<IntelMemI915Object>> handles_;
  uint32_t lowest_free_ = 1;   // no handle below this one is free
};

}  // namespace hardware::intel_mem
