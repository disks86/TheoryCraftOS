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

// The buffers of the render node (docs/Hardware/AMD/AmdgpuCore.md 17.1 GEM_CREATE, GEM_MMAP, GEM_USERPTR, GEM_VA, GEM_METADATA,
// GEM_OP, GEM_WAIT_IDLE, GEM_LIST_HANDLES; 9.1 the VA hole, 9.4 the PTE bits, 9.5 PRT, 9.10 the reserved VA; AmdgpuCore.Uapi.md for
// the structures and flags).
//
// AmdCoreGemDevice places buffers: VRAM in two first-fit spaces (the part the CPU reaches through the frame-buffer BAR and the part it
// does not), system memory ("GTT" and "CPU") in 2 MiB blocks of device-reachable memory (driver::DmaBuffer), GDS/GWS/OA from their
// per-device pools (one page of size per byte or resource), doorbell buffers from the doorbell BAR's user part. It hands out the fake
// mmap offsets (from 4 GiB) and keeps a buffer's memory after its last reference until its fences have signalled. VRAM is cleared
// before a buffer gets it and again when the buffer lets it go (through IAmdGemDevicePlatform, which the device bring-up backs
// with an SDMA fill), and data moves between placements through the same platform.
//
// AmdCoreGemFile is one open render-node file: its GEM handles (lowest free from 1), its VM mapping tree (non-overlapping ranges of
// GPU pages, each a range of one buffer or a PRT range without one) written into the file's AmdCoreVm, and the eight GEM ioctls on
// the kernel's copy of their argument. The page tables are written at once unless the caller asks for AMDGPU_VM_DELAY_UPDATE; a
// range taken out is cleared at the next update and the TLB flushed (IAmdGemFilePlatform::flush_tlb). The PTEs of a buffer come from
// its placement (VRAM: vram_base_offset plus the VRAM offset; system memory: the page's bus address with SYSTEM, and SNOOPED unless
// write-combined; doorbells: the BAR's bus address with SYSTEM) and the mapping's flags through user_pte_flags (9.4).
//
// The file is also the BO_LIST's view of the buffers (IAmdBoFile): get_bo()/put_bo() hold a buffer for a list or a submission.
//
// Sync objects (GEM_VA's input fences and its VM timeline output) come from IAmdSyncObjects, the system's sync-object layer; without
// one every handle is unknown (ENOENT), as for a file that has created none.
//
// Eviction (the reference's TTM eviction, which the document leaves to the memory manager): when VRAM or GTT has no room for a
// placement, the device moves the least recently validated buffers of the same pool out of the way, VRAM to GTT (else system memory)
// and GTT to system memory, after their fences; a DISCARDABLE buffer leaving VRAM loses its memory and contents instead. A buffer is
// never evicted while it is pinned (AmdCoreGemFile::pin), held by a submission between its validation and the fences that protect it
// (AmdCoreGemFile::validate with `hold`), over user memory, VM_ALWAYS_VALID (it has no per-submission fences), or the one being
// placed. The victim's owner file is locked (try-lock only, so two evicting files never wait for each other) while it moves, and
// its mappings are rewritten for the new placement (or left without entries) before the lock is let go, so its VM never points at
// memory that was given to another buffer. An evicted buffer goes back to its preferred domain at its next validation when there is
// room, without evicting anything for it.
//
// Locking: each file has a kernel::Mutex for its handles and VM; the device has one for its spaces and lists. A file's lock is taken
// before the device's, never the other way round, except the eviction's try-lock of a victim's file under the device's lock, which
// never waits. Platform calls are made without the device's lock held.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBoList.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFence.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVm.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::amd_core {

