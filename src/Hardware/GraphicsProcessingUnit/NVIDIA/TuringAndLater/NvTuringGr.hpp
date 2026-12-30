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

// The graphics engine's register bring-up without GSP-RM (docs/Hardware/Nvidia/TuringAndLater.md 7.3, on TU10x, TU11x and GA102 to
// GA107). 7.3 says the sequence is the Pascal one (MaxwellPascal.md 7.8, 7.9, 11.4 and 11.5, written against that document: contract
// 2.1) with the changes of its table; this file is that sequence with those changes applied:
//
//   - the topology read once (MaxwellPascal 7.8 "Read once"): GPC, TPC, PPC and ROP counts, the SM list and the screen tile map;
//   - the PGRAPH init of MaxwellPascal 7.9 steps 2 to 23 with the Turing and GA10x rows of 7.3 (GPC MMU copies, register lists, active
//     FBPs, FECS exceptions, 0x40a790, the per-TPC and per-SM exception writes, ROP exceptions, exception2) and floorsweeping (`init_fs`,
//     7.3 steps 1 to 5) after the SWDX PES mask;
//   - the ZBC tables in the LTC (5.5) and in GR (Pascal's direct tables; GA102's colour entry through 0x41bcb4), then 0x4188a4;
//   - the FECS and GPCCS context-switch reset pulses of 7.3 and the golden-context preparation write (0x419bd8);
//   - GA102's GR interrupt vectors (0x400154 / 0x400160).
//
// What is not here: booting FECS and GPCCS through ACR and generating the golden context image (7.2 steps 7 and 8), which need the
// Falcon ACR flow and a channel (status file, B8).
//
// Every function takes BAR0 as an IRegisterSpace; nothing allocates. The values written are the document's; the registers 19 calls
// unnamed are written as 7.3 gives them.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFirmware.hpp"

namespace hardware::nv_turing {

enum class NvTuringGrStatus : uint8_t {
  Ok,
  Unsupported,   // the chip has no non-GSP graphics path (1.4: GSP-RM owns GR there), or the step is not on this chip
  Dead,          // BAR0 answered all-ones
  BadTopology,   // the GPC/TPC/PPC registers describe something outside the chip's maxima (7.3) or contradict each other
  BadArgument,   // a ZBC entry index or format outside its field, firmware that is not loaded
  Timeout,       // GR did not go idle within 2 s (MaxwellPascal 11.4)
  Firmware,      // FECS refused a method or did not answer it (golden context, NvTuringGrCtx)
  BadImage,      // the context image FECS saved has no main-image magic (golden context)
};
[[nodiscard]] const char* nv_turing_gr_status_name(NvTuringGrStatus status);

// Unit addresses of 7.3 and MaxwellPascal 5.9.
constexpr uint32_t nv_turing_gpc_unit(uint32_t gpc, uint32_t reg) { return 0x500000u + 0x8000u * gpc + reg; }
constexpr uint32_t nv_turing_gpc_bcast(uint32_t reg) { return 0x418000u + reg; }
constexpr uint32_t nv_turing_tpc_unit(uint32_t gpc, uint32_t tpc, uint32_t reg) { return nv_turing_gpc_unit(gpc, 0x4000u + 0x800u * tpc + reg); }
constexpr uint32_t nv_turing_ppc_unit(uint32_t gpc, uint32_t ppc, uint32_t reg) { return 0x503000u + 0x8000u * gpc + 0x200u * ppc + reg; }
constexpr uint32_t nv_turing_rop_unit(uint32_t rop, uint32_t reg) { return 0x410000u + 0x400u * rop + reg; }

// ---- topology (MaxwellPascal 7.8 "Read once") ----

struct NvTuringGrTopology {
  static constexpr uint32_t kMaxGpcs = 8;          // the largest GPC maximum of 7.3 is 7; the packed tables of init_fs hold 8 per word
  static constexpr uint32_t kMaxTpcsPerGpc = 8;    // 7.3: 6
  static constexpr uint32_t kMaxPpcs = 4;          // 7.3: 3
  static constexpr uint32_t kMaxSms = kMaxGpcs * kMaxTpcsPerGpc;
  static constexpr uint32_t kMaxTiles = 64;        // the ZCULL walk reads tiles up to the fixed tile count rounded up to 8
  static constexpr uint32_t kMaxRops = 16;

