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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGr.hpp"

namespace hardware::nv_turing {

namespace {

using S = NvTuringGrStatus;
using Topo = NvTuringGrTopology;

constexpr uint32_t kAllOnes = 0xffffffffu;

// Registers named by 7.3, 5.5 and MaxwellPascal 7.8, 7.9, 11.4, 11.5.
constexpr uint32_t kGpcCount = 0x409604;
constexpr uint32_t kLtcEnum = 0x12006c;
constexpr uint32_t kGpcTpcCount = 0x2608;       // GPC unit
constexpr uint32_t kGpcPpcMask = 0x0c30;        // GPC unit, + 4 p
constexpr uint32_t kGpcPesMask = 0x0c50;        // GPC unit
constexpr uint32_t kMmuCtrl = 0x100c80, kMmuDebugCtrl = 0x100cc4, kMmuDebugWr = 0x100cc8, kMmuDebugRd = 0x100ccc;
constexpr uint32_t kActiveLtcs = 0x100800, kLtcConfig = 0x100804;
constexpr uint32_t kGrFifo = 0x400500;
constexpr uint32_t kGrStatusRefresh = 0x400700, kGrBusy = 0x40060c;
constexpr uint32_t kLtcZbcIndex = 0x17e338, kLtcZbcColor = 0x17e33c, kLtcZbcDepth = 0x17e34c, kLtcZbcStencil = 0x17e204;
constexpr uint32_t kGrZbcColor0 = 0x418010, kGrZbcColor1 = 0x41804c, kGrZbcColor2 = 0x418088, kGrZbcColor3 = 0x4180c4;
constexpr uint32_t kGrZbcColorFormat = 0x418100, kGrZbcDepth = 0x418110, kGrZbcDepthFormat = 0x41814c;
constexpr uint32_t kGrZbcStencil = 0x41815c, kGrZbcStencilFormat = 0x418198;
constexpr uint32_t kGa102ZbcColorIndex = 0x41bcb4, kGa102ZbcColorWord = 0x41bcec;
constexpr uint32_t kAfterZbc = 0x4188a4;

bool dead(uint32_t value) { return value == kAllOnes; }

uint32_t popcount8(uint32_t value) { return static_cast<uint32_t>(__builtin_popcount(value & 0xffu)); }

// A topology handed in by a caller is checked against the arrays and the chip before anything is written, so that init_fs, ZCULL and
// the GR sequence can index with its counts and never stop half-way: the counts fit the arrays and the chip's maxima, the PPC masks
// name only TPCs their GPC has and agree with their counts, and the SM list is one entry per TPC, each a TPC that exists.
bool topology_ok(const NvTuringChip& chip, const Topo& topo) {
  if (topo.gpc_nr == 0 || topo.gpc_nr > chip.max_gpcs || topo.gpc_nr > Topo::kMaxGpcs || topo.ppc_nr > Topo::kMaxPpcs) [[unlikely]] {
    return false;
  }
  if (topo.tpc_total == 0 || topo.tpc_total > Topo::kMaxSms || topo.sm_nr != topo.tpc_total || topo.rop_nr > Topo::kMaxRops) [[unlikely]] {
    return false;
  }
  uint32_t total = 0;
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) {
    const uint32_t tpcs = topo.tpc_nr[g];
    if (tpcs > chip.max_tpcs_per_gpc || tpcs > Topo::kMaxTpcsPerGpc) [[unlikely]] return false;
    total += tpcs;
    for (uint32_t p = 0; p < topo.ppc_nr; ++p) {
      const uint32_t mask = topo.ppc_tpc_mask[g][p];
      if ((mask >> tpcs) != 0 || popcount8(mask) != topo.ppc_tpc_nr[g][p]) [[unlikely]] return false;
    }
  }
  if (total != topo.tpc_total) [[unlikely]] return false;
  for (uint32_t s = 0; s < topo.sm_nr; ++s) {
    if (topo.sm_gpc[s] >= topo.gpc_nr || topo.sm_tpc[s] >= topo.tpc_nr[topo.sm_gpc[s]]) [[unlikely]] return false;
  }
  return true;
}

// The ZBC entry checks: index 1..15, format in 7 bits.
bool zbc_index_ok(uint32_t index, uint8_t format) { return index - 1u < NvTuringZbcTable::kEntries - 1u && format <= 0x7f; }

// LTC table index: bits 3:0 on Turing, 4:0 from GA102 (5.5).
void ltc_select(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t index) {
  const uint32_t mask = chip.ga102_or_later() ? 0x1fu : 0x0fu;
  bar0.update32(kLtcZbcIndex, mask, index);
}

// The 7-bit format field of entry z in a table of fields four to a word.
void write_format(driver::IRegisterSpace& bar0, uint32_t base, uint32_t z, uint8_t format) {
  const uint32_t shift = (z % 4u) * 7u;
  bar0.update32(base + 4u * (z / 4u), 0x7fu << shift, uint32_t{format} << shift);
}

// Row offsets of 7.8 step 4 by tpc_total; 0: not in the table.
uint8_t row_offset_by_count(uint32_t tpc_total) {
  switch (tpc_total) {
    case 15: return 6;
    case 14: return 5;
    case 13: return 2;
    case 11: return 7;
    case 10: return 6;
    case 7: case 5: return 1;
    case 3: return 2;
    case 2: case 1: return 1;
    default: return 0;
  }
}

constexpr uint8_t kRowPrimes[] = {3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61};

}  // namespace

