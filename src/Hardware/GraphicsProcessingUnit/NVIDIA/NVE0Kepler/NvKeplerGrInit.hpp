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

// PGRAPH bring-up of the Kepler chips (docs/Hardware/Nvidia/NVE0Kepler.md 7.5, 7.7, 11.5, 11.8; companions GrInit.md and
// GrContext.md): the table loaders (mmio packs, the ICMD bundle port, the method injector), the idle wait, the PGRAPH init steps 1 to 23,
// the ZBC tables, and the register side of the golden context (11.5 steps 1 to 4 and 7). Step 24 of 7.5 (FECS/GPCCS) and the channel
// part of 11.5 (steps 5, 6, 8, 9) need the context-switch firmware and a channel; they are not here.
//
// The owner serializes calls (one PGRAPH per device). All waits go through the ITimeSource.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_kepler {

// The ENGINE_STATUS index of PGRAPH (PTOP engine ID; GR is engine 0 on every Kepler part the reference drives).
inline constexpr uint32_t kNvKeplerGrEngine = 0;

// Writes every row of every pack in order: value to address + i * pitch for i < count.
void nvk_gr_load_mmio(driver::IRegisterSpace& bar0, ArrayView<const NvKeplerMmioPack> packs);

// 7.7: up to 2 s of: read 0x400700; done when PMC_ENABLE bit 12 is clear (PGRAPH off), or 0x40060c bit 0 is clear and the GR engine's
// ENGINE_STATUS bit 15 (context switch in progress) is clear. DeviceLost for an all-ones 0x400700; Timeout otherwise.
[[nodiscard]] NvKeplerStatus nvk_gr_wait_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t gr_engine = kNvKeplerGrEngine);

// GrContext.md: the ICMD rows through 0x400200/0x400204 with 0x400208 = 0x80000000 around them; data written for the first row and
// whenever it changes; after each bundle a PGRAPH idle wait for GO_IDLE (low 16 bits 0xe100) and a 2 s wait for 0x400700 bit 2. On a
// timeout 0x400208 is still cleared.
[[nodiscard]] NvKeplerStatus nvk_gr_icmd_load(driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<const NvKeplerMmioPack> packs,
                                              uint32_t gr_engine = kNvKeplerGrEngine);
// GrContext.md: the method rows through the injector, 0x40448c = data when it changes, 0x404488 = 0x80000000 | class | (method << 14).
void nvk_gr_mthd_load(driver::IRegisterSpace& bar0, ArrayView<const NvKeplerMethodPack> packs);

// 11.8: one ZBC entry (index 1..15). Colour: the four DS words (only when the format is non-zero), format, index, trigger 4, then the
// L2 side with the four L2 words. Depth: value, format, index, trigger 5, then the L2 side. BadArgument for an index outside 1..15.
[[nodiscard]] NvKeplerStatus nvk_gr_zbc_color(driver::IRegisterSpace& bar0, uint32_t index, uint32_t format, ArrayView<const uint32_t> ds,
                                              ArrayView<const uint32_t> l2);
[[nodiscard]] NvKeplerStatus nvk_gr_zbc_depth(driver::IRegisterSpace& bar0, uint32_t index, uint32_t format, uint32_t value);
// 11.8: the default table (colours 1-4, depths 1-2) and every other entry with format 0 (7.5 step 23).
[[nodiscard]] NvKeplerStatus nvk_gr_zbc_init(driver::IRegisterSpace& bar0);

struct NvKeplerGrInitConfig {
  uint64_t mmu_write_scratch = 0;   // 7.5 step 2.4: VRAM addresses of the FB "MMU write" and "MMU read" scratch buffers (256-byte aligned)
  uint64_t mmu_read_scratch = 0;
  bool clock_gating = false;        // step 5 (PGRAPH BLCG, GK104 and GK110 only)
  bool nvidia_firmware = true;      // step 11: the FECS exception configuration for NVIDIA's or nouveau's context firmware
  uint32_t gr_engine = kNvKeplerGrEngine;
};

// 7.5 init steps 1 to 23, in the document's order. BadArgument for a scratch address that is not 256-byte aligned or does not fit;
// the status of the idle wait (step 4) or of the ZBC load otherwise. On a failure FIFO access to PGRAPH stays off (step 1).
[[nodiscard]] NvKeplerStatus nvk_gr_init(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip,
                                         const NvKeplerGrTopology& topology, const NvKeplerGrInitConfig& config);

// 11.5 steps 1 to 4: front-end power forced on (0x404170 = 0x12, bit 4 clear within 2 s), the FECS reset (0x409614 = 0x70, 10 us,
// bits 0x700 set, 10 us, read back), automatic power (0x404170 = 0x10, bit 4 clear), SCC RAM init (0x40802c = 1).
[[nodiscard]] NvKeplerStatus nvk_gr_golden_prepare(driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// 11.5 step 7 on the current (golden) channel: MC_UNK260 = 0 where the chip has it; the hub, gpc_0, zcull, gpc_1, tpc and ppc lists;
// idle; 0x404154 saved and cleared; the buffers and the distribution written directly (11.2, 11.3); the Kepler extra bits; the
// floorsweep registers (11.6); idle; the ICMD list; 0x404154 restored; the method list; MC_UNK260 = 1; GK110/GK110B 0x419eb0 bit 12;
// idle. A failure after the save restores 0x404154 and MC_UNK260 before it returns.
[[nodiscard]] NvKeplerStatus nvk_gr_golden_state(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip,
                                                 const NvKeplerGrTopology& topology, const NvKeplerGrBuffers& buffers,
                                                 uint32_t gr_engine = kNvKeplerGrEngine);

}  // namespace hardware::nv_kepler
