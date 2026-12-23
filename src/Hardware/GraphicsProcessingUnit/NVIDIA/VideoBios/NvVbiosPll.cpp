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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

inline uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }
inline uint32_t max32(uint32_t a, uint32_t b) { return a > b ? a : b; }
inline uint64_t distance(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

bool is_nv04_family(uint16_t chipset) { return chipset < 0x40; }
bool is_nv40_family(uint16_t chipset) { return (chipset >= 0x40 && chipset < 0x50) || (chipset >= 0x60 && chipset < 0x70); }
bool is_g84_family(uint16_t chipset) { return (chipset >= 0x84 && chipset <= 0xa0) || chipset == 0xaa || chipset == 0xac; }

bool is_vpll(const NvVbiosPllLimits& l) {
  return (l.type >= kPllVpll0 && l.type <= kPllVpll3) || l.reg == 0x614100 || l.reg == 0x614900 || l.reg == 0x680508 || l.reg == 0x680520;
}

// Reads of the limits fields: every read is bounds-checked; one failure makes the whole decode Truncated.
class Fields {
 public:
  Fields(const NvVbiosRom& rom, uint64_t base) : rom_(rom), base_(base) {}
  uint8_t u8(uint32_t at) {
    uint8_t v = 0;
    ok_ = rom_.rd8(base_ + at, &v) && ok_;
    return v;
  }
  uint16_t u16(uint32_t at) {
    uint16_t v = 0;
    ok_ = rom_.rd16(base_ + at, &v) && ok_;
    return v;
  }
  uint32_t u32(uint32_t at) {
    uint32_t v = 0;
    ok_ = rom_.rd32(base_ + at, &v) && ok_;
    return v;
  }
  uint32_t mhz(uint32_t at) { return uint32_t{u16(at)} * 1000; }
  bool ok() const { return ok_; }

 private:
  const NvVbiosRom& rom_;
  uint64_t base_;
  bool ok_ = true;
};

void decode_v10(Fields& f, const NvVbiosPllContext& c, NvVbiosPllLimits* l) {
  l->vco1_min = f.u32(0);
  l->vco1_max = f.u32(4);
  l->vco2_min = f.u32(8);
  l->vco2_max = f.u32(12);
  l->vco1_in_min = f.u32(16);
  l->vco2_in_min = f.u32(20);
  l->vco1_in_max = kPllUnlimited;
  l->vco2_in_max = kPllUnlimited;
  l->p_min = 0;
  l->p_max = 7;
  l->p_max_usable = 6;
  l->n1_min = c.chip == 0x36 ? 5 : 1;
  l->n1_max = 255;
  l->m1_min = 1;
  l->m1_max = 13;
  l->n2_min = 4;
  l->n2_max = (c.chip == 0x30 || c.chip == 0x35) ? 0x1f : 0x28;
  l->m2_min = 1;
  l->m2_max = 4;
}

// The version 0x20 layout (`vco` = offset of the eight u16 words, `nm` of the eight N/M bytes, `p`, `bias`, `ref` of the rest).
void decode_v20(Fields& f, const NvVbiosPllContext& c, uint32_t vco, uint32_t nm, uint32_t p, uint32_t bias, bool has_ref, uint32_t ref,
                NvVbiosPllLimits* l) {
  l->vco1_min = f.mhz(vco + 0);
  l->vco1_max = f.mhz(vco + 2);
  l->vco2_min = f.mhz(vco + 4);
  l->vco2_max = f.mhz(vco + 6);
  l->vco1_in_min = f.mhz(vco + 8);
  l->vco2_in_min = f.mhz(vco + 10);
  l->vco1_in_max = f.mhz(vco + 12);
  l->vco2_in_max = f.mhz(vco + 14);
  l->n1_min = f.u8(nm + 0);
  l->n1_max = f.u8(nm + 1);
  l->m1_min = f.u8(nm + 2);
  l->m1_max = f.u8(nm + 3);
  l->n2_min = f.u8(nm + 4);
  l->n2_max = f.u8(nm + 5);
  l->m2_min = f.u8(nm + 6);
  l->m2_max = f.u8(nm + 7);
  l->p_min = 0;
  l->p_max = f.u8(p);
  l->p_max_usable = c.chip < 0x60 ? 6 : l->p_max;
  l->p_bias = f.u8(bias);
  if (has_ref) l->ref_khz = f.u32(ref);
}

void apply_fixups(const NvVbiosPllContext& c, NvVbiosPllLimits* l) {
  if (l->vco1_max == 0) {
    // No table, or an empty one: the BMP's VCO range (128 - 256 MHz below BMP 5.06), unlimited inputs.
    l->vco1_min = c.bmp != nullptr ? c.bmp->min_vco_khz : 128000;
    l->vco1_max = c.bmp != nullptr ? c.bmp->max_vco_khz : 256000;
    l->vco1_in_min = 0;
    l->vco1_in_max = kPllUnlimited;
    l->vco2_min = l->vco2_max = 0;
    l->n1_min = 1;
    l->n1_max = 255;
    l->m1_min = 1;
    if (c.crystal_khz == 13500) {
      l->m1_max = 13;
      if (c.chip < 0x11) l->m1_min = 7;
    } else {
      l->m1_max = 14;
      if (c.chip < 0x11) l->m1_min = 8;
    }
    l->p_min = 0;
    l->p_max = (c.chip < 0x17 || c.chip == 0x1a || c.chip == 0x20) ? 4 : 5;
    l->p_max_usable = l->p_max;
  }
  if (l->ref_khz == 0) l->ref_khz = c.crystal_khz;
  if (c.chip == 0x51 && c.c51_state &&
      ((l->reg == 0x680508 && (c.sel_clk & 0x20) != 0) || (l->reg == 0x680520 && (c.sel_clk & 0x80) != 0))) {
    l->ref_khz = c.cr27 < 0xa3 ? 200000 : 25000;
  }
}

}  // namespace

