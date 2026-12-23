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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyEncoders.hpp"

namespace hardware::amd_radeon {

namespace {

// LegacyDisplay 5: LVDS.
constexpr uint32_t kLvdsGenCntl = 0x02d0, kLvdsPllCntl = 0x02d4, kLvdsSsGenCntl = 0x02ec, kDispPwrMan = 0x0d08;
constexpr uint32_t kLvdsOn = 0x1, kLvdsDisplayDis = 0x2, kLvdsRstFm = 0x40, kLvdsEn = 0x80, kLvdsBlLevelMask = 0xff00,
                   kLvdsBlModEn = 0x10000, kLvdsDigon = 0x40000, kLvdsBlon = 0x80000, kLvdsSelCrtc2 = 0x800000;
constexpr uint32_t kLvdsPllEn = 0x10000, kLvdsPllReset = 0x20000, kLvdsPllSourceMask = 0xc0000, kLvdsPllSourceCrtc2 = 0x40000,
                   kLvdsPllSourceRmx = 0x80000;
constexpr uint32_t kSsDigonMask = 0xf0000, kSsBlonMask = 0xf00000;
constexpr uint32_t kAutoPwrupEn = 0x04000000;
// PLL registers.
constexpr uint32_t kVclkEcpCntl = 0x08, kPixclksCntl = 0x2d;
constexpr uint32_t kPixclkLvdsAlwaysOnb = 0x4000, kPixclkAlwaysOnbs = 0xc0, kPix2clkAlwaysOnbs = 0xc0;
// LegacyDisplay 6: primary DAC.
constexpr uint32_t kCrtcExtCntl = 0x0054, kDacCntl = 0x0058, kDacCntl2 = 0x007c, kDacExtCntl = 0x0280, kDacMacroCntl = 0x0d04,
                   kDispOutputCntl = 0x0d64;
constexpr uint32_t kCrtCrtOn = 0x8000, kDacPdwn = 0x8000, kDacMacroPdwn = 0x70000;
constexpr uint32_t kDacRangeMask = 0x3, kDacKeep = 0x7, kDacRangePs2 = 0x2, kDacCmpEn = 0x8, kDacCmpOutput = 0x80, kDac8BitEn = 0x100,
                   kDacVgaAdrEn = 0x2000, kDacMaskAll = 0xff000000, kDacTvoEn = 0x400;
constexpr uint32_t kDacClkSel = 0x1, kDacSourceMask = 0x3;
constexpr uint32_t kDacForceBlankOffEn = 0x10, kDacForceDataEn = 0x20, kDacForceDataSelRgb = 0xc0;
// LegacyDisplay 7: TV DAC.
constexpr uint32_t kTvDacCntl = 0x088c, kDispHwDebug = 0x0d14, kDispTvOutCntl = 0x0d6c, kGpiopadA = 0x019c, kCrtc2GenCntl = 0x03f8,
                   kTvMasterCntl = 0x0800, kConfigCntl = 0x00e0, kTvPreDacMuxCntl = 0x0888, kFp2GenCntl = 0x0288, kGpioMonid = 0x0068;
constexpr uint32_t kTvDacNblank = 0x1, kTvDacNhold = 0x2, kTvMonitorDetectEn = 0x10, kTvDacBgsleep = 0x40, kTvDacStdMask = 0x300,
                   kTvDacStdPal = 0x0, kTvDacStdNtsc = 0x100, kTvDacStdPs2 = 0x200, kTvDacBandgapMask = 0xf0000,
                   kTvDacAdjMask = 0xf00000, kR420TvDacAdjMask = 0x1f00000, kTvDacPowerDown = 0x07000000,
                   kR420TvDacPowerDown = 0x0e000000, kR420TvDacTvEnable = 0x10000000, kTvDacGDetect = 0x40000000,
                   kTvDacBDetect = 0x80000000;
constexpr uint32_t kDac2ClkSel = 0x2, kDac2CmpEn = 0x80, kDac2CmpOutB = 0x400, kDac2CmpOutput = 0x800;
constexpr uint32_t kTvDacSourceMask = 0xc, kTvDacSourceCrtc2 = 0x4, kTvSourceCrtc = 0x10000;
constexpr uint32_t kTvPathSrcCrtc2 = 0x10000, kCrt2Disp1Sel = 0x20;
constexpr uint32_t kCrtc2CrtOn = 0x80, kCrtc2VsyncTristat = 0x40, kCrtc2PixWidthMask = 0xf00, kCrtc2En = 0x02000000,
                   kCrtc2DispReqEnB = 0x04000000;
constexpr uint32_t kDac2ForceBlankOffEn = 0x1, kDac2ForceDataEn = 0x2, kDac2ForceDataSelRgb = 0xc0, kDac2ForceDataSelG = 0x40;
constexpr uint32_t kTvOn = 0x80000000, kTvAsyncRst = 0x1, kCrtAsyncRst = 0x2, kRestartPhaseFix = 0x8, kTvFifoAsyncRst = 0x10,
                   kCrtFifoCeEn = 0x200, kTvFifoCeEn = 0x400, kTvResyncSelMask = 0xc000;
constexpr uint32_t kPreDacMuxProbe = 0x2 | 0x4 | 0x60 | 0x600 | 0x6000 | 0x109u << 16;
// R200 external DAC probe.
constexpr uint32_t kGpioA0 = 0x1, kGpioY0 = 0x100;
constexpr uint32_t kDispLinTransGrphA = 0x0d80;   // A..F at +4 each
constexpr uint32_t kCrtc2Timing = 0x0300;          // H_TOTAL_DISP, H_SYNC_STRT_WID, V_TOTAL_DISP, V_SYNC_STRT_WID
// LegacyDisplay 8: TMDS.
constexpr uint32_t kFpGenCntl = 0x0284, kTmdsPllCntl = 0x02a8, kTmdsTransmitterCntl = 0x02a4;
constexpr uint32_t kFpFpon = 0x1, kFpTmdsEn = 0x4, kFpPanelFormat = 0x8, kFpSelCrtc2 = 0x2000, kFpSourceMask = 0xc00,
                   kFpSourceCrtc2 = 0x400, kFpSourceRmx = 0x800, kFpDontShadowVpar = 0x10000, kFpDontShadowHend = 0x20000,
                   kFpUseShadowVend = 0x40000, kFpRmxHvsyncEn = 0x100000, kFpDfpSyncSel = 0x200000, kFpLock8Dot = 0x400000,
                   kFpCrtSyncSel = 0x800000, kFpUseShadowEn = 0x1000000, kFpCrtSyncAlt = 0x4000000;
constexpr uint32_t kTmdsPllEn = 0x1, kTmdsPllRst = 0x2, kRv280Bit22 = 1u << 22;
constexpr uint32_t kFp2BlankEn = 0x2, kFp2On = 0x4, kFp2PanelFormat = 0x8, kFp2SrcSelMask = 0x6000, kFp2SrcSelCrtc2 = 0x2000,
                   kFp2SourceTransform = 0xc00, kFp2PadFlopEn = 0x400000, kFp2DvoEn = 0x02000000, kFp2DvoRateSdr = 0x04000000,
                   kR200Fp2DvoRateSdr = 0x08000000, kR300Fp2DvoClockSingle = 0x10000000;
constexpr uint32_t kDispOutDacSourceRmx = 0x2, kDispOutTransformGraphics = 0x10;

bool r200_or_r300(const AmdRadeonChip& chip) { return chip.is(Family::R200) || chip.r300_class(); }

}  // namespace

LvdsPanel lvds_panel_of(const CombiosPanel* panel, bool mac_laptop) {
  LvdsPanel out;
  out.mac_laptop = mac_laptop;
  if (panel == nullptr) return out;
  out.gen_cntl = panel->lvds_gen_cntl;
  out.digon_delay = panel->digon_delay;
  out.blon_delay = panel->blon_delay;
  out.power_delay_ms = panel->power_delay_ms;
  return out;
}

// --- 8.3.

void AmdRadeonLegacyEncoders::prepare() {
  if (scratch_ != nullptr) scratch_->output_lock(true);
}

void AmdRadeonLegacyEncoders::commit() {
  if (scratch_ != nullptr) scratch_->output_lock(false);
}

// --- 5: LVDS.

void AmdRadeonLegacyEncoders::lvds_wait(const LvdsPanel& panel) { access_.time().delay_us(uint64_t{panel.power_delay_ms} * 1000); }

void AmdRadeonLegacyEncoders::lvds_on(const LvdsPanel& panel) {
  access_.update(kDispPwrMan, kAutoPwrupEn, kAutoPwrupEn);
  access_.update(kLvdsPllCntl, kLvdsPllEn, kLvdsPllEn);
  access_.time().delay_us(kLvdsPllSettleUs);
  access_.update(kLvdsPllCntl, kLvdsPllReset, 0);
  uint32_t gen = access_.read(kLvdsGenCntl);
  const uint32_t level = backlight_field_ >= 0 ? static_cast<uint32_t>(backlight_field_) << 8 : gen & kLvdsBlLevelMask;
  gen &= ~(kLvdsDisplayDis | kLvdsBlLevelMask);
  gen |= kLvdsOn | kLvdsEn | kLvdsDigon | kLvdsBlon | level;
  gen |= panel.mac_laptop ? kLvdsBlModEn : 0;
  lvds_wait(panel);
  access_.write(kLvdsGenCntl, gen);
}

void AmdRadeonLegacyEncoders::lvds_off(const LvdsPanel& panel) {
  const uint32_t pixclks = access_.pll_read(kPixclksCntl);
  access_.pll_write(kPixclksCntl, pixclks & ~kPixclkLvdsAlwaysOnb);
  uint32_t gen = access_.read(kLvdsGenCntl) | kLvdsDisplayDis;
  if (panel.mac_laptop) {
    gen &= ~kLvdsBlModEn;
    access_.write(kLvdsGenCntl, gen);
    gen &= ~(kLvdsOn | kLvdsEn);
  } else {
    access_.write(kLvdsGenCntl, gen);
    gen &= ~(kLvdsOn | kLvdsBlon | kLvdsEn | kLvdsDigon);
  }
  lvds_wait(panel);
  access_.write(kLvdsGenCntl, gen);
  access_.pll_write(kPixclksCntl, pixclks);
  lvds_wait(panel);
}

bool AmdRadeonLegacyEncoders::lvds_mode_set(const LvdsPanel& panel, uint32_t crtc, bool rmx) {
  if (crtc > 1) [[unlikely]] return false;
  const AmdRadeonChip& chip = access_.chip();
  uint32_t pll = access_.read(kLvdsPllCntl) & ~kLvdsPllEn;
  uint32_t ss = access_.read(kLvdsSsGenCntl) & ~(kSsDigonMask | kSsBlonMask);
  ss |= (panel.digon_delay & 0xf) << 16 | (panel.blon_delay & 0xf) << 20;
  uint32_t gen = panel.gen_from_register ? access_.read(kLvdsGenCntl) : panel.gen_cntl;
  gen = (gen | kLvdsDisplayDis) & ~(kLvdsOn | kLvdsBlon | kLvdsEn | kLvdsRstFm);
  if (chip.r300_class()) {
    pll &= ~kLvdsPllSourceMask;
    pll |= crtc == 1 ? kLvdsPllSourceCrtc2 : rmx ? kLvdsPllSourceRmx : 0;
  } else {
    gen = crtc == 1 ? gen | kLvdsSelCrtc2 : gen & ~kLvdsSelCrtc2;
  }
  access_.write(kLvdsGenCntl, gen);
  access_.write(kLvdsPllCntl, pll);
  access_.write(kLvdsSsGenCntl, ss);
  if (chip.is(Family::RV410)) access_.pll_park_index();
  return true;
}

bool AmdRadeonLegacyEncoders::backlight_negative(const AmdRadeonChip& chip, uint32_t firmware_level, MacModel mac) {
  if (firmware_level == 0) return true;
  if (firmware_level == 255) return false;
  if (mac != MacModel::None) return true;
  const bool positive_family = chip.is(Family::RV200) || chip.is(Family::RV250) || chip.is(Family::RV280) || chip.is(Family::RV350);
  return !positive_family;
}

void AmdRadeonLegacyEncoders::lvds_backlight_init(MacModel mac) {
  const uint32_t level = (access_.read(kLvdsGenCntl) & kLvdsBlLevelMask) >> 8;
  backlight_negative_ = backlight_negative(access_.chip(), level, mac);
}

void AmdRadeonLegacyEncoders::set_backlight_level(uint8_t level) {
  const uint32_t field = backlight_negative_ ? 255u - level : level;
  backlight_field_ = static_cast<int32_t>(field);
  const uint32_t gen = access_.read(kLvdsGenCntl);
  if ((gen & kLvdsOn) != 0) access_.write(kLvdsGenCntl, (gen & ~kLvdsBlLevelMask) | field << 8);
}

// --- 6: primary DAC.

void AmdRadeonLegacyEncoders::dac_on() {
  if (!access_.chip().has(flag::kSingleCrtc)) access_.update(kCrtcExtCntl, kCrtCrtOn, kCrtCrtOn);
  access_.update(kDacCntl, kDacPdwn, 0);
  access_.update(kDacMacroCntl, kDacMacroPdwn, 0);
}

void AmdRadeonLegacyEncoders::dac_off() {
  if (!access_.chip().has(flag::kSingleCrtc)) access_.update(kCrtcExtCntl, kCrtCrtOn, 0);
  access_.update(kDacCntl, kDacPdwn, kDacPdwn);
  access_.update(kDacMacroCntl, kDacMacroPdwn, kDacMacroPdwn);
}

bool AmdRadeonLegacyEncoders::dac_mode_set(uint32_t crtc, uint32_t ps2_pdac_adj, bool from_bios) {
  if (crtc > 1) [[unlikely]] return false;
  const AmdRadeonChip& chip = access_.chip();
  if (r200_or_r300(chip)) {
    access_.update(kDispOutputCntl, kDacSourceMask, crtc);
  } else {
    access_.update(kDacCntl2, kDacClkSel, crtc);
  }
  const uint32_t dac = (access_.read(kDacCntl) & kDacKeep) | kDacMaskAll | kDacVgaAdrEn | kDac8BitEn;
  access_.write(kDacCntl, dac);
  const uint32_t macro = from_bios ? ps2_pdac_adj : access_.read(kDacMacroCntl);
  access_.write(kDacMacroCntl, macro | kDacMacroPdwn);
  return true;
}

uint32_t AmdRadeonLegacyEncoders::dac_detect_data(const AmdRadeonChip& chip) {
  if (chip.r300_class()) return 0x1b6;
  const bool rv = chip.is(Family::RV100) || chip.is(Family::RV200) || chip.is(Family::RS100) || chip.is(Family::RS200) ||
                  chip.is(Family::RV250) || chip.is(Family::RV280) || chip.is(Family::RS300);
  return rv ? 0x1ac : 0x180;
}

LoadDetect AmdRadeonLegacyEncoders::dac_detect() {
  const AmdRadeonChip& chip = access_.chip();
  if (chip.rn50()) return LoadDetect::Present;   // the server variant's DAC feeds a KVM
  const uint32_t vclk = access_.pll_read(kVclkEcpCntl);
  const uint32_t crtc_ext = access_.read(kCrtcExtCntl);
  const uint32_t dac_ext = access_.read(kDacExtCntl);
  const uint32_t dac = access_.read(kDacCntl);
  const uint32_t macro = access_.read(kDacMacroCntl);

  access_.pll_write(kVclkEcpCntl, vclk & ~kPixclkAlwaysOnbs);
  access_.write(kCrtcExtCntl, crtc_ext | kCrtCrtOn);
  access_.write(kDacExtCntl, kDacForceBlankOffEn | kDacForceDataEn | kDacForceDataSelRgb | dac_detect_data(chip) << 8);
  access_.write(kDacCntl, (dac & ~(kDacRangeMask | kDacPdwn)) | kDacRangePs2 | kDacCmpEn);
  access_.write(kDacMacroCntl, macro & ~kDacMacroPdwn);
  access_.time().delay_us(kDacDetectUs);
  const bool present = (access_.read(kDacCntl) & kDacCmpOutput) != 0;

  access_.write(kDacMacroCntl, macro);
  access_.write(kDacCntl, dac);
  access_.write(kDacExtCntl, dac_ext);
  access_.write(kCrtcExtCntl, crtc_ext);
  access_.pll_write(kVclkEcpCntl, vclk);
  return present ? LoadDetect::Present : LoadDetect::Absent;
}

// --- 7: TV DAC.

bool AmdRadeonLegacyEncoders::r420_tv_dac(const AmdRadeonChip& chip) {
  return chip.is(Family::R420) || chip.is(Family::R423) || chip.is(Family::RV410);
}

uint32_t AmdRadeonLegacyEncoders::tv_dac_power_down_bits(const AmdRadeonChip& chip) {
  return r420_tv_dac(chip) ? kR420TvDacPowerDown : kTvDacPowerDown;
}

void AmdRadeonLegacyEncoders::tv_dac_on(TvDacOutput output) {
  const AmdRadeonChip& chip = access_.chip();
  if (chip.is(Family::R200)) {
    access_.update(kFp2GenCntl, kFp2On | kFp2DvoEn, kFp2On | kFp2DvoEn);
    return;
  }
  if (output == TvDacOutput::Tv) {
    access_.update(kTvMasterCntl, kTvOn, kTvOn);
  } else if (!chip.has(flag::kSingleCrtc)) {
    access_.update(kCrtc2GenCntl, kCrtc2CrtOn, kCrtc2CrtOn);
  }
  access_.update(kTvDacCntl, tv_dac_power_down_bits(chip) | kTvDacBgsleep, 0);
}

void AmdRadeonLegacyEncoders::tv_dac_off(TvDacOutput output) {
  const AmdRadeonChip& chip = access_.chip();
  if (chip.is(Family::R200)) {
    access_.update(kFp2GenCntl, kFp2On | kFp2DvoEn, 0);
    return;
  }
  if (output == TvDacOutput::Tv) {
    access_.update(kTvMasterCntl, kTvOn, 0);
  } else if (!chip.has(flag::kSingleCrtc)) {
    access_.update(kCrtc2GenCntl, kCrtc2CrtOn, 0);
  }
  const uint32_t bits = tv_dac_power_down_bits(chip) | kTvDacBgsleep;
  access_.update(kTvDacCntl, bits, bits);
}

bool AmdRadeonLegacyEncoders::tv_dac_mode_set(uint32_t crtc, TvDacOutput output, TvStandard standard, const TvDacAdjust& adjust) {
  const AmdRadeonChip& chip = access_.chip();
  const bool r200 = chip.is(Family::R200), r300 = chip.r300_class(), tv = output == TvDacOutput::Tv;
  if (crtc > 1 || (r200 && tv)) [[unlikely]] return false;
  const bool older = chip.before(Family::R200);

  if (!r200) {
    const bool r420 = r420_tv_dac(chip);
    uint32_t value = access_.read(kTvDacCntl);
    value &= ~(kTvDacStdMask | kTvDacBandgapMask | (r420 ? kR420TvDacAdjMask | kR420TvDacPowerDown | kR420TvDacTvEnable
                                                           : kTvDacAdjMask | kTvDacPowerDown));
    value |= kTvDacNblank | kTvDacNhold;
    if (tv) {
      const bool ntsc_adj = standard == TvStandard::Ntsc || standard == TvStandard::NtscJ || standard == TvStandard::PalM ||
                            standard == TvStandard::Pal60;
      const bool ntsc_std = standard == TvStandard::Ntsc || standard == TvStandard::NtscJ;
      value |= (ntsc_adj ? adjust.ntsc : adjust.pal) | (ntsc_std ? kTvDacStdNtsc : kTvDacStdPal);
    } else {
      value |= kTvDacStdPs2 | adjust.ps2;
    }
    access_.write(kTvDacCntl, value);
  }

  if (tv) {
    access_.update(kDacCntl, kDacTvoEn, 0);
    if (r300) access_.update(kGpiopadA, 0x1, 0);
    access_.update(kDacCntl2, kDac2ClkSel, 0);
    if (r300) access_.update(kDispOutputCntl, kTvDacSourceMask | kTvSourceCrtc, kTvSourceCrtc);
    if (older) {
      access_.update(kDispHwDebug, kCrt2Disp1Sel, crtc == 0 ? kCrt2Disp1Sel : 0);
    } else {
      access_.update(kDispTvOutCntl, kTvPathSrcCrtc2, crtc == 1 ? kTvPathSrcCrtc2 : 0);
    }
    return true;
  }

  access_.update(kDacCntl2, kDac2ClkSel, kDac2ClkSel);
  if (r300) {
    access_.update(kDispOutputCntl, kTvDacSourceMask, crtc == 1 ? kTvDacSourceCrtc2 : 0);
    access_.update(kGpiopadA, 0x1, 0x1);
  } else if (r200) {
    if (crtc == 0) {
      access_.update(kFp2GenCntl, kFp2SourceTransform | kR200Fp2DvoRateSdr, 0);
    } else {
      access_.update(kFp2GenCntl, kFp2SourceTransform, kFpSourceCrtc2);
    }
  } else {
    access_.update(kDispHwDebug, kCrt2Disp1Sel, crtc == 0 ? kCrt2Disp1Sel : 0);
  }
  return true;
}

LoadDetect AmdRadeonLegacyEncoders::r200_dac_detect() {
  const uint32_t monid = access_.read(kGpioMonid);
  const uint32_t fp2 = access_.read(kFp2GenCntl);
  const uint32_t disp_out = access_.read(kDispOutputCntl);
  const uint32_t crtc2 = access_.read(kCrtc2GenCntl);
  uint32_t lin[6];
  for (uint32_t i = 0; i < 6; ++i) lin[i] = access_.read(kDispLinTransGrphA + i * 4);
  uint32_t timing[4];
  for (uint32_t i = 0; i < 4; ++i) timing[i] = access_.read(kCrtc2Timing + i * 4);

  access_.write(kGpioMonid, monid & ~kGpioA0);
  access_.write(kFp2GenCntl, kFp2On | kFp2PanelFormat | kFp2SourceTransform | kFp2DvoEn | kR200Fp2DvoRateSdr);
  access_.write(kDispOutputCntl, kDispOutDacSourceRmx | kDispOutTransformGraphics);
  access_.write(kCrtc2GenCntl, kCrtc2En | kCrtc2DispReqEnB);
  for (uint32_t i = 0; i < 6; ++i) access_.write(kDispLinTransGrphA + i * 4, (i & 1) != 0 ? 0x3f0 : 0);
  access_.write(kCrtc2Timing + 0x0, 0x01000008);
  access_.write(kCrtc2Timing + 0x4, 0x00000800);
  access_.write(kCrtc2Timing + 0x8, 0x00080001);
  access_.write(kCrtc2Timing + 0xc, 0x00000080);
  bool found = false;
  for (uint32_t i = 0; i < kR200Polls; ++i) {
    if ((access_.read(kGpioMonid) & kGpioY0) != 0) {
      found = true;
      break;
    }
    access_.time().delay_us(kR200PollUs);
  }

  access_.write(kGpioMonid, monid);
  access_.write(kFp2GenCntl, fp2);
  access_.write(kDispOutputCntl, disp_out);
  access_.write(kCrtc2GenCntl, crtc2);
  for (uint32_t i = 0; i < 6; ++i) access_.write(kDispLinTransGrphA + i * 4, lin[i]);
  for (uint32_t i = 0; i < 4; ++i) access_.write(kCrtc2Timing + i * 4, timing[i]);
  return found ? LoadDetect::Present : LoadDetect::Absent;
}

LoadDetect AmdRadeonLegacyEncoders::tv_dac_detect_crt(bool crtc2_free, bool monochrome) {
  if (!crtc2_free) return LoadDetect::Skipped;
  const AmdRadeonChip& chip = access_.chip();
  if (chip.is(Family::R200)) return r200_dac_detect();
  const bool single = chip.has(flag::kSingleCrtc), r300 = chip.r300_class();

  const uint32_t pixclks = access_.pll_read(kPixclksCntl);
  const uint32_t crtc = access_.read(single ? kCrtcExtCntl : kCrtc2GenCntl);
  const uint32_t gpiopad = r300 && !single ? access_.read(kGpiopadA) : 0;
  const uint32_t routing = single ? 0 : access_.read(r300 ? kDispOutputCntl : kDispHwDebug);
  const uint32_t tv_dac = access_.read(kTvDacCntl);
  const uint32_t dac_ext = access_.read(kDacExtCntl);
  const uint32_t dac2 = access_.read(kDacCntl2);

  access_.pll_write(kPixclksCntl, pixclks & ~kPix2clkAlwaysOnbs);
  if (single) {
    access_.write(kCrtcExtCntl, crtc | kCrtCrtOn);
  } else {
    access_.write(kCrtc2GenCntl, (crtc & ~kCrtc2PixWidthMask) | 2u << 8 | kCrtc2CrtOn);
    if (r300) {
      access_.write(kGpiopadA, gpiopad | 0x1);
      access_.write(kDispOutputCntl, (routing & ~kTvDacSourceMask) | kTvDacSourceCrtc2);
    } else {
      access_.write(kDispHwDebug, routing & ~kCrt2Disp1Sel);
    }
  }
  access_.write(kTvDacCntl, kTvDacNblank | kTvDacNhold | kTvMonitorDetectEn | kTvDacStdPs2);
  const uint32_t data = r300 ? 0x1b6 : 0x180;
  access_.write(kDacExtCntl, kDac2ForceBlankOffEn | kDac2ForceDataEn | (monochrome ? kDac2ForceDataSelG : kDac2ForceDataSelRgb) |
                                 data << 8);
  access_.write(kDacCntl2, dac2 | kDac2ClkSel | kDac2CmpEn);
  access_.time().delay_us(kTvDacCrtDetectUs);
  const bool present = (access_.read(kDacCntl2) & (r300 ? kDac2CmpOutB : kDac2CmpOutput)) != 0;

  access_.write(kDacCntl2, dac2);
  access_.write(kDacExtCntl, dac_ext);
  access_.write(kTvDacCntl, tv_dac);
  if (single) {
    access_.write(kCrtcExtCntl, crtc);
  } else {
    access_.write(r300 ? kDispOutputCntl : kDispHwDebug, routing);
    if (r300) access_.write(kGpiopadA, gpiopad);
    access_.write(kCrtc2GenCntl, crtc);
  }
  access_.pll_write(kPixclksCntl, pixclks);
  return present ? LoadDetect::Present : LoadDetect::Absent;
}

LoadDetect AmdRadeonLegacyEncoders::tv_dac_detect_tv(bool crtc2_free) {
  const AmdRadeonChip& chip = access_.chip();
  if (!crtc2_free || chip.is(Family::R200) || chip.is(Family::RS400) || chip.is(Family::RS480)) return LoadDetect::Skipped;
  driver::ITimeSource& time = access_.time();
  constexpr uint32_t kDetect = kTvDacGDetect | kTvDacBDetect;
  bool present = false;
  if (chip.r300_class()) {
    const uint32_t gpiopad = access_.read(kGpiopadA);
    const uint32_t dac2 = access_.read(kDacCntl2);
    const uint32_t crtc2 = access_.read(kCrtc2GenCntl);
    const uint32_t dac_ext = access_.read(kDacExtCntl);
    const uint32_t tv_dac = access_.read(kTvDacCntl);
    const uint32_t disp_out = access_.read(kDispOutputCntl);

    access_.write(kGpiopadA, gpiopad & ~0x1u);
    access_.write(kDacCntl2, kDac2ClkSel);
    access_.write(kCrtc2GenCntl, kCrtc2CrtOn | kCrtc2VsyncTristat);
    access_.write(kDispOutputCntl, (disp_out & ~kTvDacSourceMask) | kTvDacSourceCrtc2);
    access_.write(kDacExtCntl, kDac2ForceBlankOffEn | kDac2ForceDataEn | kDac2ForceDataSelRgb | 0xecu << 8);
    const uint32_t base = kTvDacStdNtsc | 8u << 16 | 6u << 20;
    access_.write(kTvDacCntl, base);
    (void)access_.read(kTvDacCntl);
    time.delay_us(kTvProbeFirstUs);
    access_.write(kTvDacCntl, base | kTvDacNblank | kTvDacNhold | kTvMonitorDetectEn);
    (void)access_.read(kTvDacCntl);
    time.delay_us(kTvProbeSecondUs);
    present = (access_.read(kTvDacCntl) & kDetect) != 0;

    access_.write(kDispOutputCntl, disp_out);
    access_.write(kTvDacCntl, tv_dac);
    access_.write(kDacExtCntl, dac_ext);
    access_.write(kCrtc2GenCntl, crtc2);
    access_.write(kDacCntl2, dac2);
    access_.write(kGpiopadA, gpiopad);
  } else {
    const uint32_t dac2 = access_.read(kDacCntl2);
    const uint32_t master = access_.read(kTvMasterCntl);
    const uint32_t tv_dac = access_.read(kTvDacCntl);
    const uint32_t config = access_.read(kConfigCntl);
    const uint32_t mux = access_.read(kTvPreDacMuxCntl);

    access_.write(kDacCntl2, dac2 & ~kDac2ClkSel);
    uint32_t m = master | kTvOn | kTvFifoAsyncRst | kCrtAsyncRst;
    m &= ~(kTvAsyncRst | kRestartPhaseFix | kCrtFifoCeEn | kTvFifoCeEn | kTvResyncSelMask);
    access_.write(kTvMasterCntl, m);
    const uint32_t adjust = (config & 0xf0000) != 0 ? 4u : 8u;
    access_.write(kTvDacCntl, kTvDacNblank | kTvDacNhold | kTvMonitorDetectEn | kTvDacStdNtsc | 8u << 16 | adjust << 20);
    access_.write(kTvPreDacMuxCntl, kPreDacMuxProbe);
    time.delay_us(kTvProbeOlderUs);
    present = (access_.read(kTvDacCntl) & kDetect) != 0;

    access_.write(kTvPreDacMuxCntl, mux);
    access_.write(kTvMasterCntl, master);
    access_.write(kTvDacCntl, tv_dac);
    access_.write(kDacCntl2, dac2);
  }
  return present ? LoadDetect::Present : LoadDetect::Absent;
}

// --- 8.1: internal TMDS.

void AmdRadeonLegacyEncoders::tmds_on() { access_.update(kFpGenCntl, kFpFpon | kFpTmdsEn, kFpFpon | kFpTmdsEn); }

void AmdRadeonLegacyEncoders::tmds_off() { access_.update(kFpGenCntl, kFpFpon | kFpTmdsEn, 0); }

uint32_t AmdRadeonLegacyEncoders::tmds_pll_value(const AmdRadeonChip& chip, uint32_t current, uint32_t clock_khz,
                                                 const TmdsPllTable& table) {
  const bool rv280 = chip.is(Family::RV280);
  uint32_t value = current & 0xfffff;
  if (rv280) {
    value ^= kRv280Bit22;
    current ^= kRv280Bit22;
  }
  const uint32_t clock = clock_khz / 10;
  for (const TmdsPllTable::Entry& entry : table.entries) {
    if (entry.freq == 0) break;
    if (clock < entry.freq) {
      value = entry.value;
      break;
    }
  }
  if (chip.r300_class() || rv280) {
    if ((value & 0xfff00000) != 0) return value;
    return (current & 0xfff00000) | value;
  }
  return value;
}

bool AmdRadeonLegacyEncoders::tmds_mode_set(uint32_t crtc, uint32_t clock_khz, const TmdsPllTable& table, bool rmx) {
  if (crtc > 1) [[unlikely]] return false;
  const AmdRadeonChip& chip = access_.chip();
  const uint32_t pll = tmds_pll_value(chip, access_.read(kTmdsPllCntl), clock_khz, table);
  uint32_t transmitter = access_.read(kTmdsTransmitterCntl) & ~kTmdsPllRst;
  const bool pll_off = chip.is(Family::R100) || chip.is(Family::R200) || chip.r300_class();
  transmitter = pll_off ? transmitter & ~kTmdsPllEn : transmitter | kTmdsPllEn;
  uint32_t fp = access_.read(kFpGenCntl);
  fp &= ~(kFpFpon | kFpTmdsEn | kFpRmxHvsyncEn | kFpDfpSyncSel | kFpCrtSyncSel | kFpLock8Dot | kFpUseShadowEn | kFpUseShadowVend |
          kFpCrtSyncAlt);
  fp |= kFpDontShadowVpar | kFpDontShadowHend | kFpPanelFormat;
  if (r200_or_r300(chip)) {
    fp = (fp & ~kFpSourceMask) | (crtc == 1 ? kFpSourceCrtc2 : rmx ? kFpSourceRmx : 0);
  } else {
    fp = crtc == 1 ? fp | kFpSelCrtc2 : fp & ~kFpSelCrtc2;
  }
  access_.write(kTmdsPllCntl, pll);
  access_.write(kTmdsTransmitterCntl, transmitter);
  access_.write(kFpGenCntl, fp);
  return true;
}

// --- 8.2: external TMDS.

bool AmdRadeonLegacyEncoders::pad_flop_quirk(const AmdRadeonChip& chip) {
  return chip.device_id() == 0x4850 && chip.subsystem_vendor() == 0x1028 && chip.subsystem_device() == 0x2001;
}

void AmdRadeonLegacyEncoders::ext_tmds_on() {
  const uint32_t dvo = access_.chip().at_least(Family::R200) ? kFp2DvoEn : 0;
  access_.update(kFp2GenCntl, kFp2BlankEn | kFp2On | dvo, kFp2On | dvo);
}

void AmdRadeonLegacyEncoders::ext_tmds_off() { access_.update(kFp2GenCntl, kFp2BlankEn | kFp2On | kFp2DvoEn, kFp2BlankEn); }

ScriptStatus AmdRadeonLegacyEncoders::ext_tmds_mode_set(uint32_t crtc, bool rmx, AmdRadeonCombiosScripts* scripts,
                                                        const ExternalTmds& tmds) {
  if (crtc > 1) [[unlikely]] return ScriptStatus::Absent;
  const AmdRadeonChip& chip = access_.chip();
  uint32_t fp2 = access_.read(kFp2GenCntl) | kFp2PanelFormat;
  fp2 &= ~(kFp2On | kFp2DvoEn | (chip.is(Family::R200) ? kR200Fp2DvoRateSdr : kFp2DvoRateSdr));
  if (chip.r300_class()) {
    fp2 |= kR300Fp2DvoClockSingle | (pad_flop_quirk(chip) ? 0 : kFp2PadFlopEn);
  }
  if (chip.at_least(Family::R200)) {
    fp2 = (fp2 & ~kFp2SourceTransform) | (crtc == 1 ? kFpSourceCrtc2 : rmx ? kFpSourceRmx : 0);
  } else {
    fp2 = (fp2 & ~kFp2SrcSelMask) | (crtc == 1 ? kFp2SrcSelCrtc2 : 0);
  }
  access_.write(kFp2GenCntl, fp2);
  if (scripts == nullptr) return ScriptStatus::Ok;
  return scripts->external_tmds_init(tmds);
}

}  // namespace hardware::amd_radeon
