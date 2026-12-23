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

// The PGRAPH topology of a Fermi GPU and the floor-sweeping arithmetic that follows from it (docs/Hardware/Nvidia/NVC0Fermi.md sections
// 5.6, 7.6 "one-time topology read" and 11.4): GPC, TPC and ROP counts, SM numbering, the screen-tile row offset, the tile-to-GPC map,
// the ROP/tile words, the alpha/beta tables and the zcull bank map, and the register writes that carry them to the hardware.
//
// The topology is read once at first init and kept by the device; the write functions are called from the init sequence (7.6) and from
// golden-context generation (11.3 step 7.6). Nothing here is synchronized: bring-up and resume run single-threaded.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"

namespace hardware::nv_fermi {

// ---- The PGRAPH address map (5.6) ----
constexpr uint32_t nvf_rop_bcast(uint32_t r) { return 0x408800u + r; }
constexpr uint32_t nvf_rop_unit(uint32_t u, uint32_t r) { return 0x410000u + u * 0x400u + r; }
constexpr uint32_t nvf_gpc_bcast(uint32_t r) { return 0x418000u + r; }
constexpr uint32_t nvf_gpc_unit(uint32_t g, uint32_t r) { return 0x500000u + g * 0x8000u + r; }
constexpr uint32_t nvf_ppc_unit(uint32_t g, uint32_t m, uint32_t r) { return 0x503000u + g * 0x8000u + m * 0x200u + r; }
constexpr uint32_t nvf_tpc_unit(uint32_t g, uint32_t t, uint32_t r) { return 0x504000u + g * 0x8000u + t * 0x800u + r; }

// Fermi has at most 4 GPCs of 4 TPCs (5.6; table 1.5), so at most 16 SMs. The tile map has 32 entries.
inline constexpr uint8_t kNvfMaxGpcs = 4;
inline constexpr uint8_t kNvfMaxTpcsPerGpc = 4;
inline constexpr uint8_t kNvfMaxTpcs = kNvfMaxGpcs * kNvfMaxTpcsPerGpc;
inline constexpr uint8_t kNvfTiles = 32;
inline constexpr uint8_t kNvfUnusedTile = 0xff;
inline constexpr uint8_t kNvfAlphaBetaEntries = 32;

struct NvFermiSm {
  uint8_t gpc = 0;
  uint8_t tpc = 0;
};

struct NvFermiGrTopology {
  uint8_t gpc_nr = 0;                          // 0x409604 bits 4:0
  uint8_t rop_nr = 0;                          // 0x409604 bits 20:16
  uint8_t tpc_total = 0;
  uint8_t tpc_max = 0;                         // the largest tpc_nr
  uint8_t tpc_nr[kNvfMaxGpcs] = {};            // GPC_UNIT(g, 0x2608) bits 4:0
  uint8_t ppc_tpc_mask[kNvfMaxGpcs] = {};      // GF117: GPC_UNIT(g, 0x0c30), the TPC mask of PPC 0 (0 on the other chips)
  uint8_t sm_count = 0;
  NvFermiSm sm[kNvfMaxTpcs] = {};              // SM s sits at (sm[s].gpc, sm[s].tpc)
  uint8_t row_offset = 0;                      // screen-tile row offset
  uint8_t tile[kNvfTiles] = {};                // tile-to-GPC map, kNvfUnusedTile past tpc_total

  // The GRAPH_UNITS value of section 17: gpc_nr | tpc_total << 8 | rop_nr << 32.
  uint64_t graph_units() const { return uint64_t{gpc_nr} | uint64_t{tpc_total} << 8 | uint64_t{rop_nr} << 32; }
};

// The one-time read of 7.6 steps 1 and 2 (the PMU must already have turned GPC power-gating off, 15.5), followed by
// nvf_gr_compute_layout. NoDevice for an all-ones 0x409604; DeviceError for a GPC, TPC or ROP count of 0 or above the die's (table 1.5).
[[nodiscard]] NvFermiStatus nvf_gr_read_topology(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiGrTopology* out);

// Fills tpc_total, tpc_max, the SM numbering, the row offset and the tile map from gpc_nr and tpc_nr[] (7.6 step 3, 11.4). False (and the
// derived fields untouched) when gpc_nr is 0 or above kNvfMaxGpcs, a tpc_nr is above kNvfMaxTpcsPerGpc, or there are no TPCs.
[[nodiscard]] bool nvf_gr_compute_layout(NvFermiGrTopology* topology);

// The screen-tile row offset of 11.4 for a TPC total of 1 to 31 (0 for 0).
uint8_t nvf_gr_row_offset(uint32_t tpc_total);

// The ROP/tile words of 11.4: the six 5-bit-field words of the tile map and the two divisor words.
struct NvFermiRopTileWords {
  uint32_t data[6] = {};
  uint32_t data2[2] = {};
};
NvFermiRopTileWords nvf_gr_rop_tile_words(const NvFermiGrTopology& topology);

// The alpha TPC target of alpha/beta entry `i` (the table of 11.4, or nouveau's fallback for the totals without a row).
uint8_t nvf_gr_alpha_target(uint8_t tpc_total, uint8_t entry);
// The alpha and beta masks of entry `i` (11.4).
struct NvFermiAlphaBeta {
  uint32_t alpha = 0;
  uint32_t beta = 0;
};
NvFermiAlphaBeta nvf_gr_alpha_beta(const NvFermiGrTopology& topology, uint8_t entry);

// The zcull values of 11.4: the bank-map words (one per 8 tiles, up to align(tpc_total, 32)) and the magic divisor.
struct NvFermiZcullWords {
  uint32_t bank[4] = {};
  uint32_t magic = 0;
};
NvFermiZcullWords nvf_gr_zcull_words(const NvFermiGrTopology& topology);

// ---- Register writes ----

// The floor-sweeping writes of 11.4 in the document's order: SM numbering, TPCs per GPC, the SM-to-GPC table, the ROP/tile mapping, the
// alpha/beta tables, the L2 eviction tweak and (GF117) the distribution skip table. NoDevice when 0x022430 reads all-ones; DeviceError
// when 0x022430/0x022434 describe fewer SMs than the topology has, or more than the address scheme allows (32 GPCs of 8 TPCs).
[[nodiscard]] NvFermiStatus nvf_gr_floor_sweep(const NvFermiChip& chip, const NvFermiGrTopology& topology, driver::IRegisterSpace& bar0);

// The zcull configuration of 7.6 step 6 (11.4, with the GF117 broadcast register).
void nvf_gr_write_zcull(const NvFermiChip& chip, const NvFermiGrTopology& topology, driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_fermi
