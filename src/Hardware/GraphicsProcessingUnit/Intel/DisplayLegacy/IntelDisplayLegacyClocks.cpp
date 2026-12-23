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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

constexpr uint32_t div_round(uint64_t value, uint64_t divisor) {
  return static_cast<uint32_t>((value + divisor / 2) / divisor);
}
constexpr uint32_t div_ceil(uint64_t value, uint64_t divisor) {
  return static_cast<uint32_t>((value + divisor - 1) / divisor);
}

// HPLL VCO rows of section 7.5, in kHz (0 ends a row).
constexpr uint32_t kVcoG33[7] = {3200000, 4000000, 5333333, 4800000, 6400000, 0, 0};
constexpr uint32_t kVcoPineview[7] = {3200000, 4000000, 5333333, 4800000, 2666667, 0, 0};
constexpr uint32_t kVcoI965gm[7] = {3200000, 4000000, 5333333, 6400000, 3333333, 3566667, 4266667};
constexpr uint32_t kVcoG45[7] = {3200000, 4000000, 5333333, 4800000, 0, 0, 0};
constexpr uint32_t kVcoGm45[7] = {3200000, 4000000, 5333333, 6400000, 2666667, 4266667, 0};

// G33/G45 divisor table (VCO 3200, 4000, 4800, 5333 MHz; index 0..5).
struct DivisorRow {
  uint32_t vco;
  uint8_t divisors[6];
};
constexpr DivisorRow kG33Divisors[] = {
    {3200000, {12, 10, 8, 7, 5, 16}},
    {4000000, {14, 12, 10, 8, 6, 20}},
    {4800000, {20, 14, 12, 10, 8, 24}},
    {5333333, {20, 16, 12, 12, 8, 28}},
};
struct DivisorRow3 {
  uint32_t vco;
  uint8_t divisors[3];
};
constexpr DivisorRow3 kI965gmDivisors[] = {
    {3200000, {16, 10, 8}},
    {4000000, {20, 12, 10}},
    {5333333, {24, 16, 14}},
};

constexpr uint32_t kCckVco[4] = {800000, 1600000, 2000000, 2400000};

}  // namespace

ClockStraps read_clock_straps(const IPciBus& bus, const Chip& chip) {
  ClockStraps straps;
  if (display_generation(chip.platform) >= 3 && is_gmch(chip.platform) && !is_vlv_or_chv(chip.platform))
    straps.gcfgc = static_cast<uint16_t>(bus.read32({0, 2, 0}, 0xF0));
  if (chip.platform == Platform::I85x) {
    straps.hpllcc = static_cast<uint8_t>(bus.read32({0, 0, 3}, 0xC0));
    straps.host_bridge_revision = static_cast<uint8_t>(bus.read32({0, 0, 0}, 0x08));
  }
  return straps;
}

Optional<uint32_t> hpll_vco_from_index(const Chip& chip, uint8_t index) {
  const uint32_t* row = nullptr;
  switch (chip.platform) {
    case Platform::G33: row = kVcoG33; break;
    case Platform::Pineview: row = kVcoPineview; break;
    case Platform::I965GM: row = kVcoI965gm; break;
    case Platform::G45: row = kVcoG45; break;
    case Platform::GM45: row = kVcoGm45; break;
    default: return {};
  }
  if (index >= 7 || row[index] == 0) [[unlikely]] return {};
  return row[index];
}

Optional<uint32_t> read_hpll_vco(driver::IRegisterSpace& mmio, const Chip& chip) {
  const bool mobile_register = chip.platform == Platform::Pineview || chip.mobile;
  const uint32_t value = mobile_register ? mmio.read8(reg::kHpllvcoMobile.offset) : mmio.read32(reg::kHpllvco.offset);
  return hpll_vco_from_index(chip, static_cast<uint8_t>(value & 0x7));
}

