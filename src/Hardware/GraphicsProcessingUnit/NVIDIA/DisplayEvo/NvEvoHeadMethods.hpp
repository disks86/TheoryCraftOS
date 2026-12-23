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

// The core channel's head methods (docs/Hardware/Nvidia/DisplayEvo.md 12.2.1, 12.2.2, 9.1) for every head method layout: 507d, 827d
// (837d to 887d), 907d, 917d (927d to 987d), c37d, c57d (c67d, c77d) and ca7d. Each group of 12.2.2 (view, mode, core surface, dither,
// procamp, output resource with HEAD_SET_CONTROL, head usage bounds) appends its methods to an NvEvoMethodList; the values come from the
// head arithmetic of NvEvoHead (raster, viewport, dither word, saturation). Cursor and LUT methods are in their own modules (9.2, 9.3).
//
// Locking: pure encoders over a caller-owned list.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHead.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

// The heads a core class has methods for: 2 (507d to 887d), 4 (907d to 987d), 8 (c37d on).
uint32_t nv_evo_head_method_count(NvEvoHeadLayout layout);

// `view` (12.2.2): output scaler (1 tap each way, no bias; EVO), VIEWPORT_SIZE_IN, _OUT, _OUT_MIN (EVO), _OUT_MAX (907d on).
[[nodiscard]] NvEvoStatus nv_evo_head_view(const NvEvoChip& chip, uint32_t head, const NvEvoViewport& viewport, NvEvoMethodList& out);

// `mode` (12.2.1, 12.2.2): the pixel clock (kHz with CLK_CUSTOM on 507d/827d; Hz and _MAX from 907d, with PIXEL_CLOCK_CONFIGURATION
// CLK_CUSTOM on 907d and the HI words on ca7d), the raster words, VERT_BLANK2 (on NVDisplay the unnamed word at 0x2074, interlaced only),
// VERT_BLANK_DMI (507d/827d), overscan and default base colour 0 (EVO). HEAD_SET_CONTROL carries the interlace bit here on 507d/827d and
// NVDisplay; from 907d it is written by nv_evo_head_output_resource(). BadArgument for a value wider than its field.
[[nodiscard]] NvEvoStatus nv_evo_head_mode(const NvEvoChip& chip, uint32_t head, const NvEvoRaster& raster, NvEvoMethodList& out);

// The core channel's own surface (EVO only, 12.2.2 `core`, 9.1): shown when no base is enabled.
struct NvEvoCoreSurface {
  bool enable = false;          // false: CONTEXT_DMA_ISO = 0 and nothing else
  uint64_t offset = 0;          // byte offset in the ctxdma, 256-byte aligned
  uint32_t width = 0, height = 0;
  uint32_t pitch = 0;           // bytes: a multiple of 256 (pitch layout) or of 64 (block-linear: the width in GOBs)
  bool block_linear = false;
  uint8_t block_height = 0;     // log2 GOBs per block, 0 to 5
  uint8_t format = 0xcf;        // SURFACE FORMAT code (9.1), A8R8G8B8 by default
  uint8_t kind = 0;             // 507d page kind (0 = pitch); later classes take it from the ctxdma
  uint32_t ctxdma = 0;          // the ISO ctxdma handle
  uint32_t x = 0, y = 0;        // VIEWPORT_POINT_IN
};
// Unsupported on NVDisplay (the core has no surface; windows show images). BadArgument for an unaligned offset or pitch, a size or
// pitch wider than its field, a block height above 5, a format not in the class, a kind on 827d and later.
[[nodiscard]] NvEvoStatus nv_evo_head_core_surface(const NvEvoChip& chip, uint32_t head, const NvEvoCoreSurface& surface, NvEvoMethodList& out);

// `dither` (12.2.4) through nv_evo_dither_word for the layout.
[[nodiscard]] NvEvoStatus nv_evo_head_dither(const NvEvoChip& chip, uint32_t head, const NvEvoDither& dither, NvEvoMethodList& out);

// `procamp` (12.2.2): RGB; chroma LPF auto (EVO) or off (NVDisplay); VESA range and no range compression from 907d; graphics black level
// on c37d; the saturation words (12.2.4) on every class that has them. Unsupported for a non-neutral saturation on c57d and later, which
// have no saturation fields.
[[nodiscard]] NvEvoStatus nv_evo_head_procamp(const NvEvoChip& chip, uint32_t head, const NvEvoSaturation& saturation, NvEvoMethodList& out);

// `or` (12.2.2, 907d on): HEAD_SET_CONTROL_OUTPUT_RESOURCE and, on 907d to 987d, HEAD_SET_CONTROL = 0x31ec6000 | head << 25 | interlace.
struct NvEvoHeadOutput {
  bool hsync_negative = false, vsync_negative = false;
  uint8_t depth = 0;      // EVO pixel depth code (0 default, 1 to 9 as 12.14.3); NVDisplay gets it translated (6 -> 5, 5 -> 4, 2 -> 1, 0 -> 4)
  uint8_t crc_mode = 0;   // 0 active raster, 1 complete raster, 2 non-active raster
  bool interlaced = false;
};
// Unsupported on 507d/827d (the polarities and depth are the OR's SET_CONTROL there). BadArgument for a depth above 9 or a CRC mode
// above 2.
[[nodiscard]] NvEvoStatus nv_evo_head_output_resource(const NvEvoChip& chip, uint32_t head, const NvEvoHeadOutput& output, NvEvoMethodList& out);

// HEAD_SET_HEAD_USAGE_BOUNDS (NVDisplay, 12.2.2 `mode`): the largest cursor (0 none, 1 32x32, 2 64x64, 3 128x128, 4 256x256), whether an
// output LUT is used (c37d: 1025 entries; c57d on: OLUT allowed with a 2-tap output scaler) and upscaling.
struct NvEvoHeadUsage {
  uint8_t cursor = 4;
  bool output_lut = true;
  bool upscaling = true;
};
// Unsupported on EVO (no such method). BadArgument for a cursor code above 4.
[[nodiscard]] NvEvoStatus nv_evo_head_usage_bounds(const NvEvoChip& chip, uint32_t head, const NvEvoHeadUsage& usage, NvEvoMethodList& out);

// NVDisplay depth code from the EVO one (12.2.2 `or`).
constexpr uint8_t nv_evo_nvd_depth(uint8_t evo_depth) { return evo_depth == 0 ? 4 : static_cast<uint8_t>(evo_depth - 1); }

}  // namespace hardware::nv_evo
