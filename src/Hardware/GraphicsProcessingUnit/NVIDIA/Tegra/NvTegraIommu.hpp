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

// The address spaces of the host1x clients (docs/Hardware/Nvidia/Tegra.md 9.1).
//
// - The shared domain (NvTegraIovaSpace): one IOMMU domain that every client of Tegra DRM is attached to (the engines through their `iommus`). Its usable
//   range is the domain aperture masked to the host1x DMA mask; the top 64 MiB of it is the carveout for the kernel's own allocations (the engines'
//   firmware images), the range below it is for GEM objects. Both are handed out by an IOVA allocator at page granularity.
// - Memory contexts (NvTegraMemoryContexts): on Tegra186+, the host1x "context devices" of the `iommu-map` property, each with its own stream ID and
//   so its own SMMU context. A process that opens a channel to an engine with context isolation (VIC with suitable firmware, 7.5) gets one of them
//   (shared by all its channels), its buffers are mapped there, and its jobs run with that stream ID (10.6).
//
// The unit does not program the SMMU (docs/Hardware/DriverArchitecture.md 3.10): the IOMMU layer offers its domains through INvTegraIommu (integration
// request R5). Without it nothing here is used: buffers are contiguous device memory inside the DMA mask and the IOVA an engine sees is the bus
// address (9.1).
//
// Thread safety: every range has its own mutex; the context pool has one. Lock order: the pool's mutex, then a range's. Callers may hold a DRM file's
// or device's mutex.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kIommuRead = 1u << 0, kIommuWrite = 1u << 1, kIommuReadWrite = kIommuRead | kIommuWrite;
inline constexpr uint64_t kIovaCarveoutBytes = 64ull << 20;   // 9.1: the top 64 MiB of the shared range
inline constexpr uint32_t kIovaMinPageBytes = 4096;

// One paging domain of an IOMMU (Tegra30-210 SMMU address space, Tegra186+ ARM SMMU context bank). Integration request R5.
class INvTegraIommuDomain {
 public:
  // The smallest page the domain maps: a power of two, at least 4 KiB.
  virtual uint32_t page_bytes() const = 0;
  // The addresses the domain translates, [aperture_start, aperture_last].
  virtual uint64_t aperture_start() const = 0;
  virtual uint64_t aperture_last() const = 0;
  // Maps [iova, iova + bytes) to the physical range at `physical` (all page-aligned) with kIommuRead/kIommuWrite. False: nothing mapped.
  [[nodiscard]] virtual bool map(uint64_t iova, uint64_t physical, uint64_t bytes, uint32_t access) = 0;
  // Takes the range out again and flushes the IOMMU's TLB for it.
  virtual void unmap(uint64_t iova, uint64_t bytes) = 0;
  // Puts the master that `iommu` (an `iommus` entry, or one made from an `iommu-map` entry) names into this domain: its stream ID (Tegra186+) or its
  // swgroup (Tegra30-210). False: nothing changed (another domain holds it, or the IOMMU does not know it).
  [[nodiscard]] virtual bool attach(const driver::PlatformReference& iommu) = 0;
  virtual void detach(const driver::PlatformReference& iommu) = 0;

 protected:
  constexpr INvTegraIommuDomain() = default;
  ~INvTegraIommuDomain() = default;
};

// The platform's IOMMUs. Integration request R5.
class INvTegraIommu {
 public:
  // A new, empty paging domain of the IOMMU whose node has phandle `provider` (null: that IOMMU gives none, or no memory).
  [[nodiscard]] virtual INvTegraIommuDomain* create_domain(uint32_t provider) = 0;
  // Every master detached and every range unmapped first.
  virtual void destroy_domain(INvTegraIommuDomain* domain) = 0;

 protected:
  constexpr INvTegraIommu() = default;
  ~INvTegraIommu() = default;
};

// A range of IOVAs in one domain, handed out at the domain's page size.
class NvTegraIovaRange {
 public:
  static constexpr uint32_t kMaxMappings = 2048;

  NvTegraIovaRange() = default;
  NvTegraIovaRange(const NvTegraIovaRange&) = delete;
  NvTegraIovaRange& operator=(const NvTegraIovaRange&) = delete;

  // [start, start + bytes) of `domain`, both page-aligned. False: an empty or misaligned range.
  [[nodiscard]] bool initialize(INvTegraIommuDomain& domain, uint64_t start, uint64_t bytes);
  // Maps the physically contiguous `bytes` at `physical` (page-aligned; `bytes` rounded up to whole pages) at a new IOVA. False: no room, a misaligned
  // address, or the domain refused (nothing is left behind).
  [[nodiscard]] bool map(uint64_t physical, uint64_t bytes, uint32_t access, uint64_t* iova);
  // Unmaps and frees the mapping that starts at `iova`. False: there is none.
  [[nodiscard]] bool unmap(uint64_t iova);

