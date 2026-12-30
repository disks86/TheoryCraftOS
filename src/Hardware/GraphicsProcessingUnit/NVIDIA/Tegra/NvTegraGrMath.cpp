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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGrMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace E = uapi_err;

namespace {

constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }

// The GM200+ fixed tile tables (MaxwellPascal.md 7.8 step 4).
struct FixedTiles {
  uint32_t gpcs, tpcs, row_offset;
  uint8_t tile[24];
};
constexpr FixedTiles kFixedTiles[] = {
    {2, 8, 1, {0, 1, 1, 0, 0, 1, 1, 0}},
    {4, 16, 4, {0, 1, 2, 3, 2, 3, 0, 1, 3, 0, 1, 2, 1, 2, 3, 0}},
    {6, 24, 5, {0, 1, 2, 3, 4, 5, 3, 4, 5, 0, 1, 2, 0, 1, 2, 3, 4, 5, 3, 4, 5, 0, 1, 2}},
};

constexpr uint8_t kRowOffsetPrimes[] = {3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61};

// The lowest `keep` set bits of `mask`.
uint32_t lowest_bits(uint32_t mask, uint32_t keep) {
  uint32_t out = 0;
  for (uint32_t i = 0; i < keep && mask != 0; ++i) {
    const uint32_t bit = mask & (0u - mask);
    out |= bit;
    mask &= ~bit;
  }
  return out;
}

void build_tiles(const NvTegraGrChip& chip, NvTegraGrTopology& t) {
  for (const FixedTiles& fixed : kFixedTiles) {
    if (chip.gm200_tiles && fixed.gpcs == t.gpc_count && fixed.tpcs == t.tpc_total) {
      for (uint32_t i = 0; i < fixed.tpcs; ++i) t.tile[i] = fixed.tile[i];
      t.row_offset = fixed.row_offset;
      return;
    }
  }
  t.row_offset = nv_tegra_gr_row_offset(t.tpc_total);
  // Sort the GPCs by TPC count, largest first, keeping the order of equal counts (a stable insertion sort).
  uint32_t map[kGrMaxGpcs] = {};
  for (uint32_t g = 0; g < t.gpc_count; ++g) map[g] = g;
  for (uint32_t i = 1; i < t.gpc_count; ++i) {
    const uint32_t gpc = map[i];
    uint32_t j = i;
    while (j > 0 && t.tpc_count[map[j - 1]] < t.tpc_count[gpc]) {
      map[j] = map[j - 1];
      --j;
    }
    map[j] = gpc;
  }
  const int32_t mul = ((t.gpc_count * t.tpc_max) & 1u) ? 2 : 1;
  const int32_t denom = static_cast<int32_t>(t.gpc_count * t.tpc_max) * mul;
  int32_t frac[kGrMaxGpcs] = {}, err[kGrMaxGpcs] = {};
  for (uint32_t i = 0; i < t.gpc_count; ++i) {
    frac[i] = static_cast<int32_t>(t.tpc_count[map[i]] * t.gpc_count) * mul;
    err[i] = frac[i] + static_cast<int32_t>(i * t.tpc_max) * mul - denom / 2;
  }
  // Every pass over the GPCs gives out at least one tile (the error terms grow by frac each pass), so this ends; the bound only guards it.
  uint32_t assigned = 0;
  for (uint32_t pass = 0; assigned < t.tpc_total && pass < 4 * kGrMaxTpcs; ++pass) {
    for (uint32_t i = 0; i < t.gpc_count && assigned < t.tpc_total; ++i) {
      if (2 * err[i] >= denom) {
        t.tile[assigned++] = static_cast<uint8_t>(map[i]);
        err[i] += frac[i] - denom;
      } else {
        err[i] += frac[i];
      }
    }
  }
}

}  // namespace

