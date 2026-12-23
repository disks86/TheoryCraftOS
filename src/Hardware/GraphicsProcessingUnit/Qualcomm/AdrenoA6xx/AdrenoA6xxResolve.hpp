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

// GMEM resolves, loads and clears through the RB's resolve event (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.7): RB_RESOLVE_OPERATION, the
// system and GMEM buffer registers, the clear colour packed in the format's memory order, the blit scissor, then CP_EVENT_WRITE CCU_RESOLVE.
//
// Points the document leaves open (status file): the clear colour of a format of more than 32 bits continues in DW1..DW3 channel by channel
// (16-bit channels two per dword, 32-bit channels one per dword); Z24_UNORM_S8_UINT packs depth in bits 23:0 and stencil in 31:24; an MSAA
// store into a single-sampled image takes sample 0 for integer and depth formats and averages otherwise, and is refused where the event
// cannot average (the caller resolves with the 2D engine, AdrenoA6xxBlit); the system-buffer registers are not written for a pure GMEM clear.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxBlit.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a6xx {

enum class ResolveType : uint8_t { Store = 0, StoreAndClear = 1, Clear = 2, Load = 3 };

// Whether a resolve event can average the samples of `fmt6` (11.7): unsigned-normalised and small integer formats, not SNORM, sRGB, YUV,
// channels above 10 bits (every float format), 8_8, 4_4_4_4, 5_5_5_1 or Z24S8.
bool resolve_can_average(uint8_t fmt6, bool srgb);

// The RB_RESOLVE_CLEAR_COLOR_DW0..3 values: `api` holds the API colour's stored codes in R, G, B, A order at each channel's width (UNORM /
// SNORM codes, integers, float bits at the channel's width: 16-bit halves, 11- and 10-bit floats, 32-bit floats); they are reordered by the
// format's swap (memory order) and packed from bit 0 up. Depth formats: 16_UNORM (depth code), 32_FLOAT (float bits), Z24_UNORM_S8_UINT
// (api[0] depth code, api[1] stencil), 8_UINT (separate stencil). Empty for formats with no channel layout (compressed, YUV, 9_9_9_E5) or
// a code wider than its channel.
[[nodiscard]] Optional<ChannelValues> resolve_clear_value(uint8_t fmt6, uint8_t swap, const ChannelValues& api);

struct ResolveSurface {
  uint8_t format = formats::kNoFormat;
  uint8_t swap = formats::swap::kWZYX;
  uint8_t tile_mode = kTile6Linear;
  uint8_t samples_log2 = 0;
  uint8_t yuv_plane = 0;             // RB_RESOLVE_CNTL_0
  uint64_t base = 0;                 // 64-byte aligned
  uint32_t pitch = 0;                // bytes, multiple of 64
  uint64_t array_pitch = 0;          // bytes, multiple of 64
  uint64_t flag_base = 0;            // UBWC metadata (0: none)
  uint32_t flag_pitch = 0;           // multiple of 64
  uint32_t flag_array_pitch = 0;     // multiple of 128
};

struct ResolveJob {
  ResolveType type = ResolveType::Store;
  ResolveSurface system;             // unused for Clear
  uint8_t format = formats::kNoFormat;   // the GMEM attachment's format (sample rule, refusals)
  bool srgb = false;
  uint32_t gmem_offset = 0;          // 4 KiB aligned
  uint8_t gmem_samples_log2 = 0;
  uint32_t width = 0, height = 0;    // the render area; the scissor is aligned to 16 x 4
  bool depth = false;                // a depth or stencil attachment
  uint8_t clear_mask = 0;            // Clear / StoreAndClear: the components to clear (4 bits)
  ChannelValues clear;               // packed (resolve_clear_value)
};

// One resolve event. Refused: an MSAA store into fewer samples that the event cannot average and that is not integer or depth, a clear
// without a mask (or a mask on a store or load), a misaligned GMEM offset, base, pitch or flag buffer, a field overflow, an empty or
// oversized render area, a load into an MSAA GMEM from a different sample count.
void emit_resolve(StreamWriter& out, const ResolveJob& job);

}  // namespace hardware::adreno_a6xx