  uint64_t start() const { return start_; }
  uint64_t bytes() const { return bytes_; }
  uint32_t page_bytes() const { return page_; }
  uint32_t mappings();
  uint64_t free_bytes();

 private:
  kernel::Mutex mutex_;
  INvTegraIommuDomain* domain_ = nullptr;
  uint64_t start_ = 0, bytes_ = 0;
  uint32_t page_ = 0;
  RangeAllocator<kMaxMappings> ranges_;
};

// One mapping in a range, unmapped when the object goes (or reset()). Moves, does not copy.
class NvTegraIovaMapping {
 public:
  NvTegraIovaMapping() = default;
  ~NvTegraIovaMapping() { reset(); }
  NvTegraIovaMapping(const NvTegraIovaMapping&) = delete;
  NvTegraIovaMapping& operator=(const NvTegraIovaMapping&) = delete;
  NvTegraIovaMapping(NvTegraIovaMapping&& other) { take(other); }
  NvTegraIovaMapping& operator=(NvTegraIovaMapping&& other) {
    if (this != &other) {
      reset();
      take(other);
    }
    return *this;
  }

  // Replaces what this held with a new mapping of `range`. False: nothing held.
  [[nodiscard]] bool map(NvTegraIovaRange& range, uint64_t physical, uint64_t bytes, uint32_t access);
  void reset();
  bool mapped() const { return range_ != nullptr; }
  uint64_t iova() const { return iova_; }

 private:
  void take(NvTegraIovaMapping& other) {
    range_ = other.range_;
    iova_ = other.iova_;
    other.range_ = nullptr;
    other.iova_ = 0;
  }
  NvTegraIovaRange* range_ = nullptr;
  uint64_t iova_ = 0;
};

// The usable addresses of a domain: [aperture_start, aperture_last] cut to the DMA mask (`dma_bits`), page-aligned inwards. False: nothing usable.
[[nodiscard]] bool iova_usable_range(const INvTegraIommuDomain& domain, uint32_t dma_bits, uint64_t* start, uint64_t* bytes);

// The shared domain of the Tegra DRM clients (9.1).
class NvTegraIovaSpace {
 public:
  enum class Region : uint8_t { Buffers, Carveout };
  enum class Error : uint8_t { None, NoDomain, TooSmall, Range };
  static constexpr uint32_t kMaxAttached = 32;

  NvTegraIovaSpace() = default;
  ~NvTegraIovaSpace() { shutdown(); }
  NvTegraIovaSpace(const NvTegraIovaSpace&) = delete;
  NvTegraIovaSpace& operator=(const NvTegraIovaSpace&) = delete;

  // A new domain of IOMMU `provider`, laid out for a host1x with a `dma_bits` DMA mask: TooSmall when the usable range is not larger than the carveout.
  // Nothing is kept on failure.
  [[nodiscard]] Error initialize(INvTegraIommu& iommu, uint32_t provider, uint32_t dma_bits);
  // Detaches every client and destroys the domain. Every mapping must have been given back (the buffers and engines are gone).
  void shutdown();
  bool ready() const { return domain_ != nullptr; }
  uint32_t provider() const { return provider_; }

  // Puts a client (its `iommus` entry) in the domain. False: the entry belongs to another IOMMU, the table is full, or the IOMMU refused. Attaches of one
  // master are counted: the last detach takes it out.
  [[nodiscard]] bool attach(const driver::PlatformReference& iommu);
  void detach(const driver::PlatformReference& iommu);
  uint32_t attached() const { return attached_count_; }

  NvTegraIovaRange& region(Region which) { return which == Region::Carveout ? carveout_ : buffers_; }
  [[nodiscard]] bool map(Region which, NvTegraIovaMapping& out, uint64_t physical, uint64_t bytes, uint32_t access) {
    return ready() && out.map(region(which), physical, bytes, access);
  }

 private:
  INvTegraIommu* iommu_ = nullptr;
  INvTegraIommuDomain* domain_ = nullptr;
  uint32_t provider_ = 0;
  kernel::Mutex mutex_;   // the attached table
  driver::PlatformReference attached_[kMaxAttached];
  uint32_t attach_users_[kMaxAttached] = {};   // clients behind one master (several heads on one stream ID) attach it once and count
  uint32_t attached_count_ = 0;
  NvTegraIovaRange buffers_;
  NvTegraIovaRange carveout_;
};

