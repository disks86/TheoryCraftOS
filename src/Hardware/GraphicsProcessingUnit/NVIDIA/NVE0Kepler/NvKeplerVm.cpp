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


#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFifo.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
using S = NvKeplerStatus;

namespace {

constexpr uint64_t k128K = 0x20000;
constexpr uint32_t kTagLineLimit = 1u << 17;        // the 17-bit comptag field of the PTE (9.2)
constexpr uint32_t kVmInvalidateType = 0x1;         // 9.5: all pages of this page directory ("0x80000001 for a VM flush")

bool aligned(uint64_t v, uint64_t page) { return (v & (page - 1)) == 0; }

}  // namespace

Optional<uint32_t> nvk_tags_for(uint64_t bytes, bool big_page_64k) {
  if (bytes == 0 || bytes > ~uint64_t{0} - (k128K - 1)) [[unlikely]] return {};
  const uint64_t rounded = (bytes + k128K - 1) & ~(k128K - 1);
  const uint64_t tags = rounded >> (big_page_64k ? 16 : 17);
  if (tags > kTagLineLimit) [[unlikely]] return {};
  return static_cast<uint32_t>(tags);
}

// ---- Tag pool ----

NvKeplerStatus NvKeplerTagPool::initialize(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                           const NvKeplerLtcCounts& counts, const NvKeplerTagRam& tag_ram, bool big_page_64k) {
  ready_ = false;
  mf::NvMemFifoChip memfifo;
  const S described = nvk_memfifo_chip(chip, &memfifo);
  if (described != S::Ok) [[unlikely]] return described;
  if (tag_ram.tags == 0 || tag_ram.tags > kTagLineLimit || counts.ltcs == 0 || counts.slices == 0) [[unlikely]] return S::BadArgument;
  if (!allocator_.initialize(memfifo, bar0, tag_ram.tags, big_page_64k ? 0x10000 : k128K)) [[unlikely]] return S::BadArgument;
  if (allocator_.scheme() != mf::NvMemFifoTagScheme::TagLine || allocator_.tags() != tag_ram.tags) [[unlikely]] return S::BadState;
  bar0_ = &bar0;
  time_ = &time;
  counts_ = counts;
  big_page_64k_ = big_page_64k;
  in_use_ = 0;
  ready_ = true;
  return S::Ok;
}

NvKeplerStatus NvKeplerTagPool::allocate(uint64_t bytes, NvKeplerTags* out) {
  if (!ready_ || out == nullptr) [[unlikely]] return S::BadArgument;
  const Optional<uint32_t> count = nvk_tags_for(bytes, big_page_64k_);
  if (!count.has_value()) [[unlikely]] return S::BadArgument;
  const Optional<uint32_t> first = allocator_.allocate(count.value());
  if (!first.has_value()) return S::OutOfMemory;
  const S cleared = nvk_ltc_cbc_clear(*bar0_, *time_, counts_, first.value(), first.value() + count.value() - 1);
  if (cleared != S::Ok) [[unlikely]] {
    (void)allocator_.release(first.value());
    return cleared;
  }
  out->first = first.value();
  out->count = count.value();
  ++in_use_;
  return S::Ok;
}

NvKeplerStatus NvKeplerTagPool::release(const NvKeplerTags& tags) {
  if (!ready_ || !tags.valid() || tags.first > ~uint32_t{0} - tags.count) [[unlikely]] return S::BadArgument;
  // Cleared before it is given back, so the next owner never sees this one's compression state (9.7 step 5). A failed clear keeps the
  // range out of the pool: handing out tags in an unknown state would corrupt the next surface.
  const S cleared = nvk_ltc_cbc_clear(*bar0_, *time_, counts_, tags.first, tags.first + tags.count - 1);
  if (cleared != S::Ok) [[unlikely]] return cleared;
  if (!allocator_.release(tags.first)) [[unlikely]] return S::BadArgument;
  --in_use_;
  return S::Ok;
}

// ---- Address space ----

NvKeplerVm::NvKeplerVm(allocators::IAllocator& allocator, NvKeplerInstmem& instmem, NvKeplerTagPool* tags)
    : instmem_(instmem), tags_(tags), space_(allocator, instmem) {}

NvKeplerStatus NvKeplerVm::initialize() {
  if (!instmem_.ready() || space_.ready()) [[unlikely]] return S::BadState;
  mf::NvMemFifoSpaceConfig config;
  config.start = 0;
  config.bytes = uint64_t{1} << kVaBits;
  config.big_page_bytes = instmem_.big_page_bytes();
  if (!space_.initialize(instmem_.memfifo(), config)) [[unlikely]] return S::OutOfMemory;
  if (!small_va_.reset(kVaStart, kBigVaStart - kVaStart) || !big_va_.reset(kBigVaStart, config.bytes - kBigVaStart)) [[unlikely]] {
    space_.shutdown();
    return S::BadState;
  }
  return S::Ok;
}

void NvKeplerVm::shutdown() {
  space_.shutdown();
  small_va_ = RangeAllocator<1024>();
  big_va_ = RangeAllocator<1024>();
}

NvKeplerStatus NvKeplerVm::invalidate() {
  const Optional<mf::NvMemFifoPdb> root = space_.pdb();
  if (!root.has_value()) [[unlikely]] return S::BadState;
  return nvk_status_from_wait(mf::nvmf_tlb_invalidate(instmem_.memfifo(), instmem_.bar0(), instmem_.time(), root.value().aperture,
                                                      root.value().address, mf::nvmf_invalidate_from_type(kVmInvalidateType)));
}

