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

// What a Maxwell / Pascal discrete GPU lends its ACR (docs/Hardware/Nvidia/MaxwellPascal.md 8.5 and 8.6 step 2), over the device's memory
// stage (NvMaxwellMemory):
//
//   - the WPR area: one VRAM block of the size and alignment 8.5 gives (GM200/GP100: the WPR itself; GP102..GP108: twice that, the shadow
//     in the lower half). The image is written through the PRAMIN window and flushed (0x070000); a write that does not start or end on a
//     word keeps the neighbouring bytes (read, merge, write).
//   - the ACR address space (8.6 step 2: "a VMM (9) with its own 4 KiB instance block"): a GPU address space of the chip's format and big
//     page size, tables in coherent system memory like the BAR spaces, created on first use. Its instance block is 4 KiB of VRAM written
//     whole (zero but for the root words of 9.1) and flushed before the falcon binds it.
//   - the HS image copies: coherent system memory (the GPU snoops the aperture, so the Falcon unit's patches right before the run are
//     seen), one block per image, mapped at 4 KiB pages into the ACR space from 1 MiB up with an unmapped 4 KiB page after each, so that a
//     DMA past an image faults instead of reading its neighbour, and VA 0 stays unmapped. The TLB of the space is invalidated after
//     every map and unmap.
//
// release() gives everything back: the copies unmapped (and the TLB invalidated) and freed, the space shut down, the instance block and the
// WPR area returned to the VRAM allocator. A dead GPU gets no register writes. The Tegra chips have no VRAM and are the Tegra unit's: the
// WPR there is a carve-out (8.5), so a system-memory WPR is refused (Unsupported).
//
// Not synchronized: the device calls it under its bring-up lock (NvMaxwellSecureBoot runs inside start(), stop() and resume).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellSecureBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "ObjectContainer/Hive.hpp"

namespace hardware::nv_maxwell {

// The ACR address space: 1 GiB from VA 0, the HS copies from 1 MiB up.
inline constexpr uint64_t kNvMaxwellAcrSpaceBytes = uint64_t{1} << 30;
inline constexpr uint64_t kNvMaxwellAcrFirstVa = uint64_t{1} << 20;

struct NvMaxwellAcrMemoryReport {
  NvMaxwellVramBlock wpr;          // the WPR area (8.5)
  NvMaxwellVramBlock instance;     // the ACR space's instance block
  uint32_t hs_images = 0;          // HS copies mapped
  uint64_t next_va = 0;            // where the next copy goes
  bool space_ready = false;
};

class NvMaxwellAcrMemory final : public INvMaxwellAcrMemory {
 public:
  // `memory` must be running (its chip, VRAM allocator and system tables are used) for as long as anything is allocated here.
  NvMaxwellAcrMemory(allocators::IAllocator& allocator, NvMaxwellMemory& memory, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
  ~NvMaxwellAcrMemory() { release(); }
  NvMaxwellAcrMemory(const NvMaxwellAcrMemory&) = delete;
  NvMaxwellAcrMemory& operator=(const NvMaxwellAcrMemory&) = delete;

  // INvMaxwellAcrMemory. BadArgument without a running memory stage, for a zero size, an alignment that is not a power of two, or a write
  // outside the WPR area; InUse for a second WPR area; Unsupported for a WPR in system memory; OutOfMemory when VRAM, system memory or the
  // ACR space's VA runs out (nothing is kept from the failed call); Timeout / DeviceLost / PrivError from the window, flush or invalidate.
  [[nodiscard]] NvMaxwellStatus allocate_wpr(uint64_t bytes, uint64_t alignment, bool video_memory, uint64_t* address) override;
  [[nodiscard]] NvMaxwellStatus write_wpr(uint64_t offset, ConstByteView bytes) override;
  [[nodiscard]] NvMaxwellStatus allocate_hs(uint64_t bytes, ByteView* cpu, uint64_t* address) override;
  [[nodiscard]] NvMaxwellStatus acr_instance(nv_falcon::NvFalconInstanceTarget* target, uint64_t* address) override;
  void release() override;

  const NvMaxwellAcrMemoryReport& report() const { return report_; }
  const NvMaxwellAddressSpace& space() const { return space_; }

 private:
  struct HsCopy {
    driver::DmaBuffer buffer;
    uint64_t va = 0;
    uint64_t mapped_bytes = 0;
  };

  [[nodiscard]] NvMaxwellStatus ensure_space();
  [[nodiscard]] NvMaxwellStatus write_partial(uint64_t address, ConstByteView bytes);
  bool alive() const;

  allocators::IAllocator& allocator_;
  NvMaxwellMemory& memory_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvMaxwellAddressSpace space_;
  Hive<HsCopy> copies_;
  NvMaxwellAcrMemoryReport report_;
};

}  // namespace hardware::nv_maxwell
