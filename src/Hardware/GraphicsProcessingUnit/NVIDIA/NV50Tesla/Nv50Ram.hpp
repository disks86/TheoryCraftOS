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

// I4, memory reclocking of the G80-GT200 family (docs/Hardware/Nvidia/NV50Tesla.md 15.6 "G80 to GT200", 15.2, and the vblank wait of
// section 12), on GDDR3 boards:
//
//   - the calculation (step 1): the first VBIOS performance entry whose memory clock is at least the target, its RAM-configuration
//     sub-entry for the board's strap and the timing entry that sub-entry names (VideoBios.PerfTables.md through the VideoBios unit), the
//     nine timing words T0-T8 of 0x100220 by the table of 15.6 (or the present words with CL, CWL and WR derived from them when there
//     is no timing entry), the GDDR3 mode registers MR0 / MR1 with the CL and WR code tables, and the MPLL coefficients (single stage)
//     from the VBIOS limits of 0x4008;
//   - the vblank head of section 12: the largest mode among the heads enabled in 0x610050, waited for with the HWSQ event of its head;
//   - the HWSQ script of steps 2-12 (Nv50Hwsq), built from the registers' present values, and its run.
//
// Taken from nvkm `ramnv50.c` / `rammap.c` because the document does not give them bit by bit (status file, open gaps): the rebuild of
// 0x100710-0x10071c in step 9, the ramcfg bytes the named flags live in (byte 3: 0x01, 0x02, 0x04 DLL off, 0x08, 0x10 RON, 0x80
// FBVDDQ; byte 4: 0x02, 0x04, 0x20; the timing index at byte 1, 0xff = none), and the GPIO drive of the ODT and FBVDDQ lines inside the
// script (the nibble of the line in 0xe104 / 0xe108 / 0xe280 / 0xe284, bit 3 of the nibble inverting the sense, log[1] bit 0 the
// polarity, then (state | 2) into bits 1:0 and 20 us).
//
// GT215, GT216 and GT218 reclock memory through a script the PMU's MEMX process runs (15.6); its step 10 rebuild of 0x100714-0x10071c and
// 0x111100 is not in the document (status file I4b), so the script is not built here and those chips, MCP7x/MCP89 (no MPLL of this kind) and boards with another memory type are refused with Unsupported.
//
// All frequencies are in kHz. Nothing is synchronized: the device calls these under its lock, with no channel being edited.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Clock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Hwsq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kRamTiming0 = 0x100220;   // T0-T8: kRamTiming0 + 4 x i
inline constexpr uint32_t kRamMr0 = 0x1002c0, kRamMr1 = 0x1002c4, kRamMr2 = 0x1002e0, kRamMr3 = 0x1002e4;
inline constexpr uint32_t kRamPrecharge = 0x1002d4, kRamRefresh = 0x1002d0, kRamAutoRefresh = 0x100210, kRamSelfRefresh = 0x1002dc;
inline constexpr uint32_t kRamDisplayFetch = 0x611200, kRamMpllCoef = 0x00400c, kRamG92Unk = 0x100da0;
inline constexpr uint32_t kRamHeadMode = 0x610b40, kRamHeadStride = 0x540, kRamHeadEnable = 0x610050;
inline constexpr uint8_t kRamGpioOdt = 0x2e, kRamGpioFbvddq = 0x18;
inline constexpr uint32_t kRamSlowMpllKhz = 750000;

enum class Nv50RamStatus : uint8_t {
  Ok,
  Unsupported,    // GT215 family (MEMX, I4b), MCP7x / MCP89, not GDDR3, or a performance table version this path does not read
  NotFound,       // no performance table, or no entry with a memory clock at least the target
  BadTable,       // the entry, its RAM-configuration sub-entry or its timing entry is unreadable
  BadTiming,      // CL, CWL or WR outside what the GDDR3 code tables and the timing words hold
  NoSolution,     // no MPLL coefficients within the VBIOS limits
  BadArgument,
  ScriptFailed,   // the HWSQ script could not be built
  ScriptTooLong,  // the script does not fit the chip's sequencer (64 words on G80-G92, 128 on G94-GT200; 15.2): nothing was changed
  Timeout,        // the sequencer did not finish within 2 s
  DeviceLost,
};
const char* nv50_ram_status_name(Nv50RamStatus status);

