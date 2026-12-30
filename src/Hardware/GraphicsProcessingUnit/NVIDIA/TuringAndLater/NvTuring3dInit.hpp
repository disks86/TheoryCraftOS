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

// The once-per-channel 3D state of docs/Hardware/Nvidia/TuringAndLater.md 11.2 (steps 1 to 12) as one all-or-nothing push group, for
// every 3D class from TURING_A to BLACKWELL_B. The class differences the section names are applied by class: SET_MME_DATA_FIFO_CONFIG
// only where the class has it (not on Blackwell), the SET_PRIV_REG targets of Volta to Ada or of Hopper and later,
// SET_SHADER_CACHE_CONTROL = 1 from Ada on, SET_ROOT_TABLE_PREFETCH from Ampere B on and SET_TEXTURE_HEADER_VERSION = 1 from Hopper on.
//
// SET_ZCULL_BOUNDS: 11.2 step 7 names it, the Commands companion folds its two fields into the SET_ZCULL row (0x1968); its own offset
// 0x196c is taken from the class header clc597.h and recorded in the status file.
//
// Decisions where 11.2 is silent (status file): the MME shadow scratch slots are this driver's own (the SET_PRIV_REG macro owns 0 to 2;
// 11.2 step 4 and 11 store "NVK's" values in slots NVK chooses), see kNvTuringScratch* below. The zcull region, the ZBC tables and the
// SM watermarks of SET_VTG_* are not part of the channel state of 11.2 (ZBC is GR register state, sections 7 and 8).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMacros.hpp"

namespace hardware::nv_turing {

// SET_ZCULL_BOUNDS (see above).
inline constexpr uint32_t kNvTuringSetZcullBounds = 0x196c;

// The MME shadow scratch slots the driver uses (SET_MME_SHADOW_SCRATCH(i)); 0 to 2 belong to the SET_PRIV_REG macro.
inline constexpr uint32_t kNvTuringScratchConservativeRaster = 3;   // shadow of the conservative-raster state, ~0 forces the first write
inline constexpr uint32_t kNvTuringScratchTessellation = 4;         // shadow of SET_TESSELLATION_PARAMETERS, 0
inline constexpr uint32_t kNvTuringScratchConstantBuffer0High = 5;  // constant buffer 0 address, bits 39:32
inline constexpr uint32_t kNvTuringScratchConstantBuffer0Low = 6;   // constant buffer 0 address, bits 31:0

// The SM register bits 11.2 step 3 clears through SET_PRIV_REG.
inline constexpr uint32_t kNvTuringSmDispatchControl = 0x419ba4;        // Volta to Ada; bit 3
inline constexpr uint32_t kNvTuringSmDispatchControlHopper = 0x4243a4;  // Hopper and later
inline constexpr uint32_t kNvTuringWarpErrorReportMask = 0x419ea8;      // Volta to Ada; bit 14
inline constexpr uint32_t kNvTuringWarpErrorReportMaskHopper = 0x4246a8;
// The conservative rasterisation control register NVK also writes through SET_PRIV_REG (11.10): bits 24:23.
inline constexpr uint32_t kNvTuringConservativeRasterControl = 0x418800;        // Volta to Ada
inline constexpr uint32_t kNvTuringConservativeRasterControlHopper = 0x420800;  // Hopper and later
inline constexpr uint32_t kNvTuringConservativeRasterMask = 0x3u << 23;

// The SET_VARIABLE_PIXEL_RATE_SAMPLE_ORDER(0..12) values of 11.2 step 8.
inline constexpr uint32_t kNvTuringVariablePixelRateSampleOrder[13] = {0xa23eb139, 0xfb72ea61, 0xd950c843, 0x88fac4e5, 0x1ab3e1b6,
                                                                       0xa98fedc2, 0x2107654b, 0xe0539773, 0x698badcf, 0x71032547,
                                                                       0xdef05397, 0x56789abc, 0x1234};

struct NvTuring3dSetup {
  uint8_t sm = 0;                          // SM version of the chip (nv_turing_sm_version), for the PS warp watermark
  uint64_t constant_buffer0 = 0;           // 64-byte aligned, below 2^40
  uint32_t constant_buffer0_bytes = 0;     // multiple of 16, 16 to 65536; filled with zeros
  uint64_t zero_page = 0;                  // a zero-filled page for SET_VERTEX_STREAM_SUBSTITUTE; 4-byte aligned, below 2^40, not 0
  uint64_t texture_header_pool = 0;        // 0: no pool; below 2^40
  uint32_t texture_header_count = 0;       // 1 to 2^22
  uint64_t sampler_pool = 0;               // 0: no pool; below 2^40
  uint32_t sampler_count = 0;              // 1 to 2^20
};

// Steps 1 to 12 of 11.2 on the 3D subchannel. `library` must be built for `threed_class`. The compute class's own channel state
// (including its pools, step 12) is nv_turing_compute_init. Writes nothing on failure.
[[nodiscard]] bool nv_turing_3d_init(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringMacroLibrary& library,
                                     const NvTuring3dSetup& setup);

// 11.10: bits 24:23 of the conservative rasterisation control register (0x418800, Hopper and later 0x420800) set to `field` through
// the SET_PRIV_REG macro, the other bits left as they are. 11.10 names the register and its mask, not what each value of the field
// selects: the caller passes the field as its compiler or API layer defines it. False (nothing written) for a class that is not a 3D
// class of this family, a library not built for it, or a field above 3.
[[nodiscard]] bool nv_turing_set_conservative_raster_priv(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class,
                                                          const NvTuringMacroLibrary& library, uint32_t field);

}  // namespace hardware::nv_turing