  uint8_t gpc_nr = 0;                              // 0x409604 bits 4:0
  uint8_t rop_nr = 0;                              // 0x12006c (GM200 and later)
  uint8_t tpc_nr[kMaxGpcs] = {};                   // 0x502608 + 0x8000 g
  uint8_t tpc_max = 0, tpc_total = 0;
  uint8_t ppc_nr = 0;                              // PPC slots read per GPC (the chip's maximum)
  uint8_t ppc_tpc_mask[kMaxGpcs][kMaxPpcs] = {};   // 0x500c30 + 0x8000 g + 4 p; 0 = the PPC is absent
  uint8_t ppc_tpc_nr[kMaxGpcs][kMaxPpcs] = {};
  uint8_t ppc_tpc_min = 0, ppc_tpc_max = 0;        // over present PPCs
  // The SM list in TPC-major order (7.8 step 3): entry s is the TPC (gpc, tpc) that gets SM ID s. One entry per TPC (the two SMs of a
  // Turing TPC share it, as the SM ID tables of init_fs do).
  uint8_t sm_gpc[kMaxSms] = {}, sm_tpc[kMaxSms] = {};
  uint8_t sm_nr = 0;
  // The screen tile map (7.8 step 4): tile[i] is the GPC screen tile i goes to; tiles past tpc_total are 0, as the ZCULL walk reads them.
  uint8_t tile[kMaxTiles] = {};
  uint8_t screen_tile_row_offset = 0;
};

// The screen tile map and row offset of 7.8 step 4 for counts already in `topo` (gpc_nr, tpc_nr, tpc_max, tpc_total). False when the
// counts are outside the arrays.
[[nodiscard]] bool nv_turing_gr_tile_map(NvTuringGrTopology* topo);
// Reads the registers above and derives the rest. BadTopology when gpc_nr is 0 or above the chip's maximum, a GPC has more TPCs than
// the maximum, a PPC mask names a TPC the GPC does not have, the PPC masks of a GPC do not add up to its TPC count, or the ROP count
// is 0 or above kMaxRops.
[[nodiscard]] NvTuringGrStatus nv_turing_gr_read_topology(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringGrTopology* out);

// ---- ZBC (5.5; MaxwellPascal 11.5; NVC0Fermi 11.8 for the formats and the defaults) ----

struct NvTuringZbcColor {
  uint8_t format = 0;    // 0: unused (the entry is cleared); the NVC0Fermi 11.8 codes, 7 bits
  uint32_t ds[4] = {};   // data-stream values: the GR table on Turing
  uint32_t l2[4] = {};   // L2 format: the LTC table, and GR on GA102 and later
};
struct NvTuringZbcValue {
  uint8_t format = 0;    // 0: unused; depth format 1 is FP32
  uint32_t ds = 0;       // the GR value
  uint32_t l2 = 0;       // the LTC value
};
struct NvTuringZbcTable {
  static constexpr uint32_t kEntries = 16;   // index 0 is reserved ("no ZBC"); 1 to 15 hold values
  NvTuringZbcColor color[kEntries];
  NvTuringZbcValue depth[kEntries];
  NvTuringZbcValue stencil[kEntries];
};
// The defaults NVC0Fermi 11.8 writes at init: colours 1 ZERO, 2 UNORM_ONE (ds 1.0f, l2 all ones), 3 RF32_GF32_BF32_AF32 0.0, 4 the same
// format at 1.0; depths 1 FP32 0.0 and 2 FP32 1.0. No stencil entry (none is named).
[[nodiscard]] NvTuringZbcTable nv_turing_zbc_defaults();
// Writes one entry, LTC side first (index then values), then GR. BadArgument for index 0 or above 15, or a format above 0x7f.
[[nodiscard]] NvTuringGrStatus nv_turing_zbc_write_color(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t index, const NvTuringZbcColor& entry);
[[nodiscard]] NvTuringGrStatus nv_turing_zbc_write_depth(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t index, const NvTuringZbcValue& entry);
[[nodiscard]] NvTuringGrStatus nv_turing_zbc_write_stencil(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t index, const NvTuringZbcValue& entry);
// Every entry 1 to 15 of the three tables (unused ones cleared), then 0x4188a4 bits 25:24 = 3 (7.3 "after ZBC").
[[nodiscard]] NvTuringGrStatus nv_turing_zbc_load(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const NvTuringZbcTable& table);

// ---- the init sequence ----

inline constexpr uint64_t kNvTuringGrIdleTimeoutUs = 2'000'000;   // MaxwellPascal 11.4

struct NvTuringGrInit {
  const NvTuringGrFirmware* firmware = nullptr;   // loaded: its non-context lists are step 4
  const NvTuringGrTopology* topology = nullptr;   // from nv_turing_gr_read_topology
  const NvTuringZbcTable* zbc = nullptr;          // step 23
  // The GR engine's status register for the idle wait (Turing: PFIFO ENGINE_STATUS 0x002640 + 8 e; Ampere: runlist + 0x200 + 0x40 e).
  uint32_t engine_status = 0;
};

// GR idle (MaxwellPascal 11.4): read 0x400700, then idle when 0x40060c bit 0 is 0 and the engine status shows no context switch (bit 15).
[[nodiscard]] NvTuringGrStatus nv_turing_gr_wait_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t engine_status);

