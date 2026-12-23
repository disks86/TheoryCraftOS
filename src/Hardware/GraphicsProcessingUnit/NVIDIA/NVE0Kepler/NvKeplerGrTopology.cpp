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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_kepler {

namespace {

constexpr uint64_t kVaLimit = uint64_t{1} << 40;

// 11.6: the fixed row offsets by TPC total (0 = not in the list, use the prime search).
constexpr uint8_t kRowOffsets[16] = {0, 1, 1, 2, 0, 1, 0, 1, 0, 0, 6, 7, 0, 2, 5, 6};
constexpr uint8_t kOddPrimes[] = {3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61};

}  // namespace

uint8_t nvk_gr_row_offset(uint32_t tpc_total) {
  if (tpc_total == 0) [[unlikely]] return 0;
  if (tpc_total < 16 && kRowOffsets[tpc_total] != 0) return kRowOffsets[tpc_total];
  for (const uint8_t prime : kOddPrimes)
    if (tpc_total % prime != 0) return prime;
  return 3;
}

bool nvk_gr_tile_map(NvKeplerGrTopology* t) {
  if (!t || t->gpcs == 0 || t->gpcs > kNvKeplerMaxGpcs || t->tpc_max == 0 || t->tpc_total == 0 || t->tpc_total > kNvKeplerMaxTpcs)
      [[unlikely]]
    return false;
  // Step 1: GPC indices sorted by TPC count, largest first; equal counts keep their index order (a stable insertion sort).
  uint8_t order[kNvKeplerMaxGpcs];
  for (uint32_t i = 0; i < t->gpcs; ++i) {
    uint32_t at = i;
    while (at > 0 && t->tpcs[order[at - 1]] < t->tpcs[i]) {
      order[at] = order[at - 1];
      --at;
    }
    order[at] = static_cast<uint8_t>(i);
  }
  // Steps 2 and 3.
  const int32_t gpcs = t->gpcs, tpc_max = t->tpc_max;
  const int32_t mul = ((gpcs * tpc_max) & 1) ? 2 : 1;
  const int32_t denom = gpcs * tpc_max * mul;
  int32_t frac[kNvKeplerMaxGpcs], err[kNvKeplerMaxGpcs];
  for (int32_t i = 0; i < gpcs; ++i) {
    frac[i] = t->tpcs[order[i]] * gpcs * mul;
    err[i] = frac[i] + i * tpc_max * mul - denom / 2;
  }
  // Step 4. Every pass over the GPCs gives at least one tile when the counts are consistent; the bound catches the case that is not.
  for (auto& tile : t->tile) tile = 0;
  uint32_t given = 0;
  for (uint32_t pass = 0; given < t->tpc_total; ++pass) {
    if (pass > kNvKeplerMaxTpcs * kNvKeplerMaxGpcs * 2) [[unlikely]] return false;
    for (int32_t j = 0; j < gpcs && given < t->tpc_total; ++j) {
      if (2 * err[j] >= denom) {
        t->tile[given++] = order[j];
        err[j] += frac[j] - denom;
      } else {
        err[j] += frac[j];
      }
    }
  }
  return true;
}

void nvk_gr_sm_ids(NvKeplerGrTopology* t) {
  uint32_t n = 0;
  for (uint32_t tpc = 0; tpc < t->tpc_max; ++tpc) {
    for (uint32_t g = 0; g < t->gpcs; ++g) {
      if (tpc >= t->tpcs[g] || n >= kNvKeplerMaxTpcs) continue;
      t->sm[n].gpc = static_cast<uint8_t>(g);
      t->sm[n].tpc = static_cast<uint8_t>(tpc);
      ++n;
    }
  }
  t->sm_count = static_cast<uint8_t>(n);
}

NvKeplerStatus nvk_gr_topology(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, NvKeplerGrTopology* out) {
  if (!out || chip.ppc_per_gpc == 0 || chip.ppc_per_gpc > kNvKeplerMaxPpcsPerGpc) [[unlikely]] return NvKeplerStatus::BadArgument;
  const uint32_t units = bar0.read32(reg::kGrUnitCounts);
  if (units == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  NvKeplerGrTopology t;
  t.gpcs = static_cast<uint8_t>(units & 0x1f);
  t.rops = static_cast<uint8_t>((units >> 16) & 0x1f);
  t.ppcs_per_gpc = chip.ppc_per_gpc;
  if (t.gpcs == 0 || t.gpcs > kNvKeplerMaxGpcs || t.rops > kNvKeplerMaxRops) [[unlikely]] return NvKeplerStatus::BadState;
  uint32_t total = 0;
  for (uint32_t g = 0; g < t.gpcs; ++g) {
    const uint32_t tpcs = bar0.read32(nvk_gpc(g, 0x2608));
    if (tpcs == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
    t.tpcs[g] = static_cast<uint8_t>(tpcs & 0x1f);
    if (t.tpcs[g] > kNvKeplerMaxTpcsPerGpc) [[unlikely]] return NvKeplerStatus::BadState;
    total += t.tpcs[g];
    t.tpc_max = t.tpcs[g] > t.tpc_max ? t.tpcs[g] : t.tpc_max;
    const uint32_t present = (1u << t.tpcs[g]) - 1u;
    for (uint32_t p = 0; p < t.ppcs_per_gpc; ++p) {
      const uint32_t mask = bar0.read32(nvk_gpc(g, 0x0c30 + p * 4));
      if (mask == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
      if ((mask & ~present) != 0) [[unlikely]] return NvKeplerStatus::BadState;
      t.ppc_mask[g][p] = static_cast<uint8_t>(mask);
      t.ppc_tpcs[g][p] = static_cast<uint8_t>(__builtin_popcount(mask));
    }
  }
  if (total == 0 || total > kNvKeplerMaxTpcs) [[unlikely]] return NvKeplerStatus::BadState;
  t.tpc_total = static_cast<uint8_t>(total);
  t.row_offset = nvk_gr_row_offset(total);
  if (!nvk_gr_tile_map(&t)) [[unlikely]] return NvKeplerStatus::BadState;
  nvk_gr_sm_ids(&t);
  *out = t;
  return NvKeplerStatus::Ok;
}

Optional<NvKeplerPbdmas> nvk_pbdma_probe(driver::IRegisterSpace& bar0) {
  const uint32_t old = bar0.read32(reg::kPmcPbdmaEnable);
  bar0.write32(reg::kPmcPbdmaEnable, 0xffffffffu);
  const uint32_t mask = bar0.read32(reg::kPmcPbdmaEnable);
  bar0.write32(reg::kPmcPbdmaEnable, old);
  if (mask == 0xffffffffu || mask == 0) [[unlikely]] return {};
  NvKeplerPbdmas p;
  p.mask = mask;
  p.count = static_cast<uint32_t>(__builtin_popcount(mask));
  return p;
}

void nvk_gr_zcull_init(driver::IRegisterSpace& bar0, const NvKeplerGrTopology& t) {
  const uint32_t per_tpc = (0x800000u + t.tpc_total - 1u) / t.tpc_total;   // ceil(0x800000 / total)
  uint8_t bank[kNvKeplerMaxGpcs] = {};
  for (uint32_t i = 0; i < kNvKeplerScreenTiles; i += 8) {
    uint32_t data = 0;
    for (uint32_t j = 0; j < 8 && i + j < t.tpc_total; ++j) {
      const uint8_t gpc = t.tile[i + j] < kNvKeplerMaxGpcs ? t.tile[i + j] : 0;
      data |= static_cast<uint32_t>(bank[gpc] & 0xf) << (j * 4);
      ++bank[gpc];
    }
    bar0.write32(nvk_gpc_bcast(0x0980 + (i / 8) * 4), data);
  }
  for (uint32_t g = 0; g < t.gpcs; ++g) {
    bar0.write32(nvk_gpc(g, 0x0914), (static_cast<uint32_t>(t.row_offset) << 8) | t.tpcs[g]);
    bar0.write32(nvk_gpc(g, 0x0910), 0x00040000u | t.tpc_total);
    bar0.write32(nvk_gpc(g, 0x0918), per_tpc);
  }
  bar0.write32(nvk_gpc_bcast(0x3fd4), per_tpc);
}

void nvk_gr_floorsweep(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, const NvKeplerGrTopology& t) {
  // Step 1: SM numbers.
  for (uint32_t n = 0; n < t.sm_count; ++n) {
    const uint32_t g = t.sm[n].gpc, tpc = t.sm[n].tpc;
    bar0.write32(nvk_tpc(g, tpc, 0x698), n);
    bar0.write32(nvk_tpc(g, tpc, 0x4e8), n);
    bar0.write32(nvk_gpc(g, 0x0c10 + tpc * 4), n);
    bar0.write32(nvk_tpc(g, tpc, 0x088), n);
    bar0.write32(nvk_gpc(g, 0x0c08), t.tpcs[g]);
    bar0.write32(nvk_gpc(g, 0x0c8c), t.tpcs[g]);
  }
  // Step 2: TPCs per GPC, 4 bits per GPC, 8 GPCs per word.
  for (uint32_t word = 0; word * 8 < t.gpcs; ++word) {
    uint32_t data = 0;
    for (uint32_t g = word * 8; g < t.gpcs && g < word * 8 + 8; ++g) data |= static_cast<uint32_t>(t.tpcs[g] & 0xf) << ((g % 8) * 4);
    bar0.write32(0x405870 + word * 4, data);
    bar0.write32(0x406028 + word * 4, data);
  }
  // Step 3: the ROP mapping.
  uint32_t data[6] = {};
  for (uint32_t i = 0; i < kNvKeplerScreenTiles; ++i) data[i / 6] |= static_cast<uint32_t>(t.tile[i] & 7) << ((i % 6) * 5);
  uint32_t ntpcv = t.tpc_total, shift = 0;
  while ((ntpcv & (1u << 4)) == 0) {   // tpc_total is 1..31 (nvk_gr_topology), so this ends within 4 shifts
    ntpcv <<= 1;
    ++shift;
  }
  const uint32_t head = (static_cast<uint32_t>(t.tpc_total) << 8) | t.row_offset;
  bar0.write32(0x418bb8, head);
  for (uint32_t i = 0; i < 6; ++i) bar0.write32(0x418b08 + i * 4, data[i]);
  uint32_t mods = 0;
  for (uint32_t i = 1; i <= 6; ++i) mods |= ((1u << (i + 5)) % ntpcv) << ((i - 1) * 5);
  bar0.write32(0x41bfd0, head | (ntpcv << 16) | (shift << 21) | ((32u % ntpcv) << 24));
  bar0.write32(0x41bfe4, mods);
  for (uint32_t i = 0; i < 6; ++i) bar0.write32(0x41bf00 + i * 4, data[i]);
  bar0.write32(0x4078bc, head);
  for (uint32_t i = 0; i < 6; ++i) bar0.write32(0x40780c + i * 4, data[i]);
  // Step 4: the alpha/beta tables. A PPC gives all its TPCs to one side: alpha while alpha is the side still short (and has a target
  // left), else beta; the side flips after every PPC that gave TPCs.
  for (uint32_t row = 0; row < 32; ++row) {
    uint32_t atarget = t.tpc_total * row / 32;
    atarget = atarget > 0 ? atarget : 1;
    uint32_t btarget = t.tpc_total - atarget;
    bool alpha = atarget < btarget;
    uint64_t amask = 0, bmask = 0;
    for (uint32_t g = 0; g < t.gpcs; ++g) {
      for (uint32_t p = 0; p < t.ppcs_per_gpc; ++p) {
        const uint32_t tpcs = t.ppc_tpcs[g][p];
        uint32_t abits, bbits;
        if (alpha) {
          abits = atarget ? tpcs : 0;
          bbits = tpcs - abits;
        } else {
          bbits = btarget ? tpcs : 0;
          abits = tpcs - bbits;
        }
        const uint64_t mask = t.ppc_mask[g][p];
        amask |= (abits ? mask : 0) << (g * 8);
        bmask |= (bbits ? mask : 0) << (g * 8);
        atarget -= abits < atarget ? abits : atarget;
        btarget -= bbits < btarget ? bbits : btarget;
        if (abits > 0 || bbits > 0) alpha = !alpha;
      }
    }
    for (uint32_t j = 0; j < t.gpcs; j += 4, amask >>= 32, bmask >>= 32) {
      bar0.write32(0x406800 + row * 0x20 + j, static_cast<uint32_t>(amask));
      bar0.write32(0x406c00 + row * 0x20 + j, static_cast<uint32_t>(bmask));
    }
  }
  // Step 5: the distribution skip table.
  for (uint32_t i = 0; i < 8; ++i) bar0.write32(0x4064d0 + i * 4, 0);
  // Step 6.
  bar0.write32(0x405b00, (static_cast<uint32_t>(t.tpc_total) << 8) | t.gpcs);
  // Step 7.
  (void)bar0.update32(0x419f78, chip.sm_419f78_clear, 0);
}

void NvKeplerMmioList::write(uint32_t address, uint32_t value) {
  if (overflowed_ || storage_.size() / 8 <= pairs_) [[unlikely]] {
    overflowed_ = true;
    return;
  }
  ByteWriter w(storage_.subview(uint64_t{pairs_} * 8, 8));
  w.le32(address);
  w.le32(value);
  ++pairs_;
}

bool NvKeplerMmioList::pair(uint32_t index, uint32_t* address, uint32_t* value) const {
  if (index >= pairs_ || !address || !value) [[unlikely]] return false;
  ByteReader r(ConstByteView(storage_.subview(uint64_t{index} * 8, 8)));
  *address = r.le32();
  *value = r.le32();
  return r.ok();
}

void nvk_gr_attrib_distribution(INvKeplerGrWriter& out, const NvKeplerGrTopology& t) {
  const uint32_t alpha = kNvKeplerAlphaNr, beta = kNvKeplerAttribNr;
  out.write(0x405830, (beta << 16) | alpha);
  out.write(0x4064c4, ((alpha / 4) << 16) | 0xffff);
  uint32_t bo = 0, ao = kNvKeplerAttribNrMax * t.tpc_total;
  for (uint32_t g = 0; g < t.gpcs; ++g) {
    for (uint32_t p = 0; p < t.ppcs_per_gpc; ++p) {
      const uint32_t tpcs = t.ppc_tpcs[g][p];
      if (tpcs == 0) continue;   // absent PPC
      out.write(nvk_ppc(g, p, 0x0c0), (1u << 28) | ((beta * tpcs) << 16) | bo);
      bo += kNvKeplerAttribNrMax * tpcs;
      out.write(nvk_ppc(g, p, 0x0e4), ((alpha * tpcs) << 16) | ao);
      ao += kNvKeplerAlphaNrMax * tpcs;
    }
  }
}

NvKeplerStatus nvk_gr_write_buffers(INvKeplerGrWriter& out, driver::IRegisterSpace& bar0, const NvKeplerChip& chip,
                                    const NvKeplerGrTopology& t, const NvKeplerGrBuffers& b) {
  const bool bad_va = (b.pagepool_va & (kNvKeplerPagePoolAlign - 1)) | (b.bundle_va & (kNvKeplerBundleAlign - 1)) |
                      (b.attrib_va & (kNvKeplerAttribAlign - 1));
  const bool too_far = (b.pagepool_va >= kVaLimit) | (b.bundle_va >= kVaLimit) | (b.attrib_va >= kVaLimit);
  if (bad_va || too_far || b.bundle_bytes == 0 || (b.bundle_bytes & 0xff) != 0 || (b.bundle_bytes >> 8) > 0x7ff || t.tpc_total == 0)
      [[unlikely]]
    return NvKeplerStatus::BadArgument;
  // Page pool.
  out.write(0x40800c, static_cast<uint32_t>(b.pagepool_va >> 8));
  out.write(0x408010, 0x80000000u);
  out.write(0x419004, static_cast<uint32_t>(b.pagepool_va >> 8));
  out.write(0x419008, 0);
  out.write(0x4064cc, 0x80000000u);
  // Bundle CB.
  const uint32_t units = b.bundle_bytes >> 8;
  out.write(0x408004, static_cast<uint32_t>(b.bundle_va >> 8));
  out.write(0x408008, 0x80000000u | units);
  out.write(0x418808, static_cast<uint32_t>(b.bundle_va >> 8));
  out.write(0x41880c, 0x80000000u | units);
  const uint32_t granules = b.bundle_bytes / 0x20;
  const uint32_t state_limit = chip.bundle_min_gpm_fifo_depth < granules ? chip.bundle_min_gpm_fifo_depth : granules;
  out.write(0x4064c8, (state_limit << 16) | chip.bundle_token_limit);
  // Attribute CB.
  out.write(0x418810, 0x80000000u | static_cast<uint32_t>(b.attrib_va >> 12));
  out.write(0x419848, 0x10000000u | static_cast<uint32_t>(b.attrib_va >> 12));
  // 11.3.
  nvk_gr_attrib_distribution(out, t);
  out.write(0x17e91c, bar0.read32(0x17e91c));
  out.write(0x17e920, bar0.read32(0x17e920));
  return NvKeplerStatus::Ok;
}

}  // namespace hardware::nv_kepler