namespace gem {
inline constexpr uint64_t kPage = 4096;
// AMDGPU_GEM_CREATE_SETTABLE_MASK: the flags GEM_CREATE accepts and GEM_LIST_HANDLES reports.
inline constexpr uint64_t kSettableMask = 0x1F6CF;
static_assert(kSettableMask == (uapi::drm::kAmdgpuGemCreateCpuAccessRequired | uapi::drm::kAmdgpuGemCreateNoCpuAccess |
                                uapi::drm::kAmdgpuGemCreateCpuGttUswc | uapi::drm::kAmdgpuGemCreateVramCleared |
                                uapi::drm::kAmdgpuGemCreateVmAlwaysValid | uapi::drm::kAmdgpuGemCreateExplicitSync |
                                uapi::drm::kAmdgpuGemCreateVramWipeOnRelease | uapi::drm::kAmdgpuGemCreateEncrypted |
                                uapi::drm::kAmdgpuGemCreateGfx12Dcc | uapi::drm::kAmdgpuGemCreateDiscardable |
                                uapi::drm::kAmdgpuGemCreateCoherent | uapi::drm::kAmdgpuGemCreateUncached |
                                uapi::drm::kAmdgpuGemCreateExtCoherent));
// 9.10: the null-pointer area at the bottom, and the trap, seq64 and CSA areas at the top of each VM.
inline constexpr uint64_t kVaReservedBottom = 64 * kKiB;
inline constexpr uint64_t kVaReservedTop = 64 * kKiB + 2 * kMiB + 2 * kMiB;
// The DRM fake-offset space of mmap: from 4 GiB, 0xFFFFF * 256 pages.
inline constexpr uint64_t kMmapOffsetStart = uint64_t{1} << 32;
inline constexpr uint64_t kMmapOffsetBytes = uint64_t{0xFFFFF} * 256 * kPage;
// System memory of a buffer is taken in blocks of this size (the last one smaller).
inline constexpr uint64_t kSystemBlock = 2 * kMiB;
// The GEM_VA flags of a mapping of a buffer, and of a PRT range.
inline constexpr uint32_t kVaValidFlags = uapi::drm::kAmdgpuVmDelayUpdate | uapi::drm::kAmdgpuVmPageReadable |
                                          uapi::drm::kAmdgpuVmPageWriteable | uapi::drm::kAmdgpuVmPageExecutable |
                                          uapi::drm::kAmdgpuVmMtypeMask | uapi::drm::kAmdgpuVmPageNoalloc;
inline constexpr uint32_t kVaPrtFlags = uapi::drm::kAmdgpuVmDelayUpdate | uapi::drm::kAmdgpuVmPagePrt;
inline constexpr uint32_t kUserptrFlags = uapi::drm::kAmdgpuGemUserptrReadonly | uapi::drm::kAmdgpuGemUserptrAnononly |
                                          uapi::drm::kAmdgpuGemUserptrValidate | uapi::drm::kAmdgpuGemUserptrRegister;
inline constexpr uint32_t kMetadataBytes = 256;
}  // namespace gem

// Whether a domain mask may be asked for: any mix of CPU, GTT and VRAM, or exactly one of the special domains alone.
bool gem_domains_valid(uint32_t domains);

// A first-fit allocator of ranges with no fixed limit on their number: free ranges sorted by start in a List. Alignment may be any
// non-zero value (a multiple of it, not only a power of two). release() never needs memory: allocate() keeps room in the list for
// every split the live ranges can cause. Not locked: its owner serializes.
class AmdCoreRangeSpace {
 public:
  explicit AmdCoreRangeSpace(allocators::IAllocator& allocator) : free_(allocator) {}
  // Everything forgotten; [start, start + bytes) free (bytes 0: an empty space). False when memory ran out or the range wraps.
  [[nodiscard]] bool reset(uint64_t start, uint64_t bytes);
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment);
  // Gives [start, start + bytes) back; false (and nothing changes) when any of it is free already or outside the space.
  [[nodiscard]] bool release(uint64_t start, uint64_t bytes);
  uint64_t free_bytes() const;
  uint64_t size() const { return size_; }
  uint32_t live() const { return live_; }

 private:
  struct Range {
    uint64_t start = 0, bytes = 0;
  };
  List<Range> free_;
  uint64_t start_ = 0, size_ = 0;
  uint32_t live_ = 0;
};