// Floorsweeping, 7.3 `init_fs` steps 1 to 5.
[[nodiscard]] NvTuringGrStatus nv_turing_gr_init_fs(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const NvTuringGrTopology& topo);
// ZCULL (MaxwellPascal 7.9 step 8) with the tile count of the chip's fixed maxima (max GPCs x max TPCs).
[[nodiscard]] NvTuringGrStatus nv_turing_gr_init_zcull(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const NvTuringGrTopology& topo);

// The whole register sequence up to and including the ZBC tables (MaxwellPascal 7.9 steps 2 to 23 with the changes of 7.3).
// Unsupported on chips without the non-GSP path; BadArgument when the firmware is not loaded or an input is missing; BadTopology (nothing
// written) when the topology does not fit the arrays or the chip or contradicts itself (init_fs and ZCULL check it the same way); Timeout
// when GR does not go idle after the register lists; Dead when BAR0 answers all-ones.
[[nodiscard]] NvTuringGrStatus nv_turing_gr_init(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvTuringGrInit& init);

// ---- context-switch firmware start (7.3) ----

// FECS reset: Turing 0x409614 = 0x70, 10 us, 0x770, 10 us, read back; GA102 0x409614 = 0x10 and 0x41a614 = 0x20, 10 us, 0x110 and 0xa20,
// 10 us, both read back. Then GA102's GPCCS reset: 0x41a610 = 0, 1 ms, 0x41a610 = 1.
[[nodiscard]] NvTuringGrStatus nv_turing_gr_ctxsw_reset(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
// Before golden context generation: 0x419bd8 bits 10:8 = 0.
[[nodiscard]] NvTuringGrStatus nv_turing_gr_golden_prepare(const NvTuringChip& chip, driver::IRegisterSpace& bar0);

// GA102 to GA107: the GR stall and non-stall vectors of the interrupt tree (0x400154 / 0x400160 bits 11:0). Unsupported on Turing (GR
// is a PMC bit there).
struct NvTuringGrVectors {
  uint16_t stall = 0, nonstall = 0;
};
[[nodiscard]] NvTuringGrStatus nv_turing_gr_vectors(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringGrVectors* out);

}  // namespace hardware::nv_turing
