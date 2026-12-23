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

// The method stream of KEPLER_DMA_COPY_A (class 0xa0b5, docs/Hardware/Nvidia/NVE0Kepler.md 13.1 and NVE0Kepler.MethodsOther.md): one
// copy is OFFSET_IN/OFFSET_OUT, the pitches, LINE_LENGTH_IN and LINE_COUNT, the block-linear surface parameters of each side that is
// block linear (SET_SRC_* / SET_DST_*), the physical-address targets of a side given by physical address (SET_*_PHYS_MODE), the optional
// component remapping (SET_REMAP_*) and semaphore release (SET_SEMAPHORE_*), then LAUNCH_DMA with the transfer type, the flush, the
// semaphore and interrupt types, the layouts, multi-line, remap, the L2 bypass, the address types and the semaphore reduction.
//
// Every request is checked against the conditions the engine reports as launch errors (13.1: INVALID_ARGUMENT, MEM2MEM_RECT_OUT_OF_BOUNDS,
// SRC/DST_LINE_EXCEEDS_PITCH, INVALID_VALUE, 2D_LAYER_EXCEEDS_DEPTH), so a stream this file writes never raises LAUNCHERR. Written
// through MemoryAndFifo's push-buffer writer (10.7 headers); a group that does not fit is taken back whole. Pure functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"

namespace hardware::nv_kepler {

// Mesa's subchannel convention (10.7): 4 = copy.
inline constexpr uint32_t kNvKeplerCopySubchannel = 4;

enum class NvKeplerCeLayout : uint8_t { Pitch, BlockLinear };

struct NvKeplerCeSurface {
  uint64_t address = 0;                  // GPU VA in the channel's space (or, with `physical`, the physical address), below 2^40
  bool physical = false;
  nv_memfifo::NvMemFifoAperture aperture = nv_memfifo::NvMemFifoAperture::Vram;   // physical only: VRAM, coherent or non-coherent
  NvKeplerCeLayout layout = NvKeplerCeLayout::Pitch;
  uint32_t pitch = 0;                    // pitch layout: bytes from one line to the next (lines > 1)
  // Block linear (9.8): blocks of 1 GOB (64 bytes; quarter_gob_width: 16 bytes) x 2^block_height x 2^block_depth GOBs.
  bool quarter_gob_width = false;
  uint8_t block_height_log2 = 0;         // 0-5
  uint8_t block_depth_log2 = 0;          // 0-5
  bool fermi_gob = true;                 // GOB height 8 (Fermi/Kepler); false: 4 (Tesla)
  uint32_t width = 0;                    // bytes per line of the surface
  uint32_t height = 0;                   // lines
  uint32_t depth = 1;
  uint32_t layer = 0;                    // < depth
  uint16_t origin_x = 0;                 // bytes
  uint16_t origin_y = 0;                 // lines
};

struct NvKeplerCeRemap {
  bool enable = false;
  uint8_t dst[4] = {0, 1, 2, 3};         // per destination component: 0-3 source X-W, 4 CONST_A, 5 CONST_B, 6 NO_WRITE
  uint8_t component_bytes = 4;           // 1-4
  uint8_t src_components = 4;            // 1-4
  uint8_t dst_components = 4;            // 1-4
  uint32_t const_a = 0;
  uint32_t const_b = 0;
};

enum class NvKeplerCeSemaphoreKind : uint8_t { None, OneWord, FourWord };

struct NvKeplerCeSemaphore {
  NvKeplerCeSemaphoreKind kind = NvKeplerCeSemaphoreKind::None;
  uint64_t address = 0;                  // GPU VA: 4-byte aligned (one word) or 16-byte aligned (four words), below 2^40
  uint32_t payload = 0;
  bool reduction = false;                // one-word only: combine with the old value instead of writing it
  uint32_t reduction_op = 0;             // LAUNCH_DMA SEMAPHORE_REDUCTION (IMIN ... IMUL)
  bool reduction_unsigned = false;
};

enum class NvKeplerCeInterrupt : uint8_t { None = 0, Blocking = 1, NonBlocking = 2 };

struct NvKeplerCeCopy {
  NvKeplerCeSurface src;
  NvKeplerCeSurface dst;
  uint32_t line_bytes = 0;               // LINE_LENGTH_IN (with remapping: source pixels)
  uint32_t lines = 1;                    // LINE_COUNT; more than one sets MULTI_LINE_ENABLE
  bool pipelined = false;                // PIPELINED may overlap the previous copy; NON_PIPELINED waits for it
  bool flush = true;                     // FLUSH_ENABLE: the writes are visible before the semaphore release
  bool bypass_l2 = false;                // FORCE_VOLATILE
  NvKeplerCeRemap remap;
  NvKeplerCeSemaphore semaphore;
  NvKeplerCeInterrupt interrupt = NvKeplerCeInterrupt::None;
};

// The LAUNCH_DMA word for `copy`. BadArgument for a request the engine would refuse (see above).
[[nodiscard]] NvKeplerStatus nvk_ce_launch_value(const NvKeplerCeCopy& copy, uint32_t* out);
// SET_OBJECT 0xa0b5 on `subchannel` (5-7 or 4; 0-3 belong to PGRAPH, 10.7).
[[nodiscard]] NvKeplerStatus nvk_ce_bind(nv_memfifo::NvMemFifoPushWriter& push, uint32_t subchannel);
// The whole stream of one copy. BadArgument for a request the engine would refuse; OutOfMemory when the push buffer is full (nothing of
// the copy stays in it).
[[nodiscard]] NvKeplerStatus nvk_ce_copy(nv_memfifo::NvMemFifoPushWriter& push, uint32_t subchannel, const NvKeplerCeCopy& copy);

}  // namespace hardware::nv_kepler
