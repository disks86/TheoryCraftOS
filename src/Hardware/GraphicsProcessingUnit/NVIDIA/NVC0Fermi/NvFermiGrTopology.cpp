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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr uint32_t kGrTopology = 0x409604;      // bits 4:0 GPC count, bits 20:16 ROP count (5.6)
constexpr uint32_t kGpcTpcCount = 0x2608;       // GPC_UNIT: bits 4:0 TPC count
constexpr uint32_t kGpcPpcTpcMask = 0x0c30;     // GPC_UNIT + m * 4: TPC mask of PPC m (GF117)

// The address scheme's limits (5.6), used to bound the SM-to-GPC table.
constexpr uint32_t kSchemeMaxGpcs = 32;
constexpr uint32_t kSchemeMaxTpcsPerGpc = 8;

// The explicit row offsets of 11.4, indexed by the TPC total; 0 = no entry (use the prime rule).
constexpr uint8_t kRowOffsets[16] = {0, 1, 1, 2, 0, 1, 0, 1, 0, 0, 6, 7, 0, 2, 5, 6};
constexpr uint8_t kOddPrimes[] = {3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61};

bool is_gf117(const NvFermiChip& chip) { return chip.gr == NvFermiGr::Gf117; }

void compute_tile_map(NvFermiGrTopology& t) {
  for (uint8_t& tile : t.tile) tile = kNvfUnusedTile;
  // 1. GPC indices sorted by TPC count, descending; a bubble sort that swaps only on a strict "less" keeps equal counts in order.
  uint8_t map[kNvfMaxGpcs] = {};
  for (uint8_t g = 0; g < t.gpc_nr; ++g) map[g] = g;
  for (uint8_t pass = 0; pass + 1 < t.gpc_nr; ++pass) {
    for (uint8_t j = 0; j + 1 < t.gpc_nr - pass; ++j) {
      if (t.tpc_nr[map[j]] < t.tpc_nr[map[j + 1]]) {
        const uint8_t swap = map[j];
        map[j] = map[j + 1];
        map[j + 1] = swap;
      }
    }
  }
  // 2.-3. The error-diffusion terms (signed: err starts negative).
  const int32_t product = int32_t{t.gpc_nr} * t.tpc_max;
  const int32_t mul = (product & 1) != 0 ? 2 : 1;
  const int32_t denom = product * mul;
  int32_t frac[kNvfMaxGpcs] = {};
  int32_t run[kNvfMaxGpcs] = {};
  for (uint8_t i = 0; i < t.gpc_nr; ++i) {
    frac[i] = int32_t{t.tpc_nr[map[i]]} * t.gpc_nr * mul;
    const int32_t err = int32_t{i} * t.tpc_max * mul - denom / 2;
    run[i] = frac[i] + err;
  }
  // 4. Hand out the tiles. Each pass over the GPCs gives out at least one tile (the largest GPC's run reaches denom within tpc_max
  // passes), so tpc_total * kNvfMaxGpcs passes is a bound that a correct topology never meets.
  uint8_t assigned = 0;
  for (uint32_t pass = 0; assigned < t.tpc_total && pass < uint32_t{kNvfTiles} * kNvfMaxGpcs; ++pass) {
    for (uint8_t i = 0; i < t.gpc_nr && assigned < t.tpc_total; ++i) {
      if (2 * run[i] >= denom) {
        t.tile[assigned++] = map[i];
        run[i] += frac[i] - denom;
      } else {
        run[i] += frac[i];
      }
    }
  }
}

}  // namespace

uint8_t nvf_gr_row_offset(uint32_t tpc_total) {
  if (tpc_total == 0) [[unlikely]] return 0;
  if (tpc_total < 16 && kRowOffsets[tpc_total] != 0) return kRowOffsets[tpc_total];
  for (uint8_t prime : kOddPrimes) {
    if (tpc_total % prime != 0) return prime;
  }
  return 3;
}