const char* nv_turing_gr_status_name(NvTuringGrStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Unsupported: return "not on this chip";
    case S::Dead: return "device does not answer";
    case S::BadTopology: return "GPC/TPC registers out of range";
    case S::BadArgument: return "bad argument";
    case S::Timeout: return "graphics engine not idle";
    case S::Firmware: return "FECS refused or did not answer";
    case S::BadImage: return "context image without its magic";
  }
  return "?";
}

bool nv_turing_gr_tile_map(NvTuringGrTopology* topo) {
  const uint32_t gpc_nr = topo->gpc_nr, tpc_total = topo->tpc_total, tpc_max = topo->tpc_max;
  if (gpc_nr == 0 || gpc_nr > Topo::kMaxGpcs || tpc_total == 0 || tpc_total > Topo::kMaxTiles || tpc_max == 0) [[unlikely]] return false;
  for (uint8_t& tile : topo->tile) tile = 0;

  // GM200 and later: the three fixed maps.
  struct Fixed {
    uint8_t gpcs, tpcs, row_offset;
    uint8_t tiles[24];
  };
  static constexpr Fixed kFixed[] = {
      {2, 8, 1, {0, 1, 1, 0, 0, 1, 1, 0}},
      {4, 16, 4, {0, 1, 2, 3, 2, 3, 0, 1, 3, 0, 1, 2, 1, 2, 3, 0}},
      {6, 24, 5, {0, 1, 2, 3, 4, 5, 3, 4, 5, 0, 1, 2, 0, 1, 2, 3, 4, 5, 3, 4, 5, 0, 1, 2}},
  };
  for (const Fixed& fixed : kFixed) {
    if (fixed.gpcs != gpc_nr || fixed.tpcs != tpc_total) continue;
    for (uint32_t i = 0; i < tpc_total; ++i) topo->tile[i] = fixed.tiles[i];
    topo->screen_tile_row_offset = fixed.row_offset;
    return true;
  }

  uint8_t row = row_offset_by_count(tpc_total);
  if (row == 0) {
    row = 3;
    for (const uint8_t prime : kRowPrimes) {
      if (tpc_total % prime != 0) {
        row = prime;
        break;
      }
    }
  }
  topo->screen_tile_row_offset = row;

  // GPCs sorted by TPC count, largest first (stable bubble sort).
  uint8_t map[Topo::kMaxGpcs];
  for (uint32_t g = 0; g < gpc_nr; ++g) map[g] = static_cast<uint8_t>(g);
  for (uint32_t pass = 0; pass + 1 < gpc_nr; ++pass) {
    for (uint32_t i = 0; i + 1 < gpc_nr - pass; ++i) {
      if (topo->tpc_nr[map[i]] < topo->tpc_nr[map[i + 1]]) {
        const uint8_t t = map[i];
        map[i] = map[i + 1];
        map[i + 1] = t;
      }
    }
  }
  const int64_t mul = ((gpc_nr * tpc_max) & 1u) ? 2 : 1;
  const int64_t denom = int64_t{gpc_nr} * tpc_max * mul;
  int64_t frac[Topo::kMaxGpcs], err[Topo::kMaxGpcs];
  for (uint32_t i = 0; i < gpc_nr; ++i) {
    frac[i] = int64_t{topo->tpc_nr[map[i]]} * gpc_nr * mul;
    err[i] = frac[i] + int64_t{i} * tpc_max * mul - denom / 2;
  }
  // Error diffusion: each pass over the GPCs adds frac[i] in total to every error term, so a GPC with TPCs reaches the threshold at
  // least once every denom / frac passes. The cap only guards against counts that contradict each other.
  uint32_t assigned = 0;
  for (uint32_t round = 0; assigned < tpc_total; ++round) {
    if (round > tpc_total * Topo::kMaxTpcsPerGpc * 4u) [[unlikely]] return false;
    for (uint32_t i = 0; i < gpc_nr && assigned < tpc_total; ++i) {
      if (2 * err[i] >= denom) {
        topo->tile[assigned++] = map[i];
        err[i] += frac[i] - denom;
      } else {
        err[i] += frac[i];
      }
    }
  }
  return true;
}