Optional<uint32_t> gmch_cdclk(const Chip& chip, const ClockStraps& straps, uint32_t vco_khz) {
  const uint32_t gcfgc_index = (straps.gcfgc >> 4) & 0x7;
  switch (chip.platform) {
    case Platform::I830: return 133333u;
    case Platform::I845G: return 200000u;
    case Platform::I865G: return 266667u;
    case Platform::I915G: return 333333u;
    case Platform::I945G:
    case Platform::I965G:
    case Platform::SandyBridge:
    case Platform::IvyBridge: return 400000u;
    case Platform::Ironlake: return 450000u;
    case Platform::I85x: {
      if (straps.host_bridge_revision == 1) return 133333u;
      switch (straps.hpllcc & 0x7) {
        case 0:
        case 1:
        case 4: return 200000u;
        case 7: return 250000u;
        case 2: return 133333u;
        default: return 266667u;   // 3, 5, 6
      }
    }
    case Platform::I915GM:
    case Platform::I945GM: {
      const bool i945 = chip.platform == Platform::I945GM;
      if (straps.gcfgc & 0x80) return 133333u;
      if (gcfgc_index == 4) return i945 ? 320000u : 333333u;
      return i945 ? 200000u : 190000u;
    }
    case Platform::Pineview: {
      constexpr uint32_t kPineview[8] = {266667, 333333, 444444, 0, 0, 200000, 133333, 166667};
      const uint32_t value = kPineview[gcfgc_index];
      if (value == 0) [[unlikely]] return {};
      return value;
    }
    case Platform::G33:
    case Platform::G45: {
      for (const DivisorRow& row : kG33Divisors) {
        if (row.vco == vco_khz && gcfgc_index < 6) return div_round(vco_khz, row.divisors[gcfgc_index]);
      }
      return 190476u;   // outside the table (section 7.5)
    }
    case Platform::I965GM: {
      const uint32_t index = ((straps.gcfgc >> 8) & 0x1F) - 1;   // wraps for 0: outside the table
      for (const DivisorRow3& row : kI965gmDivisors) {
        if (row.vco == vco_khz && index < 3) return div_round(vco_khz, row.divisors[index]);
      }
      return {};
    }
    case Platform::GM45: {
      const bool high = (straps.gcfgc & (1u << 12)) != 0;
      if (vco_khz == 2666667 || vco_khz == 4000000 || vco_khz == 5333333) return high ? 333333u : 222222u;
      if (vco_khz == 3200000) return high ? 320000u : 228571u;
      return {};
    }
    default: return {};
  }
}

Optional<uint32_t> lcpll_cdclk(const Chip& chip, uint32_t lcpll_ctl, bool cdclk_limited) {
  if (!is_ddi(chip.platform)) [[unlikely]] return {};
  if (lcpll_ctl & reg::kLcpllCdSourceFclk) return 800000u;
  if (cdclk_limited) return 450000u;
  const uint32_t frequency = (lcpll_ctl >> 26) & 0x3;
  if (chip.platform == Platform::Haswell) {
    if (frequency == 0) return 450000u;
    return chip.ult || chip.ulx ? 337500u : 540000u;
  }
  constexpr uint32_t kBroadwell[4] = {450000, 540000, 337500, 675000};
  return kBroadwell[frequency];
}

uint32_t cck_hpll_vco(uint32_t cck_fuse) {
  return kCckVco[cck_fuse & 0x3];
}

uint32_t cck_clock(uint32_t vco_khz, uint32_t clock_control) {
  const uint32_t status = (clock_control >> 8) & 0x1F;
  return div_round(uint64_t{vco_khz} * 2, status + 1);
}

Optional<CdclkState> read_cdclk(const Chip& chip, driver::IRegisterSpace& mmio, const IPciBus* bus, Sideband* sideband, const Fuses& fuses) {
  CdclkState state;
  const Platform p = chip.platform;
  if (is_vlv_or_chv(p)) {
    if (!sideband) [[unlikely]] return {};
    uint32_t fuse = 0, control = 0;
    if (sideband->iosf_read(iosf::kCck, cck::kFuse, &fuse) != SidebandStatus::Ok) [[unlikely]] return {};
    if (sideband->iosf_read(iosf::kCck, cck::kDisplayClockControl, &control) != SidebandStatus::Ok) [[unlikely]] return {};
    state.vco = cck_hpll_vco(fuse);
    state.cdclk = cck_clock(state.vco, control);
    return state;
  }
  if (is_ddi(p)) {
    const uint32_t lcpll = mmio.read32(reg::kLcpllCtl.offset);
    if (lcpll == kAllOnes) [[unlikely]] return {};
    const Optional<uint32_t> cdclk = lcpll_cdclk(chip, lcpll, fuses.cdclk_limited);
    if (!cdclk.has_value()) [[unlikely]] return {};
    state.cdclk = *cdclk;
    return state;
  }
  ClockStraps straps;
  const bool needs_config = p == Platform::I85x || p == Platform::I915GM || p == Platform::I945GM || p == Platform::Pineview || p == Platform::G33 ||
                            p == Platform::G45 || p == Platform::I965GM || p == Platform::GM45;
  if (needs_config) {
    if (!bus) [[unlikely]] return {};
    straps = read_clock_straps(*bus, chip);
  }
  if (p == Platform::G33 || p == Platform::G45 || p == Platform::I965GM || p == Platform::GM45) {
    const Optional<uint32_t> vco = read_hpll_vco(mmio, chip);
    state.vco = vco.value_or(0);   // an unknown VCO gives the table's fallback (G33/G45) or no value (i965GM, GM45)
  }
  const Optional<uint32_t> cdclk = gmch_cdclk(chip, straps, state.vco);
  if (!cdclk.has_value()) [[unlikely]] return {};
  state.cdclk = *cdclk;
  return state;
}