uint32_t crystal_from_straps(uint32_t pextdev_boot0) {
  const bool b6 = (pextdev_boot0 & (1u << 6)) != 0, b22 = (pextdev_boot0 & (1u << 22)) != 0;
  constexpr uint32_t kKhz[4] = {13500, 14318, 27000, 25000};
  return kKhz[(b22 ? 2 : 0) | (b6 ? 1 : 0)];
}

bool pll_register_for_type(uint16_t chipset, uint8_t type, uint32_t* reg) {
  *reg = 0;
  if (is_nv04_family(chipset) || is_nv40_family(chipset)) {
    const bool nv40 = is_nv40_family(chipset);
    switch (type) {
      case kPllCore: *reg = nv40 ? 0x004000 : 0x680500; return true;
      case kPllMemory: *reg = nv40 ? 0x004020 : 0x680504; return true;
      case kPllVpll0: *reg = 0x680508; return true;
      case kPllVpll1: *reg = 0x680520; return true;
      default: return false;
    }
  }
  if (chipset == 0x50) {
    switch (type) {
      case kPllCore: *reg = 0x4028; return true;
      case kPllShader: *reg = 0x4020; return true;
      case kPllNvio: *reg = 0x4000; return true;
      case kPllMemory: *reg = 0x4008; return true;
      case kPllZ: *reg = 0xe810; return true;
      case kPllR1: *reg = 0xe818; return true;
      case kPllR2: *reg = 0xe824; return true;
      case kPllVpll0: *reg = 0x614100; return true;
      case kPllVpll1: *reg = 0x614900; return true;
      default: return false;
    }
  }
  if (is_g84_family(chipset)) {
    switch (type) {
      case kPllCore: *reg = 0x4028; return true;
      case kPllShader: *reg = 0x4020; return true;
      case kPllMemory: *reg = 0x4008; return true;
      case kPllVdec: *reg = 0x4030; return true;
      case kPllR1: *reg = 0xe818; return true;
      case kPllVpll0: *reg = 0x614100; return true;
      case kPllVpll1: *reg = 0x614900; return true;
      default: return false;
    }
  }
  return false;
}

bool fallback_pll_limits(const NvVbiosPllContext& context, bool by_type, uint32_t key, NvVbiosPllLimits* out) {
  *out = NvVbiosPllLimits{};
  uint32_t reg = key;
  if (by_type && !pll_register_for_type(context.chipset, static_cast<uint8_t>(key), &reg)) [[unlikely]] return false;
  out->type = by_type ? static_cast<uint8_t>(key) : 0;
  out->reg = reg;
  apply_fixups(context, out);
  return true;
}

