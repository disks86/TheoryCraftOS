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

// PGRAPH initialisation of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md section 7.6 steps 1-16, and the helpers of 11.3 that the
// golden-context generation shares): the idle wait, the MMIO list writer, the bundle (icmd) and class-method (mthd) uploads, the chip
// extras ("unkn") and the init sequence itself. Step 17 (the context-switch firmware and the golden context) builds on these.
//
// Single-threaded: run from bring-up, resume and the PGRAPH reset recovery, which the device serializes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiZbc.hpp"

namespace hardware::nv_fermi {

// Which context-switch firmware runs on FECS/GPCCS (8.2): the sources' built-in firmware or NVIDIA's.
enum class NvFermiCtxFirmware : uint8_t { BuiltIn, Nvidia };

// The PGRAPH idle test of 11.3 (one evaluation): read 0x400700 to refresh the status, then idle if PGRAPH is disabled in PMC, or if
// 0x40060c bit 0 is clear and PFIFO's PGRAPH engine status shows no context switch pending while busy.
bool nvf_gr_idle_now(driver::IRegisterSpace& bar0);
// Waits up to 2 s for nvf_gr_idle_now. Timeout otherwise.
[[nodiscard]] NvFermiStatus nvf_gr_wait_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// Writes one list: for each row, `count` writes of `value` to `address + i * stride`.
void nvf_gr_write_list(driver::IRegisterSpace& bar0, const tables::List& list);
// Writes the lists of a composition in order.
void nvf_gr_write_lists(driver::IRegisterSpace& bar0, tables::Lists lists);

// The ICMD (bundle) upload of 11.3. Timeout when a bundle does not drain (0x400700 bit 2) or the idle wait after a 0xe100 bundle fails;
// 0x400208 is cleared again on every path.
[[nodiscard]] NvFermiStatus nvf_gr_upload_icmd(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const tables::List& icmd);
// The class method upload of 11.3: 0x40448c when the value changes, then 0x404488 = 0x80000000 | class | method << 14 per method.
void nvf_gr_upload_mthd(driver::IRegisterSpace& bar0, ArrayView<const tables::ClassList> lists);

// The chip extras of 11.3 step 7.5 (GF108, GF117, GF119; nothing on the others).
void nvf_gr_chip_extras(const NvFermiChip& chip, driver::IRegisterSpace& bar0);

struct NvFermiGrInitParams {
  uint64_t mmu_wr = 0;     // the GPC MMU debug write target (7.6 step 4 of the topology read), 4 KiB aligned, below 2^40
  uint64_t mmu_rd = 0;     // the read target
  NvFermiCtxFirmware firmware = NvFermiCtxFirmware::BuiltIn;
};

// Steps 1-16 of the 7.6 init sequence: front end off, GPC MMU, the chip's init lists and an idle wait, the GF108 write, the VSC stream
// master, zcull, the partition configuration, front end on, the interrupt, FECS-up, trap and error enables of every GPC, TPC and ROP,
// and the ZBC table. BadArgument for a debug buffer that is unaligned or above 40 bits, or a chip without its lists; Timeout when PGRAPH
// does not go idle after the lists.
[[nodiscard]] NvFermiStatus nvf_gr_init_hw(const NvFermiChip& chip, const NvFermiGrTopology& topology, const NvFermiZbc& zbc,
                                           const NvFermiGrInitParams& params, driver::IRegisterSpace& bar0,
                                           driver::ITimeSource& time);

}  // namespace hardware::nv_fermi
