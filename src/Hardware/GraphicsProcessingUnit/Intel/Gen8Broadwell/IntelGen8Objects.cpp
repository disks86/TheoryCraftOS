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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Objects.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"

namespace hardware::intel_gen8 {

namespace {
constexpr uint64_t kPage = 4096;
}

// ---------------------------------------------------------------- Gen8GgttBuffer

MemStatus Gen8GgttBuffer::allocate(allocators::IAllocator& allocator, intel_mem::IntelMemGgtt& ggtt, uint64_t bytes, CacheLevel cache,
                                   const intel_mem::GgttPlacement& placement) {
  release();
  if (bytes == 0 || bytes > (uint64_t{1} << 32)) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  if (!buffer_.allocate(allocator, rounded, kPage, driver::DmaZone::Anywhere)) [[unlikely]] return MemStatus::OutOfMemory;
  uint64_t address = 0;
  MemStatus s = ggtt.allocate(rounded, placement, &address);
  if (s != MemStatus::Ok) [[unlikely]] {
    buffer_.release();
    return s;
  }
  buffer_.clean();   // the zeroes reach memory before the GPU can read the block
  s = ggtt.bind_contiguous(address, buffer_.bus(), rounded, cache);
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)ggtt.release(address);
    buffer_.release();
    return s;
  }
  ggtt_ = &ggtt;
  address_ = address;
  return MemStatus::Ok;
}

void Gen8GgttBuffer::release() {
  if (ggtt_ != nullptr) (void)ggtt_->release(address_);   // the entries go back to scratch before the pages are reused
  ggtt_ = nullptr;
  address_ = 0;
  buffer_.release();
}

// ---------------------------------------------------------------- IntelGen8Context

IntelGen8Context::IntelGen8Context(const Gen8DeviceInfo& device, const intel_mem::IntelMemDevice& mem_device)
    : device_(device), mem_device_(mem_device), writer_(device, mem_device) {}

void IntelGen8Context::release() {
  sched_.reset();
  timeline_.release();
  ring_memory_.release();
  image_.release();
}

MemStatus IntelGen8Context::write_image(ConstByteView default_image) {
  const MemStatus s = default_image.empty() ? writer_.create(params_, image_.dwords())
                                            : writer_.create_from_default(params_, image_.dwords(), default_image);
  image_.clean();
  return s;
}

MemStatus IntelGen8Context::build(allocators::IAllocator& allocator, intel_mem::IntelMemGgtt& ggtt, const Gen8ContextConfig& config,
                                  ConstByteView default_image) {
  release();
  if (config.vm == nullptr || !config.vm->ready() || config.engine >= Gen8Engine::Count || !gen8_has_engine(device_, config.engine)) [[unlikely]]
    return MemStatus::BadArgument;
  uint64_t pdp[4] = {};
  if (!config.vm->context_pdps(pdp)) [[unlikely]] return MemStatus::BadArgument;
  uint32_t image_bytes = 0;
  MemStatus s = IntelGen8ContextImage::image_bytes(mem_device_, config.engine, &image_bytes);
  if (s != MemStatus::Ok) [[unlikely]] return s;

  // 9.2: the image, the ring and the timeline are GPU objects in the GGTT (cached: LLC on Broadwell, snooped on Cherryview, 9.3).
  if ((s = image_.allocate(allocator, ggtt, image_bytes, CacheLevel::Cached)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = ring_memory_.allocate(allocator, ggtt, config.ring_bytes, CacheLevel::Cached)) != MemStatus::Ok ||
      (s = timeline_.allocate(allocator, ggtt, kPage, CacheLevel::Cached)) != MemStatus::Ok) [[unlikely]] {
    release();
    return s;
  }
  if ((s = ring_.init(ring_memory_.dwords(), ring_memory_.ggtt(), mem_device_)) != MemStatus::Ok) [[unlikely]] {
    release();
    return s;
  }

  params_ = Gen8ContextParams{};
  params_.engine = config.engine;
  params_.image_ggtt = image_.ggtt();
  params_.ring_ggtt = ring_memory_.ggtt();
  params_.ring_size = static_cast<uint32_t>(ring_memory_.bytes());
  if (config.vm->legacy_32bit()) {
    for (uint32_t i = 0; i < 4; ++i) params_.page_directories[i] = pdp[i];
  } else {
    params_.pml4 = pdp[0];
  }
  params_.wa_batch_ggtt = config.wa_batch_ggtt;
  params_.wa_batch_bytes = config.wa_batch_bytes;
  params_.power_clock_state = config.power_clock_state;
  if ((s = write_image(default_image)) != MemStatus::Ok) [[unlikely]] {
    release();
    return s;
  }

  Gen8SchedContextConfig c;
  c.ring = &ring_;
  c.image = &writer_.logical();
  c.lrca = image_.ggtt();
  c.timeline = timeline_.dwords();
  c.seqno_dword = kSeqnoDword;
  c.seqno_ggtt = static_cast<uint32_t>(timeline_.ggtt() + hw::kHwspSequenceOffset);
  if (config.vm->legacy_32bit())
    for (uint32_t i = 0; i < 4; ++i) c.pdp[i] = pdp[i];
  sched_.emplace(c);
  return MemStatus::Ok;
}

MemStatus IntelGen8Context::rebuild(ConstByteView default_image) {
  if (!sched_.has_value()) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = write_image(default_image);
  sched_.value().mark_image_modified();
  return s;
}

}  // namespace hardware::intel_gen8