enum class GemPlace : uint8_t { kNone, kCpu, kGtt, kVram, kGds, kGws, kOa, kDoorbell, kUserptr };
// The domain bit of a placement (kUserptr is GTT; kNone 0).
uint32_t gem_place_domain(GemPlace place);

// A contiguous piece of a buffer's memory: a VRAM offset, a bus address of system memory, or a doorbell BAR offset.
struct GemSegment {
  uint64_t address = 0;
  uint64_t bytes = 0;
  GemPlace place = GemPlace::kNone;
};

// Where a buffer's memory is now.
struct AmdGemPlacement {
  explicit AmdGemPlacement(allocators::IAllocator& allocator) : blocks(allocator), pages(allocator) {}
  GemPlace place = GemPlace::kNone;
  uint64_t offset = 0;             // kVram/kDoorbell: byte offset; kGds/kGws/kOa: units
  uint64_t bytes = 0;              // what was taken from the space (VRAM: the whole range, GDS/GWS/OA: units)
  bool visible = false;            // kVram: inside the CPU-visible part
  List<driver::DmaBuffer> blocks;  // kCpu, kGtt
  List<uint64_t> pages;            // kUserptr: the pinned pages' bus addresses
};

// The memory of [offset, offset + bytes) of a buffer of `size` bytes placed at `placement`, as segments in buffer order (user pages
// next to each other in memory make one segment). False when memory ran out or the range is not inside.
[[nodiscard]] bool gem_segments(const AmdGemPlacement& placement, uint64_t size, uint64_t offset, uint64_t bytes, List<GemSegment>& out);

struct AmdGemDeviceConfig {
  GmcGeneration generation = GmcGeneration::kUnknown;
  IpVersion gc;
  uint32_t family = 0;                // AMDGPU_FAMILY_* (the tiling check of SET_METADATA)
  AddressingProfile profile;
  uint64_t max_pfn = 0;               // the per-process VM size in 4 KiB pages (PageTableGeometry::max_pfn)
  Gc12_1Policy gc12_1;
  bool tmz = false;                   // TMZ is on (9.10): ENCRYPTED may be asked for
  bool uswc = true;                   // write-combined CPU mappings of system memory work (else USWC is dropped)
  uint64_t vram_start = 0, vram_bytes = 0;   // the VRAM user buffers may take (offsets)
  uint64_t visible_vram_bytes = 0;    // VRAM offsets below this are reached through the frame-buffer BAR
  uint64_t vram_base_offset = 0;      // the PTE address of VRAM offset 0 (MC_VM_FB_OFFSET << 24)
  uint64_t fb_bar_bus = 0;            // the CPU's bus address of VRAM offset 0 through BAR 0
  uint64_t gtt_bytes = 0;             // the GTT size (the limit of a buffer that may live in system memory)
  uint64_t gds_bytes = 0, gws_count = 0, oa_count = 0;
  uint64_t doorbell_bus = 0;          // the doorbell BAR's bus address
  uint64_t doorbell_start = 0, doorbell_bytes = 0;   // the part of it user doorbell buffers take
};

class IAmdGemDevicePlatform {
 public:
  // Writes zeros over every segment (VRAM through the SDMA or the BAR). 0 or a negative errno.
  [[nodiscard]] virtual int clear(ArrayView<const GemSegment> segments) = 0;
  // Copies `bytes` from the segments of one placement to those of another (both cover at least `bytes`). 0 or a negative errno.
  [[nodiscard]] virtual int copy(ArrayView<const GemSegment> from, ArrayView<const GemSegment> to, uint64_t bytes) = 0;
  // Every CPU mapping of the fake offset range is taken down (the next access faults in the new placement).
  virtual void unmap_cpu(uint64_t mmap_offset, uint64_t bytes) = 0;

 protected:
  constexpr IAmdGemDevicePlatform() = default;
  ~IAmdGemDevicePlatform() = default;
};

class AmdCoreGemDevice;
class AmdCoreGemFile;
class IAmdGemFilePlatform;