NvTuringGrStatus nv_turing_gr_read_topology(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringGrTopology* out) {
  if (chip.gsp_only() || !chip.graphics || chip.max_gpcs == 0) [[unlikely]] return S::Unsupported;
  *out = NvTuringGrTopology{};
  const uint32_t gpcs = bar0.read32(kGpcCount);
  if (dead(gpcs)) [[unlikely]] return S::Dead;
  out->gpc_nr = static_cast<uint8_t>(gpcs & 0x1f);
  if (out->gpc_nr == 0 || out->gpc_nr > chip.max_gpcs || out->gpc_nr > Topo::kMaxGpcs) [[unlikely]] return S::BadTopology;
  const uint32_t rops = bar0.read32(kLtcEnum);
  if (dead(rops)) [[unlikely]] return S::Dead;
  if (rops == 0 || rops > Topo::kMaxRops) [[unlikely]] return S::BadTopology;
  out->rop_nr = static_cast<uint8_t>(rops);

  out->ppc_nr = chip.max_ppcs_per_gpc;
  if (out->ppc_nr == 0 || out->ppc_nr > Topo::kMaxPpcs) [[unlikely]] return S::BadTopology;
  out->ppc_tpc_min = 0xff;
  uint32_t total = 0;
  for (uint32_t g = 0; g < out->gpc_nr; ++g) {
    const uint32_t tpcs = bar0.read32(nv_turing_gpc_unit(g, kGpcTpcCount));
    if (dead(tpcs)) [[unlikely]] return S::Dead;
    if (tpcs > chip.max_tpcs_per_gpc || tpcs > Topo::kMaxTpcsPerGpc) [[unlikely]] return S::BadTopology;
    out->tpc_nr[g] = static_cast<uint8_t>(tpcs);
    out->tpc_max = out->tpc_nr[g] > out->tpc_max ? out->tpc_nr[g] : out->tpc_max;
    total += tpcs;
    uint32_t covered = 0;
    for (uint32_t p = 0; p < out->ppc_nr; ++p) {
      const uint32_t mask = bar0.read32(nv_turing_gpc_unit(g, kGpcPpcMask + 4 * p));
      if (dead(mask)) [[unlikely]] return S::Dead;
      // A PPC may only name TPCs the GPC has, and no TPC belongs to two PPCs.
      if ((mask >> tpcs) != 0 || (mask & covered) != 0) [[unlikely]] return S::BadTopology;
      covered |= mask;
      out->ppc_tpc_mask[g][p] = static_cast<uint8_t>(mask);
      out->ppc_tpc_nr[g][p] = static_cast<uint8_t>(popcount8(mask));
      if (mask == 0) continue;
      const uint8_t n = out->ppc_tpc_nr[g][p];
      out->ppc_tpc_min = n < out->ppc_tpc_min ? n : out->ppc_tpc_min;
      out->ppc_tpc_max = n > out->ppc_tpc_max ? n : out->ppc_tpc_max;
    }
    if (popcount8(covered) != tpcs) [[unlikely]] return S::BadTopology;
  }
  if (total == 0 || total > Topo::kMaxSms) [[unlikely]] return S::BadTopology;
  out->tpc_total = static_cast<uint8_t>(total);
  if (out->ppc_tpc_min == 0xff) [[unlikely]] return S::BadTopology;

  // 7.8 step 3: TPC-major.
  for (uint32_t t = 0; t < out->tpc_max; ++t) {
    for (uint32_t g = 0; g < out->gpc_nr; ++g) {
      if (t >= out->tpc_nr[g]) continue;
      out->sm_gpc[out->sm_nr] = static_cast<uint8_t>(g);
      out->sm_tpc[out->sm_nr] = static_cast<uint8_t>(t);
      ++out->sm_nr;
    }
  }
  if (!nv_turing_gr_tile_map(out)) [[unlikely]] return S::BadTopology;
  return S::Ok;
}

