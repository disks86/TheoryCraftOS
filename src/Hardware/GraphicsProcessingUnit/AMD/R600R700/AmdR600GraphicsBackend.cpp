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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600GraphicsBackend.hpp"

#if defined(AMD_R600_GRAPHICS_DEVICE)

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Screen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"

namespace hardware::amd_r600 {

namespace {
constexpr uint64_t kPage = 4096;
}

AmdR600GraphicsBackend::AmdR600GraphicsBackend(allocators::IAllocator& allocator, const AmdR600Chip& chip, AmdR600Asic& asic,
                                               AmdR600DisplayStack* display)
    : allocator_(allocator), chip_(chip), asic_(&asic), tiling_(AmdR600Tiling::from(asic.engine())), display_(display), blocks_(allocator) {}

AmdR600GraphicsBackend::~AmdR600GraphicsBackend() {
  detach();
  blocks_.clear();   // (each DmaBuffer gives its memory back)
}

void AmdR600GraphicsBackend::detach() {
  if (!asic_) return;
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) {
    Block* b = blocks_.element(cursor);
    if (b->gpu_address != 0) asic_->unbind_gtt(b->gpu_address, b->bytes);
    b->gpu_address = 0;
  }
  asic_ = nullptr;
}

bool AmdR600GraphicsBackend::attach(AmdR600Asic& asic) {
  detach();
  const AmdR600Tiling now = AmdR600Tiling::from(asic.engine());
  if (now.banks != tiling_.banks || now.pipes != tiling_.pipes || now.group_bytes != tiling_.group_bytes) [[unlikely]] return false;
  asic_ = &asic;
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) {
    Block* b = blocks_.element(cursor);
    b->gpu_address = asic.bind_gtt(b->dma);
    if (b->gpu_address == 0) [[unlikely]] {
      detach();
      return false;
    }
  }
  return true;
}

AmdR600GdMemory* AmdR600GraphicsBackend::allocate(uint64_t bytes) {
  if (!asic_ || bytes == 0 || bytes > UINT64_MAX - (kPage - 1)) [[unlikely]] return nullptr;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  Block* b = blocks_.emplace();
  if (!b) [[unlikely]] return nullptr;
  // 4: 32 address bits on AGP and PCI, 40 on PCIe and the IGPs.
  const driver::DmaZone zone = chip_.dma_address_bits() <= 32 ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
  if (!b->dma.allocate(allocator_, rounded, kPage, zone)) [[unlikely]] {
    (void)blocks_.erase(b);
    return nullptr;
  }
  const uint64_t gpu = asic_->bind_gtt(b->dma);
  if (gpu == 0) [[unlikely]] {
    (void)blocks_.erase(b);
    return nullptr;
  }
  b->gpu_address = gpu;
  b->bytes = rounded;
  b->cpu = b->dma.view();
  return b;
}

void AmdR600GraphicsBackend::release(AmdR600GdMemory* memory) {
  if (!memory) return;
  // The block `memory` is (the device only hands back what allocate() returned). Found by address, not by a downcast: the
  // reinterpret_cast only forms the address the hive compares with its slots, and the element comes back typed from the hive.
  ObjectCursor cursor;
  if (!blocks_.cursor_of(reinterpret_cast<const Block*>(memory), &cursor)) [[unlikely]] return;
  Block* b = blocks_.element(cursor);
  if (static_cast<AmdR600GdMemory*>(b) != memory) [[unlikely]] return;
  if (asic_ && b->gpu_address != 0) asic_->unbind_gtt(b->gpu_address, b->bytes);
  (void)blocks_.erase(b);
}

bool AmdR600GraphicsBackend::execute(uint64_t gpu_address, uint32_t dwords) {
  if (!running() || dwords == 0) [[unlikely]] return false;
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) blocks_.element(cursor)->dma.clean();
  amd_radeon::IbSubmission submission;
  submission.ring = amd_radeon::RingIndex::Gfx;
  submission.address = gpu_address;
  submission.words = dwords;
  amd_radeon::AmdRadeonSync sync;
  amd_radeon::RingFence fence;
  if (asic_->scheduler().schedule(submission, sync, &fence) != amd_radeon::ScheduleStatus::Ok) [[unlikely]] return false;
  // The scheduler's lockup timeout (10 s unless the option changed it) bounds the wait; a hang is reported, and recovery is the
  // device's (15).
  const bool done = asic_->scheduler().wait(fence, 10'000'000) == amd_radeon::ScheduleStatus::Ok;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) blocks_.element(cursor)->dma.invalidate();
  return done;
}

IGraphicsProcessingUnit* AmdR600GraphicsBackend::display() { return display_ ? display_->screen() : nullptr; }

}  // namespace hardware::amd_r600

#endif  // AMD_R600_GRAPHICS_DEVICE