class AmdCoreGemObject {
 public:
  AmdCoreGemObject(AmdCoreGemDevice& device, allocators::IAllocator& allocator);
  ~AmdCoreGemObject();
  AmdCoreGemObject(const AmdCoreGemObject&) = delete;
  AmdCoreGemObject& operator=(const AmdCoreGemObject&) = delete;

  uint64_t size() const { return size_; }
  uint64_t alignment() const { return alignment_; }
  uint32_t preferred_domains() const { return preferred_; }
  uint32_t allowed_domains() const { return allowed_; }
  uint64_t flags() const { return flags_; }
  GemPlace place() const { return placement_.place; }
  bool userptr() const { return userptr_; }
  uint64_t userptr_address() const { return userptr_address_; }
  bool readonly() const { return userptr_ && (userptr_flags_ & uapi::drm::kAmdgpuGemUserptrReadonly) != 0; }
  // Pinned (never evicted), moved out by an eviction and not back yet, and the LRU stamp of its last validation (read under the
  // device's lock for exact values; tests read them when nothing else runs).
  bool pinned() const;
  bool evicted() const;
  bool held() const;   // by a submission (AmdCoreGemFile::validate with `hold`)
  uint64_t lru() const;
  uint64_t mmap_offset() const { return mmap_offset_; }
  uint64_t tiling_flags() const { return tiling_flags_; }
  uint32_t generation() const { return generation_; }
  const void* owner() const { return owner_; }
  const AmdGemPlacement& placement() const { return placement_; }
  AmdCoreReservation& reservation() { return reservation_; }
  // The memory of [offset, offset + bytes) as segments (in buffer order). False when memory ran out or the range is not inside.
  [[nodiscard]] bool segments(uint64_t offset, uint64_t bytes, List<GemSegment>& out) const;

 private:
  friend class AmdCoreGemDevice;
  friend class AmdCoreGemFile;
  AmdCoreGemDevice& device_;
  uint64_t size_ = 0, alignment_ = 0, placement_alignment_ = 0;
  uint32_t preferred_ = 0, allowed_ = 0;
  uint64_t flags_ = 0;
  AmdGemPlacement placement_;
  uint64_t mmap_offset_ = 0;
  bool userptr_ = false;
  uint64_t userptr_address_ = 0;
  uint32_t userptr_flags_ = 0;
  uint64_t tiling_flags_ = 0;
  ByteBuffer metadata_;
  uint64_t metadata_flags_ = 0;
  uint32_t generation_ = 1;           // goes up at every move
  const void* owner_ = nullptr;       // the file whose VM may map it (ALWAYS_VALID, user pointers, every buffer of a file)
  IAmdGemFilePlatform* pinner_ = nullptr;   // who pinned the user pages (and unpins them)
  AmdCoreReservation reservation_;
  // Under the device's lock. `pins_` and `holds_` only go up under the owner file's lock too, so an evictor holding that lock sees
  // no new ones appear.
  uint64_t lru_ = 0;
  uint32_t pins_ = 0, holds_ = 0;
  bool evicted_ = false;
};
using AmdGemRef = SharedPointer<AmdCoreGemObject>;

class AmdCoreGemDevice {
 public:
  AmdCoreGemDevice(allocators::IAllocator& allocator, IAmdGemDevicePlatform& platform, driver::ITimeSource& time,
                   const AmdGemDeviceConfig& config);
  ~AmdCoreGemDevice();
  AmdCoreGemDevice(const AmdCoreGemDevice&) = delete;
  AmdCoreGemDevice& operator=(const AmdCoreGemDevice&) = delete;

  // Sets the spaces up from the configuration. False when memory ran out or a range in it is bad.
  [[nodiscard]] bool initialize();
  const AmdGemDeviceConfig& config() const { return config_; }
  driver::ITimeSource& time() { return time_; }
  allocators::IAllocator& allocator() { return allocator_; }
  IAmdGemDevicePlatform& platform() { return platform_; }