uint32_t max_cdclk(const Chip& chip, const Fuses& fuses, uint32_t current) {
  switch (chip.platform) {
    case Platform::Broadwell:
      if (fuses.cdclk_limited || chip.ulx) return 450000;
      return chip.ult ? 540000 : 675000;
    case Platform::Valleyview: return 400000;
    case Platform::Cherryview: return 320000;
    default: return current;
  }
}

uint32_t cdclk_guardband(Platform platform) {
  if (is_ddi(platform)) return 100;
  return platform == Platform::Cherryview ? 95 : 90;
}

uint32_t plane_min_cdclk(Platform platform, uint32_t pixel_rate_khz, const PlaneDemand& plane, uint32_t active_planes, bool double_wide) {
  const uint64_t rate = pixel_rate_khz;
  const uint8_t cpp = plane.bytes_per_pixel;
  uint32_t num = 1, den = 1;
  if (platform == Platform::IvyBridge) {
    const bool scaled = plane.kind == PlaneKind::Sprite && plane.source_width != 0 && plane.destination_width != 0 &&
                        plane.source_width != plane.destination_width;
    if (scaled) {
      if (cpp == 8) num = 12, den = 8;
      else if (cpp == 4) num = 19, den = 16;
      else if (cpp == 2) num = 33, den = 32;
      const uint32_t base = div_ceil(rate * num, den);
      const uint32_t smaller = plane.source_width < plane.destination_width ? plane.source_width : plane.destination_width;
      return div_ceil(uint64_t{base} * plane.source_width, smaller);
    }
    if (active_planes >= 2) {
      if (cpp == 8) num = 10, den = 8;
      else if (cpp == 4) num = 17, den = 16;
    } else if (cpp == 8) {
      num = 9, den = 8;
    }
    return div_ceil(rate * num, den);
  }
  if (is_ddi(platform)) {
    if (cpp == 8) {
      num = active_planes >= 2 ? 10 : 9;
      den = 8;
    }
    return div_ceil(rate * num, den);
  }
  if (is_vlv_or_chv(platform)) {
    if (active_planes >= 3) {
      if (cpp == 8) num = 11, den = 8;
      else if (cpp == 4) num = 18, den = 16;
    } else if (active_planes == 2) {
      if (cpp == 8) num = 10, den = 8;
      else if (cpp == 4) num = 17, den = 16;
    } else if (cpp == 8) {
      num = 10, den = 8;
    }
    return div_ceil(rate * num, den);
  }
  if (plane.kind == PlaneKind::Sprite) {
    // G4x, Ironlake and Sandy Bridge sprites; Gen2 to i965 have none.
    if (!(is_g4x(platform) || platform == Platform::Ironlake || platform == Platform::SandyBridge)) [[unlikely]] return 0;
    uint64_t hscale = uint64_t{1} << 16;
    if (plane.destination_width != 0 && plane.source_width > plane.destination_width)
      hscale = (uint64_t{plane.source_width} << 16) / plane.destination_width;
    const uint32_t whole = static_cast<uint32_t>(hscale >> 16);
    const uint32_t decimate = 31u - static_cast<uint32_t>(__builtin_clz(whole));   // whole >= 1
    hscale >>= decimate;
    const int32_t limit = 9 - static_cast<int32_t>(decimate) - (plane.rgb ? 1 : 0);
    if (limit <= 0) [[unlikely]] return 0xFFFFFFFFu;   // more downscaling than the sprite can do
    return div_ceil(rate * 10 * hscale, uint64_t(limit) << 16);
  }
  // Gen2 to Gen6 primary (`i9xx`).
  if (cpp == 8) num = 10, den = 8;
  if (double_wide) den *= 2;
  return div_ceil(rate * num, den);
}

uint32_t pipe_min_cdclk(Platform platform, const PipeDemand& pipe) {
  const uint64_t rate = pipe.pixel_rate_khz;
  const uint32_t ppc = pipe.double_wide ? 2 : 1;
  uint32_t need = div_ceil(rate * 100, uint64_t{cdclk_guardband(platform)} * ppc);
  const auto raise = [&need](uint32_t value) { need = value > need ? value : need; };
  if (is_ddi(platform) && (pipe.ips || pipe.fbc)) raise(div_ceil(rate * 100, 95));
  if (platform == Platform::Broadwell && pipe.dp_audio && pipe.dp_link_rate_khz >= 540000 && pipe.dp_lanes == 4) raise(432000);
  if (is_vlv_or_chv(platform) && pipe.dp_audio) raise(pipe.dp_link_rate_khz);
  if (platform == Platform::Valleyview && pipe.dsi) raise(320000);
  const uint32_t active = static_cast<uint32_t>(pipe.planes.size());
  for (const PlaneDemand& plane : pipe.planes) raise(plane_min_cdclk(platform, pipe.pixel_rate_khz, plane, active, pipe.double_wide));
  return need;
}

