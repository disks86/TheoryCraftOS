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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyTv.hpp"

namespace hardware::amd_radeon {

namespace {

// 9.2.
constexpr TvTimingSet kSets[4] = {
    {990, 740, 813, 824, 632, 625592, 592, 91, 4, 1022},
    {1144, 706, 812, 824, 669, 696700, 1382, 231, 4, 759},
    {1018, 727, 813, 840, 633, 630627, 347, 14, 8, 1022},
    {1131, 742, 813, 840, 633, 708369, 211, 9, 8, 759},
};

// 9.3 (a 0 ends each table; the rest of the 32-entry buffers stays 0).
constexpr uint16_t kHorNtsc[] = {0x0007, 0x003f, 0x0263, 0x0a24, 0x2a6b, 0x0a36, 0x126d, 0x1bfe, 0x1a8f,
                                 0x1ec7, 0x3863, 0x1bfe, 0x1bfe, 0x1a2a, 0x1e95, 0x0e31, 0x201b, 0};
constexpr uint16_t kVertNtsc[] = {0x2001, 0x200d, 0x1006, 0x0c06, 0x1006, 0x1818, 0x21e3, 0x1006, 0x0c06, 0x1006, 0x1817, 0x21d4, 0x0002, 0};
constexpr uint16_t kHorPal[] = {0x0007, 0x0058, 0x027c, 0x0a31, 0x2a77, 0x0a95, 0x124f, 0x1bfe, 0x1b22,
                                0x1ef9, 0x387c, 0x1bfe, 0x1bfe, 0x1b31, 0x1eb5, 0x0e43, 0x201b, 0};
constexpr uint16_t kVertPal[] = {0x2001, 0x200c, 0x1005, 0x0c05, 0x1005, 0x1401, 0x1821, 0x2240, 0x1005, 0x0c05, 0x1005, 0x1401, 0x1822, 0x2230, 0x0002, 0};
static_assert(sizeof(kHorNtsc) / 2 <= TvRegisters::kCodeEntries && sizeof(kVertPal) / 2 <= TvRegisters::kCodeEntries);
constexpr uint32_t kHorPos1 = 6, kHorPos2 = 8;

// 9.1.
struct StandardConstants {
  uint32_t clock_period, frame_total, lines, zero_size, size_unit;
};
constexpr StandardConstants kNtscConstants = {233, 1, 525, 479166, 9478};
constexpr StandardConstants kPalConstants = {188, 3, 625, 473200, 9360};

// 9.4 and 9.5 flicker filter.
constexpr uint32_t kSlopeLimit[5] = {6, 5, 4, 3, 2};
constexpr uint32_t kSlopeValue[5] = {1, 2, 2, 4, 8};
constexpr uint32_t kYCoefficient[5] = {2, 2, 0, 4, 0};
constexpr uint32_t kYCoefficientEnable[5] = {1, 1, 0, 1, 0};
constexpr uint32_t kFrac = 1u << 13;   // F = 2^13

// Registers.
constexpr uint32_t kTvMasterCntl = 0x0800, kTvRgbCntl = 0x0804, kTvSyncCntl = 0x0808, kTvHtotal = 0x080c, kTvHdisp = 0x0810,
                   kTvHstart = 0x0818, kTvVtotal = 0x0820, kTvVdisp = 0x0824, kTvFtotal = 0x082c, kTvFrestart = 0x0834,
                   kTvHrestart = 0x0838, kTvVrestart = 0x083c, kTvHostWriteData = 0x0844, kTvHostRdWtCntl = 0x0848,
                   kTvVscalerCntl1 = 0x084c, kTvTimingCntl = 0x0850, kTvVscalerCntl2 = 0x0854, kTvYFallCntl = 0x0858,
                   kTvYRiseCntl = 0x085c, kTvYSawToothCntl = 0x0860, kTvGainLimit = 0x0868, kTvLinearGain = 0x086c,
                   kTvModulatorCntl1 = 0x0870, kTvModulatorCntl2 = 0x0874, kTvDacCntl = 0x088c, kTvPreDacMuxCntl = 0x0888,
                   kTvCrcCntl = 0x0890, kTvUvAdr = 0x08ac, kTestDebugMux = 0x0124;
constexpr uint32_t kTvAsyncRst = 0x1, kCrtAsyncRst = 0x2, kRestartPhaseFix = 0x8, kTvFifoAsyncRst = 0x10, kVinAsyncRst = 0x20,
                   kCrtFifoCeEn = 0x200, kTvFifoCeEn = 0x400, kTvclkAlwaysOnb = 0x40000000, kTvOn = 0x80000000;
constexpr uint32_t kHostFifoWt = 0x4000, kHostFifoWtAck = 0x8000;
constexpr uint32_t kTvDacNblank = 0x1, kTvDacNhold = 0x2, kTvDacBgsleep = 0x40, kTvDacStdNtsc = 0x100;
// PLL registers.
constexpr uint32_t kPllTestCntl = 0x13, kTvPllCntl = 0x21, kTvPllCntl1 = 0x22, kHtotalCntlVgaEn = 0x10000000, kPixclksCntl = 0x2d;
constexpr uint32_t kPllMaskReadB = 0x200, kTvpllReset = 0x2, kTvpllSleep = 0x8, kTvclkSrcSelTvpll = 0x40000000, kTvpdcMask = 0xc000;
constexpr uint32_t kPix2clkSrcMask = 0x3, kPix2clkP2pll = 0x3, kPixclkTvSrcSel = 0x100;
constexpr uint32_t kClockCntlDataByte3 = 0x000f;

bool ntsc_dividers(TvStandard s) { return s == TvStandard::Ntsc || s == TvStandard::NtscJ; }
bool ntsc_timing(TvStandard s) { return ntsc_dividers(s) || s == TvStandard::PalM; }
bool ntsc_frame(TvStandard s) { return ntsc_timing(s) || s == TvStandard::Pal60; }

template <uint32_t N>
void copy_table(const uint16_t (&from)[N], uint16_t (&to)[TvRegisters::kCodeEntries]) {
  static_assert(N <= TvRegisters::kCodeEntries);
  for (uint32_t i = 0; i < N; ++i) to[i] = from[i];
}

}  // namespace

const TvTimingSet& AmdRadeonLegacyTv::timing_set(uint32_t index) { return kSets[index & 3]; }

uint32_t AmdRadeonLegacyTv::set_index(TvStandard standard, uint32_t reference_freq) {
  const uint32_t base = reference_freq == kReference27MHz ? 0 : 2;
  return base + (ntsc_timing(standard) ? 0 : 1);
}

bool AmdRadeonLegacyTv::has_tv_out(const AmdRadeonChip& chip) {
  return chip.at_least(Family::RV100) && !chip.is(Family::R200) && chip.legacy_display();
}

bool AmdRadeonLegacyTv::compute(const AmdRadeonChip& chip, TvStandard standard, uint32_t reference_freq, const TvPosition& position,
                                TvSource source, const TvDacAdjust& adjust, TvRegisters* out) {
  const auto in_range = [](int32_t v) { return v >= -5 && v <= 5; };
  if (!has_tv_out(chip) || !in_range(position.h_pos) || !in_range(position.v_pos) || !in_range(position.h_size)) [[unlikely]] {
    return false;
  }
  TvRegisters r;
  r.set = set_index(standard, reference_freq);
  const TvTimingSet& set = kSets[r.set];
  const StandardConstants& size = ntsc_timing(standard) ? kNtscConstants : kPalConstants;
  const StandardConstants& frame = ntsc_frame(standard) ? kNtscConstants : kPalConstants;

  // 9.3: code tables and the horizontal position.
  if (ntsc_frame(standard)) {
    copy_table(kHorNtsc, r.h_code);
    copy_table(kVertNtsc, r.v_code);
  } else {
    copy_table(kHorPal, r.h_code);
    copy_table(kVertPal, r.v_code);
  }
  int32_t h_offset = position.h_pos * 10;
  const uint16_t* originals = kHorPal;
  if (ntsc_timing(standard)) {
    h_offset -= 50;
    originals = kHorNtsc;
  }
  r.h_code[kHorPos1] = static_cast<uint16_t>(static_cast<int32_t>(originals[kHorPos1]) + h_offset);
  r.h_code[kHorPos2] = static_cast<uint16_t>(static_cast<int32_t>(originals[kHorPos2]) - h_offset);

  // 9.4: restart values and the horizontal size.
  const int64_t offset_crtc = int64_t{h_offset} * set.pixels_per_tv_clock_x1000 / 1000;
  const int64_t v_offset = int64_t{set.vtotal} * set.htotal * 2 * position.v_pos / frame.lines;
  uint64_t restart = static_cast<uint64_t>(int64_t{set.default_restart} - v_offset - offset_crtc);
  r.hrestart = static_cast<uint32_t>(restart % set.htotal);
  restart /= set.htotal;
  r.vrestart = static_cast<uint32_t>(restart % set.vtotal);
  restart /= set.vtotal;
  r.frestart = static_cast<uint32_t>(restart % (frame.frame_total + 1));
  const int64_t size_den = int64_t{position.h_size} * size.size_unit + size.zero_size;
  r.h_inc = static_cast<uint32_t>(int64_t{800} * 4096 * size.clock_period / size_den);

  // 9.5.
  r.master_cntl = kVinAsyncRst | kCrtFifoCeEn | kTvFifoCeEn | kTvOn;
  r.master_cntl |= chip.before(Family::R300) ? kTvclkAlwaysOnb : 0;
  r.master_cntl |= ntsc_dividers(standard) ? kRestartPhaseFix : 0;

  r.modulator_cntl1 = 0x800000 | 0x80 | 0x4 | 0x8 | 6u << 28;
  int32_t u_burst = -78, v_burst = 62;
  if (ntsc_dividers(standard)) {
    r.modulator_cntl1 |= 0x46u << 16 | 0x3bu << 8;
    u_burst = -111, v_burst = 0;
  } else if (standard == TvStandard::ScartPal) {
    r.modulator_cntl1 |= 0x40;
    u_burst = 0, v_burst = 0;
  } else {
    r.modulator_cntl1 |= 0x40 | 0x3bu << 16 | 0x3bu << 8;
  }
  r.modulator_cntl2 = (static_cast<uint32_t>(u_burst) & 0x1ff) | (static_cast<uint32_t>(v_burst) & 0x1ff) << 16;

  r.rgb_cntl = 0x20 | 0x4000000 | 0x0bu << 16 | 0x07u << 20 | 3u << 24 | 0xcu << 28;
  r.rgb_cntl |= source == TvSource::Crtc2 ? 0x200 : source == TvSource::Crtc1Rmx ? 0x100 : 0;

  const uint32_t vert_space = uint32_t{set.vtotal} * 2 * 10000 / frame.lines;
  r.uv_inc = vert_space * 16384 / 10000;
  r.vscaler_cntl1_set = (r.uv_inc & 0xffff) | 2u << 26 | (reference_freq == kReference27MHz ? 0x20000000u : 0);
  r.vscaler_cntl2_set = 0x10u << 24 | 0x1 | 0x2 | 0x4 | 0x8;
  r.timing_cntl = ((16384u * 256 * 10 / r.uv_inc + 5) / 10) << 24 | 0x000b0000 | (r.h_inc & 0xfff);

  const bool ntsc_adj = ntsc_frame(standard);
  r.dac_cntl = (ntsc_adj ? adjust.ntsc : adjust.pal) | kTvDacNblank | kTvDacNhold | (ntsc_dividers(standard) ? kTvDacStdNtsc : 0);

  const bool ref27 = reference_freq == kReference27MHz;
  uint32_t m, n, p;
  if (ntsc_dividers(standard)) {
    m = ref27 ? 22 : 33, n = ref27 ? 175 : 693, p = ref27 ? 5 : 7;
  } else {
    m = ref27 ? 113 : 19, n = ref27 ? 668 : 353, p = ref27 ? 3 : 5;
  }
  r.pll_cntl = (m & 0xff) | ((m >> 8) & 0x7) << 18 | (n & 0x1ff) << 8 | ((n >> 9) & 0x3) << 21 | (p & 0xf) << 24;
  r.uv_adr = 0xc8;
  r.ftotal = frame.frame_total;
  r.htotal = set.htotal - 1u;
  r.hdisp = 799;
  r.hstart = set.hstart;
  r.vtotal = set.vtotal - 1u;
  r.vdisp = 599;

  // Flicker filter: the first slope limit equal to the rounded flicker value (at least 3, so always in the table).
  uint32_t flicker = (uint32_t{set.vtotal} * 2 * 1000 / frame.lines + 500) / 1000;
  flicker = flicker < 3 ? 3 : flicker;
  uint32_t i = 0;
  while (i < 5 && kSlopeLimit[i] != flicker) ++i;
  if (i == 5) [[unlikely]] return false;   // a flicker value above 6 (no such timing set): refuse rather than index past the table
  r.flicker = flicker;
  const uint32_t slope = kSlopeValue[i];
  r.y_saw_tooth_cntl = ((vert_space * slope * kFrac + 5001) / 10000 / 8) | (slope * kFrac / 8) << 16;
  r.y_fall_cntl = kYCoefficientEnable[i] << 17 | (kYCoefficient[i] * 256 / 8) << 24 | 0x10000 | ((272 * slope / 8) * kFrac / 1024);
  r.y_rise_cntl = 0x10000 | ((flicker * 1024 - 272) * slope / 8 * kFrac / 1024);
  *out = r;
  return true;
}

bool AmdRadeonLegacyTv::code_table_addresses(uint32_t uv_adr, uint32_t* horizontal, uint32_t* vertical) {
  const uint32_t max_uv = uv_adr & 0xff, table1_bot = (uv_adr >> 8) & 0xff, table3_top = (uv_adr >> 16) & 0xff;
  switch ((uv_adr >> 25) & 3) {
    case 0: *horizontal = 0x1ff; break;
    case 1: *horizontal = table1_bot * 2; break;
    case 2: *horizontal = table3_top * 2; break;
    default: return false;
  }
  switch ((uv_adr >> 27) & 3) {
    case 0: *vertical = max_uv * 2 + 1; break;
    case 1: *vertical = table1_bot * 2 + 1; break;
    case 2: *vertical = table3_top * 2 + 1; break;
    default: return false;
  }
  return true;
}

bool AmdRadeonLegacyTv::fifo_write(uint32_t address, uint32_t value) {
  access_.write(kTvHostWriteData, value);
  access_.write(kTvHostRdWtCntl, address);
  access_.write(kTvHostRdWtCntl, address | kHostFifoWt);
  bool acknowledged = false;
  for (uint32_t i = 0; i < kFifoPolls; ++i) {
    if ((access_.read(kTvHostRdWtCntl) & kHostFifoWtAck) == 0) {
      acknowledged = true;
      break;
    }
  }
  access_.write(kTvHostRdWtCntl, 0);
  return acknowledged;
}

bool AmdRadeonLegacyTv::pll_lock_test(uint32_t tests, uint32_t loops, uint8_t threshold) {
  access_.write(kTestDebugMux, (access_.read(kTestDebugMux) & 0xffff60ff) | 0x100);
  const uint32_t test_cntl = access_.pll_read(kPllTestCntl);
  access_.pll_write(kPllTestCntl, test_cntl & ~kPllMaskReadB);
  bool reached = false;
  access_.with_pll_selected(kPllTestCntl, [&](driver::IRegisterSpace& space) {
    for (uint32_t t = 0; t < tests; ++t) {
      space.write8(kClockCntlDataByte3, 0);
      reached = false;
      for (uint32_t l = 0; l < loops; ++l) {
        if (space.read8(kClockCntlDataByte3) >= threshold) {
          reached = true;
          break;
        }
      }
    }
  });
  access_.pll_write(kPllTestCntl, test_cntl);
  access_.update(kTestDebugMux, 0x1f00, 0);
  return reached;
}

TvProgramResult AmdRadeonLegacyTv::program(const TvRegisters& r) {
  TvProgramResult result;
  const AmdRadeonChip& chip = access_.chip();
  // 1, 2.
  access_.write(kTvMasterCntl, r.master_cntl | kTvAsyncRst | kCrtAsyncRst | kTvFifoAsyncRst);
  const uint32_t power_down = (chip.is(Family::R420) || chip.is(Family::R423) || chip.is(Family::RV410)) ? 0x0e000000 : 0x07000000;
  access_.update(kTvDacCntl, kTvDacNblank | kTvDacBgsleep | power_down, kTvDacBgsleep | power_down);
  // 3: the TV PLL.
  access_.pll_update(kTvPllCntl1, kTvclkSrcSelTvpll, 0);
  access_.pll_write(kTvPllCntl, r.pll_cntl);
  access_.pll_update(kTvPllCntl1, kTvpllReset, kTvpllReset);
  result.lock_tests_short += !pll_lock_test(200, 800, 135);
  access_.pll_update(kTvPllCntl1, kTvpllReset, 0);
  result.lock_tests_short += !pll_lock_test(300, 160, 27);
  result.lock_tests_short += !pll_lock_test(200, 800, 135);
  access_.pll_update(kTvPllCntl1, 0xf, 0);
  access_.pll_update(kTvPllCntl1, kTvclkSrcSelTvpll, kTvclkSrcSelTvpll);
  access_.pll_update(kTvPllCntl1, kTvpdcMask, 1u << 14);
  access_.pll_update(kTvPllCntl1, kTvpllSleep, 0);
  // 4.
  access_.write(kTvRgbCntl, r.rgb_cntl);
  access_.write(kTvHtotal, r.htotal);
  access_.write(kTvHdisp, r.hdisp);
  access_.write(kTvHstart, r.hstart);
  access_.write(kTvVtotal, r.vtotal);
  access_.write(kTvVdisp, r.vdisp);
  access_.write(kTvFtotal, r.ftotal);
  access_.write(kTvVscalerCntl1, (access_.read(kTvVscalerCntl1) & kVscaler1Keep) | r.vscaler_cntl1_set);
  access_.write(kTvVscalerCntl2, (access_.read(kTvVscalerCntl2) & kVscaler2Keep) | r.vscaler_cntl2_set);
  access_.write(kTvYFallCntl, r.y_fall_cntl);
  access_.write(kTvYRiseCntl, r.y_rise_cntl);
  access_.write(kTvYSawToothCntl, r.y_saw_tooth_cntl);
  // 5, 6.
  access_.write(kTvMasterCntl, r.master_cntl | kTvAsyncRst | kCrtAsyncRst);
  access_.write(kTvFrestart, r.frestart);
  access_.write(kTvHrestart, r.hrestart);
  access_.write(kTvVrestart, r.vrestart);
  // 7: the code tables (9.8).
  access_.write(kTvUvAdr, r.uv_adr);
  uint32_t h_address = 0, v_address = 0;
  if (code_table_addresses(r.uv_adr, &h_address, &v_address)) {
    for (uint32_t i = 0; i + 1 < TvRegisters::kCodeEntries; i += 2, --h_address) {
      result.fifo_timeouts += !fifo_write(h_address, uint32_t{r.h_code[i]} << 14 | r.h_code[i + 1]);
      if (r.h_code[i] == 0 || r.h_code[i + 1] == 0) break;
    }
    for (uint32_t i = 0; i + 1 < TvRegisters::kCodeEntries; i += 2, ++v_address) {
      result.fifo_timeouts += !fifo_write(v_address, uint32_t{r.v_code[i + 1]} << 14 | r.v_code[i]);
      if (r.v_code[i] == 0 || r.v_code[i + 1] == 0) break;
    }
  }
  // 8 to 12.
  access_.write(kTvMasterCntl, r.master_cntl | kTvAsyncRst);
  access_.write(kTvSyncCntl, 0x8 | 0x20);
  access_.write(kTvTimingCntl, r.timing_cntl);
  access_.write(kTvModulatorCntl1, r.modulator_cntl1);
  access_.write(kTvModulatorCntl2, r.modulator_cntl2);
  access_.write(kTvPreDacMuxCntl, 0x1 | 0x2 | 0x4 | 0x8);
  access_.write(kTvCrcCntl, 0);
  access_.write(kTvMasterCntl, r.master_cntl);
  access_.write(kTvGainLimit, 0x17fu << 16 | 0x5ff);
  access_.write(kTvLinearGain, 0x100u << 16 | 0x100);
  access_.write(kTvDacCntl, r.dac_cntl);
  return result;
}

LegacyTiming AmdRadeonLegacyTv::crtc_timing(const TvTimingSet& set, const LegacyTiming& current) {
  LegacyTiming t;
  t.h_total_disp = (set.htotal / 8u - 1) | (800u / 8 - 1) << 16;
  t.h_sync_strt_wid = (current.h_sync_strt_wid & ~0x1fffu) | (set.hsync_start / 8u - 1) << 3 | (set.hsync_start & 7u);
  t.v_total_disp = (set.vtotal - 1u) | 599u << 16;
  t.v_sync_strt_wid = (current.v_sync_strt_wid & ~0xfffu) | (set.vsync_start - 1u);
  return t;
}

bool AmdRadeonLegacyTv::apply_crtc_timing(uint32_t crtc, const TvTimingSet& set) {
  if (crtc > 1) [[unlikely]] return false;
  const uint32_t base = crtc == 0 ? 0x0200 : 0x0300;
  LegacyTiming current;
  current.h_sync_strt_wid = access_.read(base + 0x4);
  current.v_sync_strt_wid = access_.read(base + 0xc);
  const LegacyTiming t = crtc_timing(set, current);
  access_.write(base + 0x0, t.h_total_disp);
  access_.write(base + 0x4, t.h_sync_strt_wid);
  access_.write(base + 0x8, t.v_total_disp);
  access_.write(base + 0xc, t.v_sync_strt_wid);
  return true;
}

LegacyPllSettings AmdRadeonLegacyTv::pll_settings(uint32_t crtc, const TvTimingSet& set, uint32_t reference_freq) {
  LegacyPllSettings p;
  p.reference_freq = reference_freq;
  p.ref_div = set.crtc_pll_m;
  p.fb_div = set.crtc_pll_n;
  p.post_div = set.crtc_post_div;
  p.htotal_cntl = (set.htotal & 7u) | (crtc == 0 ? kHtotalCntlVgaEn : 0);
  return p;
}

void AmdRadeonLegacyTv::apply_pixel_clock_source(uint32_t crtc) {
  if (crtc == 0) {
    access_.pll_update(kPixclksCntl, kPix2clkSrcMask | kPixclkTvSrcSel, 0);
    access_.pll_update(kPixclksCntl, kPix2clkSrcMask, kPix2clkP2pll);
  } else {
    access_.pll_update(kPixclksCntl, kPix2clkSrcMask | kPixclkTvSrcSel, kPix2clkP2pll | kPixclkTvSrcSel);
  }
}

}  // namespace hardware::amd_radeon
