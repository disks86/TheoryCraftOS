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

// The driver's bring-up on top of the engine (docs/Hardware/Nvidia/DisplayEvo.md 7.5 steps 4 and 5): the core channel's init methods
// (the notifier ctxdma or, on GB202, its address; the window format and usage bounds of NVDisplay; GB202's physical windows, head usage
// bounds and tiles), and reading the capabilities: on EVO with GET_CAPABILITIES into the core notifier (polled up to 2 s for DONE), on
// NVDisplay from the capability area at 0x640000 (5.10). The capabilities are parsed for every notifier layout (NOTIFIER_1 of 507d to
// 837d, NOTIFIER_2 of 857d and 887d, NOTIFIER_3 of 907d to 987d) and the c373 area.
//
// Locking: the core push buffer belongs to the caller, who serializes it; nothing here keeps state.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCursorLut.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

inline constexpr uint32_t kNvEvoSyncBufCtxDma = 0xf0000000u;

struct NvEvoCoreInitParams {
  uint32_t window_mask = 0xff;   // NVDisplay: the windows to give usage bounds (7.5: the 8 of the static mapping; NvEvoResources::window_mask)
  uint32_t head_mask = 0xf;      // GB202: the heads to give usage bounds and a tile (7.5: 4 heads)
  NvEvoSurfaceRef notifier{kNvEvoSyncBufCtxDma, 0, surface_target::kVram};   // the sync buffer (GB202: its address; offset of the core notifier added)
};

// 7.5 step 4. EVO: SET_CONTEXT_DMA_NOTIFIER = the SYNCBUF ctxdma. GV100 and TU10x+: the same, then for each window in the mask
// WINDOW_SET_WINDOW_FORMAT_USAGE_BOUNDS (RGB packed 1, 2, 4, 8 bytes; GV100 also YUV packed 4:2:2), WINDOW_SET_WINDOW_ROTATED_FORMAT_
// USAGE_BOUNDS = 0 and WINDOW_SET_WINDOW_USAGE_BOUNDS (0x7fff pixels a line, input LUT 1025 (GV100) or ILUT allowed, 2-tap input scaler,
// no upscaling). GB202: SET_SURFACE_ADDRESS_HI/LO_NOTIFIER instead of the ctxdma, the window bounds plus WINDOW_SET_PHYSICAL(i) = 1 << i,
// and for each head in the mask HEAD_SET_HEAD_USAGE_BOUNDS (cursor 256x256, OLUT, 2-tap output scaler, upscaling), HEAD_SET_TILE_MASK(h)
// = 1 << h and TILE_SET_TILE_SIZE(h) = 0. Unsupported on NV04; BadArgument for a window above 31 or a head above 7, an unaligned GB202
// notifier; NoSpace when the list is full.
[[nodiscard]] NvEvoStatus nv_evo_core_init_methods(const NvEvoChip& chip, const NvEvoCoreInitParams& params, NvEvoMethodList& out);
// The methods of nv_evo_core_init_methods sent through the core push buffer and kicked.
[[nodiscard]] NvEvoStatus nv_evo_core_init(const NvEvoChip& chip, const NvEvoCoreInitParams& params, NvEvoPushBuffer& core);

// What 7.5 step 5 reads.
struct NvEvoSorCaps {
  bool lvds18 = false, lvds24 = false, dual_lvds18 = false, dual_lvds24 = false;
  bool tmds_a = false, tmds_b = false, dual_tmds = false;
  bool dp_a = false, dp_b = false, dp_interlace = false, dp_8lane = false;
  uint8_t dp_clk_max = 0, tmds_clk_max = 0, lvds_clk_max = 0;   // raw capability codes (NOTIFIER_3, the c373 SOR_CLK_CAP)
};
struct NvEvoCaps {
  static constexpr uint32_t kSors = 8;
  static constexpr uint32_t kHeads = 8;
  uint32_t sors = 0;                 // SOR entries filled (2 for NOTIFIER_1, 8 otherwise)
  NvEvoSorCaps sor[kSors];
  uint8_t head_clk_max[kHeads] = {};   // NOTIFIER_3 CAP_HEAD PCLK_MAX, NVDisplay HEAD_CLK_CAP bits 7:0
  uint32_t head_mask = 0, sor_mask = 0, window_mask = 0;   // NVDisplay SYS_CAP and SYS_CAPB
  bool vm_usable4iso = false, nvm_usable4iso = false;      // EVO capability word (VM and VRAM usable for isochronous fetch)
};

// Parses a filled EVO core notifier (at least nv_evo_core_notifier_words words). BadArgument for a short view, Unsupported on a non-EVO chip.
[[nodiscard]] NvEvoStatus nv_evo_parse_caps(const NvEvoChip& chip, ArrayView<const uint32_t> notifier, NvEvoCaps& out);

// EVO (7.5 step 5): clears the capability word, sends SET_NOTIFIER_CONTROL (write, the core notifier's offset in the sync buffer, notify),
// GET_CAPABILITIES (0), SET_NOTIFIER_CONTROL (notify off), kicks, polls `notifier` (the CPU view of the core notifier in the sync buffer)
// up to 2 s for DONE, then parses it. Timeout when DONE never comes; a push buffer failure is passed up; Unsupported on NVDisplay and NV04.
[[nodiscard]] NvEvoStatus nv_evo_read_caps(const NvEvoChip& chip, NvEvoPushBuffer& core, ArrayView<uint32_t> notifier, driver::ITimeSource& time,
                                           NvEvoCaps& out);
// NVDisplay (5.10): reads the capability area the engine init filled (SYS_CAP, SYS_CAPB, the SOR capabilities, HEAD_CLK_CAP, SOR_CLK_CAP).
// DeviceLost on an all-ones SYS_CAP; Unsupported on EVO.
[[nodiscard]] NvEvoStatus nv_evo_read_caps_nvd(const NvEvoChip& chip, driver::IRegisterSpace& bar0, NvEvoCaps& out);

inline constexpr uint64_t kNvEvoCapsTimeoutUs = 2'000'000;

}  // namespace hardware::nv_evo