// ---- ZBC ----

NvTuringZbcTable nv_turing_zbc_defaults() {
  NvTuringZbcTable table;
  constexpr uint32_t kOne = 0x3f800000u;   // 1.0f
  table.color[1].format = 0x01;            // ZERO
  table.color[2].format = 0x02;            // UNORM_ONE
  table.color[3].format = 0x04;            // RF32_GF32_BF32_AF32, 0.0
  table.color[4].format = 0x04;            // the same, 1.0
  for (uint32_t w = 0; w < 4; ++w) {
    table.color[2].ds[w] = kOne;
    table.color[2].l2[w] = kAllOnes;
    table.color[4].ds[w] = kOne;
    table.color[4].l2[w] = kOne;
  }
  table.depth[1] = {0x01, 0, 0};          // FP32 0.0
  table.depth[2] = {0x01, kOne, kOne};    // FP32 1.0
  return table;
}

NvTuringGrStatus nv_turing_zbc_write_color(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t index, const NvTuringZbcColor& entry) {
  if (chip.gsp_only() || !chip.graphics) [[unlikely]] return S::Unsupported;
  if (!zbc_index_ok(index, entry.format)) [[unlikely]] return S::BadArgument;
  const bool used = entry.format != 0;
  ltc_select(chip, bar0, index);
  for (uint32_t w = 0; w < 4; ++w) bar0.write32(kLtcZbcColor + 4 * w, used ? entry.l2[w] : 0u);
  const uint32_t z = index - 1;
  if (chip.ga102_or_later()) {
    // 7.3: the entry in 0x41bcb4 bits 4:0, then the four L2-format words (zero for an unused entry).
    bar0.update32(kGa102ZbcColorIndex, 0x1f, index);
    for (uint32_t w = 0; w < 4; ++w) bar0.write32(kGa102ZbcColorWord + 4 * w, used ? entry.l2[w] : 0u);
    return S::Ok;
  }
  if (used) {
    bar0.write32(kGrZbcColor0 + 4 * z, entry.ds[0]);
    bar0.write32(kGrZbcColor1 + 4 * z, entry.ds[1]);
    bar0.write32(kGrZbcColor2 + 4 * z, entry.ds[2]);
    bar0.write32(kGrZbcColor3 + 4 * z, entry.ds[3]);
  }
  write_format(bar0, kGrZbcColorFormat, z, entry.format);
  return S::Ok;
}

NvTuringGrStatus nv_turing_zbc_write_depth(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t index, const NvTuringZbcValue& entry) {
  if (chip.gsp_only() || !chip.graphics) [[unlikely]] return S::Unsupported;
  if (!zbc_index_ok(index, entry.format)) [[unlikely]] return S::BadArgument;
  const bool used = entry.format != 0;
  ltc_select(chip, bar0, index);
  bar0.write32(kLtcZbcDepth, used ? entry.l2 : 0u);
  const uint32_t z = index - 1;
  if (used) bar0.write32(kGrZbcDepth + 4 * z, entry.ds);
  write_format(bar0, kGrZbcDepthFormat, z, entry.format);
  return S::Ok;
}

NvTuringGrStatus nv_turing_zbc_write_stencil(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t index, const NvTuringZbcValue& entry) {
  if (chip.gsp_only() || !chip.graphics) [[unlikely]] return S::Unsupported;
  if (!zbc_index_ok(index, entry.format)) [[unlikely]] return S::BadArgument;
  const bool used = entry.format != 0;
  ltc_select(chip, bar0, index);
  bar0.write32(kLtcZbcStencil, used ? entry.l2 : 0u);
  const uint32_t z = index - 1;
  if (used) bar0.write32(kGrZbcStencil + 4 * z, entry.ds);
  write_format(bar0, kGrZbcStencilFormat, z, entry.format);
  return S::Ok;
}

