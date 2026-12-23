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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

bool is_gm107_gr(const NvMaxwellChip& chip) { return chip.gr == NvMaxwellGr::Gm107; }
bool has_pes_mask(const NvMaxwellChip& chip) {
  return chip.gr == NvMaxwellGr::Gp102 || chip.gr == NvMaxwellGr::Gp104 || chip.gr == NvMaxwellGr::Gp107 || chip.gr == NvMaxwellGr::Gp108;
}

NvMaxwellStatus read_checked(driver::IRegisterSpace& bar0, uint32_t offset, uint32_t* value) {
  *value = bar0.read32(offset);
  return nvmaxwell_check_read(*value);
}

struct FixedTiles {
  uint8_t gpc_nr, tpc_total, row_offset;
  uint8_t tile[24];
};
// 7.8 step 4, GM200 and later.
constexpr FixedTiles kFixedTiles[] = {
    {2, 8, 1, {0, 1, 1, 0, 0, 1, 1, 0}},
    {4, 16, 4, {0, 1, 2, 3, 2, 3, 0, 1, 3, 0, 1, 2, 1, 2, 3, 0}},
    {6, 24, 5, {0, 1, 2, 3, 4, 5, 3, 4, 5, 0, 1, 2, 0, 1, 2, 3, 4, 5, 3, 4, 5, 0, 1, 2}},
};

}  // namespace

uint8_t nvmaxwell_screen_tile_row_offset(uint32_t tpc_total) {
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
  static constexpr uint8_t kPrimes[] = {3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61};
  for (uint8_t prime : kPrimes)
    if (tpc_total % prime) return prime;
  return 3;
}

