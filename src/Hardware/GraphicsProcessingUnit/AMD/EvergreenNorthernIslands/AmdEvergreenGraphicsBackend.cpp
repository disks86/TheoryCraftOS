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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGraphicsBackend.hpp"

#if !defined(__aarch64__)

namespace hardware::amd_evergreen {

namespace {
constexpr uint64_t kPage = amd_radeon::kGpuPageBytes;
}

AmdEvergreenGraphicsBackend::AmdEvergreenGraphicsBackend(AmdEvergreenDevice& device)
    : device_(device), chip_(device.chip()), blocks_(device.allocator()) {}

AmdEvergreenGraphicsBackend::~AmdEvergreenGraphicsBackend() {
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) {
    Block* block = blocks_.element(cursor);
    device_.unbind_client_gtt(block->gtt_offset, block->buffer.size());
  }
  blocks_.clear();   // frees the buffers
}

bool AmdEvergreenGraphicsBackend::initialize() {
  const uint64_t total = device_.gtt_bytes();
  const uint64_t start = (AmdEvergreenDevice::kGttDriverBytes + kPage - 1) & ~(kPage - 1);
  if (total <= start || !space_.reset(start, total - start)) [[unlikely]] return false;
  ready_ = true;
  return true;
}

AmdEvergreenGdMemory* AmdEvergreenGraphicsBackend::allocate(uint64_t bytes) {
  if (!ready_ || bytes == 0 || bytes > (uint64_t{1} << 32) || !running()) [[unlikely]] return nullptr;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  Block* block = blocks_.emplace();
  if (block == nullptr) [[unlikely]] return nullptr;
  const Optional<uint64_t> offset = space_.allocate(rounded, kPage);
  if (!offset.has_value() || !block->buffer.allocate(device_.allocator(), rounded, kPage)) [[unlikely]] {
    if (offset.has_value()) (void)space_.release(*offset);
    (void)blocks_.erase(block);
    return nullptr;
  }
  if (!device_.bind_client_gtt(block->buffer, *offset)) [[unlikely]] {
    device_.unbind_client_gtt(*offset, rounded);   // a bind that failed half way leaves no page behind
    (void)space_.release(*offset);
    (void)blocks_.erase(block);
    return nullptr;
  }
  block->gtt_offset = *offset;
  block->gpu_address = device_.gtt_address(*offset);
  block->bytes = rounded;
  block->cpu = block->buffer.view();
  block->cpu.fill(0);
  return block;
}

void AmdEvergreenGraphicsBackend::release(AmdEvergreenGdMemory* memory) {
  Block* block = static_cast<Block*>(memory);
  if (memory == nullptr || !blocks_.contains(block)) [[unlikely]] return;
  // The device waited for every IB it sent (execute), so no work still reads the pages.
  device_.unbind_client_gtt(block->gtt_offset, block->buffer.size());
  (void)space_.release(block->gtt_offset);
  (void)blocks_.erase(block);
}

bool AmdEvergreenGraphicsBackend::execute(uint64_t gpu_address, uint32_t dwords) {
  return device_.run_gfx_ib(gpu_address, dwords, kExecuteTimeoutUs);
}

}  // namespace hardware::amd_evergreen

#endif  // !__aarch64__