  struct CreateRequest {
    uint64_t bytes = 0, alignment = 0;
    uint32_t domains = 0;
    uint64_t flags = 0;
    const void* owner = nullptr;
  };
  // A buffer placed in one of the domains (amdgpu_bo_create): size and alignment rounded per domain, the size checked against the
  // domain's total (ENOMEM), VRAM cleared, a fake mmap offset. 0, kEnomem or the platform's error.
  [[nodiscard]] int create(const CreateRequest& request, AmdGemRef* out);
  // A buffer over user memory (GEM_USERPTR): GTT only, no pages until pinned.
  [[nodiscard]] int create_userptr(uint64_t address, uint64_t bytes, uint32_t userptr_flags, const void* owner, AmdGemRef* out);
  // Moves `object` into a placement of `domains` (VRAM: `visible_only` restricts it to the CPU-visible part), after its fences, with
  // its data copied and its CPU mappings taken down. A buffer already in such a placement stays. `locked`: the file whose lock the
  // caller holds (null: none); with `evict`, other buffers are evicted when the pool is full. 0, kEnomem, kEperm (user memory) or
  // the platform's error; on error the buffer is where it was.
  [[nodiscard]] int move(AmdCoreGemObject& object, uint32_t domains, bool visible_only = false, AmdCoreGemFile* locked = nullptr,
                         bool evict = true);
  // A submission is done with a buffer it held (AmdCoreGemFile::validate with `hold`).
  void unhold(AmdCoreGemObject& object);
  // The buffer whose fake mmap range holds all of [offset, offset + bytes), for comparing with a file's handles only (null if
  // none); `start` gets the buffer's first offset.
  const void* find_mmap(uint64_t offset, uint64_t bytes, uint64_t* start) const;
  // Frees the memory of released buffers whose fences have signalled. Called by create() and by the owner's fence work.
  void reap();
  uint32_t retired() const;
  uint64_t vram_free() const;
  uint64_t visible_vram_free() const;
  uint64_t gtt_used() const;
  uint64_t cpu_used() const;
  // Since the device was set up (INFO NUM_EVICTIONS, NUM_BYTES_MOVED, NUM_VRAM_CPU_PAGE_FAULTS): buffers evicted, bytes copied
  // between placements, and CPU accesses that had to move a buffer out of invisible VRAM.
  uint64_t evictions() const;
  uint64_t bytes_moved() const;
  uint64_t vram_cpu_page_faults() const;

 private:
  friend class AmdCoreGemObject;
  friend class AmdCoreGemFile;
  // Who may be evicted for a placement: `locked` is the file whose lock the caller holds, `self` the buffer being placed.
  struct EvictScope {
    AmdCoreGemFile* locked = nullptr;
    const AmdCoreGemObject* self = nullptr;
  };
  int place_try_locked(uint32_t domains, uint64_t bytes, uint64_t alignment, uint64_t flags, bool visible_only, AmdGemPlacement& out);
  // Evicts the least recently used buffer that may go and lies in `place` (kVram with `visible_only`: in the visible part). True
  // when one went (its memory is free now).
  bool evict_one(GemPlace place, bool visible_only, const EvictScope& scope);
  int move_impl(AmdCoreGemObject& object, uint32_t domains, bool visible_only, const EvictScope* evict);
  // A DISCARDABLE buffer's memory taken away after its fences (contents lost; placed again when next validated).
  int discard(AmdCoreGemObject& object);
  void touch_locked(AmdCoreGemObject& object) { object.lru_ = ++lru_clock_; }
  void attach(AmdCoreGemFile& file);
  void detach(AmdCoreGemFile& file);
  struct Retired {
    explicit Retired(allocators::IAllocator& allocator) : placement(allocator), fences(allocator) {}
    AmdGemPlacement placement;
    List<AmdFenceRef> fences;
    IAmdGemFilePlatform* pinner = nullptr;
    bool readonly = false, wipe = false;
    uint64_t size = 0;
  };
  int place_locked(GemPlace place, uint64_t bytes, uint64_t alignment, bool visible_only, bool prefer_invisible,
                   AmdGemPlacement& out);
  int place_any(uint32_t domains, uint64_t bytes, uint64_t alignment, uint64_t flags, bool visible_only, AmdGemPlacement& out,
                const EvictScope* evict);
  void free_locked(AmdGemPlacement& placement);
  int clear_vram(const AmdGemPlacement& placement, uint64_t bytes);
  void release_object(AmdCoreGemObject& object);
  void forget_mmap_locked(uint64_t offset);

