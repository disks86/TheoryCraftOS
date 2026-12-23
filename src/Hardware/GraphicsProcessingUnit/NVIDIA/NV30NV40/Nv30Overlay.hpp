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

// The PVIDEO overlay of the NV30/NV40 family (docs/Hardware/Nvidia/NV30NV40.md section 13, "PVIDEO (overlay)"): driven on the chips up to
// 0x40 only (NV30-NV36 and NV40; NV41 and later have no usable overlay, section 19), double-buffered, shrinking by at most a factor of 2.
// The register programming is DisplayEvo's NvEvoPvideo (the NV10-NV40 stripe is the same on every chip that has it); this class adds the
// family's rules: which chips, the start-up state (interrupts off, stopped), and suspend/resume of the frame being shown.
//
// The display owner serializes calls. Nothing allocates.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Overlay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"

namespace hardware::nv_nv30 {

class Nv30Overlay {
 public:
  // `config`: the NV04-style display facts of the chip (heads); `vram_bytes`: the end of what a surface may use.
  Nv30Overlay(driver::IRegisterSpace& bar0, const Nv30Chip& chip, const nv_evo::NvEvoNv04Config& config, uint64_t vram_bytes)
      : bar0_(bar0), chip_(chip), pvideo_(bar0, config, vram_bytes) {}

  bool available() const { return chip_.has_overlay; }
  // INTR_EN = 0 and STOP = 1. Unsupported on a chip without the overlay; NoDevice when PVIDEO reads all-ones.
  [[nodiscard]] Nv30Status init();
  // Shows `frame` on its head (the buffer not on screen is programmed, FORMAT last, then BUFFER). Unsupported before init() or without an
  // overlay; BadArgument for what NvEvoPvideo refuses (sizes, a shrink beyond 2, pitch, surface past VRAM, controls, head).
  [[nodiscard]] Nv30Status show(const nv_evo::NvEvoOverlayFrame& frame);
  // STOP = 1. Unsupported before init().
  [[nodiscard]] Nv30Status hide();
  bool visible() const { return visible_; }

  // Suspend stops the overlay and keeps the frame; resume sets the start-up state again and shows the kept frame when it was visible.
  [[nodiscard]] Nv30Status suspend();
  [[nodiscard]] Nv30Status resume();

 private:
  driver::IRegisterSpace& bar0_;
  Nv30Chip chip_;
  nv_evo::NvEvoPvideo pvideo_;
  nv_evo::NvEvoOverlayFrame frame_{};
  bool initialized_ = false, visible_ = false, resume_visible_ = false;
};

}  // namespace hardware::nv_nv30