NvTuringGrStatus nv_turing_zbc_load(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const NvTuringZbcTable& table) {
  if (chip.gsp_only() || !chip.graphics) [[unlikely]] return S::Unsupported;
  // Check every entry first, so a bad one leaves the GPU untouched.
  for (uint32_t i = 1; i < NvTuringZbcTable::kEntries; ++i) {
    if (table.color[i].format > 0x7f || table.depth[i].format > 0x7f || table.stencil[i].format > 0x7f) [[unlikely]] return S::BadArgument;
  }
  for (uint32_t i = 1; i < NvTuringZbcTable::kEntries; ++i) {
    if (const S s = nv_turing_zbc_write_color(chip, bar0, i, table.color[i]); s != S::Ok) [[unlikely]] return s;
  }
  for (uint32_t i = 1; i < NvTuringZbcTable::kEntries; ++i) {
    if (const S s = nv_turing_zbc_write_depth(chip, bar0, i, table.depth[i]); s != S::Ok) [[unlikely]] return s;
  }
  for (uint32_t i = 1; i < NvTuringZbcTable::kEntries; ++i) {
    if (const S s = nv_turing_zbc_write_stencil(chip, bar0, i, table.stencil[i]); s != S::Ok) [[unlikely]] return s;
  }
  bar0.update32(kAfterZbc, 0x03000000u, 0x03000000u);
  return S::Ok;
}

// ---- init ----

NvTuringGrStatus nv_turing_gr_wait_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t engine_status) {
  const uint64_t start = time.now_us();
  for (;;) {
    const uint32_t refresh = bar0.read32(kGrStatusRefresh);
    const uint32_t busy = bar0.read32(kGrBusy);
    const uint32_t status = engine_status != 0 ? bar0.read32(engine_status) : 0u;
    if (dead(refresh) && dead(busy)) [[unlikely]] return S::Dead;
    if ((busy & 1u) == 0 && (status & 0x8000u) == 0) return S::Ok;
    if (time.now_us() - start >= kNvTuringGrIdleTimeoutUs) [[unlikely]] return S::Timeout;
    time.delay_us(10);
  }
}

NvTuringGrStatus nv_turing_gr_init_fs(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const NvTuringGrTopology& topo) {
  if (chip.gsp_only() || !chip.graphics || chip.max_gpcs == 0) [[unlikely]] return S::Unsupported;
  if (!topology_ok(chip, topo)) [[unlikely]] return S::BadTopology;
  // Step 1: SM ID config as Pascal.
  uint32_t dist[Topo::kMaxSms / 4] = {};
  uint32_t gpcs[16] = {};
  for (uint32_t s = 0; s < topo.sm_nr; ++s) {
    const uint32_t g = topo.sm_gpc[s], t = topo.sm_tpc[s];
    dist[s / 4] |= ((g << 4) | t) << ((s % 4) * 8);
    const uint32_t slot = g + uint32_t{chip.max_gpcs} * (t / 4);
    if (slot >= 16) [[unlikely]] return S::BadTopology;
    gpcs[slot] |= s << ((t % 4) * 8);
  }
  const uint32_t dist_words = (uint32_t{topo.tpc_total} + 3) / 4;
  for (uint32_t i = 0; i < dist_words; ++i) bar0.write32(0x405b60 + 4 * i, dist[i]);
  for (uint32_t i = 0; i < 16; ++i) bar0.write32(0x405ba0 + 4 * i, gpcs[i]);
  // Step 2.
  bar0.write32(0x405b00, (uint32_t{topo.tpc_total} << 8) | topo.gpc_nr);
  // Step 3: the PES-aware TPC number.
  for (uint32_t s = 0; s < topo.sm_nr; ++s) {
    const uint32_t g = topo.sm_gpc[s], t = topo.sm_tpc[s];
    uint32_t before = 0;
    bool found = false;
    for (uint32_t p = 0; p < topo.ppc_nr; ++p) {
      const uint32_t mask = topo.ppc_tpc_mask[g][p];
      if (mask & (1u << t)) {
        before += popcount8(mask & ((1u << t) - 1u));
        found = true;
        break;
      }
      before += topo.ppc_tpc_nr[g][p];
    }
    if (!found) [[unlikely]] return S::BadTopology;
    bar0.write32(nv_turing_gpc_unit(g, 0x0c10 + 4 * before), s);
  }
  // Step 4: the distribution skip table.
  uint32_t skip[8] = {};
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) {
    for (uint32_t p = 0; p < topo.ppc_nr; ++p) {
      const uint32_t original = topo.ppc_tpc_mask[g][p];
      uint32_t mask = original;
      uint32_t n = topo.ppc_tpc_nr[g][p];
      while (n > topo.ppc_tpc_min && mask != 0) {
        mask &= mask - 1;   // drop the lowest set bit
        --n;
      }
      skip[g / 4] |= ((mask ^ original) & 0xffu) << ((g % 4) * 8);
    }
  }
  for (uint32_t i = 0; i < 8; ++i) bar0.write32(0x4064d0 + 4 * i, skip[i]);
  // Step 5: TPCs per GPC, eight 4-bit fields per word.
  uint32_t counts[4] = {};
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) counts[g / 8] |= (uint32_t{topo.tpc_nr[g]} & 0xfu) << ((g % 8) * 4);
  for (uint32_t i = 0; i < 4; ++i) {
    bar0.write32(0x406028 + 4 * i, counts[i]);
    bar0.write32(0x405870 + 4 * i, counts[i]);
  }
  return S::Ok;
}

