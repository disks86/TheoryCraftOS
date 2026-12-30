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

// The arithmetic of the Tegra K1/X1/X2 GPU's graphics engine set-up (docs/Hardware/Nvidia/Tegra.md 11.4, with the family rules it points to:
// NVE0Kepler.md 7.5, 11.2, 11.3, 11.6 for GK20A and MaxwellPascal.md 7.8, 7.9, 11.2 for GM20B and GP10B): the unit counts and their limits, the
// screen-tile map with its row offset, the SM numbering, and every word that GR init and the golden context derive from them (zcull map, ROP
// mapping, alpha/beta tables, the distribution skip table, the TPC mask, the SM ID configuration, the global context buffer sizes and the
// attribute distribution). Pure functions on plain values: no registers, so every rule is tested on its own.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuClock.hpp"

namespace hardware::nv_tegra {

// Bounds on the counts read from the hardware. The Tegra GPUs have one GPC with one or two TPCs (3.5); larger values are a priv error pattern
// or a different chip. The ROP mapping needs the TPC total below 32 (MaxwellPascal.md 7.8 step 3 shifts it until bit 4 is set).
inline constexpr uint32_t kGrMaxGpcs = 4;
inline constexpr uint32_t kGrMaxTpcsPerGpc = 7;
inline constexpr uint32_t kGrMaxPpcsPerGpc = 2;
inline constexpr uint32_t kGrMaxTpcs = kGrMaxGpcs * kGrMaxTpcsPerGpc;
inline constexpr uint32_t kGrTileSlots = 32;          // the ROP mapping packs 32 tiles
inline constexpr uint32_t kGrAlphaBetaRows = 32;
inline constexpr uint32_t kGrSkipWords = 8;
inline constexpr uint32_t kGrSmGpcWordsPascal = 16;
inline constexpr uint32_t kGrMaxRops = 8;

// What differs between the three chips (Tegra.md 11.4; MaxwellPascal.md 1.3 and 11.2; NVE0Kepler.md 11.2).
struct NvTegraGrChip {
  NvTegraGpuChip chip = NvTegraGpuChip::Gk20a;
  uint32_t ppcs_per_gpc = 1;
  uint32_t gpc_max = 0;          // 0: from the registers (bounded by kGrMaxGpcs); GP10B 1
  uint32_t tpc_max = 0;          // 0: from the registers; GP10B 2
  uint32_t tpc_per_gpc = 0;      // the TPC mask field width of 0x4041c4 (GM20B 4, GP10B 2; GK20A has no such register)
  bool gm200_tiles = false;      // the GM200+ fixed tile tables (MaxwellPascal.md 7.8 step 4)
  // Global context buffers (NVE0Kepler.md 11.2, MaxwellPascal.md 11.2, Tegra.md 11.4).
  uint32_t page_pool_bytes = 0;
  uint32_t bundle_bytes = 0;
  uint32_t bundle_min_gpm_fifo_depth = 0;
  uint32_t bundle_token_limit = 0;
  uint32_t attrib_nr = 0, attrib_nr_max = 0, alpha_nr = 0, alpha_nr_max = 0;
};
// False for a chip other than GK20A, GM20B and GP10B.
[[nodiscard]] bool nv_tegra_gr_chip(NvTegraGpuChip chip, NvTegraGrChip* out);

struct NvTegraGrSm {
  uint8_t gpc = 0, tpc = 0;
};

struct NvTegraGrTopology {
  uint32_t gpc_count = 0;
  uint32_t rop_count = 0;
  uint32_t ppcs_per_gpc = 1;
  uint32_t tpc_count[kGrMaxGpcs] = {};
  uint32_t ppc_mask[kGrMaxGpcs][kGrMaxPpcsPerGpc] = {};
  uint32_t ppc_tpcs[kGrMaxGpcs][kGrMaxPpcsPerGpc] = {};   // popcount of the mask
  uint32_t tpc_total = 0, tpc_max = 0;
  uint32_t ppc_tpc_min = 0, ppc_tpc_max = 0;              // over the present PPCs
  uint8_t tile[kGrTileSlots] = {};                         // the GPC of each screen tile (tpc_total of them; the rest 0)
  uint32_t row_offset = 0;
  NvTegraGrSm sm[kGrMaxTpcs] = {};                         // TPC-major order (MaxwellPascal.md 7.8 step 3)
  uint32_t sm_count = 0;
};

// The raw values the unit counts come from (NVE0Kepler.md 7.6, MaxwellPascal.md 7.8 step 1, 2).
struct NvTegraGrCounts {
  uint32_t gpc_count = 0;
  uint32_t rop_count = 0;
  uint32_t tpc_count[kGrMaxGpcs] = {};
  uint32_t ppc_mask[kGrMaxGpcs][kGrMaxPpcsPerGpc] = {};
};

// Builds the topology: counts checked (a GPC count of 0 or above the chip's maximum, a GPC without TPCs or with more than the maximum, a PPC
// mask naming a TPC the GPC does not have, a TPC not covered by any PPC, a ROP count above kGrMaxRops) -> -EIO; then the SM list, the row
// offset and the tile map.
[[nodiscard]] int nv_tegra_gr_topology(const NvTegraGrChip& chip, const NvTegraGrCounts& counts, NvTegraGrTopology* out);

uint32_t nv_tegra_gr_row_offset(uint32_t tpc_total);

// --- Words derived from the topology.

// The zcull SM-in-GPC map (MaxwellPascal.md 7.9 step 8, NVE0Kepler.md 11.6): one word per group of eight tiles of the `tile_nr` tiles; a tile past
// tpc_total contributes 0. `words` gets tile_nr / 8 values (tile_nr a multiple of 8, at most 32).
uint32_t nv_tegra_gr_zcull_map(const NvTegraGrTopology& t, uint32_t tile_nr, uint32_t* words);
// The tile count the zcull map covers: tpc_total rounded up to 32, or gpc_max * tpc_max rounded up to 8 where the chip fixes them (GP10B).
uint32_t nv_tegra_gr_zcull_tiles(const NvTegraGrChip& chip, const NvTegraGrTopology& t);
uint32_t nv_tegra_gr_zcull_ratio(const NvTegraGrTopology& t);   // ceil(0x800000 / tpc_total)

struct NvTegraGrRopMapping {
  uint32_t data[6] = {};
  uint32_t shift = 0, ntpcv = 0;
  uint32_t d0 = 0, d1 = 0;
  uint32_t config = 0;   // tpc_total << 8 | row_offset
};
NvTegraGrRopMapping nv_tegra_gr_rop_mapping(const NvTegraGrTopology& t);

// Alpha and beta TPC masks for the 32 rows (8 bits per GPC).
struct NvTegraGrAlphaBeta {
  uint64_t alpha[kGrAlphaBetaRows] = {};
  uint64_t beta[kGrAlphaBetaRows] = {};
};
NvTegraGrAlphaBeta nv_tegra_gr_alpha_beta(const NvTegraGrTopology& t);

// The GM200+ distribution skip table (MaxwellPascal.md 7.8 step 5): eight words.
void nv_tegra_gr_skip_table(const NvTegraGrTopology& t, uint32_t words[kGrSkipWords]);
uint32_t nv_tegra_gr_tpc_mask(const NvTegraGrChip& chip, const NvTegraGrTopology& t);

// The SM ID configuration (MaxwellPascal.md 7.8 step 10).
struct NvTegraGrSmConfig {
  uint32_t dist[kGrMaxTpcs / 4] = {};
  uint32_t dist_count = 0;
  uint32_t gpcs[kGrSmGpcWordsPascal] = {};
  uint32_t gpc_count = 0;
};
NvTegraGrSmConfig nv_tegra_gr_sm_config(const NvTegraGrChip& chip, const NvTegraGrTopology& t);

// The attribute circular buffer size (MaxwellPascal.md 11.2; NVE0Kepler.md 11.2).
uint32_t nv_tegra_gr_attrib_bytes(const NvTegraGrChip& chip, const NvTegraGrTopology& t);
// The bundle state limit: min(bundle_min_gpm_fifo_depth, bundle_bytes / 0x20).
uint32_t nv_tegra_gr_bundle_state_limit(const NvTegraGrChip& chip);

}  // namespace hardware::nv_tegra