NvKeplerStatus NvKeplerVm::join(ByteView block) {
  const Optional<mf::NvMemFifoPdb> root = space_.pdb();
  if (!root.has_value()) [[unlikely]] return S::BadState;
  return mf::nvmf_bind_instance_pdb(instmem_.memfifo(), block, root.value()) ? S::Ok : S::BadArgument;
}

NvKeplerStatus NvKeplerVm::map(const NvKeplerMapRequest& r, NvKeplerMapping* out) {
  if (out == nullptr || !space_.ready() || r.bytes == 0) [[unlikely]] return S::BadArgument;
  const uint8_t big = big_shift();
  const bool contiguous = r.pages.empty();
  uint8_t shift = r.page_shift;
  if (shift == 0) {
    if (!contiguous) [[unlikely]] return S::BadArgument;
    const uint64_t page = uint64_t{1} << big;
    shift = (aligned(r.va, page) && aligned(r.physical, page) && aligned(r.bytes, page)) ? big : 12;
  }
  if (shift != 12 && shift != big) [[unlikely]] return S::BadArgument;
  const uint64_t page = uint64_t{1} << shift;
  if (!aligned(r.va, page) || !aligned(r.bytes, page) || (contiguous && !aligned(r.physical, page))) [[unlikely]] return S::BadArgument;
  if (!contiguous && r.pages.size() != r.bytes >> shift) [[unlikely]] return S::BadArgument;

  NvKeplerMapping m;
  m.bytes = r.bytes;
  m.page_shift = shift;
  const bool big_page = shift == big;
  RangeAllocator<1024>& va_space = big_page ? big_va_ : small_va_;
  if (r.va == 0) {
    const Optional<uint64_t> va = va_space.allocate(r.bytes, page);
    if (!va.has_value()) return S::OutOfMemory;
    m.va = va.value();
    m.va_allocated = true;
  } else {
    const uint64_t low = big_page ? kBigVaStart : kVaStart;
    const uint64_t high = big_page ? (uint64_t{1} << kVaBits) : kBigVaStart;
    if (r.va < low || r.va > high - r.bytes) [[unlikely]] return S::BadArgument;
    m.va = r.va;
  }

  // 9.3: compression only for a compressed kind in VRAM on big pages, backed by tags. Without tags the space writes the uncompressed kind.
  const mf::NvMemFifoChip& chip = instmem_.memfifo();
  const bool compressible = r.compress && r.aperture == mf::NvMemFifoAperture::Vram && shift == big && mf::nvmf_kind_compressed(chip, r.kind);
  NvKeplerTags tags;
  uint32_t first = 0;
  if (compressible && r.object_tags.valid()) {
    tags = r.object_tags;
    const uint64_t line = uint64_t{tags.first} + (r.object_offset >> 17);
    if (line >= kTagLineLimit) [[unlikely]] {
      if (m.va_allocated) (void)va_space.release(m.va);
      return S::BadArgument;
    }
    first = static_cast<uint32_t>(line);
  } else if (compressible && tags_ != nullptr && tags_->ready()) {
    const S got = tags_->allocate(r.bytes, &m.own_tags);
    if (got == S::Ok) {
      tags = m.own_tags;
      first = tags.first;
    } else if (got != S::OutOfMemory) [[unlikely]] {
      if (m.va_allocated) (void)va_space.release(m.va);
      return got;
    }
  }

  mf::NvMemFifoMapRequest request;
  request.va = m.va;
  request.bytes = r.bytes;
  request.aperture = r.aperture;
  request.physical = r.physical;
  request.pages = r.pages;
  request.page_shift = shift;
  request.kind = r.kind;
  request.tags = tags.valid();
  request.comptag_first = first;
  request.attributes.read_only = r.read_only;
  request.attributes.privileged = r.privileged;
  request.attributes.volatile_ = r.volatile_default ? r.aperture == mf::NvMemFifoAperture::SystemCoherent : r.volatile_;
  const S mapped = nvk_status_from_map(space_.map(request));
  S status = mapped;
  if (mapped == S::Ok) {
    status = invalidate();
    if (status != S::Ok) [[unlikely]] (void)space_.unmap(m.va, m.bytes);
  }
  if (status != S::Ok) [[unlikely]] {
    if (m.own_tags.valid()) (void)tags_->release(m.own_tags);
    if (m.va_allocated) (void)va_space.release(m.va);
    return status;
  }
  *out = m;
  return S::Ok;
}

NvKeplerStatus NvKeplerVm::unmap(NvKeplerMapping* m) {
  if (m == nullptr || !m->valid() || !space_.ready()) [[unlikely]] return S::BadArgument;
  const S unmapped = nvk_status_from_map(space_.unmap(m->va, m->bytes));
  if (unmapped != S::Ok) [[unlikely]] return unmapped;
  // The TLB first, then the tags: a walker that still had the old PTE would otherwise compress through a freed tag range.
  const S flushed = invalidate();
  S status = flushed;
  if (m->own_tags.valid() && tags_ != nullptr) {
    const S released = tags_->release(m->own_tags);
    if (status == S::Ok) status = released;
  }
  if (m->va_allocated) (void)(m->page_shift == 12 ? small_va_ : big_va_).release(m->va);
  *m = NvKeplerMapping{};
  return status;
}

}  // namespace hardware::nv_kepler