bool nv_tegra_gr_chip(NvTegraGpuChip chip, NvTegraGrChip* out) {
  if (!out) [[unlikely]] return false;
  NvTegraGrChip c;
  c.chip = chip;
  c.ppcs_per_gpc = 1;
  switch (chip) {
    case NvTegraGpuChip::Gk20a:
      // Tegra.md 11.4: bundle 0x1800, GPM fifo depth 0x62, token limit 0x100, page pool 0x8000, attribute 0x240 and alpha 0x648, maxima x1.5.
      c.page_pool_bytes = 0x8000;
      c.bundle_bytes = 0x1800;
      c.bundle_min_gpm_fifo_depth = 0x62;
      c.bundle_token_limit = 0x100;
      c.attrib_nr = 0x240;
      c.attrib_nr_max = 0x240 * 3 / 2;
      c.alpha_nr = 0x648;
      c.alpha_nr_max = 0x648 * 3 / 2;
      break;
    case NvTegraGpuChip::Gm20b:
      c.tpc_per_gpc = 4;
      c.gm200_tiles = true;
      c.page_pool_bytes = 0x8000;
      c.bundle_bytes = 0x1800;
      c.bundle_min_gpm_fifo_depth = 0x182;
      c.bundle_token_limit = 0x1c0;
      c.attrib_nr = 0x400;
      c.attrib_nr_max = 0x600;
      c.alpha_nr = 0x800;
      c.alpha_nr_max = 0xc00;
      break;
    case NvTegraGpuChip::Gp10b:
      c.gpc_max = 1;
      c.tpc_max = 2;
      c.tpc_per_gpc = 2;
      c.gm200_tiles = true;
      c.page_pool_bytes = 0x20000;
      c.bundle_bytes = 0x3000;
      c.bundle_min_gpm_fifo_depth = 0x180;
      c.bundle_token_limit = 0x1080;
      c.attrib_nr = 0x440;
      c.attrib_nr_max = 0x660;
      c.alpha_nr = 0x800;
      c.alpha_nr_max = 0xc00;
      break;
    default:
      return false;
  }
  *out = c;
  return true;
}

uint32_t nv_tegra_gr_row_offset(uint32_t tpc_total) {
  switch (tpc_total) {
    case 15: return 6;
    case 14: return 5;
    case 13: return 2;
    case 11: return 7;
    case 10: return 6;
    case 7:
    case 5: return 1;
    case 3: return 2;
    case 2:
    case 1: return 1;
    default: break;
  }
  for (const uint8_t prime : kRowOffsetPrimes) {
    if (tpc_total % prime != 0) return prime;
  }
  return 3;
}

int nv_tegra_gr_topology(const NvTegraGrChip& chip, const NvTegraGrCounts& counts, NvTegraGrTopology* out) {
  if (!out) [[unlikely]] return E::kEinval;
  const uint32_t gpc_limit = chip.gpc_max ? chip.gpc_max : kGrMaxGpcs;
  uint32_t tpc_limit = chip.tpc_max ? chip.tpc_max : kGrMaxTpcsPerGpc;
  if (chip.tpc_per_gpc) tpc_limit = min_u32(tpc_limit, chip.tpc_per_gpc);
  if (counts.gpc_count == 0 || counts.gpc_count > gpc_limit || counts.rop_count > kGrMaxRops) [[unlikely]] return E::kEio;
  if (chip.ppcs_per_gpc == 0 || chip.ppcs_per_gpc > kGrMaxPpcsPerGpc) [[unlikely]] return E::kEinval;
  NvTegraGrTopology t;
  t.gpc_count = counts.gpc_count;
  t.rop_count = counts.rop_count;
  t.ppcs_per_gpc = chip.ppcs_per_gpc;
  t.ppc_tpc_min = ~0u;
  for (uint32_t g = 0; g < t.gpc_count; ++g) {
    const uint32_t tpcs = counts.tpc_count[g];
    if (tpcs == 0 || tpcs > tpc_limit) [[unlikely]] return E::kEio;
    t.tpc_count[g] = tpcs;
    t.tpc_total += tpcs;
    t.tpc_max = max_u32(t.tpc_max, tpcs);
    const uint32_t all = (1u << tpcs) - 1;
    uint32_t covered = 0;
    for (uint32_t p = 0; p < t.ppcs_per_gpc; ++p) {
      const uint32_t mask = counts.ppc_mask[g][p];
      if ((mask & ~all) != 0 || (mask & covered) != 0) [[unlikely]] return E::kEio;
      covered |= mask;
      t.ppc_mask[g][p] = mask;
      t.ppc_tpcs[g][p] = static_cast<uint32_t>(__builtin_popcount(mask));
      if (mask != 0) {
        t.ppc_tpc_min = min_u32(t.ppc_tpc_min, t.ppc_tpcs[g][p]);
        t.ppc_tpc_max = max_u32(t.ppc_tpc_max, t.ppc_tpcs[g][p]);
      }
    }
    if (covered != all) [[unlikely]] return E::kEio;
  }
  // TPC-major SM numbering.
  for (uint32_t tpc = 0; tpc < t.tpc_max; ++tpc) {
    for (uint32_t g = 0; g < t.gpc_count; ++g) {
      if (tpc < t.tpc_count[g]) t.sm[t.sm_count++] = {static_cast<uint8_t>(g), static_cast<uint8_t>(tpc)};
    }
  }
  build_tiles(chip, t);
  *out = t;
  return 0;
}

