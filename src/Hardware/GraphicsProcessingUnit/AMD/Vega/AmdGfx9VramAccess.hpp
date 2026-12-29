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

// CPU access to VRAM (Vega.md 4.1, 9.1; AmdgpuCore.md 6.4): through the frame-buffer aperture (BAR 0) for the part of VRAM the BAR
// shows, and through MM_INDEX / MM_INDEX_HI / MM_DATA (AmdCoreMmio::vram_read32 / vram_write32) for the rest, so that every byte of VRAM
// is reachable whatever the BAR size (the shared layer cannot tell this unit how large BAR 0 is: integration request R3).
//
// A 64-bit entry the GPU reads while the CPU writes it (a GART PTE) is written so that the GPU never sees a VALID entry with a stale half:
// an entry with VALID (bit 0) is written high word first, an entry without VALID low word first.
//
// The aperture is not synchronized here: callers that write the same words serialize themselves (the GART table has one owner).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"

namespace hardware::amd_gfx9 {

class AmdGfx9VramAccess {
 public:
  // `aperture` may be null (no BAR 0 window: every access goes through MM_INDEX). Only the first min(aperture length, vram_bytes) bytes
  // are used through it.
  AmdGfx9VramAccess(amd_core::AmdCoreMmio& mmio, driver::IRegisterSpace* aperture, uint64_t vram_bytes)
      : mmio_(mmio), aperture_(aperture), vram_bytes_(vram_bytes),
        aperture_bytes_(aperture ? (aperture->length() < vram_bytes ? aperture->length() : vram_bytes) : 0) {}

  uint64_t vram_bytes() const { return vram_bytes_; }
  uint64_t aperture_bytes() const { return aperture_bytes_; }
  driver::IRegisterSpace* aperture() const { return aperture_; }

  // False for a misaligned offset or one whose word does not lie inside VRAM.
  [[nodiscard]] bool read32(uint64_t offset, uint32_t* value);
  [[nodiscard]] bool write32(uint64_t offset, uint32_t value);
  [[nodiscard]] bool read64(uint64_t offset, uint64_t* value);
  // The PTE rule above.
  [[nodiscard]] bool write64(uint64_t offset, uint64_t value);
  // `bytes` (a multiple of 4) at `offset` set to `value` per word.
  [[nodiscard]] bool fill32(uint64_t offset, uint64_t bytes, uint32_t value);

 private:
  [[nodiscard]] bool inside(uint64_t offset, uint64_t bytes) const {
    return (offset & 3) == 0 && bytes <= vram_bytes_ && offset <= vram_bytes_ - bytes;
  }

  amd_core::AmdCoreMmio& mmio_;
  driver::IRegisterSpace* aperture_;
  uint64_t vram_bytes_;
  uint64_t aperture_bytes_;
};

}  // namespace hardware::amd_gfx9