  allocators::IAllocator& allocator_;
  IAmdGemDevicePlatform& platform_;
  driver::ITimeSource& time_;
  AmdGemDeviceConfig config_;
  mutable kernel::Mutex lock_;
  AmdCoreRangeSpace visible_, invisible_, gds_, gws_, oa_, doorbells_, mmap_;
  struct MmapEntry {
    uint64_t offset = 0;
    AmdCoreGemObject* object = nullptr;   // not a reference: the object's destructor removes the entry first
  };
  List<MmapEntry> mmaps_;                 // sorted by offset
  Hive<Retired> retired_;
  uint64_t gtt_used_ = 0, cpu_used_ = 0;
  uint64_t lru_clock_ = 0, evictions_ = 0, bytes_moved_ = 0, vram_cpu_page_faults_ = 0;
  AmdCoreGemFile* files_ = nullptr;       // the open files (intrusive list through AmdCoreGemFile::next_file_)
};

// The system's sync objects as GEM_VA (and later CS) needs them. Absent: every handle is unknown.
class IAmdSyncObjects {
 public:
  // The fence of `handle` at `point` (0: its current fence). kEnoent for an unknown handle, kEinval when it has no fence.
  [[nodiscard]] virtual int find_fence(uint32_t handle, uint64_t point, AmdFenceRef* out) = 0;
  // The same with DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT (USERQ_WAIT): a handle or point without a fence yet is waited for, up to
  // 5 seconds, until one is attached (a point that has already signalled and was dropped gives a signalled fence). 0, kEnoent for
  // an unknown handle, -62 (ETIME) when none came in time, or -512 (ERESTARTSYS) when the caller was interrupted.
  [[nodiscard]] virtual int find_fence_for_submit(uint32_t handle, uint64_t point, AmdFenceRef* out) = 0;
  [[nodiscard]] virtual bool exists(uint32_t handle) = 0;
  // Point 0 replaces the object's fence; another point is added to its timeline. 0 or a negative errno.
  [[nodiscard]] virtual int signal(uint32_t handle, uint64_t point, const AmdFenceRef& fence) = 0;

 protected:
  constexpr IAmdSyncObjects() = default;
  ~IAmdSyncObjects() = default;
};

