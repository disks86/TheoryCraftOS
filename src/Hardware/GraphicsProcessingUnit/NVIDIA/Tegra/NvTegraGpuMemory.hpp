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

// The Tegra K1/X1/X2 integrated GPU's instance memory and the memory side of its MMU (docs/Hardware/Nvidia/Tegra.md 4.4, 7.7 step 4, 9.4): the GPU has
// no VRAM, so every object (instance blocks, page tables, the flush page, the MMU debug buffers, channel and GR objects) lives in system memory.
//
// - Without an IOMMU domain an object is one block of contiguous device memory, and its GPU address is its bus address, which must lie below the DMA
//   mask (`iommu_bit` bits: 34 on GK20A and GM20B, 36 on GP10B).
// - With an IOMMU domain (INvTegraGpuIommu, integration request R5) an object's pages are mapped one by one, contiguously, at an IOVA taken from the
//   domain's space of (1 << iommu_bit) bytes, and the GPU address is that IOVA with bit `iommu_bit` set: the GPU's MMU sends such addresses through the
//   SMMU, and addresses without it are physical. With a CPU mapper as well (INvTegraCpuMapper, integration request R16) the pages are allocated one
//   by one and the CPU sees an object through a mapping made on acquire(); mappings of objects nobody holds stay cached and are recycled least
//   recently used once more than 1 MiB is mapped. Without a mapper the pages are one contiguous block (the kernel maps RAM 1:1, which is the CPU
//   view), still mapped page by page into the IOMMU.
// - The GPU does not snoop the CPU's caches (7.7 step 5): acquire() flushes the GPU's L2 and drops the CPU's lines of the object, release() after a
//   write cleans the CPU's lines (the write barrier) and invalidates the L2, so neither side keeps stale copies.
//
// It is also the table memory of the GPU's address spaces (INvMemFifoTableMemory): the MemoryAndFifo walker builds the GK104 two-level tables
// (GK20A: 128 KiB big pages, 40-bit addresses), the GM200 tables (GM20B: 64 KiB big pages chosen per instance) or the GP100 five-level tables
// (GP10B: 47-bit addresses) in objects of this memory, all of them non-coherent system memory. fb_init() writes the MMU set-up of the chip (GM20B and
// GP10B: the GM200 sequence with its system-memory flush page and debug buffers).
//
//   NvTegraGpuMemory memory(allocator);
//   memory.initialize({NvTegraGpuChip::Gm20b, iommu, mapper, &units});
//   memory.fb_init(bar0);
//   nv_memfifo::NvMemFifoAddressSpace space(allocator, memory);
//   space.initialize(memory.memfifo(), memory.space_config(start, bytes));
//   NvTegraGpuObject* block; memory.allocate(4096, 4096, &block);
//   memory.bind_instance(block, space);
//
// Thread safety: one mutex serialises every call. acquire() and release() wait for the L2 (up to 2 s each): not from an interrupt handler.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuClock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuUnits.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_tegra {

// The GPU's IOMMU paging domain (7.7 step 4; integration request R5). The domain's page size is the CPU page size if the IOMMU supports it, else the
// smallest supported size above it.
class INvTegraGpuIommu {
 public:
  virtual uint32_t page_bytes() const = 0;
  // Maps [iova, iova + bytes) to the physical range at `physical`, readable and writable by the GPU. False: nothing mapped.
  [[nodiscard]] virtual bool map(uint64_t iova, uint64_t physical, uint64_t bytes) = 0;
  virtual void unmap(uint64_t iova, uint64_t bytes) = 0;

 protected:
  constexpr INvTegraGpuIommu() = default;
  ~INvTegraGpuIommu() = default;
};

// A kernel virtual mapping of scattered pages, write-combined (9.4; integration request R16: the kernel maps RAM 1:1 and has no such mapping yet).
class INvTegraCpuMapper {
 public:
  // The pages (bus addresses, each `page_bytes` long) one after another in a new CPU mapping. False: no address space left.
  [[nodiscard]] virtual bool map(ArrayView<const uint64_t> pages, uint32_t page_bytes, ByteView* out) = 0;
  virtual void unmap(ByteView view) = 0;