NvTuringGrStatus nv_turing_gr_init_zcull(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const NvTuringGrTopology& topo) {
  if (chip.gsp_only() || !chip.graphics || chip.max_gpcs == 0) [[unlikely]] return S::Unsupported;
  if (!topology_ok(chip, topo)) [[unlikely]] return S::BadTopology;
  const uint32_t tile_nr = uint32_t{chip.max_gpcs} * chip.max_tpcs_per_gpc;
  if (tile_nr == 0 || tile_nr > Topo::kMaxTiles) [[unlikely]] return S::BadTopology;
  uint8_t bank[Topo::kMaxGpcs] = {};
  for (uint32_t i = 0; i < tile_nr; i += 8) {
    uint32_t word = 0;
    for (uint32_t j = i; j < i + 8; ++j) {
      const uint32_t gpc = j < Topo::kMaxTiles ? topo.tile[j] : 0u;
      if (gpc >= Topo::kMaxGpcs) [[unlikely]] return S::BadTopology;
      word |= (uint32_t{bank[gpc]} & 0xfu) << ((j - i) * 4);
      ++bank[gpc];
    }
    bar0.write32(nv_turing_gpc_bcast(0x0980 + (i / 8) * 4), word);
  }
  const uint32_t per_tpc = (0x00800000u + topo.tpc_total - 1) / topo.tpc_total;
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) {
    bar0.write32(nv_turing_gpc_unit(g, 0x0914), (uint32_t{topo.screen_tile_row_offset} << 8) | topo.tpc_nr[g]);
    bar0.write32(nv_turing_gpc_unit(g, 0x0910), 0x00040000u | topo.tpc_total);
    bar0.write32(nv_turing_gpc_unit(g, 0x0918), per_tpc);
  }
  bar0.write32(nv_turing_gpc_bcast(0x3fd4), per_tpc);
  return S::Ok;
}