// One host1x context device (9.1): the IOMMU it sits behind and its stream ID.
struct NvTegraContextDevice {
  uint32_t provider = 0;
  uint32_t stream_id = 0;
};
inline constexpr uint32_t kMaxContextDevices = 64;
inline constexpr uint32_t kMaxStreamId = 0xFFFF;

// The context devices that host1x's `iommu-map` property describes (9.1): entries of four big-endian cells, (first id, IOMMU phandle, first stream ID,
// count), each id of an entry being one context device with the stream ID at the same distance from the entry's first. False (and *count 0) when the
// property is malformed: not whole entries, a zero count, an id or stream ID range that wraps or passes 0xffff, an id named twice, more devices than
// `out` holds.
[[nodiscard]] bool parse_iommu_map(ConstByteView property, ArrayView<NvTegraContextDevice> out, uint32_t* count);

class NvTegraMemoryContexts;

// A context device in use by one process: its own domain, attached by its stream ID, and the IOVA range of that domain (the usable range of the domain
// cut to the engines' DMA mask: a context needs no carveout).
class NvTegraMemoryContext {
 public:
  uint32_t stream_id() const { return device_.stream_id; }
  uint64_t owner() const { return owner_; }
  NvTegraIovaRange& range() { return range_; }

 private:
  friend class NvTegraMemoryContexts;
  NvTegraContextDevice device_;
  INvTegraIommuDomain* domain_ = nullptr;
  uint64_t owner_ = 0;
  uint32_t users_ = 0;
  NvTegraIovaRange range_;
};

// A process's hold on its memory context: released (and, with the last hold, the domain destroyed) when the object goes.
class NvTegraMemoryContextLease {
 public:
  NvTegraMemoryContextLease(NvTegraMemoryContexts& pool, NvTegraMemoryContext& context) : pool_(pool), context_(context) {}
  ~NvTegraMemoryContextLease();
  NvTegraMemoryContextLease(const NvTegraMemoryContextLease&) = delete;
  NvTegraMemoryContextLease& operator=(const NvTegraMemoryContextLease&) = delete;
  NvTegraMemoryContext& context() { return context_; }
  uint32_t stream_id() const { return context_.stream_id(); }

 private:
  NvTegraMemoryContexts& pool_;
  NvTegraMemoryContext& context_;
};

// A buffer mapped into a memory context. It holds the lease, so the context outlives every mapping in it (a job in flight keeps its mappings).
struct NvTegraContextMapping {
  SharedPointer<NvTegraMemoryContextLease> lease;
  NvTegraIovaMapping mapping;
};

class NvTegraMemoryContexts {
 public:
  NvTegraMemoryContexts() = default;
  ~NvTegraMemoryContexts() { shutdown(); }
  NvTegraMemoryContexts(const NvTegraMemoryContexts&) = delete;
  NvTegraMemoryContexts& operator=(const NvTegraMemoryContexts&) = delete;

  // The pool of context devices; `dma_bits` is the engines' DMA mask. False: no device, or more than kMaxContextDevices.
  [[nodiscard]] bool initialize(INvTegraIommu& iommu, allocators::IAllocator& allocator, ArrayView<const NvTegraContextDevice> devices, uint32_t dma_bits);
  // Every lease must have gone.
  void shutdown();
  uint32_t count() const { return count_; }
  uint32_t in_use();

  // The memory context of process `owner`: the one it holds already, else a free context device with a new domain attached by its stream ID. 0,
  // -EBUSY (every device is held by another process) or -ENOMEM (no domain, the IOMMU refused the stream ID, no memory).
  [[nodiscard]] int acquire(uint64_t owner, SharedPointer<NvTegraMemoryContextLease>* out);

 private:
  friend class NvTegraMemoryContextLease;
  void release(NvTegraMemoryContext& context);

  INvTegraIommu* iommu_ = nullptr;
  allocators::IAllocator* allocator_ = nullptr;
  uint32_t dma_bits_ = 0;
  kernel::Mutex mutex_;
  NvTegraContextDevice devices_[kMaxContextDevices];
  UniquePointer<NvTegraMemoryContext> active_[kMaxContextDevices];   // made when a process takes the device, freed with its last lease
  uint32_t count_ = 0;
};

// The `iommus` reference of a context device (one cell: its stream ID), for INvTegraIommuDomain::attach.
driver::PlatformReference context_reference(const NvTegraContextDevice& device);

}  // namespace hardware::nv_tegra