bool nvf_gr_compute_layout(NvFermiGrTopology* topology) {
  NvFermiGrTopology& t = *topology;
  if (t.gpc_nr == 0 || t.gpc_nr > kNvfMaxGpcs) [[unlikely]] return false;
  uint8_t total = 0;
  uint8_t max = 0;
  for (uint8_t g = 0; g < t.gpc_nr; ++g) {
    if (t.tpc_nr[g] > kNvfMaxTpcsPerGpc) [[unlikely]] return false;
    total = static_cast<uint8_t>(total + t.tpc_nr[g]);
    max = t.tpc_nr[g] > max ? t.tpc_nr[g] : max;
  }
  if (total == 0) [[unlikely]] return false;
  for (uint8_t g = t.gpc_nr; g < kNvfMaxGpcs; ++g) t.tpc_nr[g] = 0;
  t.tpc_total = total;
  t.tpc_max = max;
  // SM numbering: TPC index outer, GPC inner (11.4).
  t.sm_count = 0;
  for (uint8_t tpc = 0; tpc < max; ++tpc) {
    for (uint8_t g = 0; g < t.gpc_nr; ++g) {
      if (tpc < t.tpc_nr[g]) t.sm[t.sm_count++] = NvFermiSm{g, tpc};
    }
  }
  t.row_offset = nvf_gr_row_offset(total);
  compute_tile_map(t);
  return true;
}

