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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIommu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;

bool same_reference(const driver::PlatformReference& a, const driver::PlatformReference& b) {
  if (a.provider != b.provider || a.cell_count != b.cell_count) return false;
  for (uint32_t i = 0; i < a.cell_count && i < 4; ++i) {
    if (a.cells[i] != b.cells[i]) return false;
  }
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------- ranges

bool NvTegraIovaRange::initialize(INvTegraIommuDomain& domain, uint64_t start, uint64_t bytes) {
  const uint32_t page = domain.page_bytes();
  if (page < kIovaMinPageBytes || (page & (page - 1)) != 0) [[unlikely]] return false;
  if (bytes == 0 || ((start | bytes) & (page - 1)) != 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  if (!ranges_.reset(start, bytes)) [[unlikely]] return false;
  domain_ = &domain;
  start_ = start;
  bytes_ = bytes;
  page_ = page;
  return true;
}

bool NvTegraIovaRange::map(uint64_t physical, uint64_t bytes, uint32_t access, uint64_t* iova) {
  kernel::ScopedMutex guard(mutex_);
  if (!domain_) [[unlikely]] return false;
  const uint64_t mask = uint64_t{page_} - 1;
  if (bytes == 0 || (physical & mask) != 0 || bytes > ~uint64_t{0} - mask) [[unlikely]] return false;
  if ((access & kIommuReadWrite) == 0 || (access & ~kIommuReadWrite) != 0) [[unlikely]] return false;
  const uint64_t rounded = (bytes + mask) & ~mask;
  if (rounded > ~uint64_t{0} - physical) [[unlikely]] return false;
  const Optional<uint64_t> at = ranges_.allocate(rounded, page_);
  if (!at.has_value()) [[unlikely]] return false;
  if (!domain_->map(*at, physical, rounded, access)) [[unlikely]] {
    (void)ranges_.release(*at);
    return false;
  }
  *iova = *at;
  return true;
}

bool NvTegraIovaRange::unmap(uint64_t iova) {
  kernel::ScopedMutex guard(mutex_);
  if (!domain_) [[unlikely]] return false;
  const Optional<RangeAllocator<kMaxMappings>::Range> found = ranges_.allocation_containing(iova);
  if (!found.has_value() || found->start != iova) [[unlikely]] return false;
  domain_->unmap(iova, found->bytes);   // (unmapped and the TLB flushed before the IOVA can be handed out again)
  return ranges_.release(iova);
}

uint32_t NvTegraIovaRange::mappings() {
  kernel::ScopedMutex guard(mutex_);
  return ranges_.allocation_count();
}

uint64_t NvTegraIovaRange::free_bytes() {
  kernel::ScopedMutex guard(mutex_);
  return domain_ ? ranges_.free_bytes() : 0;
}

bool NvTegraIovaMapping::map(NvTegraIovaRange& range, uint64_t physical, uint64_t bytes, uint32_t access) {
  reset();
  uint64_t iova = 0;
  if (!range.map(physical, bytes, access, &iova)) [[unlikely]] return false;
  range_ = &range;
  iova_ = iova;
  return true;
}

void NvTegraIovaMapping::reset() {
  if (!range_) return;
  (void)range_->unmap(iova_);   // (it was mapped by this object: the range has it)
  range_ = nullptr;
  iova_ = 0;
}

bool iova_usable_range(const INvTegraIommuDomain& domain, uint32_t dma_bits, uint64_t* start, uint64_t* bytes) {
  const uint32_t page = domain.page_bytes();
  if (page < kIovaMinPageBytes || (page & (page - 1)) != 0 || dma_bits == 0) [[unlikely]] return false;
  const uint64_t mask = uint64_t{page} - 1;
  const uint64_t dma_last = dma_bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << dma_bits) - 1;
  const uint64_t last_in = domain.aperture_last() < dma_last ? domain.aperture_last() : dma_last;
  const uint64_t first = domain.aperture_start();
  if (first > last_in || first > ~uint64_t{0} - mask) [[unlikely]] return false;
  const uint64_t aligned_first = (first + mask) & ~mask;
  // The end (exclusive) rounded down to a page; an aperture that ends at the top of the address space ends one page short (an exclusive end of 2^64 has no
  // representation).
  const uint64_t end = last_in == ~uint64_t{0} ? ~mask : (last_in + 1) & ~mask;
  if (end <= aligned_first) [[unlikely]] return false;
  *start = aligned_first;
  *bytes = end - aligned_first;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------- the shared domain

NvTegraIovaSpace::Error NvTegraIovaSpace::initialize(INvTegraIommu& iommu, uint32_t provider, uint32_t dma_bits) {
  shutdown();
  INvTegraIommuDomain* domain = iommu.create_domain(provider);
  if (!domain) [[unlikely]] return Error::NoDomain;
  uint64_t start = 0, bytes = 0;
  if (!iova_usable_range(*domain, dma_bits, &start, &bytes)) [[unlikely]] {
    iommu.destroy_domain(domain);
    return Error::Range;
  }
  // The carveout is the top 64 MiB (a whole number of pages for every page size up to 64 MiB); GEM objects get the rest, which must not be empty.
  const uint64_t page = domain->page_bytes();
  const uint64_t carveout = kIovaCarveoutBytes < page ? page : kIovaCarveoutBytes;
  if (bytes <= carveout) [[unlikely]] {
    iommu.destroy_domain(domain);
    return Error::TooSmall;
  }
  const uint64_t below = bytes - carveout;
  if (!buffers_.initialize(*domain, start, below) || !carveout_.initialize(*domain, start + below, carveout)) [[unlikely]] {
    iommu.destroy_domain(domain);
    return Error::Range;
  }
  iommu_ = &iommu;
  domain_ = domain;
  provider_ = provider;
  return Error::None;
}

void NvTegraIovaSpace::shutdown() {
  if (!domain_) return;
  {
    kernel::ScopedMutex guard(mutex_);
    for (uint32_t i = 0; i < attached_count_; ++i) domain_->detach(attached_[i]);
    attached_count_ = 0;
  }
  iommu_->destroy_domain(domain_);
  domain_ = nullptr;
  iommu_ = nullptr;
  provider_ = 0;
}

bool NvTegraIovaSpace::attach(const driver::PlatformReference& iommu) {
  if (!domain_ || iommu.kind != driver::PlatformReferenceKind::Iommu || iommu.provider != provider_) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < attached_count_; ++i) {
    if (!same_reference(attached_[i], iommu)) continue;
    ++attach_users_[i];   // (two clients behind one master: attached once)
    return true;
  }
  if (attached_count_ == kMaxAttached) [[unlikely]] return false;
  if (!domain_->attach(iommu)) [[unlikely]] return false;
  attached_[attached_count_] = iommu;
  attach_users_[attached_count_] = 1;
  ++attached_count_;
  return true;
}

void NvTegraIovaSpace::detach(const driver::PlatformReference& iommu) {
  if (!domain_) return;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < attached_count_; ++i) {
    if (!same_reference(attached_[i], iommu)) continue;
    if (--attach_users_[i] != 0) return;
    domain_->detach(attached_[i]);
    --attached_count_;
    attached_[i] = attached_[attached_count_];
    attach_users_[i] = attach_users_[attached_count_];
    return;
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------- context devices

driver::PlatformReference context_reference(const NvTegraContextDevice& device) {
  driver::PlatformReference reference;
  reference.kind = driver::PlatformReferenceKind::Iommu;
  reference.provider = device.provider;
  reference.cells[0] = device.stream_id;
  reference.cell_count = 1;
  return reference;
}

bool parse_iommu_map(ConstByteView property, ArrayView<NvTegraContextDevice> out, uint32_t* count) {
  *count = 0;
  constexpr uint64_t kEntryBytes = 16;
  if (property.size() == 0 || property.size() % kEntryBytes != 0) [[unlikely]] return false;
  // The ids an entry covers, to refuse an id named twice (a context device has one stream ID).
  struct IdRange {
    uint32_t first, count;
  };
  IdRange seen[kMaxContextDevices];
  uint32_t seen_count = 0;
  uint32_t produced = 0;
  ByteReader reader(property);
  while (!reader.at_end()) {
    const uint32_t first_id = reader.be32();
    const uint32_t provider = reader.be32();
    const uint32_t first_stream = reader.be32();
    const uint32_t length = reader.be32();
    if (!reader.ok() || length == 0 || provider == 0) [[unlikely]] return false;
    if (first_id > kMaxStreamId || length - 1 > kMaxStreamId - first_id) [[unlikely]] return false;
    if (first_stream > kMaxStreamId || length - 1 > kMaxStreamId - first_stream) [[unlikely]] return false;
    if (length > out.size() - produced || seen_count == kMaxContextDevices) [[unlikely]] return false;
    for (uint32_t i = 0; i < seen_count; ++i) {
      const bool apart = first_id + length <= seen[i].first || seen[i].first + seen[i].count <= first_id;
      if (!apart) [[unlikely]] return false;
    }
    seen[seen_count++] = IdRange{first_id, length};
    for (uint32_t i = 0; i < length; ++i) out[produced++] = NvTegraContextDevice{provider, first_stream + i};
  }
  *count = produced;
  return true;
}

NvTegraMemoryContextLease::~NvTegraMemoryContextLease() { pool_.release(context_); }

bool NvTegraMemoryContexts::initialize(INvTegraIommu& iommu, allocators::IAllocator& allocator, ArrayView<const NvTegraContextDevice> devices, uint32_t dma_bits) {
  shutdown();
  if (devices.size() == 0 || devices.size() > kMaxContextDevices || dma_bits == 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  uint32_t i = 0;
  for (const NvTegraContextDevice& device : devices) devices_[i++] = device;
  count_ = i;
  iommu_ = &iommu;
  allocator_ = &allocator;
  dma_bits_ = dma_bits;
  return true;
}

void NvTegraMemoryContexts::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  // (every lease has gone, so no context is active; one that still is would be a bug of the caller: its domain is torn down all the same)
  for (uint32_t i = 0; i < count_; ++i) {
    UniquePointer<NvTegraMemoryContext>& active = active_[i];
    if (!active) continue;
    active->domain_->detach(context_reference(active->device_));
    iommu_->destroy_domain(active->domain_);
    active = UniquePointer<NvTegraMemoryContext>();
  }
  count_ = 0;
  iommu_ = nullptr;
}

uint32_t NvTegraMemoryContexts::in_use() {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (uint32_t i = 0; i < count_; ++i) n += active_[i] ? 1u : 0u;
  return n;
}

int NvTegraMemoryContexts::acquire(uint64_t owner, SharedPointer<NvTegraMemoryContextLease>* out) {
  *out = SharedPointer<NvTegraMemoryContextLease>();
  kernel::ScopedMutex guard(mutex_);
  if (count_ == 0) [[unlikely]] return E::kEnodev;
  int32_t free_index = -1;
  for (uint32_t i = 0; i < count_; ++i) {
    NvTegraMemoryContext* context = active_[i].get();
    if (!context) {
      if (free_index < 0) free_index = static_cast<int32_t>(i);
      continue;
    }
    if (context->owner_ != owner) continue;
    SharedPointer<NvTegraMemoryContextLease> lease = SharedPointer<NvTegraMemoryContextLease>::make(*allocator_, *this, *context);
    if (!lease) [[unlikely]] return E::kEnomem;
    ++context->users_;
    *out = static_cast<SharedPointer<NvTegraMemoryContextLease>&&>(lease);
    return 0;
  }
  if (free_index < 0) [[unlikely]] return E::kEbusy;
  const NvTegraContextDevice& device = devices_[free_index];
  UniquePointer<NvTegraMemoryContext> context = UniquePointer<NvTegraMemoryContext>::make(*allocator_);
  if (!context) [[unlikely]] return E::kEnomem;
  INvTegraIommuDomain* domain = iommu_->create_domain(device.provider);
  if (!domain) [[unlikely]] return E::kEnomem;
  uint64_t start = 0, bytes = 0;
  if (!iova_usable_range(*domain, dma_bits_, &start, &bytes) || !context->range_.initialize(*domain, start, bytes)) [[unlikely]] {
    iommu_->destroy_domain(domain);
    return E::kEnomem;
  }
  const driver::PlatformReference reference = context_reference(device);
  if (!domain->attach(reference)) [[unlikely]] {
    iommu_->destroy_domain(domain);
    return E::kEnomem;
  }
  context->device_ = device;
  context->domain_ = domain;
  context->owner_ = owner;
  SharedPointer<NvTegraMemoryContextLease> lease = SharedPointer<NvTegraMemoryContextLease>::make(*allocator_, *this, *context);
  if (!lease) [[unlikely]] {
    domain->detach(reference);
    iommu_->destroy_domain(domain);
    return E::kEnomem;
  }
  context->users_ = 1;
  active_[free_index] = static_cast<UniquePointer<NvTegraMemoryContext>&&>(context);
  *out = static_cast<SharedPointer<NvTegraMemoryContextLease>&&>(lease);
  return 0;
}

void NvTegraMemoryContexts::release(NvTegraMemoryContext& context) {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < count_; ++i) {
    UniquePointer<NvTegraMemoryContext>& active = active_[i];
    if (active.get() != &context) continue;
    if (--active->users_ != 0) return;
    // The last hold: every mapping went with its lease, so the domain is empty. The next process gets a new one.
    active->domain_->detach(context_reference(active->device_));
    iommu_->destroy_domain(active->domain_);
    active = UniquePointer<NvTegraMemoryContext>();
    return;
  }
}

}  // namespace hardware::nv_tegra