uint32_t nv_tegra_gr_zcull_tiles(const NvTegraGrChip& chip, const NvTegraGrTopology& t) {
  if (chip.gpc_max && chip.tpc_max) return (chip.gpc_max * chip.tpc_max + 7) & ~7u;
  return (t.tpc_total + 31) & ~31u;
}

uint32_t nv_tegra_gr_zcull_map(const NvTegraGrTopology& t, uint32_t tile_nr, uint32_t* words) {
  if (!words || tile_nr == 0 || tile_nr > kGrTileSlots || (tile_nr & 7) != 0) [[unlikely]] return 0;
  uint32_t bank[kGrMaxGpcs] = {};
  const uint32_t count = tile_nr / 8;
  for (uint32_t w = 0; w < count; ++w) {
    uint32_t word = 0;
    for (uint32_t j = 0; j < 8; ++j) {
      const uint32_t tile = w * 8 + j;
      if (tile >= t.tpc_total) continue;
      const uint32_t gpc = t.tile[tile] < kGrMaxGpcs ? t.tile[tile] : 0;
      word |= (bank[gpc] & 0xf) << (j * 4);
      ++bank[gpc];
    }
    words[w] = word;
  }
  return count;
}

uint32_t nv_tegra_gr_zcull_ratio(const NvTegraGrTopology& t) {
  if (t.tpc_total == 0) [[unlikely]] return 0;
  return (0x800000u + t.tpc_total - 1) / t.tpc_total;
}

NvTegraGrRopMapping nv_tegra_gr_rop_mapping(const NvTegraGrTopology& t) {
  NvTegraGrRopMapping m;
  for (uint32_t i = 0; i < kGrTileSlots; ++i) {
    const uint32_t gpc = i < t.tpc_total ? t.tile[i] : 0;
    m.data[i / 6] |= (gpc & 7u) << ((i % 6) * 5);
  }
  m.config = (t.tpc_total << 8) | t.row_offset;
  if (t.tpc_total == 0 || t.tpc_total >= 32) [[unlikely]] return m;
  m.ntpcv = t.tpc_total;
  while ((m.ntpcv & 0x10) == 0) {
    m.ntpcv <<= 1;
    ++m.shift;
  }
  m.d0 = (m.ntpcv << 16) | (m.shift << 21) | (((1u << 5) % m.ntpcv) << 24);
  for (uint32_t i = 1; i <= 6; ++i) m.d1 |= ((1u << (i + 5)) % m.ntpcv) << ((i - 1) * 5);
  return m;
}

NvTegraGrAlphaBeta nv_tegra_gr_alpha_beta(const NvTegraGrTopology& t) {
  NvTegraGrAlphaBeta out;
  for (uint32_t row = 0; row < kGrAlphaBetaRows; ++row) {
    uint32_t atarget = max_u32(t.tpc_total * row / 32, 1);
    uint32_t btarget = t.tpc_total > atarget ? t.tpc_total - atarget : 0;
    bool alpha = atarget < btarget;
    for (uint32_t g = 0; g < t.gpc_count; ++g) {
      for (uint32_t p = 0; p < t.ppcs_per_gpc; ++p) {
        const uint32_t n = t.ppc_tpcs[g][p];
        uint32_t abits = 0, bbits = 0;
        if (alpha) {
          abits = atarget ? n : 0;
          bbits = n - abits;
        } else {
          bbits = btarget ? n : 0;
          abits = n - bbits;
        }
        const uint32_t amask = lowest_bits(t.ppc_mask[g][p], abits);
        const uint32_t bmask = t.ppc_mask[g][p] & ~amask;
        out.alpha[row] |= uint64_t{amask & 0xffu} << (8 * g);
        out.beta[row] |= uint64_t{bmask & 0xffu} << (8 * g);
        atarget -= min_u32(abits, atarget);
        btarget -= min_u32(bbits, btarget);
        if (abits | bbits) alpha = !alpha;
      }
    }
  }
  return out;
}

