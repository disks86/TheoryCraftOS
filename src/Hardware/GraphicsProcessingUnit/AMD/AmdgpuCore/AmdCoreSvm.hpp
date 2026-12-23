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

// Shared virtual memory of one KFD process (docs/Hardware/AMD/AmdgpuCore.md 17.2.6, 9.12): the SVM ioctl (SET_ATTR and GET_ATTR over a
// page range of the CPU address space with (type, value) attributes), SET_XNACK_MODE, and the process's range list that the fault path
// of 9.12 (AmdCoreSvmRestore, through ISvmPlatform) looks pages up in.
//
// The ranges are a sorted flat list of non-overlapping page intervals. SET splits the ranges at the ends of the request and fills the
// gaps with new ranges of default attributes, then applies the attributes in their order to every range of the interval; PREFETCH_LOC
// migrates at once; without XNACK (or with GPU_ALWAYS_MAPPED) the GPUs that may access a range are mapped up front, and GPUs that lost
// access are unmapped. GET returns the intersection over the ranges in the interval. The migration, the page-table updates and the
// CPU-side checks are the memory manager's, reached through ISvmMemory.
//
// Locking: one kernel::Mutex guards the list for every call (ioctls and the fault path). ISvmMemory is called with it held, as the
// reference holds the process's SVM lock there, so an ISvmMemory must not call back into this object.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFaultPath.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

inline constexpr uint32_t kSvmMaxGpus = 64;            // the per-range access bitmaps
inline constexpr uint32_t kSvmMaxGranularity = 0x3F;
inline constexpr uint32_t kSvmDefaultFlags = 0x1u | 0x2u;   // HOST_ACCESS | COHERENT

struct SvmAttribute {
  uint32_t type = 0;
  uint32_t value = 0;
};

// One GPU of the process, in the process's GPU order (the index is the bit in the access bitmaps).
struct SvmProcessGpu {
  uint32_t gpu_id = 0;
  IpVersion gc;
  bool svm_supported = true;   // the SVM API works on it (device memory registered for migration, or an APU)
  bool noretry = true;         // retry faults off on this GPU (9.10)
};

// XNACK support per GPU (17.2.6). GFX 8 and older are not considered. GC 9.4.2, 9.4.3, 9.4.4 and 9.5.0 choose XNACK per process;
// GC 10.1.1 and later cannot (no shader preemption during page faults); other GC 9 parts only in the mode the boot-time retry setting
// gives.
bool svm_gpu_considered(IpVersion gc);
bool svm_gpu_allows_xnack(const SvmProcessGpu& gpu, bool enable);
// The process's initial mode: on only when every considered GPU allows it with its own retry setting.
bool svm_default_xnack(ArrayView<const SvmProcessGpu> gpus);

struct SvmRange {
  uint64_t id = 0;
  uint64_t first_page = 0, last_page = 0;
  uint32_t preferred = kSvmLocationUndefined;
  uint32_t prefetch = kSvmLocationUndefined;
  uint32_t actual = kSvmLocationSystem;
  uint32_t flags = kSvmDefaultFlags;
  uint64_t access = 0;            // ACCESS, by GPU index
  uint64_t access_in_place = 0;   // ACCESS_IN_PLACE, by GPU index
  uint64_t validated_us = 0;
  uint8_t granularity = kSvmDefaultGranularity;
  bool skip_recovery = false;
};

// The memory manager under the ranges. Every call returns 0 or a negative errno.
class ISvmMemory {
 public:
  // The CPU address space maps [first, last] (pages) completely with ordinary memory (no I/O or PFN mappings).
  virtual bool cpu_range_valid(uint64_t first_page, uint64_t last_page) = 0;
  // Moves the pages to `location` (a gpu_id's VRAM, or kSvmLocationSystem).
  [[nodiscard]] virtual int migrate(uint64_t range_id, uint64_t first_page, uint64_t last_page, uint32_t location) = 0;
  // Validates and maps the pages on the GPUs of `gpus` (bits by GPU index) with the range's flags, with the TLB flush of 9.7.
  [[nodiscard]] virtual int map(uint64_t range_id, uint64_t first_page, uint64_t last_page, uint64_t gpus, uint32_t flags) = 0;
  virtual void unmap(uint64_t range_id, uint64_t first_page, uint64_t last_page, uint64_t gpus) = 0;

