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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGraphicsQueue.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGtHardware.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

namespace {
constexpr uint64_t kPage = 4096;
}  // namespace

MemStatus XeLpGtBatchRunner::run_render_batch(ArrayView<const uint32_t> batch) {
  return gt_.run_kernel_batch(intel_mem::EngineClass::Render, batch, kTimeoutUs);
}

// The runner appends MI_BATCH_BUFFER_END: one dword less than the GT takes.
uint32_t XeLpGtBatchRunner::max_batch_dwords() const { return IntelXeLpGtHardware::kKernelBatchMaxDwords - 1; }

XeLpRenderQueue::XeLpRenderQueue(allocators::IAllocator& allocator, XeLpPpgtt& vm, IXeLpBatchRunner& runner, const XeLpIdentity& identity,
                                 const XeLpFeatures& features, const XeLpTopology& topology)
    : allocator_(allocator), vm_(vm), runner_(runner), identity_(identity), features_(features), topology_(topology) {
  window_ok_ = window_.reset(kWindowStart, kWindowBytes);
}

XeLpRenderQueue::~XeLpRenderQueue() = default;

MemStatus XeLpRenderQueue::map_range(uint64_t bus, uint64_t bytes, uint64_t alignment, uint64_t* gpu) {
  if (!window_ok_) [[unlikely]] return MemStatus::NotReady;
  if (bytes == 0 || (bytes & (kPage - 1)) != 0 || (bus & (kPage - 1)) != 0 || alignment < kPage || (alignment & (alignment - 1)) != 0)
      [[unlikely]]
    return MemStatus::BadArgument;
  const Optional<uint64_t> at = window_.allocate(bytes, alignment);
  if (!at) [[unlikely]] return MemStatus::NoSpace;
  XeLpMapping mapping;
  mapping.cache = intel_mem::CacheLevel::Cached;
  const MemStatus st = vm_.map(*at, bus, bytes, mapping);
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)window_.release(*at);
    return st;
  }
  mapped_bytes_ += bytes;
  *gpu = *at;
  return MemStatus::Ok;
}

void XeLpRenderQueue::unmap_range(uint64_t gpu) {
  uint64_t bytes = 0;
  const Optional<RangeAllocator<1024>::Range> r = window_.allocation_containing(gpu);
  if (!r || r->start != gpu) [[unlikely]] return;
  // The window keeps the range allocated when the PPGTT cannot unmap it: a stale translation must not be handed out again.
  if (vm_.unmap(gpu, r->bytes) != MemStatus::Ok) [[unlikely]] return;
  if (window_.release(gpu, &bytes)) mapped_bytes_ -= bytes;
}

MemStatus XeLpRenderQueue::allocate(uint64_t bytes, uint64_t alignment, XeLpGpuMemory* out) {
  if (out == nullptr || bytes == 0 || bytes > kWindowBytes || alignment < kPage || (alignment & (alignment - 1)) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  XeLpGpuMemory m;
  // The memory itself only needs page alignment: the GPU address carries the alignment the surface rules ask for.
  if (!m.memory.allocate(allocator_, (bytes + kPage - 1) & ~(kPage - 1), kPage, driver::DmaZone::Anywhere)) [[unlikely]]
    return MemStatus::OutOfMemory;
  uint64_t gpu = 0;
  const MemStatus st = map_range(m.memory.bus(), m.memory.size(), alignment, &gpu);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  m.gpu = gpu;
  *out = static_cast<XeLpGpuMemory&&>(m);
  return MemStatus::Ok;
}

void XeLpRenderQueue::release(XeLpGpuMemory& memory) {
  if (!memory.valid()) return;
  unmap_range(memory.gpu);
  memory.memory.release();
  memory.gpu = 0;
}

MemStatus XeLpRenderQueue::map_tables(uint64_t bus, uint64_t bytes, uint64_t alignment, uint64_t* gpu) {
  if (gpu == nullptr) [[unlikely]] return MemStatus::BadArgument;
  return map_range(bus, bytes, alignment < kPage ? kPage : alignment, gpu);
}

void XeLpRenderQueue::unmap_tables(uint64_t gpu, uint64_t bytes) {
  (void)bytes;
  unmap_range(gpu);
}

}  // namespace hardware::intel_xelp