Optional<CdclkChoice> choose_cdclk(Platform platform, ArrayView<const PipeDemand> pipes, uint32_t vco_khz, uint32_t max_cdclk_khz) {
  uint32_t need = 0;
  for (const PipeDemand& pipe : pipes) {
    const uint32_t value = pipe_min_cdclk(platform, pipe);
    need = value > need ? value : need;
  }
  if (need > max_cdclk_khz) [[unlikely]] return {};
  CdclkChoice choice;
  if (platform == Platform::Broadwell) {
    if (need > 540000) choice.cdclk = 675000, choice.voltage_level = 3;
    else if (need > 450000) choice.cdclk = 540000, choice.voltage_level = 1;
    else if (need > 337500) choice.cdclk = 450000, choice.voltage_level = 0;
    else choice.cdclk = 337500, choice.voltage_level = 2;
    return choice;
  }
  if (is_vlv_or_chv(platform)) {
    if (vco_khz == 0) [[unlikely]] return {};
    const uint32_t freq_320 = (uint64_t{vco_khz} * 2) % 320000 != 0 ? 333333 : 320000;
    if (platform == Platform::Valleyview && need > freq_320) choice.cdclk = 400000;
    else if (need > 266667) choice.cdclk = freq_320;
    else if (need > 0) choice.cdclk = 266667;
    else choice.cdclk = 200000;   // only with every pipe off
    if (platform == Platform::Valleyview) {
      choice.voltage_level = choice.cdclk >= 320000 ? 2 : (choice.cdclk >= 266667 ? 1 : 0);
    } else {
      choice.voltage_level = static_cast<uint8_t>(div_round(uint64_t{vco_khz} * 2, choice.cdclk) - 1);
    }
    return choice;
  }
  return {};
}

Optional<uint32_t> fsb_from_clkcfg(const Chip& chip, uint32_t clkcfg) {
  const uint32_t code = clkcfg & 0x7;
  // Mobile parts and Pineview use CLKCFG_FSB_*, desktop parts CLKCFG_FSB_*_ALT where one exists (Registers.md, CLKCFG). Which set
  // applies is not in DisplayLegacy.md; it was resolved from Linux display/intel_dram.c (i9xx_fsb_freq).
  constexpr uint32_t kMobile[8] = {400000, 533333, 800000, 666667, 0, 0, 1066667, 1333333};
  constexpr uint32_t kDesktop[8] = {1066667, 533333, 800000, 666667, 1333333, 400000, 1600000, 0};
  const uint32_t value = (chip.mobile || chip.platform == Platform::Pineview) ? kMobile[code] : kDesktop[code];
  if (value == 0) [[unlikely]] return {};
  return value;
}

Optional<uint32_t> ironlake_fsb_from_csipll0(uint32_t csipll0) {
  switch (csipll0 & 0x3FF) {
    case 0x0C: return 3200000u;
    case 0x0E: return 3733333u;
    case 0x10: return 4266667u;
    case 0x12: return 4800000u;
    case 0x14: return 5333333u;
    case 0x16: return 5866667u;
    case 0x18: return 6400000u;
    default: return {};
  }
}

Optional<uint32_t> read_raw_clock(const Chip& chip, driver::IRegisterSpace& mmio, Sideband* sideband) {
  const Platform p = chip.platform;
  if (is_pch_split(p)) {
    const uint32_t value = mmio.read32(reg::kPchRawclkFreq.offset);
    const uint32_t mhz = value & 0x3FF;
    if (value == kAllOnes || mhz == 0) [[unlikely]] return {};
    return mhz * 1000;
  }
  if (is_vlv_or_chv(p)) {
    if (!sideband) [[unlikely]] return {};
    uint32_t fuse = 0, control = 0;
    if (sideband->iosf_read(iosf::kCck, cck::kFuse, &fuse) != SidebandStatus::Ok) [[unlikely]] return {};
    if (sideband->iosf_read(iosf::kCck, cck::kDisplayReferenceClockControl, &control) != SidebandStatus::Ok) [[unlikely]] return {};
    const uint32_t clock = cck_clock(cck_hpll_vco(fuse), control);
    mmio.write32(reg::kRawclkFreqVlv.offset, div_round(clock, 1000));
    return clock;
  }
  if (is_g4x(p) || p == Platform::Pineview) {
    const uint32_t clkcfg = mmio.read32(reg::kClkcfg.offset);
    if (clkcfg == kAllOnes) [[unlikely]] return {};
    const Optional<uint32_t> fsb = fsb_from_clkcfg(chip, clkcfg);
    if (!fsb.has_value()) [[unlikely]] return {};
    return div_round(*fsb, 4);
  }
  return {};
}

}  // namespace hardware::intel_display_legacy