NvTuringGrStatus nv_turing_gr_init(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvTuringGrInit& init) {
  if (chip.gsp_only() || !chip.graphics || chip.max_gpcs == 0) [[unlikely]] return S::Unsupported;
  if (init.firmware == nullptr || !init.firmware->loaded() || init.topology == nullptr || init.zbc == nullptr) [[unlikely]] {
    return S::BadArgument;
  }
  const NvTuringGrTopology& topo = *init.topology;
  if (!topology_ok(chip, topo)) [[unlikely]] return S::BadTopology;
  const bool ga = chip.ga102_or_later();

  // Step 2: stop FIFO access.
  bar0.update32(kGrFifo, 0x00010001u, 0);
  // Step 3: GPC MMU (7.3: mask 0xf8001fff; GA102 does not write 0x418890).
  const uint32_t mmu_ctrl = bar0.read32(kMmuCtrl);
  if (dead(mmu_ctrl)) [[unlikely]] return S::Dead;
  bar0.write32(0x418880, mmu_ctrl & 0xf8001fffu);
  if (!ga) bar0.write32(0x418890, 0);
  bar0.write32(0x418894, 0);
  bar0.write32(0x4188b4, bar0.read32(kMmuDebugWr));
  bar0.write32(0x4188b8, bar0.read32(kMmuDebugRd));
  bar0.write32(0x4188b0, bar0.read32(kMmuDebugCtrl));
  // Step 4: sw_nonctx, or NET_img.bin regions 48 to 51 in that order.
  for (uint32_t list = 0; list < init.firmware->nonctx_count(); ++list) {
    const NvTuringRegisterList& registers = init.firmware->nonctx(list);
    for (uint32_t i = 0; i < registers.count(); ++i) {
      const NvTuringListEntry entry = registers.at(i);
      bar0.write32(entry.address, static_cast<uint32_t>(entry.value));
    }
  }
  // Step 5.
  if (const S s = nv_turing_gr_wait_idle(bar0, time, init.engine_status); s != S::Ok) [[unlikely]] return s;
  // Step 7: PE is the stream master.
  bar0.update32(nv_turing_gpc_unit(0, 0x3018), 1, 1);
  // Step 8.
  if (const S s = nv_turing_gr_init_zcull(chip, bar0, topo); s != S::Ok) [[unlikely]] return s;
  // Step 9: active LTCs.
  bar0.write32(nv_turing_gpc_bcast(0x08ac), bar0.read32(kActiveLtcs));
  bar0.write32(nv_turing_gpc_bcast(0x033c), bar0.read32(kLtcConfig));
  // Step 10: active FBPs (Turing only).
  if (!ga) {
    const uint32_t fbps = bar0.read32(kLtcEnum) & 0xfu;
    bar0.update32(0x408850, 0xf, fbps);
    bar0.update32(0x408958, 0xf, fbps);
  }
  // Step 12: SWDX PES mask, then floorsweeping.
  uint32_t pes = 0;
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) pes |= (bar0.read32(nv_turing_gpc_unit(g, kGpcPesMask)) & 0xfu) << (4 * g);
  bar0.write32(0x4181d0, pes);
  if (const S s = nv_turing_gr_init_fs(chip, bar0, topo); s != S::Ok) [[unlikely]] return s;
  // Step 13.
  bar0.write32(kGrFifo, 0x00010001u);
  bar0.write32(0x400100, kAllOnes);
  bar0.write32(0x40013c, kAllOnes);
  bar0.write32(0x400124, 0x00000002u);
  // Step 14: FECS exceptions; GA102 0x40a790.
  bar0.write32(0x409c24, 0x006e0003u);
  if (ga) bar0.write32(0x40a790, 0xc0000000u);
  // Step 15.
  bar0.write32(0x405848, 0xc0000000u);
  bar0.update32(0x40584c, 1, 1);
  // Step 16.
  bar0.write32(0x404000, 0xc0000000u);
  bar0.write32(0x404600, 0xc0000000u);
  bar0.write32(0x408030, 0xc0000000u);
  bar0.write32(0x406018, 0xc0000000u);
  bar0.write32(0x404490, 0xc0000000u);
  bar0.write32(0x407020, 0x40000000u);
  bar0.write32(0x405840, 0xc0000000u);
  bar0.write32(0x405844, 0x00ffffffu);
  bar0.update32(0x419cc0, 0x8, 0x8);
  // Step 18: present PPCs.
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) {
    for (uint32_t p = 0; p < topo.ppc_nr; ++p) {
      if (topo.ppc_tpc_mask[g][p] != 0) bar0.write32(nv_turing_ppc_unit(g, p, 0x038), 0xc0000000u);
    }
  }
  // Step 19: GPC and TPC exceptions, with the 7.3 per-TPC row (0x430 = 0x403f0000, and per SM 0x610 = 1 and 0x72c + 0x80 s = 4).
  for (uint32_t g = 0; g < topo.gpc_nr; ++g) {
    bar0.write32(nv_turing_gpc_unit(g, 0x0420), 0xc0000000u);
    bar0.write32(nv_turing_gpc_unit(g, 0x0900), 0xc0000000u);
    bar0.write32(nv_turing_gpc_unit(g, 0x1028), 0xc0000000u);
    bar0.write32(nv_turing_gpc_unit(g, 0x0824), 0xc0000000u);
    for (uint32_t t = 0; t < topo.tpc_nr[g]; ++t) {
      bar0.write32(nv_turing_tpc_unit(g, t, 0x508), kAllOnes);
      bar0.write32(nv_turing_tpc_unit(g, t, 0x50c), kAllOnes);
      bar0.write32(nv_turing_tpc_unit(g, t, 0x224), 0xc0000000u);
      bar0.write32(nv_turing_tpc_unit(g, t, 0x084), 0xc0000000u);
      bar0.write32(nv_turing_tpc_unit(g, t, 0x430), 0x403f0000u);
      bar0.write32(nv_turing_tpc_unit(g, t, 0x644), 0x00dffffeu);
      bar0.write32(nv_turing_tpc_unit(g, t, 0x64c), 0x00000105u);
      for (uint32_t sm = 0; sm < 2; ++sm) {
        bar0.write32(nv_turing_tpc_unit(g, t, 0x610), 1);
        bar0.write32(nv_turing_tpc_unit(g, t, 0x72c + 0x80 * sm), 4);
      }
    }
    bar0.write32(nv_turing_gpc_unit(g, 0x2c90), kAllOnes);
    bar0.write32(nv_turing_gpc_unit(g, 0x2c94), kAllOnes);
  }
  // Step 20: ROP exceptions.
  if (ga) {
    bar0.write32(0x41bcbc, 0x40000000u);
    bar0.write32(0x41bc38, 0x40000000u);
    bar0.write32(0x41ac94, bar0.read32(0x502c94));
  } else {
    for (uint32_t u = 0; u < topo.rop_nr; ++u) {
      bar0.write32(nv_turing_rop_unit(u, 0x144), 0x40000000u);
      bar0.write32(nv_turing_rop_unit(u, 0x070), 0x40000000u);
      bar0.write32(nv_turing_rop_unit(u, 0x204), kAllOnes);
      bar0.write32(nv_turing_rop_unit(u, 0x208), kAllOnes);
    }
  }
  // Step 21 (exception2, 0x40011c and 0x400134, only on Turing).
  bar0.write32(0x400108, kAllOnes);
  bar0.write32(0x400138, kAllOnes);
  bar0.write32(0x400118, kAllOnes);
  bar0.write32(0x400130, kAllOnes);
  if (!ga) {
    bar0.write32(0x40011c, kAllOnes);
    bar0.write32(0x400134, kAllOnes);
  }
  // Step 23: ZBC, then 0x4188a4.
  if (const S s = nv_turing_zbc_load(chip, bar0, *init.zbc); s != S::Ok) [[unlikely]] return s;
  if (dead(bar0.read32(kGpcCount))) [[unlikely]] return S::Dead;
  return S::Ok;
}

