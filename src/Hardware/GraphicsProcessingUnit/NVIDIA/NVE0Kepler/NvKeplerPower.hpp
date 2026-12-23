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

// Power gating and clock gating of the Kepler chips (docs/Hardware/Nvidia/NVE0Kepler.md 15.4, 15.5): PGOB switched off before PGRAPH
// init (through the Falcon unit's sequence, docs/Hardware/Nvidia/Falcon.md), the FB BLCG lists (7.4 step 3.3), and engine-level clock
// gating (ELCG) on and off. The PGRAPH BLCG list is applied by nvk_gr_init (7.5 step 5).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"

namespace hardware::nv_kepler {

// 15.4: PGOB off ("enable = false", the only direction the reference uses). GK104/GK106/GK107: fuse 0x31c bit 0 is read through the
// fuse window of 15.2; with it clear nothing is switched (applied = false). Otherwise the Falcon unit's nv_falcon_pgob runs with the
// GK104-family PRIV workaround (15.4 step 7). GK110/GK110B/GK208: the table sequence. DeviceLost for all-ones reads; Timeout counts the
// polls that ran out (the sequence goes on after them, as the reference's does) and is not a failure.
struct NvKeplerPgob {
  bool applied = false;
  uint32_t timeouts = 0;
};
[[nodiscard]] NvKeplerStatus nvk_pgob_disable(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip,
                                              NvKeplerPgob* out);

// 15.5 step 1, FB side: the chip's FB BLCG list (gk104 or gk110 first block).
void nvk_fb_blcg(driver::IRegisterSpace& bar0, const NvKeplerChip& chip);

// The ELCG engines of 15.5 (bit n = register 0x020200 + n * 4).
enum NvKeplerGatedEngine : uint32_t {
  kGateGr = 1u << 0,
  kGateMspdec = 1u << 1,
  kGateMsppp = 1u << 2,
  kGateMsvld = 1u << 3,
  kGateCe0 = 1u << 4,
  kGateCe1 = 1u << 5,
  kGateMsenc = 1u << 6,
  kGateCe2 = 1u << 7,
};
inline constexpr uint32_t kGateAll = 0xff;

// 15.5 steps 2 to 4 for the engines in `engines`: bits 15:8 = 0x45 for each, the FECS and hub-MMU idle filters (0x00001000), then bits
// 7:0 = 0x45 for each (RUN -> AUTO).
void nvk_elcg_enable(driver::IRegisterSpace& bar0, uint32_t engines);
// 15.5, before suspend or unload: bits 7:0 = 0x54 for each engine (clock back to RUN, power AUTO).
void nvk_elcg_disable(driver::IRegisterSpace& bar0, uint32_t engines);

}  // namespace hardware::nv_kepler
