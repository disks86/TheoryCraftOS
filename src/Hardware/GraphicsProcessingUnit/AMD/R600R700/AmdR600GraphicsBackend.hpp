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

// The GPU behind AmdR600GraphicsDevice on the real chip (docs/Hardware/AMD/R600R700.md 9.3, 10.6): GTT blocks of DMA memory bound
// through the GART (AmdR600Asic::bind_gtt; below 4 GiB when the chip's DMA mask is 32 bits, 4), IBs scheduled on the GFX ring through
// the radeon scheduler and waited for (the scheduler's lockup timeout decides a hang), and the display stack's screen for present().
//
// A rebuild of the sequence driver (a resume whose start-up had to begin again, 7.2) replaces the AmdR600Asic and its GART: detach()
// gives every range back to the old one and keeps the memory (system memory survives), attach() binds every block into the new one.
// The device reads a block's GPU address only when it writes the relocations of an IB, so the new addresses are taken up at the next
// submit, and the client's buffers, images and pipelines stay valid. While detached the GPU is not running (submit() answers so) and
// no memory is handed out.
//
// Cache maintenance: before each IB every block is cleaned (the CPU's writes reach memory: vertex data, textures, constants, the IB
// itself), after it every block is invalidated (the CPU then reads what the GPU wrote: read_pixels, present). The GART maps the pages
// snooped on PCIe, but the cleaning keeps the order right on the platforms where it is not.
#pragma once

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600GraphicsDevice.hpp"

#if defined(AMD_R600_GRAPHICS_DEVICE)

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Asic.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DisplayStack.hpp"
#include "ObjectContainer/Hive.hpp"

namespace hardware::amd_r600 {

class AmdR600GraphicsBackend final : public AmdR600GdBackend {
 public:
  // `display` may be null (no present); the screen is asked for at each present, so a display that came up later is used.
  AmdR600GraphicsBackend(allocators::IAllocator& allocator, const AmdR600Chip& chip, AmdR600Asic& asic, AmdR600DisplayStack* display);
  ~AmdR600GraphicsBackend();
  AmdR600GraphicsBackend(const AmdR600GraphicsBackend&) = delete;
  AmdR600GraphicsBackend& operator=(const AmdR600GraphicsBackend&) = delete;

  const AmdR600Chip& chip() const override { return chip_; }
  AmdR600Tiling tiling() const override { return tiling_; }
  bool running() override { return asic_ && asic_->running() && !asic_->suspended() && asic_->accelerated(); }
  AmdR600GdMemory* allocate(uint64_t bytes) override;
  void release(AmdR600GdMemory* memory) override;
  [[nodiscard]] bool execute(uint64_t gpu_address, uint32_t dwords) override;
  IGraphicsProcessingUnit* display() override;

  uint64_t blocks() const { return blocks_.count(); }
  bool attached() const { return asic_ != nullptr; }
  // Every range back to the sequence driver that is going away; the memory stays.
  void detach();
  // Every block bound into `asic` (the new sequence driver of the same chip). False, and detached again, when the GTT has no room for
  // all of them or the engine set-up differs (the depth images' tiling would not match).
  [[nodiscard]] bool attach(AmdR600Asic& asic);

 private:
  struct Block : AmdR600GdMemory {
    driver::DmaBuffer dma;
  };

  allocators::IAllocator& allocator_;
  const AmdR600Chip& chip_;
  AmdR600Asic* asic_;
  AmdR600Tiling tiling_;
  AmdR600DisplayStack* display_;
  Hive<Block> blocks_;
};

}  // namespace hardware::amd_r600

#endif  // AMD_R600_GRAPHICS_DEVICE
