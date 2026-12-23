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

// Curie reclocking (docs/Hardware/Nvidia/NV30NV40.md section 9 "Memory reclocking (Curie)", section 15 "PLLs"): the memory clock change
// with the displays held off memory, the DRAM in self refresh, every memory PLL the chip has, and the VBIOS memory reset script; and a
// performance-level change that sets core, shader and memory together (the core/shader half is nv30_curie_program_clocks).
//
// Rankine memory clocks are not changed (section 9: the Linux driver never does; nothing documents a procedure), so every call answers
// Unsupported on Rankine. The IGPs (0x4c, 0x4e, 0x6x) have no memory PLL of their own: their memory is the host's (status file).
//
// Threads: runs under the device's clock lock with no channel running (the caller pauses PFIFO); it sleeps (the vblank waits, 100 us
// settles) and must not run in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"

namespace hardware::nv_nv30 {

// Registers of the memory reclock (section 9).
inline constexpr uint32_t kNv30HeadScanPosition = 0x600808;   // +0x2000 for head 1; bit 16: in vertical blank
inline constexpr uint32_t kNv30HeadScanVblank = 1u << 16;
inline constexpr uint32_t kNv30PfbPrecharge = 0x1002d4;
inline constexpr uint32_t kNv30PfbRefresh = 0x1002d0;
inline constexpr uint32_t kNv30PfbRefreshControl = 0x100210;     // bit 31: auto refresh
inline constexpr uint32_t kNv30PfbSelfRefresh = 0x1002dc;
inline constexpr uint32_t kNv30MemoryPllMask = 0xc0771100;
inline constexpr uint32_t kNv30MemoryClockGate = 3u << 14;       // 0x00c040 bits 15:14
inline constexpr uint32_t kNv30ReclockSettleUs = 100;
inline constexpr uint32_t kNv30ScanActiveUs = 32;                // "changes within about 32 us"
inline constexpr uint8_t kNv30Sr01ScreenOff = 0x20;

// Step 1: the control and coefficient words of the memory PLLs.
struct Nv30MemoryPll {
  uint32_t control = 0;
  uint32_t coefficients = 0;
};
// `c` from the search (log2 P in c.p), `limits` the VBIOS MPLL entry (type 0x04: bias and maximum of the post divider). BadArgument for a
// coefficient outside its field (N, M 1..255, log2 P up to 7) or a post divider above 7.
[[nodiscard]] Nv30Status nv30_memory_pll(const nv_vbios::NvVbiosPllCoefficients& c, const nv_vbios::NvVbiosPllLimits& limits, Nv30MemoryPll* out);

// Which memory PLL registers a chip has (step 4): 0x4020/0x4024 on every chip, 0x4038/0x403c on NV40-NV43, NV45, NV47, NV49, NV4B, and
// 0x402c/0x4030 with 0x4044/0x4048 on NV40, NV41, NV42, NV45, NV47.
struct Nv30MemoryPlls {
  bool pll_4038 = false;
  bool pll_402c_4044 = false;
};
Nv30MemoryPlls nv30_memory_plls(const Nv30Chip& chip);

// What a reclock did.
struct Nv30ReclockReport {
  uint32_t active_heads = 0;       // bit h: head h was scanning out and was held off memory
  uint8_t saved_sr01[2] = {0, 0};
  bool script_ran = false;
  bool script_ok = false;
};

// Steps 2-7. `vga` the chip's NV04 display ports (SR01 per head), `reset_script` the BIT 'M' memory reset script (its first 16-bit pointer)
// run through `scripts` (the VBIOS init-script interpreter). Unsupported on Rankine and the IGPs; BadArgument for a missing script or
// runner (checked before anything is touched); Timeout when a head's vblank does not come within 2 s (before the memory is touched: the
// heads already held are released); BadArgument when the reset script fails (the memory runs at the new clock, the displays are released).
[[nodiscard]] Nv30Status nv30_reclock_memory(const Nv30Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                             nv_evo::NvEvoNv04Vga& vga, const Nv30MemoryPll& pll, uint16_t reset_script,
                                             nv_vbios::INvVbiosScriptCall* scripts, Nv30ReclockReport* report);

// A whole performance level: core and shader (step 1-3 of "Programming a Curie core/shader clock", nv30_curie_program_clocks) and, when
// `memory` is given, the memory clock above. The core/shader plan is checked before anything is written.
struct Nv30PerformanceLevel {
  Nv30CurieClockPlan core_shader{};
  const Nv30MemoryPll* memory = nullptr;
};
[[nodiscard]] Nv30Status nv30_set_performance_level(const Nv30Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                    nv_evo::NvEvoNv04Vga& vga, const Nv30PerformanceLevel& level,
                                                    uint16_t reset_script, nv_vbios::INvVbiosScriptCall* scripts,
                                                    Nv30ReclockReport* report);

}  // namespace hardware::nv_nv30