// The calling process and the file's VM as the GEM ioctls need them.
class IAmdGemFilePlatform {
 public:
  [[nodiscard]] virtual bool copy_from_user(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool copy_to_user(uint64_t address, ConstByteView in) = 0;
  // access_ok: the range lies inside the process's user address space.
  [[nodiscard]] virtual bool user_range_ok(uint64_t address, uint64_t bytes) = 0;
  // Pins the pages of [address, address + bytes) and gives their bus addresses (one per 4 KiB page). `anon_only`: refuse
  // file-backed memory (kEperm). 0, kEfault (not mapped, or not writable when `writable`), kEperm or kEnomem.
  [[nodiscard]] virtual int pin_user_pages(uint64_t address, uint64_t bytes, bool writable, bool anon_only, List<uint64_t>& pages) = 0;
  virtual void unpin_user_pages(ArrayView<const uint64_t> pages, bool dirty) = 0;
  // The GPU's TLBs of the file's VM are flushed (9.7, by PASID). Called after page-table entries were taken out or changed.
  virtual void flush_tlb() = 0;
  // GC 9.4.x: the MTYPE of a mapping by locality (the Vega family document); absent when no family unit decides it.
  virtual Optional<Mtype> resolve_gc9_4_mtype(const AmdCoreGemObject* object, Mtype requested) = 0;
  // The system's sync objects of this file, or null.
  virtual IAmdSyncObjects* sync_objects() = 0;
  // The render node's user queues of this file stop while one of its buffers is evicted, and start again afterwards
  // (AmdCoreUserqManager::suspend/resume of the file's manager; a file without user queues answers 0). Called with the file's lock
  // held, never the device's. 0, or the error that keeps the buffer where it is (another one is evicted instead).
  [[nodiscard]] virtual int suspend_user_queues() = 0;
  virtual void resume_user_queues() = 0;

 protected:
  constexpr IAmdGemFilePlatform() = default;
  ~IAmdGemFilePlatform() = default;
};

// One mapping of the file's VM (GEM_OP GET_MAPPING_INFO reports these).
struct AmdGemMapping {
  uint64_t start = 0, last = 0;   // folded GPU page numbers, inclusive
  uint64_t offset = 0;            // bytes into the buffer
  uint32_t flags = 0;             // AMDGPU_VM_PAGE_* and the MTYPE
  AmdGemRef bo;                   // null: a PRT range
  uint32_t written = 0;           // the buffer generation its entries were written for (0: not written)
};

class AmdCoreGemFile final : public IAmdBoFile {
 public:
  AmdCoreGemFile(AmdCoreGemDevice& device, IAmdGemFilePlatform& platform, AmdCoreVm& vm);
  ~AmdCoreGemFile();
  AmdCoreGemFile(const AmdCoreGemFile&) = delete;
  AmdCoreGemFile& operator=(const AmdCoreGemFile&) = delete;

  // The ioctls on the kernel's copy of the argument (the plan of drm_ioctl_plan()). 0 or a negative errno.
  [[nodiscard]] int gem_create(ByteView args);
  [[nodiscard]] int gem_mmap(ByteView args);
  [[nodiscard]] int gem_userptr(ByteView args);
  [[nodiscard]] int gem_va(ByteView args);
  [[nodiscard]] int gem_metadata(ByteView args);
  [[nodiscard]] int gem_op(ByteView args);
  [[nodiscard]] int gem_wait_idle(ByteView args);
  [[nodiscard]] int gem_list_handles(ByteView args);
  // GEM_CLOSE (DRM core): the handle goes, and with the buffer's last handle in this file its mappings.
  [[nodiscard]] int close_handle(uint32_t handle);

  // The buffer of a handle (null: ENOENT).
  AmdGemRef lookup(uint32_t handle) const;
  uint32_t handle_count() const;
  // Writes every mapping not written yet and clears the ranges taken out (what a submission does before it runs). 0 or kEnomem /
  // the pin error of a user-memory buffer; mappings that could not be written stay pending.
  [[nodiscard]] int commit();
  // Makes `object` reachable for the GPU in an allowed domain (a moved or unpinned buffer) and rewrites its mappings. `hold`: the
  // buffer is not evicted until AmdCoreGemDevice::unhold (a submission holds its buffers until their fences are added).
  [[nodiscard]] int validate(AmdCoreGemObject& object, bool hold = false);
  // Pins a buffer of this file into `domains` (moved there first, evicting others if needed): it is never evicted or moved by a
  // validation until unpinned. Pins nest. kEperm for user memory, kEinval for no domain or a buffer of another file, or a move error.
  [[nodiscard]] int pin(AmdCoreGemObject& object, uint32_t domains);
  // kEinval when the buffer is not pinned.
  [[nodiscard]] int unpin(AmdCoreGemObject& object);
  // mmap of `bytes` at fake offset `offset` through this file: the buffer (the mapping holds it) and the byte offset into it where
  // the mapping starts. kEinval for no buffer holding the whole range, kEacces for a buffer this file has no handle of, kEperm for user memory or NO_CPU_ACCESS.
  [[nodiscard]] int mmap(uint64_t offset, uint64_t bytes, AmdGemRef* out, uint64_t* object_offset);
  // A CPU access to page `page_offset` of a buffer mapped by mmap(): the buffer is moved where the CPU reaches it when it is not
  // (invisible VRAM: visible VRAM, else GTT; no memory yet: its domains), and its mappings rewritten. The CPU's bus address of the
  // page, and whether it is write-combined (VRAM, USWC system memory) or uncached (doorbells). kEacces for a buffer of another
  // file, kEperm for user memory or NO_CPU_ACCESS, kEinval outside the buffer, or a move error.
  struct CpuPage {
    uint64_t bus = 0;
    bool write_combined = false;
    bool uncached = false;
  };
  [[nodiscard]] int cpu_fault(AmdCoreGemObject& object, uint64_t page_offset, CpuPage* out);