 protected:
  constexpr ISvmMemory() = default;
  ~ISvmMemory() = default;
};

class AmdCoreSvmRanges {
 public:
  // `gpus` is copied (at most kSvmMaxGpus). `svm_disabled`: the process may not use the SVM API (EPERM).
  AmdCoreSvmRanges(allocators::IAllocator& allocator, ISvmMemory& memory, ArrayView<const SvmProcessGpu> gpus,
                   uint32_t page_shift = 12, uint8_t default_granularity = kSvmDefaultGranularity, bool svm_disabled = false);
  AmdCoreSvmRanges(const AmdCoreSvmRanges&) = delete;
  AmdCoreSvmRanges& operator=(const AmdCoreSvmRanges&) = delete;

  // AMDKFD_IOC_SVM on the kernel's argument buffer (kfd_ioctl_svm_args followed by nattr attributes; the caller's size includes
  // them). Start and size page aligned and not zero, the attributes inside the buffer, op SET_ATTR or GET_ATTR: EINVAL otherwise.
  // GET writes the values back into the buffer.
  [[nodiscard]] int ioctl_svm(ByteView args);
  // AMDKFD_IOC_SET_XNACK_MODE: `xnack_enabled` >= 0 sets the mode (EBUSY while the process has queues, EPERM when a GPU does not
  // allow it), a negative value writes the current mode back.
  [[nodiscard]] int ioctl_set_xnack_mode(ByteView args, bool has_queues);

  [[nodiscard]] int set_attributes(uint64_t first_page, uint64_t pages, ArrayView<const SvmAttribute> attributes);
  [[nodiscard]] int get_attributes(uint64_t first_page, uint64_t pages, ArrayView<SvmAttribute> attributes);
  [[nodiscard]] int set_xnack_mode(int32_t requested, bool has_queues, int32_t* current);
  bool xnack_enabled() const;

  // The CPU unmapped [first, last]: the pages leave their ranges (split where needed) and are unmapped from the GPUs. 0 or ENOMEM.
  [[nodiscard]] int remove(uint64_t first_page, uint64_t last_page);

  // The fault path (9.12 steps 2 to 4): the range holding `page` as the fault path sees it for the GPU `gpu_id`.
  bool find(uint64_t page, uint32_t gpu_id, SvmRangeInfo* out) const;
  // Step 2: a range of default attributes over the CPU mapping [vma_first, vma_last] around `page`, clipped to its neighbours. EINVAL
  // when `page` is outside the mapping, EEXIST when a range already holds it, ENOMEM.
  [[nodiscard]] int create_unregistered(uint64_t vma_first, uint64_t vma_last, uint64_t page, uint32_t gpu_id, SvmRangeInfo* out);
  void set_actual(uint64_t range_id, uint32_t location);
  void set_validated(uint64_t range_id, uint64_t now_us);
  void set_skip_recovery(uint64_t range_id, bool skip);

  uint64_t count() const;
  [[nodiscard]] Optional<SvmRange> range_at(uint64_t page) const;

 private:
  int gpu_index(uint32_t gpu_id) const;
  uint64_t supported_mask() const;
  SvmRange default_range(uint64_t first, uint64_t last);
  uint64_t lower_bound(uint64_t page) const;   // the first range whose last page is at least `page`
  [[nodiscard]] bool split_at(uint64_t page);  // a range boundary just before `page`
  int check_set(ArrayView<const SvmAttribute> attributes) const;
  SvmRange* by_id(uint64_t id);
  void fill_info(const SvmRange& range, uint32_t gpu_id, SvmRangeInfo* out) const;

  allocators::IAllocator& allocator_;
  ISvmMemory& memory_;
  SvmProcessGpu gpus_[kSvmMaxGpus];
  uint32_t gpu_count_ = 0;
  uint32_t page_shift_;
  uint8_t default_granularity_;
  bool svm_disabled_;
  bool xnack_ = false;
  uint64_t next_id_ = 1;
  mutable kernel::Mutex lock_;
  List<SvmRange> ranges_;
};

}  // namespace hardware::amd_core