NvTuringGrStatus nv_turing_gr_ctxsw_reset(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (chip.gsp_only() || !chip.graphics) [[unlikely]] return S::Unsupported;
  if (chip.ga102_or_later()) {
    bar0.write32(0x409614, 0x00000010u);
    bar0.write32(0x41a614, 0x00000020u);
    time.delay_us(10);
    bar0.write32(0x409614, 0x00000110u);
    bar0.write32(0x41a614, 0x00000a20u);
    time.delay_us(10);
    const uint32_t fecs = bar0.read32(0x409614);
    const uint32_t gpccs = bar0.read32(0x41a614);
    if (dead(fecs) && dead(gpccs)) [[unlikely]] return S::Dead;
    // The GPCCS reset of 7.3.
    bar0.write32(0x41a610, 0);
    time.delay_us(1000);
    bar0.write32(0x41a610, 1);
    return S::Ok;
  }
  bar0.write32(0x409614, 0x00000070u);
  time.delay_us(10);
  bar0.update32(0x409614, 0x00000700u, 0x00000700u);
  time.delay_us(10);
  if (dead(bar0.read32(0x409614))) [[unlikely]] return S::Dead;
  return S::Ok;
}

NvTuringGrStatus nv_turing_gr_golden_prepare(const NvTuringChip& chip, driver::IRegisterSpace& bar0) {
  if (chip.gsp_only() || !chip.graphics) [[unlikely]] return S::Unsupported;
  const uint32_t old = bar0.update32(0x419bd8, 0x00000700u, 0);
  if (dead(old)) [[unlikely]] return S::Dead;
  return S::Ok;
}

NvTuringGrStatus nv_turing_gr_vectors(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringGrVectors* out) {
  if (chip.gsp_only() || !chip.graphics || !chip.ga102_or_later()) [[unlikely]] return S::Unsupported;
  const uint32_t stall = bar0.read32(0x400154);
  const uint32_t nonstall = bar0.read32(0x400160);
  if (dead(stall) || dead(nonstall)) [[unlikely]] return S::Dead;
  out->stall = static_cast<uint16_t>(stall & 0xfffu);
  out->nonstall = static_cast<uint16_t>(nonstall & 0xfffu);
  return S::Ok;
}

}  // namespace hardware::nv_turing