  // CS: whether [va, va + bytes) (a canonical address; folded across the VA hole) lies inside one mapping of a buffer (not a PRT
  // range). `bytes` 0 checks the page of `va` only.
  bool range_mapped(uint64_t va, uint64_t bytes) const;
  // Goes up whenever page-table entries of the file's VM were changed (each TLB flush): a VMID flushed at an older value is stale.
  uint64_t tlb_seq() const { return __atomic_load_n(&tlb_seq_, __ATOMIC_ACQUIRE); }
  AmdCoreVm& vm() { return vm_; }
  AmdCoreGemDevice& device() { return device_; }
  // A snapshot of the mappings (tests and GET_MAPPING_INFO).
  [[nodiscard]] bool mappings(List<AmdGemMapping>& out) const;
  uint32_t pending_frees() const;

  // IAmdBoFile (BO_LIST, CS).
  bool copy_from_user(uint64_t address, ByteView out) override;
  Optional<AmdBoRef> get_bo(uint32_t handle) override;
  void put_bo(uint64_t bo) override;
  // The buffer of a get_bo() value (null when not held).
  AmdGemRef held(uint64_t bo) const;

 private:
  friend class AmdCoreGemDevice;   // eviction: the victim file's lock, references and mappings, and the list of files
  struct Freed {
    uint64_t start = 0, last = 0;
  };
  struct Held {
    AmdGemRef object;
    uint32_t count = 0;
  };
  int add_handle_locked(const AmdGemRef& object, uint32_t* handle);
  AmdGemRef lookup_locked(uint32_t handle) const;
  int verify_locked(const AmdCoreGemObject* object, uint64_t va, uint64_t offset, uint64_t size) const;
  int clear_range_locked(uint64_t start, uint64_t last);
  uint64_t find_index_locked(uint64_t page) const;
  int write_mapping_locked(AmdGemMapping& mapping, bool* changed);
  // Clears the freed ranges, then writes the pending mappings: all of them (`all`), or those of `only` (null: the PRT ranges), or
  // none (`write` false). The TLB is flushed when anything changed. 0 or the first error (mappings that failed stay pending).
  int update_locked(bool write, bool all, const AmdCoreGemObject* only);
  bool has_handle_locked(const AmdCoreGemObject* object) const;
  // A reference to `object` from this file's handles, mappings or held buffers (null when the file has none).
  AmdGemRef find_ref_locked(const AmdCoreGemObject* object) const;
  int validate_locked(AmdCoreGemObject& object);
  void drop_mappings_locked(const AmdCoreGemObject* object);
  int pte_flags_locked(const AmdGemMapping& mapping, uint64_t* flags);

  AmdCoreGemDevice& device_;
  IAmdGemFilePlatform& platform_;
  AmdCoreVm& vm_;
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex lock_;
  List<AmdGemRef> handles_;        // handle h at index h - 1; null for a free handle
  uint32_t free_hint_ = 1;
  List<AmdGemMapping> mappings_;   // sorted by start, not overlapping
  List<Freed> freed_;              // ranges taken out whose entries are not cleared yet
  Hive<Held> held_;
  uint64_t tlb_seq_ = 1;
  AmdCoreGemFile* next_file_ = nullptr;   // the device's list of files (under the device's lock)
};

}  // namespace hardware::amd_core