// The CL, CWL and WR the mode registers take, and the words of the 15.6 timing table.
struct Nv50RamTimings {
  uint32_t word[9] = {};
  int cl = 0, cwl = 0, wr = 0;
};
// Step 1's timing words for `type` (DDR2 or GDDR3). `timing` null: no timing entry, the present words `current` stay and CL, CWL, WR are
// derived from them. `gt200_bit`: the memory-map bit at byte 0x16 mask 0x40 (used on GT200 only). False when a value does not fit.
[[nodiscard]] bool nv50_ram_timings(uint16_t chipset, nv_memfifo::NvMemFifoRamType type, const nv_vbios::NvVbiosTiming10* timing,
                                    bool gt200_bit, const uint32_t (&current)[9], Nv50RamTimings* out);

// The GDDR3 mode registers (nvkm `gddr3.c`, 15.6 tables): `mr` holds the present MR0, MR1, MR2 on entry and the new MR0 and MR1 on
// return (MR2 bit 0 picks the high CL table). `odt` < 0: keep MR1's ODT field (no timing entry). False for a CL or WR without a code, or
// a CWL outside 1-7.
[[nodiscard]] bool nv50_gddr3_mode_registers(int cl, int cwl, int wr, int odt, uint8_t ron, bool dll, uint32_t (&mr)[3]);

// Section 12: the HWSQ vblank event (kHwsqEventHead0Vblank or kHwsqEventHead1Vblank) of the largest enabled head, or 0xff when no head
// is enabled (then there is no wait).
uint8_t nv50_ram_vblank_event(driver::IRegisterSpace& bar0);

// What the board's VBIOS gives step 1 (the device fills it from Nv50Vbios).
struct Nv50RamBios {
  const nv_vbios::NvVbiosRom* rom = nullptr;
  nv_vbios::NvVbiosPerfHeader perf;
  bool has_timing_table = false;
  nv_vbios::NvVbiosTimingHeader timing;
  uint8_t ramcfg = 0;                                 // the RAM configuration index (VideoBios ramcfg rule)
  const nv_vbios::NvVbiosGpioTable* gpio = nullptr;   // for the ODT and FBVDDQ lines; null: no GPIO table
  Nv50PllLimits mpll;                                 // the VBIOS limits of 0x4008
  uint32_t mpll_ref_khz = 0;                          // its reference (nv50_clock_pll_reference of 0x4008)
};

struct Nv50RamPlan {
  uint32_t target_khz = 0;
  uint32_t perf_index = 0, perf_memory_khz = 0;
  nv_vbios::NvVbiosRamcfgEntry ramcfg;
  bool has_timing = false;
  nv_vbios::NvVbiosTiming10 timing;
  Nv50RamTimings timings;
  uint32_t mr0 = 0, mr1 = 0;
  Nv50PllSolution mpll;
  uint32_t mpll_word = 0;   // the 0x4008 bits 31:16 of step 6 (0x91ff0000 mask)
  uint8_t vblank_event = 0xff;
  // Named flags (15.6).
  bool odt = false, dll_off = false, fbvddq = false;
  bool map_16_20 = false, map_16_40 = false, map_17_02 = false;   // the performance entry's memory-map bits
};

// Step 1 for `target_khz` (> 0).
[[nodiscard]] Nv50RamStatus nv50_ram_plan(const Nv50Chip& chip, driver::IRegisterSpace& bar0, nv_memfifo::NvMemFifoRamType type,
                                          const Nv50RamBios& bios, uint32_t target_khz, Nv50RamPlan* plan);
// Steps 2-12 for a plan, from the registers' present values, into `script` (finished). ScriptTooLong when it does not fit the chip.
[[nodiscard]] Nv50RamStatus nv50_ram_script(const Nv50Chip& chip, driver::IRegisterSpace& bar0, const Nv50RamBios& bios,
                                            const Nv50RamPlan& plan, Nv50HwsqScript* script);
// Plans, builds and runs it.
[[nodiscard]] Nv50RamStatus nv50_ram_set(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                         nv_memfifo::NvMemFifoRamType type, const Nv50RamBios& bios, uint32_t target_khz,
                                         Nv50RamPlan* plan = nullptr);

}  // namespace hardware::nv_nv50