NvVbiosTableStatus find_pll_limits(const NvVbiosRom& rom, uint32_t bit_pointer, const NvVbiosPllContext& context, bool by_type, uint32_t key,
                                   NvVbiosPllLimits* out) {
  *out = NvVbiosPllLimits{};
  uint32_t table = bit_pointer;
  bool bmp_form = false;
  if (table == 0 && context.bmp != nullptr && context.bmp->pll_limits_table.present && context.bmp->pll_limits_table.value != 0) {
    table = context.bmp->pll_limits_table.value;
    bmp_form = true;
  }
  if (table == 0) return NvVbiosTableStatus::Absent;

  NvVbiosPllLimits l;
  if (!rom.rd8(table, &l.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  uint8_t header = 1, entry_length = 0x18, count = 1;
  if (!bmp_form && l.version >= 0x20) {
    if (!rom.rd8(table + 1, &header) || !rom.rd8(table + 2, &entry_length) || !rom.rd8(table + 3, &count)) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
    if (header < 4) [[unlikely]] return NvVbiosTableStatus::Invalid;
  }

  switch (l.version) {
    case 0x10:
    case 0x11: {
      Fields f(rom, uint64_t{table} + 1);
      decode_v10(f, context, &l);
      if (!f.ok()) [[unlikely]] return NvVbiosTableStatus::Truncated;
      if (by_type) {
        l.type = static_cast<uint8_t>(key);
        if (!pll_register_for_type(context.chipset, l.type, &l.reg)) l.reg = 0;
      } else {
        l.reg = key;
      }
      break;
    }
    case 0x20:
    case 0x21: {
      if (!bmp_form && entry_length < 0x1f) [[unlikely]] return NvVbiosTableStatus::Invalid;
      if (count == 0) [[unlikely]] return NvVbiosTableStatus::Invalid;
      uint32_t wanted = key;
      const bool have_reg = !by_type || pll_register_for_type(context.chipset, static_cast<uint8_t>(key), &wanted);
      uint64_t chosen = uint64_t{table} + header;   // the first entry is the default
      for (uint32_t i = 0; i < count && have_reg; ++i) {
        const uint64_t at = uint64_t{table} + header + uint64_t{i} * entry_length;
        uint32_t reg = 0;
        if (!rom.rd32(at, &reg)) [[unlikely]] return NvVbiosTableStatus::Truncated;
        if (reg == wanted) {
          chosen = at;
          break;
        }
      }
      Fields f(rom, chosen);
      l.reg = f.u32(0);
      decode_v20(f, context, 4, 20, 29, 30, entry_length > 0x22, 31, &l);
      if (!f.ok()) [[unlikely]] return NvVbiosTableStatus::Truncated;
      if (by_type) l.type = static_cast<uint8_t>(key);
      if (have_reg && l.reg != wanted) l.reg = wanted;   // the default entry stands in for the PLL that was asked for
      break;
    }
    case 0x30:
    case 0x40:
    case 0x50: {
      const uint8_t minimum = l.version == 0x30 ? 7 : (l.version == 0x40 ? 11 : 19);
      if (entry_length < minimum) [[unlikely]] return NvVbiosTableStatus::Invalid;
      if (!by_type && l.version == 0x50) return NvVbiosTableStatus::Absent;   // no registers in version 0x50 entries
      bool found = false;
      uint64_t at = 0;
      for (uint32_t i = 0; i < count && !found; ++i) {
        at = uint64_t{table} + header + uint64_t{i} * entry_length;
        uint8_t type = 0;
        uint32_t reg = 0;
        if (!rom.rd8(at, &type) || (l.version < 0x50 && !rom.rd32(at + 3, &reg))) [[unlikely]] return NvVbiosTableStatus::Truncated;
        found = by_type ? type == key : reg == key;
        if (found) {
          l.type = type;
          l.reg = reg;
        }
      }
      if (!found) {
        *out = NvVbiosPllLimits{};
        out->version = l.version;
        return NvVbiosTableStatus::Absent;
      }
      Fields e(rom, at);
      if (l.version == 0x30) {
        const uint16_t block = e.u16(1);
        if (!e.ok()) [[unlikely]] return NvVbiosTableStatus::Truncated;
        Fields f(rom, block);
        decode_v20(f, context, 0, 16, 25, 27, true, 28, &l);
        if (!f.ok()) [[unlikely]] return NvVbiosTableStatus::Truncated;
      } else if (l.version == 0x40) {
        const uint16_t block = e.u16(1);
        l.ref_khz = e.mhz(9);
        if (!e.ok()) [[unlikely]] return NvVbiosTableStatus::Truncated;
        Fields f(rom, block);
        l.vco1_min = f.mhz(0);
        l.vco1_max = f.mhz(2);
        l.vco1_in_min = f.mhz(4);
        l.vco1_in_max = f.mhz(6);
        l.m1_min = f.u8(8);
        l.m1_max = f.u8(9);
        l.n1_min = f.u8(10);
        l.n1_max = f.u8(11);
        l.p_min = f.u8(12);
        l.p_max = f.u8(13);
        l.p_max_usable = l.p_max;
        if (!f.ok()) [[unlikely]] return NvVbiosTableStatus::Truncated;
      } else {
        l.ref_khz = e.mhz(1);
        l.vco1_min = e.mhz(5);
        l.vco1_max = e.mhz(7);
        l.vco1_in_min = e.mhz(9);
        l.vco1_in_max = e.mhz(11);
        l.m1_min = e.u8(13);
        l.m1_max = e.u8(14);
        l.n1_min = e.u8(15);
        l.n1_max = e.u8(16);
        l.p_min = e.u8(17);
        l.p_max = e.u8(18);
        l.p_max_usable = l.p_max;
        if (!e.ok()) [[unlikely]] return NvVbiosTableStatus::Truncated;
      }
      break;
    }
    default:
      return NvVbiosTableStatus::UnknownVersion;
  }
  apply_fixups(context, &l);
  *out = l;
  return NvVbiosTableStatus::Ok;
}

// --- Algorithms --------------------------------------------------------------------------------------------------------------------------

uint32_t pll_calc_single(const NvVbiosPllLimits& l, const NvVbiosPllContext& c, uint32_t khz, NvVbiosPllCoefficients* out) {
  *out = NvVbiosPllCoefficients{};
  const uint64_t f = khz, ref = l.ref_khz;
  if (f == 0 || ref == 0) [[unlikely]] return 0;
  uint32_t m_max = l.m1_max;
  if (c.bios_major < 0x60) {
    if (c.chip < 0x17 || c.chip == 0x1a || c.chip == 0x20) {
      if (khz > 250000) m_max = min32(m_max, 6);
      if (khz > 340000) m_max = min32(m_max, 2);
    } else if (c.chip < 0x40) {
      if (khz > 150000) m_max = min32(m_max, 6);
      if (khz > 200000) m_max = min32(m_max, 4);
      if (khz > 340000) m_max = min32(m_max, 2);
    }
  }
  const uint32_t max_p = l.p_max_usable;
  uint64_t vco_min = l.vco1_min, vco_max = l.vco1_max;
  if ((f << max_p) < vco_min) {
    vco_min = f * max_p;   // (sic: max P, not 2^maxP, as the reference does)
    vco_max = vco_min * 2;
  }
  if (f + f / 200 > vco_max) vco_max = f + f / 200;

  uint64_t best = ~uint64_t{0};
  for (uint32_t p = l.p_min; p <= max_p && p < 32; ++p) {
    const uint64_t clk_p = f << p;
    if (clk_p < vco_min) continue;
    if (clk_p > vco_max) break;
    for (uint32_t m = max32(l.m1_min, 1); m <= m_max; ++m) {
      if (ref / m < l.vco1_in_min) break;
      if (ref / m > l.vco1_in_max) continue;
      const uint64_t n = (clk_p * m + ref / 2) / ref;
      if (n < l.n1_min) continue;
      if (n > l.n1_max) break;
      const uint64_t div = uint64_t{1} << p;
      const uint64_t calc = ((n * ref + div / 2) / div + m / 2) / m;
      const uint64_t delta = distance(calc, f);
      if (delta < best) {
        best = delta;
        *out = {static_cast<uint32_t>(n), m, 1, 1, p, 0, static_cast<uint32_t>(calc)};
        if (delta == 0) return out->khz;
      }
    }
  }
  return out->khz;
}

uint32_t pll_calc_double(const NvVbiosPllLimits& l, const NvVbiosPllContext& c, uint32_t khz, NvVbiosPllCoefficients* out) {
  *out = NvVbiosPllCoefficients{};
  const uint64_t f = khz, ref = l.ref_khz;
  if (f == 0 || ref == 0) [[unlikely]] return 0;
  const uint64_t vco2_half = (uint64_t{l.vco2_max} - l.vco2_max / 200) / 2;
  uint32_t log2p = 0;
  while (log2p < l.p_max_usable && log2p < 31 && f <= (vco2_half >> log2p)) ++log2p;
  const uint64_t clk_p = f << log2p;
  uint64_t vco2_max = l.vco2_max;
  if (f + f / 200 > vco2_max) vco2_max = f + f / 200;
  const bool fixed_gain = l.m2_min == l.m2_max && l.n2_min == l.n2_max;

  uint64_t best = ~uint64_t{0};
  for (uint32_t m1 = max32(l.m1_min, 1); m1 <= l.m1_max; ++m1) {
    if (ref / m1 < l.vco1_in_min) break;
    if (ref / m1 > l.vco1_in_max) continue;
    for (uint32_t n1 = l.n1_min; n1 <= l.n1_max; ++n1) {
      const uint64_t vco1 = ref * n1 / m1;
      if (vco1 < l.vco1_min) continue;
      if (vco1 > l.vco1_max) break;
      if (vco1 == 0) continue;
      for (uint32_t m2 = max32(l.m2_min, 1); m2 <= l.m2_max; ++m2) {
        if (vco1 / m2 < l.vco2_in_min) break;
        if (vco1 / m2 > l.vco2_in_max) continue;
        const uint64_t n2 = (clk_p * m2 + vco1 / 2) / vco1;
        if (n2 < l.n2_min) continue;
        if (n2 > l.n2_max) break;
        uint64_t vco2 = vco1;
        if (!fixed_gain) {
          if (c.chip < 0x60) {
            const uint64_t ratio = n2 / m2;
            if (ratio < 4 || ratio > 10) continue;
          }
          vco2 = vco1 * n2 / m2;
          if (vco2 < l.vco2_min) break;
          if (vco2 > vco2_max) continue;
        }
        const uint64_t result = vco2 >> log2p;
        const uint64_t delta = distance(result, f);
        if (delta < best) {
          best = delta;
          *out = {n1, m1, static_cast<uint32_t>(n2), m2, log2p, 0, static_cast<uint32_t>(result)};
          if (delta == 0) return out->khz;
        }
      }
    }
  }
  return out->khz;
}

uint32_t pll_calc_nv04(const NvVbiosPllLimits& limits, const NvVbiosPllContext& context, bool single_stage, uint32_t khz,
                       NvVbiosPllCoefficients* out) {
  if (limits.vco2_max == 0 || single_stage) return pll_calc_single(limits, context, khz, out);
  return pll_calc_double(limits, context, khz, out);
}

uint32_t pll_calc_gt215(const NvVbiosPllLimits& l, uint32_t khz, bool fractional, NvVbiosPllCoefficients* out) {
  *out = NvVbiosPllCoefficients{};
  const int64_t f = khz, ref = l.ref_khz;
  if (f == 0 || ref == 0) [[unlikely]] return 0;
  int64_t p = l.vco1_max / khz;
  p = p < l.p_min ? l.p_min : (p > l.p_max ? l.p_max : p);
  if (p == 0) [[unlikely]] return 0;
  const int64_t in_min = l.vco1_in_min, in_max = l.vco1_in_max == kPllUnlimited ? 0 : l.vco1_in_max;
  int64_t low_m = in_max != 0 ? (ref + in_max) / in_max : 0;
  low_m = low_m > l.m1_min ? low_m : l.m1_min;
  int64_t high_m = in_min != 0 ? (ref + in_min) / in_min : l.m1_max;
  high_m = high_m < l.m1_max ? high_m : l.m1_max;
  low_m = low_m < high_m ? low_m : high_m;
  if (low_m < 1) low_m = 1;

  int64_t best_error = INT64_MAX;
  for (int64_t m = low_m; m <= high_m; ++m) {
    const int64_t t = f * p * m;
    int64_t n = t / ref;
    int64_t rem = t % ref;
    if (fractional) {
      if (rem < ref / 2) {
        --n;
        rem = t - n * ref;
      }
      if (n < l.n1_min) continue;
      if (n > l.n1_max) break;
      const uint32_t fn = static_cast<uint32_t>((((rem << 13) + ref / 2) / ref - 4096) & 0xffff);
      const int64_t fraction = static_cast<int16_t>(fn);
      const int64_t result = ref * (n * 8192 + fraction + 4096) / (8192 * m * p);
      *out = {static_cast<uint32_t>(n), static_cast<uint32_t>(m), 1, 1, static_cast<uint32_t>(p), fn, static_cast<uint32_t>(result)};
      return out->khz;
    }
    if (rem >= ref / 2) ++n;
    if (n < l.n1_min) continue;
    if (n > l.n1_max) break;
    const int64_t result = ref * n / m / p;
    const int64_t error = f > result ? f - result : result - f;
    if (error < best_error) {
      best_error = error;
      *out = {static_cast<uint32_t>(n), static_cast<uint32_t>(m), 1, 1, static_cast<uint32_t>(p), 0, static_cast<uint32_t>(result)};
    }
  }
  return out->khz;
}

// --- Programming -------------------------------------------------------------------------------------------------------------------------

NvVbiosPllGeneration pll_generation(uint16_t chipset) {
  if (chipset < 0x40) return NvVbiosPllGeneration::Nv04;
  if (is_nv40_family(chipset)) return NvVbiosPllGeneration::Nv40;
  if (chipset == 0xa3 || chipset == 0xa5 || chipset == 0xa8 || chipset == 0xaf) return NvVbiosPllGeneration::Gt215;
  if (chipset < 0xc0) return NvVbiosPllGeneration::Nv50;
  if (chipset < 0x140) return NvVbiosPllGeneration::Gf100;
  if (chipset < 0x160) return NvVbiosPllGeneration::Gv100;
  if (chipset < 0x170) return NvVbiosPllGeneration::Tu102;
  return NvVbiosPllGeneration::Ga100;
}

NvVbiosPllStatus program_pll(driver::IRegisterSpace& bar0, NvVbiosPllGeneration generation, const NvVbiosPllLimits& l,
                             const NvVbiosPllCoefficients& c) {
  const uint32_t reg = l.reg;
  switch (generation) {
    case NvVbiosPllGeneration::Nv04:
    case NvVbiosPllGeneration::Nv40:
      // The single-stage register; the two-stage sequences are NV30NV40.md's (section 12 names them there).
      if (l.vco2_max != 0 && (c.n2 != 1 || c.m2 != 1)) return NvVbiosPllStatus::Unsupported;
      if (reg == 0) [[unlikely]] return NvVbiosPllStatus::NoLimits;
      bar0.write32(reg, (c.m1 & 0xff) | (c.n1 & 0xff) << 8 | (c.p & 7) << 16);
      return NvVbiosPllStatus::Ok;
    case NvVbiosPllGeneration::Nv50: {
      if (reg == 0) [[unlikely]] return NvVbiosPllStatus::NoLimits;
      if (is_vpll(l)) {
        bar0.write32(reg, 0x10000611);
        bar0.update32(reg + 4, 0x00ff00ff, (c.m1 & 0xff) << 16 | (c.n1 & 0xff));
        bar0.update32(reg + 8, 0x7fff00ff, (c.p & 7) << 28 | (c.m2 & 0xff) << 16 | (c.n2 & 0xff));
      } else if (l.type == kPllMemory || reg == 0x4008) {
        bar0.update32(reg, 0x01ff0000, (c.p & 7) << 22 | (uint32_t{l.p_bias} & 7) << 19 | (c.p & 7) << 16);
        bar0.write32(reg + 4, (c.n1 & 0xff) << 8 | (c.m1 & 0xff));
      } else {
        bar0.update32(reg, 0x00070000, (c.p & 7) << 16);
        bar0.write32(reg + 4, (c.n1 & 0xff) << 8 | (c.m1 & 0xff));
      }
      return NvVbiosPllStatus::Ok;
    }
    case NvVbiosPllGeneration::Gt215:
      if (!is_vpll(l)) return NvVbiosPllStatus::Unsupported;
      if (reg == 0) [[unlikely]] return NvVbiosPllStatus::NoLimits;
      bar0.write32(reg, 0x50000610);
      bar0.update32(reg + 4, 0x003fffff, (c.p & 0x3f) << 16 | (c.m1 & 0xff) << 8 | (c.n1 & 0xff));
      bar0.write32(reg + 8, c.fn & 0xffff);
      return NvVbiosPllStatus::Ok;
    case NvVbiosPllGeneration::Gf100:
      if (!is_vpll(l)) return NvVbiosPllStatus::Unsupported;
      if (reg == 0) [[unlikely]] return NvVbiosPllStatus::NoLimits;
      bar0.set_bits32(reg + 0x0c, 0x100);
      bar0.write32(reg + 4, (c.p & 0x3f) << 16 | (c.n1 & 0xff) << 8 | (c.m1 & 0xff));
      bar0.write32(reg + 0x10, (c.fn & 0xffff) << 16);
      return NvVbiosPllStatus::Ok;
    case NvVbiosPllGeneration::Gv100:
    case NvVbiosPllGeneration::Tu102:
    case NvVbiosPllGeneration::Ga100: {
      if (l.type < kPllVpll0 || l.type > kPllVpll3) return NvVbiosPllStatus::Unsupported;
      const uint32_t h = 0x40u * (l.type - kPllVpll0);
      if (generation == NvVbiosPllGeneration::Ga100) {
        bar0.write32(0x00ef00 + h, 0x02080004);
        bar0.write32(0x00ef18 + h, (c.n1 & 0xffff) << 16 | (c.fn & 0xffff));
        bar0.write32(0x00ef04 + h, (c.p & 0x3f) << 16 | (c.m1 & 0xff));
        bar0.write32(0x00e9c0 + (h >> 4), 1);
        return NvVbiosPllStatus::Ok;
      }
      bar0.write32(0x00ef10 + h, (c.fn & 0xffff) << 16);
      bar0.write32(0x00ef04 + h, (c.p & 0x3f) << 16 | (c.n1 & 0xff) << 8 | (c.m1 & 0xff));
      if (generation == NvVbiosPllGeneration::Tu102) {
        bar0.write32(0x00ef0c + h, 0x900);
        bar0.write32(0x00ef00 + h, 0x02000014);
      }
      return NvVbiosPllStatus::Ok;
    }
  }
  return NvVbiosPllStatus::Unsupported;
}

NvVbiosPllStatus set_pll(const NvVbiosRom& rom, uint32_t bit_pointer, const NvVbiosPllContext& context, driver::IRegisterSpace& bar0,
                         bool by_type, uint32_t key, uint32_t khz, NvVbiosPllCoefficients* out) {
  NvVbiosPllLimits limits;
  const NvVbiosTableStatus s = find_pll_limits(rom, bit_pointer, context, by_type, key, &limits);
  if (s == NvVbiosTableStatus::Absent && limits.version == 0) {
    if (!fallback_pll_limits(context, by_type, key, &limits)) [[unlikely]] return NvVbiosPllStatus::NoLimits;
  } else if (s == NvVbiosTableStatus::Absent) [[unlikely]] {
    return NvVbiosPllStatus::NoLimits;
  } else if (s != NvVbiosTableStatus::Ok) [[unlikely]] {
    return NvVbiosPllStatus::TableError;
  }
  const NvVbiosPllGeneration generation = pll_generation(context.chipset);
  NvVbiosPllCoefficients c;
  uint32_t result = 0;
  if (generation == NvVbiosPllGeneration::Nv04 || generation == NvVbiosPllGeneration::Nv40 || generation == NvVbiosPllGeneration::Nv50) {
    // On NV50 - G98 only the VPLLs have two stages.
    const bool single = generation == NvVbiosPllGeneration::Nv50 && !is_vpll(limits);
    result = pll_calc_nv04(limits, context, single, khz, &c);
  } else {
    result = pll_calc_gt215(limits, khz, is_vpll(limits), &c);
  }
  if (result == 0) [[unlikely]] return NvVbiosPllStatus::NoSolution;
  if (out != nullptr) *out = c;
  return program_pll(bar0, generation, limits, c);
}

}  // namespace nv_vbios
}  // namespace hardware