NvFermiStatus nvf_gr_read_topology(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiGrTopology* out) {
  const uint32_t topo = bar0.read32(kGrTopology);
  if (topo == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  NvFermiGrTopology t;
  t.gpc_nr = static_cast<uint8_t>(topo & 0x1fu);
  t.rop_nr = static_cast<uint8_t>((topo & 0x001f0000u) >> 16);
  if (t.gpc_nr == 0 || t.gpc_nr > chip.die.gpcs || t.gpc_nr > kNvfMaxGpcs) [[unlikely]] return NvFermiStatus::DeviceError;
  if (t.rop_nr == 0 || t.rop_nr > chip.die.rop_partitions) [[unlikely]] return NvFermiStatus::DeviceError;
  for (uint8_t g = 0; g < t.gpc_nr; ++g) {
    // nouveau takes the register unmasked; the document places the count in bits 4:0 (5.6), so the other bits are dropped.
    t.tpc_nr[g] = static_cast<uint8_t>(bar0.read32(nvf_gpc_unit(g, kGpcTpcCount)) & 0x1fu);
    if (t.tpc_nr[g] > chip.die.tpcs_per_gpc) [[unlikely]] return NvFermiStatus::DeviceError;
    if (is_gf117(chip)) t.ppc_tpc_mask[g] = static_cast<uint8_t>(bar0.read32(nvf_gpc_unit(g, kGpcPpcTpcMask)) & 0xffu);
  }
  if (!nvf_gr_compute_layout(&t)) [[unlikely]] return NvFermiStatus::DeviceError;
  *out = t;
  return NvFermiStatus::Ok;
}

NvFermiRopTileWords nvf_gr_rop_tile_words(const NvFermiGrTopology& t) {
  NvFermiRopTileWords w;
  for (uint32_t i = 0; i < kNvfTiles; ++i) w.data[i / 6] |= uint32_t{t.tile[i] & 7u} << ((i % 6) * 5);
  uint32_t ntpcv = t.tpc_total;
  uint32_t shift = 0;
  // tpc_total is 1..16, so the loop ends within four shifts.
  while (ntpcv != 0 && (ntpcv & 0x10u) == 0) {
    ntpcv <<= 1;
    ++shift;
  }
  if (ntpcv == 0) [[unlikely]] return w;
  w.data2[0] = ntpcv << 16 | shift << 21 | ((1u << 5) % ntpcv) << 24;
  for (uint32_t i = 1; i <= 6; ++i) w.data2[1] |= ((1u << (i + 5)) % ntpcv) << ((i - 1) * 5);
  return w;
}

uint8_t nvf_gr_alpha_target(uint8_t tpc_total, uint8_t entry) {
  if (entry >= kNvfAlphaBetaEntries) [[unlikely]] return 0;
  for (const tables::AlphaTargets& row : tables::kAlphaTargets) {
    if (row.tpc_total == tpc_total) return row.target[entry];
  }
  const uint32_t fallback = uint32_t{tpc_total} * entry / kNvfAlphaBetaEntries;
  return static_cast<uint8_t>(fallback > 1 ? fallback : 1);
}

NvFermiAlphaBeta nvf_gr_alpha_beta(const NvFermiGrTopology& t, uint8_t entry) {
  NvFermiAlphaBeta out;
  const uint8_t target = nvf_gr_alpha_target(t.tpc_total, entry);
  uint8_t abits[kNvfMaxGpcs] = {};
  uint8_t given = 0;
  // Round robin, one alpha TPC per GPC per pass, skipping full GPCs; stops early if every GPC is full (target above the total).
  while (given < target) {
    bool progress = false;
    for (uint8_t g = 0; g < t.gpc_nr && given < target; ++g) {
      if (abits[g] < t.tpc_nr[g]) {
        ++abits[g];
        ++given;
        progress = true;
      }
    }
    if (!progress) [[unlikely]] break;
  }
  for (uint8_t g = 0; g < t.gpc_nr; ++g) {
    out.alpha |= ((1u << abits[g]) - 1u) << (g * 8u);
    out.beta |= (((1u << (t.tpc_nr[g] - abits[g])) - 1u) << abits[g]) << (g * 8u);
  }
  return out;
}

NvFermiZcullWords nvf_gr_zcull_words(const NvFermiGrTopology& t) {
  NvFermiZcullWords w;
  if (t.tpc_total == 0) [[unlikely]] return w;
  w.magic = (0x800000u + t.tpc_total - 1u) / t.tpc_total;
  uint8_t bank[kNvfMaxGpcs] = {};
  for (uint32_t i = 0; i < t.tpc_total && i < kNvfTiles; ++i) {
    const uint8_t gpc = t.tile[i];
    if (gpc >= kNvfMaxGpcs) [[unlikely]] continue;
    w.bank[i / 8] |= uint32_t{bank[gpc]++} << ((i % 8) * 4);
  }
  return w;
}

NvFermiStatus nvf_gr_floor_sweep(const NvFermiChip& chip, const NvFermiGrTopology& t, driver::IRegisterSpace& bar0) {
  // The SM-to-GPC table needs the fuse counts first: check them before writing anything.
  const uint32_t gpcmax = bar0.read32(reg::kMaxGpcCount);
  const uint32_t tpc_per_gpc = bar0.read32(reg::kMaxTpcPerGpc);
  if (gpcmax == 0xffffffffu && tpc_per_gpc == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  if (gpcmax > kSchemeMaxGpcs || tpc_per_gpc > kSchemeMaxTpcsPerGpc) [[unlikely]] return NvFermiStatus::DeviceError;
  const uint32_t tpcmax = tpc_per_gpc * gpcmax;
  if (tpcmax < t.sm_count) [[unlikely]] return NvFermiStatus::DeviceError;

  // SM numbering.
  for (uint8_t s = 0; s < t.sm_count; ++s) {
    const uint32_t g = t.sm[s].gpc;
    const uint32_t tpc = t.sm[s].tpc;
    bar0.write32(nvf_tpc_unit(g, tpc, 0x698), s);
    bar0.write32(nvf_tpc_unit(g, tpc, 0x4e8), s);
    bar0.write32(nvf_gpc_unit(g, 0x0c10 + tpc * 4), s);
    bar0.write32(nvf_tpc_unit(g, tpc, 0x088), s);
  }
  for (uint8_t g = 0; g < t.gpc_nr; ++g) {
    bar0.write32(nvf_gpc_unit(g, 0x0c08), t.tpc_nr[g]);
    bar0.write32(nvf_gpc_unit(g, 0x0c8c), t.tpc_nr[g]);
  }
  // TPCs per GPC: 4-bit fields, eight GPCs per word.
  for (uint32_t i = 0; i < 4; ++i) {
    uint32_t word = 0;
    for (uint32_t g = i * 8; g < i * 8 + 8 && g < t.gpc_nr; ++g) word |= uint32_t{t.tpc_nr[g]} << ((g % 8) * 4);
    bar0.write32(0x405870 + i * 4, word);
    bar0.write32(0x406028 + i * 4, word);
  }
  // SM-to-GPC table: byte j of word i = GPC of SM 4i + j, 0x1f for an SM that does not exist.
  for (uint32_t i = 0; i < (tpcmax + 3) / 4; ++i) {
    uint32_t word = 0;
    for (uint32_t j = 0; j < 4; ++j) {
      const uint32_t s = i * 4 + j;
      const uint32_t gpc = s < t.sm_count ? t.sm[s].gpc : 0x1fu;
      word |= gpc << (j * 8);
    }
    bar0.write32(0x4060a8 + i * 4, word);
  }
  // ROP/tile mapping.
  const NvFermiRopTileWords rt = nvf_gr_rop_tile_words(t);
  const uint32_t head = uint32_t{t.tpc_total} << 8 | t.row_offset;
  const bool gf117 = is_gf117(chip);
  bar0.write32(0x418bb8, head);
  for (uint32_t i = 0; i < 6; ++i) bar0.write32(0x418b08 + i * 4, rt.data[i]);
  bar0.write32(gf117 ? 0x41bfd0u : 0x419bd0u, head | rt.data2[0]);
  bar0.write32(gf117 ? 0x41bfe4u : 0x419be4u, rt.data2[1]);
  for (uint32_t i = 0; i < 6; ++i) bar0.write32((gf117 ? 0x41bf00u : 0x419b00u) + i * 4, rt.data[i]);
  bar0.write32(0x4078bc, head);
  for (uint32_t i = 0; i < 6; ++i) bar0.write32(0x40780c + i * 4, rt.data[i]);
  // Alpha/beta tables.
  for (uint8_t i = 0; i < kNvfAlphaBetaEntries; ++i) {
    const NvFermiAlphaBeta ab = nvf_gr_alpha_beta(t, i);
    bar0.write32(0x406800 + uint32_t{i} * 0x20, ab.alpha);
    bar0.write32(0x406c00 + uint32_t{i} * 0x20, ab.beta);
  }
  // L2 eviction (keyed on the PRIVRING ROP count register).
  if (bar0.read32(reg::kPrivringRopCount) == 1) bar0.update32(0x17e91c, 0x001f0000u, 0x00090000u);
  // GF117 distribution skip table.
  if (gf117) {
    for (uint32_t i = 0; i < 8; ++i) bar0.write32(0x4064d0 + i * 4, 0);
  }
  return NvFermiStatus::Ok;
}

void nvf_gr_write_zcull(const NvFermiChip& chip, const NvFermiGrTopology& t, driver::IRegisterSpace& bar0) {
  const NvFermiZcullWords z = nvf_gr_zcull_words(t);
  // Groups of 8 tiles up to align(tpc_total, 32): four words for every Fermi total (at most 16).
  for (uint32_t k = 0; k < 4; ++k) bar0.write32(nvf_gpc_bcast(0x0980 + k * 4), z.bank[k]);
  for (uint8_t g = 0; g < t.gpc_nr; ++g) {
    bar0.write32(nvf_gpc_unit(g, 0x0914), uint32_t{t.row_offset} << 8 | t.tpc_nr[g]);
    bar0.write32(nvf_gpc_unit(g, 0x0910), 0x00040000u | t.tpc_total);
    bar0.write32(nvf_gpc_unit(g, 0x0918), z.magic);
  }
  bar0.write32(nvf_gpc_bcast(is_gf117(chip) ? 0x3fd4u : 0x1bd4u), z.magic);
}

}  // namespace hardware::nv_fermi
