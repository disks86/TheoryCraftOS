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

// The frame buffer of a Kepler GPU (docs/Hardware/Nvidia/NVE0Kepler.md 5.7, 7.4 steps 2, 3 and 5), built on the MemoryAndFifo unit:
//
//   - The RAM probe of 7.4 step 2 (nvmf_detect_vram: the per-FBP sum of 0x11020c over the enabled FBPAs, the smallest FBP, linear or
//     mixed memory with the upper heap at lcomm + 0x2_0000_0000, the 256 KiB and 1 MiB reservations).
//   - The FB init of 7.4 step 3 after the RAM init (3.2 the system-memory flush page, 3.3 the FB BLCG list with clock gating, 3.4 the
//     big-page size in 0x100c80 bit 0). The RAM init itself (3.1, gk104 rammap scripts and training upload) is not here (status file, C4).
//   - The BAR binding of 7.4 step 5 (nvmf_gf100_bar_bind: 0x001704 / 0x001714 = 0x80000000 | block >> 12, bit 30 when halved, then the
//     flushes).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"

namespace hardware::nv_kepler {

// 7.4 step 2. DeviceLost for an all-ones read; BadState for registers that describe no usable memory; UnknownChip outside Kepler.
[[nodiscard]] NvKeplerStatus nvk_vram_detect(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, nv_memfifo::NvMemFifoVram* out);

struct NvKeplerFbConfig {
  uint64_t flush_page = 0;     // bus address of a 4 KiB system page that stays allocated (256-byte aligned, below 2^40)
  bool clock_gating = true;    // apply the FB BLCG list (15.5)
  bool big_page_64k = false;   // nouveau's default on Kepler is 128 KiB (big page shift 17)
};
// 7.4 steps 3.2-3.4, in that order: 0x100c10 = flush_page >> 8; the chip's FB BLCG list when clock gating is on; 0x100c80 bit 0 (set for
// 64 KiB big pages). BadArgument (nothing written) for a misplaced flush page.
[[nodiscard]] NvKeplerStatus nvk_fb_init(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, const NvKeplerFbConfig& config);

// 7.4 step 5 for BAR1 (bar = 1) or BAR2 (bar = 2). BadArgument for a block or space MemoryAndFifo refuses (nothing written), Timeout when a
// flush does not finish within its wait.
[[nodiscard]] NvKeplerStatus nvk_bar_bind(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip,
                                          const nv_memfifo::NvMemFifoGf100Bar& bar);
// Clears the binding's bit 31 and waits the same way.
[[nodiscard]] NvKeplerStatus nvk_bar_unbind(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip, uint32_t bar);

}  // namespace hardware::nv_kepler
