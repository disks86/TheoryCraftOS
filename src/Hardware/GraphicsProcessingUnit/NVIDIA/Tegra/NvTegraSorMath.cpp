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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSorMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"

namespace hardware::nv_tegra {

namespace {

namespace st1 = sor_reg::SOR_STATE1_;
namespace cc = sor_reg::SOR_CLK_CNTRL_;
namespace cfg = sor_reg::SOR_DP_CONFIG0_;

constexpr uint32_t kRates[3] = {kDpRbrKhz, kDpHbrKhz, kDpHbr2Khz};
constexpr uint32_t kLaneCounts[3] = {1, 2, 4};
constexpr uint64_t kPrecision = 100'000;   // f of 12.11

template <uint64_t N>
const tables::SorHdmiSettings* first_row(const tables::SorHdmiSettings (&rows)[N], uint64_t pixel_hz) {
  for (const tables::SorHdmiSettings& row : rows) {
    if (pixel_hz <= row.max_pixel_hz) return &row;
  }
  return nullptr;
}

}  // namespace

const tables::SorHdmiSettings* sor_hdmi_settings(NvTegraSoc soc, uint64_t pixel_hz) {
  switch (soc) {
    case NvTegraSoc::Tegra210: return first_row(tables::kTegra210SorHdmiSettings, pixel_hz);
    case NvTegraSoc::Tegra186: return first_row(tables::kTegra186SorHdmiSettings, pixel_hz);
    case NvTegraSoc::Tegra194: return first_row(tables::kTegra194SorHdmiSettings, pixel_hz);
    default: return nullptr;
  }
}

Optional<NvTegraSorDriveTables> sor_drive_tables(NvTegraSoc soc) {
  NvTegraSorDriveTables t;
  t.post_cursor = &tables::kTegra124SorPostCursor;
  t.tx_pu = &tables::kTegra124SorTxPu;
  switch (soc) {
    case NvTegraSoc::Tegra124:
    case NvTegraSoc::Tegra210:
      t.swing = &tables::kTegra124SorVoltageSwing;
      t.pre_emphasis = &tables::kTegra124SorPreEmphasis;
      return t;
    case NvTegraSoc::Tegra132:
      t.swing = &tables::kTegra124SorVoltageSwing;
      t.pre_emphasis = &tables::kTegra132SorPreEmphasis;
      return t;
    case NvTegraSoc::Tegra186:
    case NvTegraSoc::Tegra194:
      t.swing = &tables::kTegra186SorVoltageSwing;
      t.pre_emphasis = &tables::kTegra186SorPreEmphasis;
      return t;
    default:
      return Optional<NvTegraSorDriveTables>();
  }
}

NvTegraSorLaneDrive sor_lane_drive(const NvTegraSorDriveTables& t, uint32_t vs, uint32_t pe, uint32_t pc) {
  NvTegraSorLaneDrive d;
  if (vs > 3 || pe > 3 || pc > 3 || !t.swing || !t.pre_emphasis || !t.post_cursor || !t.tx_pu) [[unlikely]] return d;
  d.swing = (*t.swing)[pc][vs][pe];
  d.pre_emphasis = (*t.pre_emphasis)[pc][vs][pe];
  d.post_cursor = (*t.post_cursor)[pc][vs][pe];
  d.tx_pu = (*t.tx_pu)[pc][vs][pe];
  return d;
}

uint32_t sor_pixel_depth(uint32_t bpc) {
  switch (bpc) {
    case 6: return st1::SOR_STATE_ASY_PIXELDEPTH_BPP_18_444;
    case 10: return st1::SOR_STATE_ASY_PIXELDEPTH_BPP_30_444;
    case 12: return st1::SOR_STATE_ASY_PIXELDEPTH_BPP_36_444;
    case 16: return st1::SOR_STATE_ASY_PIXELDEPTH_BPP_48_444;
    default: return st1::SOR_STATE_ASY_PIXELDEPTH_BPP_24_444;
  }
}

Optional<NvTegraSorHeadTiming> sor_head_timing(const NvTegraMode& m) {
  if (!mode_timings(m).has_value()) [[unlikely]] return Optional<NvTegraSorHeadTiming>();
  const auto pack = [](uint32_t vertical, uint32_t horizontal) { return (vertical & 0x7FFF) << 16 | (horizontal & 0x7FFF); };
  // (mode_timings ordered the mode, and the sync widths are not 0.)
  const uint32_t vse = m.vsync_end - m.vsync_start - 1, hse = m.hsync_end - m.hsync_start - 1;
  const uint32_t vbe = vse + (m.vtotal - m.vsync_end), hbe = hse + (m.htotal - m.hsync_end);
  NvTegraSorHeadTiming t;
  t.state1 = pack(m.vtotal, m.htotal);
  t.state2 = pack(vse, hse);
  t.state3 = pack(vbe, hbe);
  t.state4 = pack(vbe + m.vdisplay, hbe + m.hdisplay);
  t.state5 = 0x001;
  return t;
}

NvTegraSorHdmiLink sor_hdmi_link(uint64_t pixel_hz) {
  NvTegraSorHdmiLink l;
  const bool fast = pixel_hz >= kSorHdmi2PixelHz;
  l.link_speed = fast ? cc::SOR_CLK_CNTRL_DP_LINK_SPEED_G5_40 : cc::SOR_CLK_CNTRL_DP_LINK_SPEED_G2_70;
  l.link_rate_code = fast ? 20 : 10;
  l.sor_clock_hz = fast ? pixel_hz / 2 : pixel_hz;
  l.scrambling = fast;
  return l;
}

uint32_t sor_hdmi_max_ac_packet(const NvTegraMode& mode) {
  const uint32_t blanking = mode.htotal > mode.hdisplay ? mode.htotal - mode.hdisplay : 0;
  constexpr uint32_t kOverhead = 0x38 + 18;
  const uint32_t value = blanking > kOverhead ? (blanking - kOverhead) / 32 : 0;
  return value < 31 ? value : 31;
}

void sor_audio_pairs(uint32_t fs, NvTegraSorAudioPair (&pairs)[kSorAudioPairs]) {
  constexpr uint32_t kNval[kSorAudioPairs] = {4096, 4704, 9408, 18816, 6144, 12288, 24576};
  constexpr bool kFixed[kSorAudioPairs] = {false, true, true, true, false, false, false};   // the 44.1 kHz family: AVAL 20000 whatever fs
  const uint64_t divisor = uint64_t{128} * fs / 1000;
  for (uint32_t i = 0; i < kSorAudioPairs; ++i) {
    pairs[i].nval = kNval[i];
    pairs[i].aval = kFixed[i] ? 20000u : divisor == 0 ? 0u : static_cast<uint32_t>(uint64_t{24000} * kNval[i] / divisor);
  }
}

uint8_t dp_bandwidth_code(uint32_t rate_khz) {
  switch (rate_khz) {
    case kDpRbrKhz: return 0x06;
    case kDpHbrKhz: return 0x0A;
    case kDpHbr2Khz: return 0x14;
    default: return 0;
  }
}

uint32_t dp_load_adjust(uint32_t rate_khz) {
  switch (rate_khz) {
    case kDpRbrKhz: return 3;
    case kDpHbrKhz: return 4;
    case kDpHbr2Khz: return 6;
    default: return 0;
  }
}

Optional<uint32_t> dp_lower_rate(uint32_t rate_khz) {
  if (rate_khz == kDpHbr2Khz) return kDpHbrKhz;
  if (rate_khz == kDpHbrKhz) return kDpRbrKhz;
  return Optional<uint32_t>();
}

bool dp_rate_supported(uint32_t rate_khz) { return dp_bandwidth_code(rate_khz) != 0; }

Optional<NvTegraDpLink> dp_choose_link(uint32_t mode_khz, uint32_t bpc, uint32_t max_lanes, uint32_t max_rate_khz) {
  if (mode_khz == 0 || bpc == 0) [[unlikely]] return Optional<NvTegraDpLink>();
  const uint64_t requirement = uint64_t{mode_khz} * bpc * 3;
  for (const uint32_t lanes : kLaneCounts) {
    if (lanes > max_lanes) break;
    for (const uint32_t rate : kRates) {
      if (rate > max_rate_khz) break;
      if (uint64_t{lanes} * rate * 8 >= requirement) {
        NvTegraDpLink link;
        link.lanes = lanes;
        link.rate_khz = rate;
        return link;
      }
    }
  }
  return Optional<NvTegraDpLink>();
}

uint32_t dp_aux_read_interval_us(uint8_t field, uint8_t dpcd_revision, bool clock_recovery) {
  const uint32_t units = field > 4 ? 4u : field;
  if (clock_recovery) return (units == 0 || dpcd_revision >= 0x14) ? 100u : units * 4000u;
  return units == 0 ? 400u : units * 4000u;
}

Optional<NvTegraDpTu> dp_transfer_unit(const NvTegraMode& mode, uint32_t bpp, uint32_t lanes, uint32_t rate_khz, bool enhanced_framing) {
  constexpr uint64_t f = kPrecision;
  const uint64_t pclk = uint64_t{mode.clock_khz} * 1000;
  const uint64_t link_rate = uint64_t{rate_khz} * 1000;
  if (pclk == 0 || bpp == 0 || lanes == 0 || link_rate == 0 || mode.hdisplay < 25 || mode.htotal < mode.hdisplay + 7) [[unlikely]] {
    return Optional<NvTegraDpTu>();
  }
  // 1.
  const uint64_t input = pclk * bpp, output = link_rate * 8 * lanes;
  if (input >= output) [[unlikely]] return Optional<NvTegraDpTu>();
  // 2.
  const uint64_t ratio = input * f / output;
  const int64_t num_clocks = static_cast<int64_t>(link_rate * mode.hdisplay / pclk);
  uint64_t best = 64 * f;
  bool found = false;
  NvTegraDpTu tu;
  // 3.
  for (uint32_t size = 64; size >= 32; --size) {
    const uint64_t active_sym = ratio * size;
    const uint64_t active_count = active_sym / f * f;
    uint64_t frac = active_sym - active_count;
    bool polarity = false;
    if (frac >= f / 2) {
      polarity = true;
      frac = f - frac;
    }
    uint32_t active_frac = 0;
    if (frac != 0) {
      frac = f * f / frac;   // 1 / fraction
      if (frac <= 15 * f) {
        active_frac = static_cast<uint32_t>(frac / f) + (polarity ? 1 : 0);
      } else {
        active_frac = polarity ? 1 : 15;
      }
    }
    if (active_frac == 1) polarity = false;
    uint64_t approx;
    if (polarity) approx = active_frac != 0 ? (active_count + uint64_t{active_frac} * (f - 1) * f) / (uint64_t{active_frac} * f) : active_count + f;
    else approx = active_frac != 0 ? active_count + f / active_frac : active_count;
    const int64_t error = (static_cast<int64_t>(active_sym) - static_cast<int64_t>(approx)) / static_cast<int64_t>(size) * num_clocks;
    const uint64_t magnitude = static_cast<uint64_t>(error < 0 ? -error : error);
    if (error <= 0 && magnitude < best) {
      found = true;
      best = magnitude;
      tu.tu_size = size;
      tu.active_count = static_cast<uint32_t>(active_count / f);
      tu.active_frac = active_frac;
      tu.active_polarity = polarity;
      if (error == 0) break;
    }
  }
  if (!found) [[unlikely]] return Optional<NvTegraDpTu>();
  tu.error = best;
  // 4.
  if (tu.active_frac == 0) {
    if (!tu.active_polarity && tu.active_count > 0) --tu.active_count;
    tu.active_polarity = false;
    tu.active_frac = 1;
  }
  // 5. The downstream watermark (16): (ratio x tu x (f - ratio) / f + error) / f + bpp / 4 - 1, capped at 30 and at the symbols per line.
  const uint64_t base = (ratio * tu.tu_size * (f - ratio) / f + best) / f;
  const uint64_t watermark = base + bpp / 4 - 1;
  const uint64_t symbols_per_line = uint64_t{mode.hdisplay} * bpp / (8 * uint64_t{lanes});
  uint64_t capped = watermark;
  if (capped > 30) capped = 30;
  if (capped > symbols_per_line) capped = symbols_per_line;
  tu.watermark = static_cast<uint32_t>(capped);
  tu.watermark_clamped = capped != watermark;
  // 6, 7.
  int64_t hblank = static_cast<int64_t>(uint64_t{mode.htotal - mode.hdisplay - 7} * link_rate / pclk);
  if (enhanced_framing) hblank -= 3;
  hblank -= 12 / static_cast<int64_t>(lanes);
  tu.hblank_symbols = hblank;
  tu.vblank_symbols = static_cast<int64_t>(uint64_t{mode.hdisplay - 25} * link_rate / pclk) - (36 / static_cast<int64_t>(lanes) + 4);
  return tu;
}

NvTegraDpTuWords dp_tu_words(const NvTegraDpTu& tu) {
  NvTegraDpTuWords w;
  w.linkctl_tu = sor_reg::SOR_DP_LINKCTL0_::SOR_DP_LINKCTL_TU_SIZE(tu.tu_size);
  w.config0 = cfg::SOR_DP_CONFIG_WATERMARK(tu.watermark) | cfg::SOR_DP_CONFIG_ACTIVE_SYM_COUNT(tu.active_count) |
              cfg::SOR_DP_CONFIG_ACTIVE_SYM_FRAC(tu.active_frac) | (tu.active_polarity ? cfg::SOR_DP_CONFIG_ACTIVE_SYM_POLARITY : 0) |
              cfg::SOR_DP_CONFIG_ACTIVE_SYM_ENABLE | cfg::SOR_DP_CONFIG_DISPARITY_NEGATIVE;
  w.hblank = static_cast<uint32_t>(tu.hblank_symbols) & 0xFFFF;
  w.vblank = static_cast<uint32_t>(tu.vblank_symbols) & 0xFFFF;
  return w;
}

}  // namespace hardware::nv_tegra