void nv_tegra_gr_skip_table(const NvTegraGrTopology& t, uint32_t words[kGrSkipWords]) {
  uint8_t bytes[kGrSkipWords * 4] = {};
  for (uint32_t g = 0; g < t.gpc_count; ++g) {
    for (uint32_t p = 0; p < t.ppcs_per_gpc; ++p) {
      const uint32_t original = t.ppc_mask[g][p];
      if (original == 0) continue;
      uint32_t m = original;
      uint32_t n = t.ppc_tpcs[g][p];
      while (n > t.ppc_tpc_min && m != 0) {
        m &= m - 1;
        --n;
      }
      bytes[g] = static_cast<uint8_t>(bytes[g] | ((m ^ original) & 0xffu));
    }
  }
  for (uint32_t i = 0; i < kGrSkipWords; ++i) {
    words[i] = uint32_t{bytes[4 * i]} | (uint32_t{bytes[4 * i + 1]} << 8) | (uint32_t{bytes[4 * i + 2]} << 16) | (uint32_t{bytes[4 * i + 3]} << 24);
  }
}

uint32_t nv_tegra_gr_tpc_mask(const NvTegraGrChip& chip, const NvTegraGrTopology& t) {
  uint32_t mask = 0;
  if (chip.tpc_per_gpc == 0) return 0;
  for (uint32_t g = 0; g < t.gpc_count; ++g) {
    const uint32_t shift = g * chip.tpc_per_gpc;
    if (shift >= 32) [[unlikely]] break;
    mask |= ((1u << t.tpc_count[g]) - 1) << shift;
  }
  return mask;
}

NvTegraGrSmConfig nv_tegra_gr_sm_config(const NvTegraGrChip& chip, const NvTegraGrTopology& t) {
  NvTegraGrSmConfig c;
  const bool pascal = chip.chip == NvTegraGpuChip::Gp10b;
  const uint32_t gpc_max = chip.gpc_max ? chip.gpc_max : t.gpc_count;
  for (uint32_t s = 0; s < t.sm_count; ++s) {
    const uint32_t g = t.sm[s].gpc, tpc = t.sm[s].tpc;
    c.dist[s / 4] |= ((g << 4) | tpc) << ((s % 4) * 8);
    if (pascal) {
      const uint32_t index = g + gpc_max * (tpc / 4);
      if (index < kGrSmGpcWordsPascal) c.gpcs[index] |= s << ((tpc % 4) * 8);
    } else if (tpc < 4 && g < kGrSmGpcWordsPascal) {
      c.gpcs[g] |= s << (tpc * 8);
    }
  }
  c.dist_count = (t.tpc_total + 3) / 4;
  c.gpc_count = pascal ? kGrSmGpcWordsPascal : t.gpc_count;
  return c;
}

uint32_t nv_tegra_gr_attrib_bytes(const NvTegraGrChip& chip, const NvTegraGrTopology& t) {
  if (chip.chip == NvTegraGpuChip::Gp10b) {
    const uint32_t s = chip.alpha_nr_max * t.tpc_total + t.gpc_count * chip.attrib_nr_max * t.ppcs_per_gpc * t.ppc_tpc_max;
    return (s * 0x20 + 128) & ~127u;
  }
  return 0x20 * (chip.attrib_nr_max + chip.alpha_nr_max) * t.tpc_total;
}

uint32_t nv_tegra_gr_bundle_state_limit(const NvTegraGrChip& chip) { return min_u32(chip.bundle_min_gpm_fifo_depth, chip.bundle_bytes / 0x20); }

}  // namespace hardware::nv_tegra
