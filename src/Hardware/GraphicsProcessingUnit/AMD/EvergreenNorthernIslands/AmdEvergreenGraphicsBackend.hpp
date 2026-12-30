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

// The GPU side of AmdEvergreenGraphicsDevice over a running AmdEvergreenDevice: GTT buffers (system memory from the DMA allocator,
// bound into the client part of the GTT through the GART, 9.3) and IBs on the GFX ring (10.2) waited for with their fence.
//
// The client GTT space, [kGttDriverBytes, GTT end), is handed out by a RangeAllocator; a block's pages stay bound until it is
// released. The calls come from the graphics device, which is used from one thread at a time (ScheduledDevice), and the device is
// destroyed before the AmdEvergreenDevice stops; suspend keeps the bindings (the GART shadow), so nothing is redone at resume.
#pragma once

#if !defined(__aarch64__)

#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGraphicsDevice.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_evergreen {

class AmdEvergreenGraphicsBackend final : public AmdEvergreenGdBackend {
 public:
  static constexpr uint64_t kExecuteTimeoutUs = 10'000'000;   // the scheduler's lockup timeout (10.4)
  static constexpr uint32_t kMaxBlocks = 1024;                // GTT ranges handed out at once

  explicit AmdEvergreenGraphicsBackend(AmdEvergreenDevice& device);
  ~AmdEvergreenGraphicsBackend();
  AmdEvergreenGraphicsBackend(const AmdEvergreenGraphicsBackend&) = delete;
  AmdEvergreenGraphicsBackend& operator=(const AmdEvergreenGraphicsBackend&) = delete;

  // False when the client GTT space is empty (a GTT no larger than the driver's own buffers).
  [[nodiscard]] bool initialize();
  void set_display(IGraphicsProcessingUnit* display) { display_ = display; }

  const AmdEvergreenChip& chip() const override { return chip_; }
  uint32_t tile_config() const override { return device_.topology().tile_config; }
  bool running() override { return device_.running() && !device_.suspended(); }
  AmdEvergreenGdMemory* allocate(uint64_t bytes) override;
  void release(AmdEvergreenGdMemory* memory) override;
  [[nodiscard]] bool execute(uint64_t gpu_address, uint32_t dwords) override;
  IGraphicsProcessingUnit* display() override { return display_; }

  uint32_t blocks() const { return static_cast<uint32_t>(blocks_.count()); }

 private:
  struct Block : AmdEvergreenGdMemory {
    driver::DmaBuffer buffer;
    uint64_t gtt_offset = 0;
  };
  AmdEvergreenDevice& device_;
  AmdEvergreenChip chip_;
  IGraphicsProcessingUnit* display_ = nullptr;
  Hive<Block> blocks_;
  RangeAllocator<kMaxBlocks> space_;
  bool ready_ = false;
};

}  // namespace hardware::amd_evergreen

#endif  // !__aarch64__
