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

// The video overlays of the NV04-style display (docs/Hardware/Nvidia/DisplayEvo.md 13.1, 13.2, 17): PVIDEO on NV10 to NV4x (double
// buffered, packed YUYV/UYVY or planar NV12/NV21, scaling with the downscale limits, colour key, BT.601/BT.709, brightness, contrast,
// hue and saturation with the integer sine approximation, the head chosen through ENGINE_CTRL bit 12) and the NV04 overlay in PRAMDAC
// (packed only, no source offset, no downscaling, CSC brightness). Pure register programming: the frames live in VRAM, owned by the caller.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

struct NvEvoOverlayFrame {
  uint32_t head = 0;
  uint32_t offset = 0;        // luma (or packed) surface, VRAM byte offset
  uint32_t uv_offset = 0;     // chroma plane (planar only)
  uint32_t pitch = 0;         // bytes; even for planar
  bool planar = false;        // NV12 / NV21
  bool yuyv = false;          // packed byte order: YUYV (else UYVY)
  bool bt709 = false;
  bool color_key = false;     // show only where the framebuffer holds `key`
  uint32_t key = 0;           // in the framebuffer format (bits 23:0)
  uint16_t src_width = 0, src_height = 0;
  int16_t dst_x = 0, dst_y = 0;
  uint16_t dst_width = 0, dst_height = 0;
  // The colour controls of 17 ("brightness", "contrast", "hue", "saturation"): brightness 0 to 1024 (512 neutral), contrast and
  // saturation 0 to 8191 (4096 = 1.0), hue 0 to 359 degrees. The NV04 overlay uses only `nv04_brightness` (its CSC offsets).
  uint16_t brightness = 512, contrast = 4096, saturation = 4096, hue = 0;
  int16_t nv04_brightness = 0;
};

// s * sin(degrees) with the approximation of 13.1 (4x(180 - x) / (40500 - x(180 - x)) on 0 to 180, negated on 180 to 360), rounded
// toward zero. `degrees` is taken modulo 360.
int32_t nv_evo_overlay_sin(uint32_t degrees, int32_t scale);
constexpr uint32_t nv_evo_overlay_cos_degrees(uint32_t degrees) { return (degrees % 360u + 90u) % 360u; }
// The LUMINANCE and CHROMINANCE words of 13.1.
uint32_t nv_evo_pvideo_luminance(uint16_t brightness, uint16_t contrast);
uint32_t nv_evo_pvideo_chrominance(uint16_t saturation, uint16_t hue);

// PVIDEO (NV10 to NV4x).
class NvEvoPvideo {
 public:
  NvEvoPvideo(driver::IRegisterSpace& bar0, const NvEvoNv04Config& config, uint64_t vram_bytes);

  // Programs the buffer that is not being shown (registers of that buffer, FORMAT last), then STOP = 0 and BUFFER = 0x1 / 0x10, and gives
  // the overlay to `frame.head` (ENGINE_CTRL bit 12 set there, cleared on the other head). BadArgument for a chip without PVIDEO, a head
  // the chip lacks, zero sizes, a downscale past the limit (dst below src >> 3 before NV30, src >> 1 from NV30), an odd planar pitch, a
  // pitch above 16 bits, a surface past the end of VRAM, or controls out of range.
  [[nodiscard]] NvEvoStatus show(const NvEvoOverlayFrame& frame);
  // STOP = 1.
  void hide();
  // The buffer the next show() programs.
  uint32_t next_buffer() const { return shown_ ^ 1u; }

 private:
  driver::IRegisterSpace& bar0_;
  NvEvoNv04Config config_;
  uint64_t vram_bytes_;
  uint32_t shown_ = 1;   // the first show() programs buffer 0
};

// The NV04 overlay (chipsets below 0x10).
class NvEvoNv04Overlay {
 public:
  NvEvoNv04Overlay(driver::IRegisterSpace& bar0, const NvEvoNv04Config& config) : bar0_(bar0), config_(config) {}

  // Zeroes the three state registers, programs the scaler, window, FIFO, key and CSC, enables the overlay and toggles SU_STATE bit 16 to
  // start the update. BadArgument on NV10+, for head 1, a planar frame, sizes of 0 or 1 line (the step divides by dst - 1), a downscale,
  // or a brightness that takes a CSC offset out of 0 to 255.
  [[nodiscard]] NvEvoStatus show(const NvEvoOverlayFrame& frame);
  // OVERLAY bit 0 cleared and the three state registers zeroed.
  void hide();

 private:
  driver::IRegisterSpace& bar0_;
  NvEvoNv04Config config_;
};

}  // namespace hardware::nv_evo
