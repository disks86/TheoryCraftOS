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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMemory.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_gmu {
namespace {

constexpr uint32_t kKiB = 1024, kMiB = 1024 * 1024;
constexpr uint32_t kDummyAddress = 0x60000000u;
constexpr uint32_t kFixedDebugAddress = 0x60400000u;
constexpr uint32_t kIcacheAddress = 0x00004000u;
constexpr uint32_t kDcacheAddress = 0x00044000u;

// A range rounded out to whole pages; false when it would wrap the 32-bit address space.
bool page_range(uint32_t address, uint32_t bytes, uint32_t* start, uint32_t* length) {
  if (bytes == 0) [[unlikely]] return false;
  const uint64_t first = address & ~uint64_t{AdrenoGmuBuffers::kPage - 1};
  const uint64_t end = (uint64_t{address} + bytes + AdrenoGmuBuffers::kPage - 1) & ~uint64_t{AdrenoGmuBuffers::kPage - 1};
  if (end > uint64_t{1} << 32) [[unlikely]] return false;
  *start = static_cast<uint32_t>(first);
  *length = static_cast<uint32_t>(end - first);
  return true;
}

bool overlaps(uint32_t a, uint32_t a_bytes, uint32_t b, uint32_t b_bytes) {
  return uint64_t{a} < uint64_t{b} + b_bytes && uint64_t{b} < uint64_t{a} + a_bytes;
}

// The part of [start, start + bytes) inside the non-cached allocation window, which the window bookkeeping must know about.
bool clip_to_uncached(uint32_t start, uint32_t bytes, uint32_t* clipped_start, uint32_t* clipped_bytes) {
  const uint64_t lo = start > AdrenoGmuBuffers::kUncachedStart ? start : AdrenoGmuBuffers::kUncachedStart;
  const uint64_t end = uint64_t{start} + bytes;
  const uint64_t hi = end < AdrenoGmuBuffers::kUncachedEnd ? end : AdrenoGmuBuffers::kUncachedEnd;
  if (lo >= hi) return false;
  *clipped_start = static_cast<uint32_t>(lo);
  *clipped_bytes = static_cast<uint32_t>(hi - lo);
  return true;
}

// Writes `payload` (whole dwords, checked by the parser) one dword per register from `first_register`.
void write_tcm(AdrenoGmuRegisterMap& map, uint32_t first_register, ConstByteView payload) {
  ByteReader reader(payload);
  uint32_t reg = first_register;
  while (reader.remaining() >= 4) {
    map.gmu_write(reg, reader.le32());
    ++reg;
  }
}

}  // namespace

AdrenoGmuBuffers::Status AdrenoGmuBuffers::allocate(const ChipInfo& chip, PowerControl power, IAdrenoGmuMemory& memory, uint32_t log_bytes) {
  release();
  if (power != PowerControl::LegacyGmu && power != PowerControl::Gmu) [[unlikely]] return Status::NotGmu;
  if (log_bytes == 0 || (log_bytes & (kPage - 1)) != 0 || log_bytes > kMaxLogBytes) [[unlikely]] return Status::BadRequest;
  memory_ = &memory;
  layout_ = gmu_layout(chip);
  if (!uncached_.reset(kUncachedStart, kUncachedEnd - kUncachedStart)) [[unlikely]] {
    release();
    return Status::NoSpace;
  }
  const Generation g = generation(chip);
  const bool big = is_a660_family(chip) || g != Generation::A6xx;   // A660 family, A7xx, A8xx
  Status status = map_fixed(kDummy, kDummyAddress, big ? 16 * kKiB : 4 * kKiB, true);
  if (status == Status::Ok && big) status = map_fixed(kDebug, kFixedDebugAddress, 7 * 4 * kKiB, false);
  if (status == Status::Ok && is_a630_family(chip)) status = map_anywhere(kDebug, 16 * kKiB);
  if (status == Status::Ok && (is_a650_family(chip) || g != Generation::A6xx)) status = map_fixed(kIcache, kIcacheAddress, 16 * kMiB - 16 * kKiB, true);
  if (status == Status::Ok && is_a640_family(chip)) {
    status = map_fixed(kIcache, kIcacheAddress, 256 * kKiB - 16 * kKiB, true);
    if (status == Status::Ok) status = map_fixed(kDcache, kDcacheAddress, 256 * kKiB - 16 * kKiB, true);
  }
  if (status == Status::Ok) status = map_anywhere(kLog, log_bytes);
  if (status == Status::Ok) status = map_anywhere(kHfi, 16 * kKiB);
  if (status != Status::Ok) [[unlikely]] release();
  return status;
}

AdrenoGmuBuffers::Status AdrenoGmuBuffers::map_fixed(Kind kind, uint32_t address, uint32_t bytes, bool in_layout) {
  uint32_t clipped = 0, clipped_bytes = 0;
  if (clip_to_uncached(address, bytes, &clipped, &clipped_bytes) && !uncached_.reserve(clipped, clipped_bytes)) [[unlikely]] return Status::Overlap;
  IAdrenoGmuMemory::Mapping mapping;
  if (!memory_->map(address, bytes, IAdrenoGmuMemory::Access::Privileged, &mapping)) [[unlikely]] return Status::MapFailed;
  buffer_[kind] = mapping;
  if (in_layout && !add_to_layout(mapping)) [[unlikely]] return Status::TooMany;
  return Status::Ok;
}

AdrenoGmuBuffers::Status AdrenoGmuBuffers::map_anywhere(Kind kind, uint32_t bytes) {
  const Optional<uint64_t> address = uncached_.allocate(bytes, kPage);
  if (!address.has_value()) [[unlikely]] return Status::NoSpace;
  IAdrenoGmuMemory::Mapping mapping;
  if (!memory_->map(static_cast<uint32_t>(address.value()), bytes, IAdrenoGmuMemory::Access::WriteCombined, &mapping)) [[unlikely]] {
    (void)uncached_.release(address.value());
    return Status::MapFailed;
  }
  buffer_[kind] = mapping;
  return Status::Ok;
}

bool AdrenoGmuBuffers::add_to_layout(const IAdrenoGmuMemory::Mapping& mapping) {
  const uint32_t index = layout_.buffer_count;
  if (!layout_.add_buffer(mapping.gmu_address, mapping.bytes)) [[unlikely]] return false;
  layout_view_[index] = mapping.host;
  return true;
}

AdrenoGmuBuffers::Status AdrenoGmuBuffers::back_requests(ArrayView<const AdrenoGmuImage::Request> requests) {
  if (!memory_) [[unlikely]] return Status::NotGmu;
  const uint32_t first_new = request_count_;
  const uint32_t layout_before = layout_.buffer_count;
  Status status = Status::Ok;
  for (const AdrenoGmuImage::Request& request : requests) {
    if (request.bytes == 0 || uint64_t{request.address} + request.bytes > uint64_t{1} << 32) [[unlikely]] {
      status = Status::BadRequest;
      break;
    }
    bool covered = false;
    for (uint32_t i = 0; i < layout_.buffer_count && !covered; ++i) covered = layout_.buffers[i].contains(request.address, request.bytes);
    if (covered) continue;
    uint32_t start = 0, bytes = 0;
    if (!page_range(request.address, request.bytes, &start, &bytes)) [[unlikely]] {
      status = Status::BadRequest;
      break;
    }
    // A request that only partly overlaps memory the GMU already has cannot be mapped beside it.
    bool clash = false;
    for (const IAdrenoGmuMemory::Mapping& existing : buffer_) clash |= existing.bytes != 0 && overlaps(start, bytes, existing.gmu_address, existing.bytes);
    for (uint32_t i = 0; i < request_count_; ++i) clash |= overlaps(start, bytes, request_[i].gmu_address, request_[i].bytes);
    if (clash) [[unlikely]] {
      status = Status::Overlap;
      break;
    }
    if (request_count_ == kMaxRequests || layout_.buffer_count == GmuLayout::kMaxBuffers) [[unlikely]] {
      status = Status::TooMany;
      break;
    }
    uint32_t clipped = 0, clipped_bytes = 0;
    if (clip_to_uncached(start, bytes, &clipped, &clipped_bytes) && !uncached_.reserve(clipped, clipped_bytes)) [[unlikely]] {
      status = Status::Overlap;
      break;
    }
    IAdrenoGmuMemory::Mapping mapping;
    if (!memory_->map(start, bytes, IAdrenoGmuMemory::Access::Privileged, &mapping)) [[unlikely]] {
      status = Status::MapFailed;
      break;
    }
    request_[request_count_++] = mapping;
    if (!add_to_layout(mapping)) [[unlikely]] {
      status = Status::TooMany;
      break;
    }
  }
  if (status == Status::Ok) return status;
  // Undo this call: its mappings and layout entries go. (A reservation in the window bookkeeping cannot be given back; the range stays unusable
  // for buffers without a fixed address, which is harmless: the window is 512 MiB and the GMU only ever asks for the same ranges again.)
  while (request_count_ > first_new) {
    --request_count_;
    memory_->unmap(request_[request_count_]);
    request_[request_count_] = IAdrenoGmuMemory::Mapping{};
  }
  for (uint32_t i = layout_before; i < layout_.buffer_count; ++i) layout_view_[i] = ByteView();
  layout_.buffer_count = layout_before;
  return status;
}

AdrenoGmuBuffers::Status AdrenoGmuBuffers::map_extra(uint32_t bytes, IAdrenoGmuMemory::Mapping* out) {
  if (!memory_) [[unlikely]] return Status::NotGmu;
  if (bytes == 0 || (bytes & (kPage - 1)) != 0) [[unlikely]] return Status::BadRequest;
  if (extra_count_ == kMaxExtras) [[unlikely]] return Status::TooMany;
  const Optional<uint64_t> address = uncached_.allocate(bytes, kPage);
  if (!address.has_value()) [[unlikely]] return Status::NoSpace;
  IAdrenoGmuMemory::Mapping mapping;
  if (!memory_->map(static_cast<uint32_t>(address.value()), bytes, IAdrenoGmuMemory::Access::WriteCombined, &mapping)) [[unlikely]] {
    (void)uncached_.release(address.value());
    return Status::MapFailed;
  }
  extra_[extra_count_++] = mapping;
  *out = mapping;
  return Status::Ok;
}

bool AdrenoGmuBuffers::unmap_extra(uint32_t gmu_address) {
  for (uint32_t i = 0; i < extra_count_; ++i) {
    if (extra_[i].gmu_address != gmu_address) continue;
    memory_->unmap(extra_[i]);
    (void)uncached_.release(gmu_address);
    extra_[i] = extra_[extra_count_ - 1];
    extra_[--extra_count_] = IAdrenoGmuMemory::Mapping{};
    return true;
  }
  return false;
}

void AdrenoGmuBuffers::release() {
  if (memory_) {
    for (uint32_t i = extra_count_; i > 0; --i) memory_->unmap(extra_[i - 1]);
    for (uint32_t i = request_count_; i > 0; --i) memory_->unmap(request_[i - 1]);
    for (uint32_t i = kKindCount; i > 0; --i) {
      if (buffer_[i - 1].bytes != 0) memory_->unmap(buffer_[i - 1]);
    }
  }
  for (IAdrenoGmuMemory::Mapping& mapping : buffer_) mapping = IAdrenoGmuMemory::Mapping{};
  for (IAdrenoGmuMemory::Mapping& mapping : request_) mapping = IAdrenoGmuMemory::Mapping{};
  for (IAdrenoGmuMemory::Mapping& mapping : extra_) mapping = IAdrenoGmuMemory::Mapping{};
  extra_count_ = 0;
  for (ByteView& view : layout_view_) view = ByteView();
  request_count_ = 0;
  layout_ = GmuLayout();
  memory_ = nullptr;
}

const char* gmu_load_status_name(GmuLoadStatus status) {
  switch (status) {
    case GmuLoadStatus::Ok: return "ok";
    case GmuLoadStatus::NotParsed: return "image not parsed against this layout";
    case GmuLoadStatus::NoBacking: return "block in a buffer without memory";
  }
  return "?";
}

namespace {

GmuLoadStatus load(AdrenoGmuRegisterMap& map, const AdrenoGmuImage& image, const GmuLayout& layout, const AdrenoGmuBuffers* buffers) {
  bool no_backing = false;
  const bool walked = image.for_each_block(layout, [&](const GmuBlock& block) {
    switch (block.target) {
      case GmuBlock::Target::Itcm:
        write_tcm(map, reg::gmu::kGmuCm3ItcmStart + block.offset / 4, block.payload);
        return true;
      case GmuBlock::Target::Dtcm:
        write_tcm(map, reg::gmu::kGmuCm3DtcmStart + block.offset / 4, block.payload);
        return true;
      case GmuBlock::Target::Buffer: {
        ByteView destination;
        if (!buffers || !buffers->layout_view(block.buffer).try_subview(block.offset, block.bytes, &destination)) [[unlikely]] {
          no_backing = true;
          return false;
        }
        (void)destination.copy_from(block.payload);
        driver::dma_clean(destination);
        return true;
      }
    }
    return false;
  });
  if (no_backing) [[unlikely]] return GmuLoadStatus::NoBacking;
  if (!walked) [[unlikely]] return GmuLoadStatus::NotParsed;
  device_write_barrier();   // the TCM writes reach the GMU before the core is released
  return GmuLoadStatus::Ok;
}

}  // namespace

GmuLoadStatus load_gmu_image(AdrenoGmuRegisterMap& map, const AdrenoGmuImage& image, const AdrenoGmuBuffers& buffers) {
  return load(map, image, buffers.layout(), &buffers);
}

GmuLoadStatus load_gmu_image(AdrenoGmuRegisterMap& map, const AdrenoGmuImage& image, const GmuLayout& layout) {
  return load(map, image, layout, nullptr);
}

}  // namespace hardware::adreno_gmu