 protected:
  constexpr INvTegraCpuMapper() = default;
  ~INvTegraCpuMapper() = default;
};

enum class NvTegraGpuAccess : uint8_t { Read, Write, ReadWrite };

inline constexpr uint64_t kGpuImemMappedLimit = 1ull << 20;   // 9.4: CPU mappings are recycled once more than 1 MiB is mapped
inline constexpr uint32_t kGpuImemMaxAlign = 1u << 21;        // the largest alignment an object may ask for (a 2 MiB GP10B page)
inline constexpr uint32_t kGpuImemIovaRanges = 1024;          // IOVA allocations at one time (objects and tables)

// One object of instance memory. Opaque outside NvTegraGpuMemory.
struct NvTegraGpuObject {
  explicit NvTegraGpuObject(allocators::IAllocator& allocator) : pages(allocator), addresses(allocator) {}
  uint64_t bytes = 0;            // the size, rounded up to the page (IOMMU) or to the alignment
  uint64_t gpu_address = 0;      // what page tables and instance blocks are given
  uint64_t iova = 0;             // IOMMU: the start of its range
  uint32_t iommu_pages = 0;      // IOMMU: pages mapped so far
  driver::DmaBuffer contiguous;  // without a CPU mapper: the whole object
  List<driver::DmaBuffer> pages;   // with a CPU mapper: one block per page
  List<uint64_t> addresses;        // with an IOMMU: the bus address of every page
  ByteView view;                 // the CPU's view (always for contiguous objects; while mapped for mapper objects)
  bool mapper_view = false;      // `view` came from the CPU mapper
  bool table = false;            // a page table of an address space: pinned while it exists
  uint32_t users = 0;            // acquire() without release()
  uint64_t last_use = 0;         // the release() clock, for least-recently-used recycling
};

class NvTegraGpuMemory final : public nv_memfifo::INvMemFifoTableMemory {
 public:
  struct Config {
    NvTegraGpuChip chip = NvTegraGpuChip::Gk20a;
    INvTegraGpuIommu* iommu = nullptr;   // null: no IOMMU domain, objects are contiguous below the DMA mask
    INvTegraCpuMapper* cpu = nullptr;    // used only with an IOMMU
    INvTegraGpuL2* l2 = nullptr;         // null: L2 maintenance is the caller's (before ltc_init the L2 holds nothing)
    uint64_t mapped_limit = kGpuImemMappedLimit;
  };

  explicit NvTegraGpuMemory(allocators::IAllocator& allocator) : allocator_(allocator), objects_(allocator) {}
  ~NvTegraGpuMemory() { shutdown(); }
  NvTegraGpuMemory(const NvTegraGpuMemory&) = delete;
  NvTegraGpuMemory& operator=(const NvTegraGpuMemory&) = delete;

  // False for a chip other than GK20A, GM20B and GP10B (GV11B, GA10B: G8), a second call, or an IOMMU page size that is not a power of two between
  // 4 KiB and 2 MiB.
  [[nodiscard]] bool initialize(const Config& config);
  // Frees every object (the flush page and debug buffers too). Objects still allocated by the caller are counted in leaked().
  void shutdown();
  bool ready() const { return ready_; }

  // An object of at least `bytes`, aligned to `align` (a power of two up to kGpuImemMaxAlign; the GPU address is aligned, and at least to 4 KiB),
  // zeroed. -EINVAL: bad size or alignment; -ENOMEM: no memory, no IOVA space, the IOMMU refused, or (without an IOMMU) memory above the DMA mask;
  // -EPERM before initialize.
  [[nodiscard]] int allocate(uint64_t bytes, uint32_t align, NvTegraGpuObject** out);
  // -EINVAL: not an object of this memory, or a page table (its address space frees it); -EBUSY: acquired.
  [[nodiscard]] int free(NvTegraGpuObject* object);