NvMaxwellStatus nvmaxwell_gr_build_maps(const NvMaxwellChip& chip, NvMaxwellGrTopology* topo) {
  if (!topo) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellGrTopology& t = *topo;
  if (t.gpc_nr == 0 || t.gpc_nr > kMaxGpcs || t.tpc_total == 0 || t.tpc_total > kMaxTpcTotal || t.tpc_max == 0 ||
      t.tpc_max > kMaxTpcsPerGpc) [[unlikely]]
    return NvMaxwellStatus::BadTopology;
  uint32_t total = 0, largest = 0;
  for (uint32_t g = 0; g < t.gpc_nr; ++g) {
    if (t.tpc_nr[g] > kMaxTpcsPerGpc) [[unlikely]] return NvMaxwellStatus::BadTopology;
    total += t.tpc_nr[g];
    largest = t.tpc_nr[g] > largest ? t.tpc_nr[g] : largest;
  }
  if (total != t.tpc_total || largest != t.tpc_max) [[unlikely]] return NvMaxwellStatus::BadTopology;

  // Step 3: TPC-major SM order.
  t.sm_nr = 0;
  for (uint32_t tpc = 0; tpc < t.tpc_max; ++tpc)
    for (uint32_t g = 0; g < t.gpc_nr; ++g)
      if (tpc < t.tpc_nr[g]) t.sm[t.sm_nr++] = NvMaxwellSm{static_cast<uint8_t>(g), static_cast<uint8_t>(tpc)};

  // Step 4: the fixed tables of GM200 and later.
  for (uint8_t& tile : t.tile) tile = 0;
  if (!is_gm107_gr(chip)) {
    for (const FixedTiles& fixed : kFixedTiles) {
      if (fixed.gpc_nr != t.gpc_nr || fixed.tpc_total != t.tpc_total) continue;
      for (uint32_t i = 0; i < fixed.tpc_total; ++i) t.tile[i] = fixed.tile[i];
      t.row_offset = fixed.row_offset;
      return NvMaxwellStatus::Ok;
    }
  }

  // The general algorithm.
  t.row_offset = nvmaxwell_screen_tile_row_offset(t.tpc_total);
  uint8_t map[kMaxGpcs];
  for (uint32_t g = 0; g < t.gpc_nr; ++g) map[g] = static_cast<uint8_t>(g);
  for (uint32_t pass = 1; pass < t.gpc_nr; ++pass) {   // stable bubble sort, most TPCs first
    for (uint32_t j = 0; j + pass < t.gpc_nr; ++j) {
      if (t.tpc_nr[map[j]] < t.tpc_nr[map[j + 1]]) {
        const uint8_t swap = map[j];
        map[j] = map[j + 1];
        map[j + 1] = swap;
      }
    }
  }
  const int32_t mul = ((t.gpc_nr * t.tpc_max) & 1) ? 2 : 1;
  const int32_t denom = static_cast<int32_t>(t.gpc_nr) * t.tpc_max * mul;
  int32_t frac[kMaxGpcs], err[kMaxGpcs];
  for (uint32_t i = 0; i < t.gpc_nr; ++i) {
    frac[i] = static_cast<int32_t>(t.tpc_nr[map[i]]) * t.gpc_nr * mul;
    err[i] = frac[i] + static_cast<int32_t>(i) * t.tpc_max * mul - denom / 2;
  }
  // Each round adds every GPC's fraction once, and the fractions add up to tpc_total * gpc_nr * mul > 0, so every round but a bounded
  // number assigns a tile; the guard only stops a loop that a broken invariant would make endless.
  uint32_t assigned = 0;
  for (uint32_t round = 0; assigned < t.tpc_total; ++round) {
    if (round > 64u * kMaxTpcTotal) [[unlikely]] return NvMaxwellStatus::BadTopology;
    for (uint32_t i = 0; i < t.gpc_nr && assigned < t.tpc_total; ++i) {
      if (2 * err[i] >= denom) {
        t.tile[assigned++] = map[i];
        err[i] += frac[i] - denom;
      } else {
        err[i] += frac[i];
      }
    }
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_read_topology(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellGrTopology* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellGrTopology t;
  uint32_t value = 0;
  NvMaxwellStatus status = read_checked(bar0, reg::kGrFecsGpcCount, &value);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  const uint32_t gpcs = value & 0x1f;
  const uint32_t gpc_limit = chip.gpc_max ? chip.gpc_max : kMaxGpcs;
  if (gpcs == 0 || gpcs > gpc_limit || gpcs > kMaxGpcs) [[unlikely]] return NvMaxwellStatus::BadTopology;
  t.gpc_nr = static_cast<uint8_t>(gpcs);
  if (is_gm107_gr(chip)) {
    t.rop_nr = static_cast<uint8_t>((value >> 16) & 0x1f);
  } else {
    if ((status = read_checked(bar0, reg::kRingEnumLtc, &value)) != NvMaxwellStatus::Ok) [[unlikely]] return status;
    t.rop_nr = static_cast<uint8_t>(value & 0x1f);
  }
  if (chip.ppc_per_gpc == 0 || chip.ppc_per_gpc > kMaxPpcs) [[unlikely]] return NvMaxwellStatus::BadTopology;
  t.ppc_nr = chip.ppc_per_gpc;

  const uint32_t tpc_limit = chip.tpc_max ? chip.tpc_max : kMaxTpcsPerGpc;
  uint32_t total = 0;
  uint32_t ppc_min = 0xff, ppc_max = 0;
  for (uint32_t g = 0; g < t.gpc_nr; ++g) {
    if ((status = read_checked(bar0, reg::kGrGpcTpcCount + reg::kGrGpcStride * g, &value)) != NvMaxwellStatus::Ok) [[unlikely]] return status;
    if (value > tpc_limit || value > kMaxTpcsPerGpc) [[unlikely]] return NvMaxwellStatus::BadTopology;
    t.tpc_nr[g] = static_cast<uint8_t>(value);
    total += value;
    t.tpc_max = t.tpc_nr[g] > t.tpc_max ? t.tpc_nr[g] : t.tpc_max;
    for (uint32_t p = 0; p < t.ppc_nr; ++p) {
      if ((status = read_checked(bar0, reg::kGrGpcPpcTpcMask + reg::kGrGpcStride * g + 4 * p, &value)) != NvMaxwellStatus::Ok) [[unlikely]]
        return status;
      if (value >> t.tpc_nr[g]) [[unlikely]] return NvMaxwellStatus::BadTopology;   // a TPC the GPC does not have
      t.ppc_tpc_mask[g][p] = static_cast<uint8_t>(value);
      t.ppc_tpc_nr[g][p] = static_cast<uint8_t>(__builtin_popcount(value));
      if (value == 0) continue;
      ppc_min = t.ppc_tpc_nr[g][p] < ppc_min ? t.ppc_tpc_nr[g][p] : ppc_min;
      ppc_max = t.ppc_tpc_nr[g][p] > ppc_max ? t.ppc_tpc_nr[g][p] : ppc_max;
    }
    if (has_pes_mask(chip)) {
      if ((status = read_checked(bar0, reg::kGrGpcPesMask + reg::kGrGpcStride * g, &value)) != NvMaxwellStatus::Ok) [[unlikely]] return status;
      t.pes_mask[g] = static_cast<uint8_t>(value & 0xf);
    }
  }
  if (total == 0 || total > kMaxTpcTotal || ppc_max == 0) [[unlikely]] return NvMaxwellStatus::BadTopology;
  t.tpc_total = static_cast<uint8_t>(total);
  t.ppc_tpc_min = static_cast<uint8_t>(ppc_min);
  t.ppc_tpc_max = static_cast<uint8_t>(ppc_max);
  status = nvmaxwell_gr_build_maps(chip, &t);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  *out = t;
  return NvMaxwellStatus::Ok;
}

void NvMaxwellRegWrites::apply(driver::IRegisterSpace& bar0) const {
  for (const NvMaxwellRegWrite& w : view()) {
    if (w.mask == 0xffffffffu) bar0.write32(w.offset, w.value);
    else (void)bar0.update32(w.offset, w.mask, w.value);
  }
}

NvMaxwellStatus nvmaxwell_gr_rop_mapping(const NvMaxwellGrTopology& topo, NvMaxwellRopMapping* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (topo.tpc_total == 0 || topo.tpc_total > kMaxTpcTotal) [[unlikely]] return NvMaxwellStatus::BadTopology;
  NvMaxwellRopMapping m;
  for (uint32_t i = 0; i < topo.tpc_total; ++i) m.data[i / 6] |= uint32_t{topo.tile[i] & 7u} << ((i % 6) * 5);
  uint32_t shift = 0, ntpcv = topo.tpc_total;
  while (!(ntpcv & 0x10)) {   // terminates: tpc_total is 1..31
    ntpcv <<= 1;
    ++shift;
  }
  m.d0 = ntpcv << 16 | shift << 21 | ((1u << 5) % ntpcv) << 24;
  for (uint32_t i = 1; i <= 6; ++i) m.d1 |= ((1u << (i + 5)) % ntpcv) << ((i - 1) * 5);
  *out = m;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_floorsweep(const NvMaxwellChip& chip, const NvMaxwellGrTopology& t, NvMaxwellRegWrites* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (t.gpc_nr == 0 || t.gpc_nr > kMaxGpcs || t.tpc_total == 0 || t.tpc_total > kMaxTpcTotal || t.sm_nr != t.tpc_total ||
      t.ppc_nr > kMaxPpcs) [[unlikely]]
    return NvMaxwellStatus::BadTopology;
  NvMaxwellRegWrites& w = *out;
  w.count = 0;
  w.overflow = false;
  const bool gm107 = is_gm107_gr(chip);

  // Step 1: SM IDs.
  for (uint32_t s = 0; s < t.sm_nr; ++s) {
    const uint32_t g = t.sm[s].gpc, tpc = t.sm[s].tpc;
    if (g >= t.gpc_nr || tpc >= t.tpc_nr[g]) [[unlikely]] return NvMaxwellStatus::BadTopology;
    w.add(reg::tpc_unit(g, tpc, 0x698), s);
    w.add(reg::gpc_unit(g, 0x0c10 + 4 * tpc), s);
    w.add(reg::tpc_unit(g, tpc, 0x088), s);
    if (gm107) {
      w.add(reg::gpc_unit(g, 0x0c08), t.tpc_nr[g]);
      w.add(reg::gpc_unit(g, 0x0c8c), t.tpc_nr[g]);
    }
  }

  // Step 2: TPCs per GPC, eight GPCs of 4 bits per word.
  uint32_t per_gpc[4] = {};
  for (uint32_t g = 0; g < t.gpc_nr; ++g) per_gpc[g / 8] |= uint32_t{t.tpc_nr[g]} << ((g % 8) * 4);
  for (uint32_t i = 0; i < 4; ++i) {
    w.add(0x405870 + 4 * i, per_gpc[i]);
    w.add(0x406028 + 4 * i, per_gpc[i]);
  }

  // Step 3: ROP mapping.
  NvMaxwellRopMapping rop;
  NvMaxwellStatus status = nvmaxwell_gr_rop_mapping(t, &rop);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  const uint32_t head = uint32_t{t.tpc_total} << 8 | t.row_offset;
  w.add(0x418bb8, head);
  for (uint32_t i = 0; i < 6; ++i) w.add(0x418b08 + 4 * i, rop.data[i]);
  w.add(0x41bfd0, head | rop.d0);
  w.add(0x41bfe4, rop.d1);
  for (uint32_t i = 0; i < 6; ++i) w.add(0x41bf00 + 4 * i, rop.data[i]);
  w.add(0x4078bc, head);
  for (uint32_t i = 0; i < 6; ++i) w.add(0x40780c + 4 * i, rop.data[i]);

  // Step 4: GM107 alpha/beta tables. `abits` is always all or none of a PPC's TPCs, so which of its set bits are kept does not matter;
  // the loop removes the lowest set bits until `abits` remain.
  if (gm107) {
    for (uint32_t i = 0; i < 32; ++i) {
      uint32_t atarget = t.tpc_total * i / 32;
      atarget = atarget ? atarget : 1;
      uint32_t btarget = t.tpc_total - atarget;
      bool alpha = atarget < btarget;
      uint64_t amask = 0, bmask = 0;
      for (uint32_t g = 0; g < t.gpc_nr; ++g) {
        for (uint32_t p = 0; p < t.ppc_nr; ++p) {
          const uint32_t tpcs = t.ppc_tpc_nr[g][p];
          uint32_t abits, bbits;
          if (alpha) {
            abits = atarget ? tpcs : 0;
            bbits = tpcs - abits;
          } else {
            bbits = btarget ? tpcs : 0;
            abits = tpcs - bbits;
          }
          uint32_t pmask = t.ppc_tpc_mask[g][p];
          for (uint32_t n = tpcs; n > abits; --n) pmask &= pmask - 1;
          amask |= uint64_t{pmask} << (g * 8);
          bmask |= uint64_t{pmask ^ t.ppc_tpc_mask[g][p]} << (g * 8);
          atarget -= abits < atarget ? abits : atarget;
          btarget -= bbits < btarget ? bbits : btarget;
          if (abits || bbits) alpha = !alpha;
        }
      }
      for (uint32_t j = 0; j < t.gpc_nr; j += 4, amask >>= 32, bmask >>= 32) {
        w.add(0x406800 + 0x20 * i + j, static_cast<uint32_t>(amask));
        w.add(0x406c00 + 0x20 * i + j, static_cast<uint32_t>(bmask));
      }
    }
  }

  // Step 5: distribution skip table.
  uint32_t skip[8] = {};
  if (!gm107) {
    for (uint32_t g = 0; g < t.gpc_nr; ++g) {
      for (uint32_t p = 0; p < t.ppc_nr; ++p) {
        uint32_t m = t.ppc_tpc_mask[g][p];
        for (uint32_t n = t.ppc_tpc_nr[g][p]; n > t.ppc_tpc_min; --n) m &= m - 1;
        m ^= t.ppc_tpc_mask[g][p];
        skip[g / 4] |= (m & 0xff) << ((g % 4) * 8);
      }
    }
  }
  for (uint32_t i = 0; i < 8; ++i) w.add(0x4064d0 + 4 * i, skip[i]);

  // Steps 6-8.
  w.add(0x406500, gm107 ? 1 : 0);
  w.add(0x405b00, uint32_t{t.tpc_total} << 8 | t.gpc_nr);
  if (gm107) w.add(0x419f78, 0, 0x8);

  if (!gm107) {
    // Step 9: TPC mask.
    const uint32_t width = chip.tpc_per_gpc;
    if (width == 0) [[unlikely]] return NvMaxwellStatus::BadTopology;
    uint32_t tpc_mask = 0;
    for (uint32_t g = 0; g < t.gpc_nr; ++g) {
      if (t.tpc_nr[g] > width || g * width + width > 32) [[unlikely]] return NvMaxwellStatus::BadTopology;
      tpc_mask |= ((1u << t.tpc_nr[g]) - 1) << (g * width);
    }
    w.add(0x4041c4, tpc_mask);

    // Step 10: SM ID configuration.
    uint32_t dist[8] = {}, gpcs[16] = {};
    const bool pascal = chip.is_pascal();
    for (uint32_t s = 0; s < t.sm_nr; ++s) {
      const uint32_t g = t.sm[s].gpc, tpc = t.sm[s].tpc;
      dist[s / 4] |= ((g << 4) | tpc) << ((s % 4) * 8);
      if (pascal) {
        const uint32_t index = g + chip.gpc_max * (tpc / 4);
        if (chip.gpc_max == 0 || index >= 16) [[unlikely]] return NvMaxwellStatus::BadTopology;
        gpcs[index] |= s << ((tpc % 4) * 8);
      } else {
        if (tpc >= 4) [[unlikely]] return NvMaxwellStatus::BadTopology;
        gpcs[g] |= s << (tpc * 8);
      }
    }
    for (uint32_t i = 0; i < (t.tpc_total + 3u) / 4; ++i) w.add(0x405b60 + 4 * i, dist[i]);
    const uint32_t words = pascal ? 16 : t.gpc_nr;
    for (uint32_t i = 0; i < words; ++i) w.add(0x405ba0 + 4 * i, gpcs[i]);
  }
  if (w.overflow) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_swdx_pes_mask(const NvMaxwellChip& chip, const NvMaxwellGrTopology& topo, uint32_t* value) {
  if (!value) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!has_pes_mask(chip)) [[unlikely]] return NvMaxwellStatus::Unsupported;
  uint32_t mask = 0;
  for (uint32_t g = 0; g < topo.gpc_nr && g < kMaxGpcs; ++g) mask |= uint32_t{topo.pes_mask[g] & 0xfu} << (4 * g);
  *value = mask;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_zcull(const NvMaxwellChip& chip, const NvMaxwellGrTopology& t, NvMaxwellRegWrites* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (t.gpc_nr == 0 || t.gpc_nr > kMaxGpcs || t.tpc_total == 0 || t.tpc_total > kMaxTpcTotal) [[unlikely]] return NvMaxwellStatus::BadTopology;
  NvMaxwellRegWrites& w = *out;
  w.count = 0;
  w.overflow = false;
  // tile_nr: gpc_max * tpc_max on chips with fixed maxima, else tpc_total rounded up to 32. Tiles past tpc_total add nothing to a word
  // (status file, decisions: the bank words cover the assigned tiles only).
  const uint32_t tile_nr = chip.gpc_max && chip.tpc_max ? uint32_t{chip.gpc_max} * chip.tpc_max : (t.tpc_total + 31u) & ~31u;
  uint8_t bank[kMaxGpcs] = {};
  for (uint32_t i = 0; i < tile_nr; i += 8) {
    uint32_t word = 0;
    for (uint32_t j = 0; j < 8 && i + j < t.tpc_total; ++j) {
      const uint8_t gpc = t.tile[i + j];
      if (gpc >= kMaxGpcs) [[unlikely]] return NvMaxwellStatus::BadTopology;
      word |= uint32_t{bank[gpc] & 0xfu} << (j * 4);
      ++bank[gpc];
    }
    w.add(reg::gpc_bcast(0x0980 + (i / 8) * 4), word);
  }
  const uint32_t magic = (0x00800000u + t.tpc_total - 1) / t.tpc_total;
  for (uint32_t g = 0; g < t.gpc_nr; ++g) {
    w.add(reg::gpc_unit(g, 0x0914), uint32_t{t.row_offset} << 8 | t.tpc_nr[g]);
    w.add(reg::gpc_unit(g, 0x0910), 0x00040000u | t.tpc_total);
    w.add(reg::gpc_unit(g, 0x0918), magic);
  }
  w.add(reg::gpc_bcast(0x3fd4), magic);
  if (w.overflow) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