  // The CPU's view of the object until release(). Flushes the GPU's L2 and drops the CPU's cached lines first. -EINVAL: not an object of this memory;
  // -ENOMEM: no CPU mapping could be made even after recycling every unused one; the L2's error (-ETIMEDOUT).
  [[nodiscard]] int acquire(NvTegraGpuObject* object, NvTegraGpuAccess access, ByteView* out);
  // Ends one acquire(). After a write: cleans the CPU's lines and invalidates the L2. -EINVAL: not acquired; the L2's error (the object is released).
  [[nodiscard]] int release(NvTegraGpuObject* object, NvTegraGpuAccess access);

  // --- The MMU (9.4)
  const nv_memfifo::NvMemFifoChip& memfifo() const { return memfifo_; }
  // An address space of [start, start + bytes) with the chip's big page size.
  nv_memfifo::NvMemFifoSpaceConfig space_config(uint64_t start, uint64_t bytes) const;
  // GK20A: the 128 KiB big-page select. GM20B, GP10B: the GM200 sequence: the system-memory flush page, big pages per instance and the two MMU debug
  // buffers (GP10B also the hub MMU copies). -EBUSY: already done; -ENOMEM; -EIO: the MemoryAndFifo sequence refused; -EPERM before initialize.
  [[nodiscard]] int fb_init(driver::IRegisterSpace& bar0);
  // Writes the space's root into an instance block (PDB, limit). -EINVAL: not an object, smaller than 4 KiB, or a space that is not ready.
  [[nodiscard]] int bind_instance(NvTegraGpuObject* block, const nv_memfifo::NvMemFifoAddressSpace& space);

  // --- INvMemFifoTableMemory
  [[nodiscard]] bool allocate_table(uint64_t bytes, uint32_t align, nv_memfifo::NvMemFifoTable* out) override;
  void free_table(const nv_memfifo::NvMemFifoTable& table) override;
  void tables_written() override;

  uint8_t iommu_bit() const { return dma_bits_; }
  bool iommu() const { return config_.iommu != nullptr; }
  const NvTegraGpuObject* flush_page() const { return flush_page_; }
  uint64_t object_count() const { return objects_.count(); }
  uint64_t mapped_bytes() const { return mapped_bytes_; }   // CPU-mapper mappings only
  uint64_t recycled() const { return recycled_; }           // mappings recycled
  uint64_t leaked() const { return leaked_; }
  uint64_t table_l2_failures() const { return table_l2_failures_; }

 private:
  bool owns(const NvTegraGpuObject* object) const { return object && objects_.contains(object); }
  int allocate_locked(uint64_t bytes, uint32_t align, NvTegraGpuObject** out);
  void destroy(NvTegraGpuObject* object);
  int map_cpu(NvTegraGpuObject* object);
  void unmap_cpu(NvTegraGpuObject* object);
  // Unmaps unused mapper views, least recently used first, until `needed` more bytes fit under the limit (or nothing more can go).
  void recycle(uint64_t needed);

  allocators::IAllocator& allocator_;
  Config config_;
  nv_memfifo::NvMemFifoChip memfifo_;
  uint8_t dma_bits_ = 0;
  uint32_t page_bytes_ = 4096;
  bool ready_ = false;
  kernel::Mutex mutex_;
  Hive<NvTegraGpuObject> objects_;
  RangeAllocator<kGpuImemIovaRanges> iova_;
  uint64_t mapped_bytes_ = 0;
  uint64_t clock_ = 0;
  uint64_t recycled_ = 0;
  uint64_t leaked_ = 0;
  uint64_t table_l2_failures_ = 0;
  NvTegraGpuObject* flush_page_ = nullptr;
  NvTegraGpuObject* debug_write_ = nullptr;
  NvTegraGpuObject* debug_read_ = nullptr;
};

}  // namespace hardware::nv_tegra
