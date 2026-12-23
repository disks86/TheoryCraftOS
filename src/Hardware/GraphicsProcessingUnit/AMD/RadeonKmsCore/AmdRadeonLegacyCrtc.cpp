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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPll.hpp"

namespace hardware::amd_radeon {

namespace {

// LegacyDisplay 1 and 1.1.
constexpr uint32_t kCrtcGenCntl = 0x0050, kCrtcExtCntl = 0x0054, kCrtc2GenCntl = 0x03f8;
constexpr uint32_t kCrtcGenKeep = 0x00718000, kCrtc2GenKeep = 0x00718080;
constexpr uint32_t kCrtcEn = 0x02000000, kCrtcExtDispEn = 0x01000000, kCrtcDispReqEnB = 0x04000000, kCrtcDblScan = 0x1,
                   kCrtcInterlace = 0x2, kCrtcCsync = 0x10, kCrtcFormatMask = 0xf00, kCrtcVstatMask = 0x60000;
constexpr uint32_t kCrtc2VsyncDis = 0x20000000, kCrtc2HsyncDis = 0x10000000, kCrtc2DispDis = 0x00800000, kCrtc2Csync = 0x08000000;
constexpr uint32_t kExtVgaXcrtCntEn = 0x40, kExtHsyncDis = 0x100, kExtVsyncDis = 0x200, kExtDisplayDis = 0x400, kExtCrtOn = 0x8000;
constexpr uint32_t kDispMergeCntl = 0x0d60, kDisp2MergeCntl = 0x0d68, kMergeGrphSelect = 0x100;
constexpr uint32_t kTiming[2] = {0x0200, 0x0300};   // H_TOTAL_DISP; +4 H_SYNC, +8 V_TOTAL, +0xc V_SYNC
constexpr uint32_t kFpH2SyncStrtWid = 0x03c4, kFpV2SyncStrtWid = 0x03c8;
constexpr uint32_t kOverscan = 0x0230;              // OVR_CLR, +4 LEFT_RIGHT, +8 TOP_BOTTOM; CRTC 2 at +0x100
// LegacyDisplay 2.
constexpr uint32_t kCrtcOffset[2] = {0x0224, 0x0324}, kCrtcOffsetCntl[2] = {0x0228, 0x0328}, kCrtcPitch[2] = {0x022c, 0x032c},
                   kDisplayBase[2] = {0x023c, 0x033c}, kTileX0Y0[2] = {0x0350, 0x0358};
constexpr uint32_t kOffsetGuiTrigLeft = 0x10000000, kOffsetXyModeEn = 0x200, kOffsetMicroTileDis = 0x0c00, kOffsetMacroTileEn = 0x8000,
                   kOffsetTileEn = 0x8000;
// 12.3: palette.
constexpr uint32_t kDacCntl2 = 0x007c, kDacCntl2PaletteCrtc2 = 0x20, kPaletteIndex = 0x00b0, kPalette30Data = 0x00b8;
// 12.3: P1PLL (PLL registers).
constexpr uint32_t kPpllCntl = 0x02, kPpllRefDiv = 0x03, kPpllDiv3 = 0x07, kVclkEcpCntl = 0x08, kHtotalCntl = 0x09;
constexpr uint32_t kPllReset = 0x1, kPllSleep = 0x2, kPllAtomicEn = 0x10000, kPllVgaAtomicEn = 0x20000, kPllGainMask = 0x3800;
constexpr uint32_t kPllAtomicUpdate = 0x8000, kRefDivMask = 0x3ff, kR300RefDivAccMask = 0x0ffc0000, kR300RefDivAccShift = 18;
constexpr uint32_t kFbDivMask = 0x7ff, kPostDivMask = 0x70000, kClockSourceMask = 0x3, kClockFromPll = 0x3;
// LegacyDisplay 4: P2PLL.
constexpr uint32_t kP2pllCntl = 0x2a, kP2pllRefDiv = 0x2b, kP2pllDiv0 = 0x2c, kPixclksCntl = 0x2d, kHtotal2Cntl = 0x2e;
// LegacyDisplay 3: RMX.
constexpr uint32_t kFpCrtcHTotalDisp = 0x0250, kFpCrtcVTotalDisp = 0x0254, kFpHorzVertActive = 0x0278, kCrtcMoreCntl = 0x027c,
                   kFpHorzStretch = 0x028c, kFpVertStretch = 0x0290, kFpHSyncStrtWid = 0x02c4, kFpVSyncStrtWid = 0x02c8;
constexpr uint32_t kHorzKeep = 0x70000000 | 0x80000000, kVertKeep = 0x71000000 | 0x80000000, kAutoRatioInc = 0x80000000;
constexpr uint32_t kStretchEnable = 0x02000000, kStretchBlend = 0x04000000;
constexpr uint32_t kMoreHCutoffActive = 0x10, kMoreAutoHorzCenter = 0x4, kMoreAutoVertCenter = 0x8;

uint32_t hsync_word(uint32_t start_field, const LegacyMode& mode) {
  uint32_t width = (mode.hsync_end - mode.hsync_start) / 8;
  width = width == 0 ? 1 : width;
  return (start_field & 0x1fff) | (width & 0x3f) << 16 | (mode.hsync_negative ? 1u << 23 : 0);
}
uint32_t vsync_word(uint32_t start_field, const LegacyMode& mode) {
  uint32_t width = mode.vsync_end - mode.vsync_start;
  width = width == 0 ? 1 : width;
  return (start_field & 0xfff) | (width & 0x1f) << 16 | (mode.vsync_negative ? 1u << 23 : 0);
}

}  // namespace

uint32_t legacy_format_bits_per_pixel(LegacyFormat format) {
  switch (format) {
    case LegacyFormat::C8: return 8;
    case LegacyFormat::Xrgb1555:
    case LegacyFormat::Rgb565: return 16;
    case LegacyFormat::Rgb888: return 24;
    case LegacyFormat::Xrgb8888: return 32;
  }
  return 0;
}

bool AmdRadeonLegacyCrtc::pack_timing(const LegacyMode& m, LegacyTiming* out) {
  // Zero or inverted values, and values that do not fit their fields, cannot be programmed.
  if (m.htotal < 8 || m.hdisplay < 8 || m.hsync_start < 8 || m.hsync_end < m.hsync_start || m.vtotal == 0 || m.vdisplay == 0 ||
      m.vsync_start == 0 || m.vsync_end < m.vsync_start) [[unlikely]] {
    return false;
  }
  if (m.htotal / 8 - 1 > 0x3ff || m.hdisplay / 8 - 1 > 0x1ff || m.hsync_start - 8 > 0x1fff || (m.hsync_end - m.hsync_start) / 8 > 0x3f ||
      m.vtotal - 1 > 0xffff || m.vdisplay - 1 > 0xffff || m.vsync_start - 1 > 0xfff || m.vsync_end - m.vsync_start > 0x1f) [[unlikely]] {
    return false;
  }
  out->h_total_disp = (m.htotal / 8 - 1) | (m.hdisplay / 8 - 1) << 16;
  out->h_sync_strt_wid = hsync_word(m.hsync_start - 8, m);
  out->v_total_disp = (m.vtotal - 1) | (m.vdisplay - 1) << 16;
  out->v_sync_strt_wid = vsync_word(m.vsync_start - 1, m);
  return true;
}

bool AmdRadeonLegacyCrtc::mode_set(uint32_t crtc, const LegacyMode& mode, LegacyFormat format) {
  LegacyTiming timing;
  if (crtc > 1 || legacy_format_bits_per_pixel(format) == 0 || !pack_timing(mode, &timing)) [[unlikely]] return false;
  const AmdRadeonChip& chip = access_.chip();
  const bool rs400 = chip.is(Family::RS400) || chip.is(Family::RS480);
  const uint32_t fmt = static_cast<uint32_t>(format) << 8;
  if (crtc == 0) {
    uint32_t gen = (access_.read(kCrtcGenCntl) & kCrtcGenKeep) | kCrtcExtDispEn | fmt | kCrtcDispReqEnB;
    gen |= (mode.double_scan ? kCrtcDblScan : 0) | (mode.composite_sync ? kCrtcCsync : 0) | (mode.interlace ? kCrtcInterlace : 0);
    gen |= rs400 ? kCrtcEn : 0;
    access_.write(kCrtcGenCntl, gen);
    access_.update(kCrtcExtCntl, kExtVgaXcrtCntEn | kExtVsyncDis | kExtHsyncDis | kExtDisplayDis,
                   kExtVgaXcrtCntEn | kExtVsyncDis | kExtHsyncDis | kExtDisplayDis);
    access_.update(kDispMergeCntl, kMergeGrphSelect, 0);
  } else {
    uint32_t gen = (access_.read(kCrtc2GenCntl) & kCrtc2GenKeep) | fmt | kCrtc2VsyncDis | kCrtc2HsyncDis | kCrtc2DispDis | kCrtcDispReqEnB;
    gen |= (mode.double_scan ? kCrtcDblScan : 0) | (mode.composite_sync ? kCrtc2Csync : 0) | (mode.interlace ? kCrtcInterlace : 0);
    gen |= rs400 ? kCrtcEn : 0;
    access_.write(kCrtc2GenCntl, gen);
    access_.update(kDisp2MergeCntl, kMergeGrphSelect, 0);
  }
  const uint32_t base = kTiming[crtc];
  access_.write(base + 0x0, timing.h_total_disp);
  access_.write(base + 0x4, timing.h_sync_strt_wid);
  access_.write(base + 0x8, timing.v_total_disp);
  access_.write(base + 0xc, timing.v_sync_strt_wid);
  if (crtc == 1) {
    access_.write(kFpH2SyncStrtWid, timing.h_sync_strt_wid);
    access_.write(kFpV2SyncStrtWid, timing.v_sync_strt_wid);
  }
  const uint32_t overscan = kOverscan + crtc * 0x100;
  access_.write(overscan + 0x0, 0);
  access_.write(overscan + 0x4, 0);
  access_.write(overscan + 0x8, 0);
  return true;
}

void AmdRadeonLegacyCrtc::crtc_on(uint32_t crtc) {
  if (crtc == 0) {
    access_.update(kCrtcGenCntl, kCrtcEn | kCrtcDispReqEnB, kCrtcEn);
    const uint32_t crt_on = access_.chip().has(flag::kSingleCrtc) ? kExtCrtOn : 0;
    access_.update(kCrtcExtCntl, kExtDisplayDis | kExtVsyncDis | kExtHsyncDis | crt_on, crt_on);
  } else if (crtc == 1) {
    access_.update(kCrtc2GenCntl, kCrtcEn | kCrtc2DispDis | kCrtc2VsyncDis | kCrtc2HsyncDis | kCrtcDispReqEnB, kCrtcEn);
  }
}

void AmdRadeonLegacyCrtc::crtc_off(uint32_t crtc) {
  if (crtc == 0) {
    access_.update(kCrtcGenCntl, kCrtcEn | kCrtcDispReqEnB, kCrtcDispReqEnB);
    access_.update(kCrtcExtCntl, kExtDisplayDis | kExtVsyncDis | kExtHsyncDis, kExtDisplayDis | kExtVsyncDis | kExtHsyncDis);
  } else if (crtc == 1) {
    const uint32_t off = kCrtc2DispDis | kCrtc2VsyncDis | kCrtc2HsyncDis | kCrtcDispReqEnB;
    access_.update(kCrtc2GenCntl, kCrtcEn | off, off);
  }
}

uint32_t AmdRadeonLegacyCrtc::pitch_register(uint32_t pitch_pixels, uint32_t bits_per_pixel) {
  const uint32_t bytes = bits_per_pixel / 8;
  if (bytes == 0) [[unlikely]] return 0;
  const uint64_t units = (uint64_t{pitch_pixels} * bytes + bytes * 8 - 1) / (bytes * 8);
  if (units > 0x7ff) [[unlikely]] return 0;
  return static_cast<uint32_t>(units | units << 16);
}

LegacySurfaceStatus AmdRadeonLegacyCrtc::set_surface(uint32_t crtc, const LegacySurface& s) {
  if (crtc > 1) [[unlikely]] return LegacySurfaceStatus::BadCrtc;
  const uint32_t bpp = legacy_format_bits_per_pixel(s.format);
  if (bpp == 0) [[unlikely]] return LegacySurfaceStatus::BadFormat;
  if (s.micro_tiled) [[unlikely]] return LegacySurfaceStatus::MicroTiled;
  if (s.address < s.vram_start || s.address - s.vram_start >= kScanoutWindow) [[unlikely]] return LegacySurfaceStatus::OutsideScanoutWindow;
  const uint32_t pitch = pitch_register(s.pitch_pixels, bpp);
  if (s.pitch_pixels == 0 || pitch == 0) [[unlikely]] return LegacySurfaceStatus::BadPitch;
  const bool r300 = access_.chip().r300_class();
  const uint64_t bytes = bpp / 8;

  uint64_t base = s.address - s.vram_start;
  uint32_t offset_cntl = kOffsetGuiTrigLeft;
  uint32_t tile_x0_y0 = 0;
  if (s.macro_tiled) {
    offset_cntl |= r300 ? (kOffsetXyModeEn | kOffsetMicroTileDis | kOffsetMacroTileEn) : kOffsetTileEn;
    if (r300) {
      tile_x0_y0 = (s.x & 0xffff) | (s.y & 0xffff) << 16;
      base &= ~uint64_t{0x7ff};
    } else {
      const uint32_t shift = bpp >> 4;   // 0 for 8 bpp, 1 for 16 (and 24), 2 for 32
      const uint64_t tile = (((uint64_t{s.y} >> 3) * s.pitch_pixels + s.x) >> (8 - shift)) << 11;
      base += tile + ((uint64_t{s.x} << shift) % 256) + ((uint64_t{s.y} % 8) << 8);
      offset_cntl |= s.y % 16;
    }
  } else {
    base += (uint64_t{s.y} * s.pitch_pixels + s.x) * bytes;
  }
  base &= ~uint64_t{7};
  if (base >= kScanoutWindow) [[unlikely]] return LegacySurfaceStatus::OutsideScanoutWindow;

  const uint32_t gen = crtc == 0 ? kCrtcGenCntl : kCrtc2GenCntl;
  access_.update(gen, kCrtcFormatMask | kCrtcVstatMask, static_cast<uint32_t>(s.format) << 8);
  access_.write(kDisplayBase[crtc], static_cast<uint32_t>(s.vram_start));
  if (r300) access_.write(kTileX0Y0[crtc], tile_x0_y0);
  access_.write(kCrtcOffsetCntl[crtc], offset_cntl);
  access_.write(kCrtcOffset[crtc], static_cast<uint32_t>(base));
  access_.write(kCrtcPitch[crtc], pitch);
  return LegacySurfaceStatus::Ok;
}

bool AmdRadeonLegacyCrtc::load_lut(uint32_t crtc, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green,
                                   ArrayView<const uint16_t> blue) {
  if (crtc > 1 || red.size() != 256 || green.size() != 256 || blue.size() != 256) [[unlikely]] return false;
  access_.update(kDacCntl2, kDacCntl2PaletteCrtc2, crtc == 1 ? kDacCntl2PaletteCrtc2 : 0);
  access_.space().write8(kPaletteIndex, 0);
  for (uint32_t i = 0; i < 256; ++i) {
    access_.write(kPalette30Data, (uint32_t{red[i]} >> 6) << 20 | (uint32_t{green[i]} >> 6) << 10 | uint32_t{blue[i]} >> 6);
  }
  return true;
}

uint32_t AmdRadeonLegacyCrtc::pll_gain(uint32_t reference_freq, uint32_t fb_div, uint32_t ref_div) {
  if (ref_div == 0) return 1;
  const uint64_t vco = uint64_t{reference_freq} * fb_div / ref_div;
  return vco >= 30000 ? 7 : vco >= 18000 ? 4 : 1;
}

// Polls the atomic-update bit of a reference-divider PLL register until it reads 0: for `polls` reads, or (polls 0) for at most
// kAtomicFirstWaitUs on the time source. False when it never cleared.
bool AmdRadeonLegacyCrtc::wait_atomic_clear(uint32_t ref_div_reg, uint32_t polls) {
  if (polls != 0) {
    for (uint32_t i = 0; i < polls; ++i) {
      if ((access_.pll_read(ref_div_reg) & kPllAtomicUpdate) == 0) return true;
    }
    return false;
  }
  driver::ITimeSource& time = access_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    if ((access_.pll_read(ref_div_reg) & kPllAtomicUpdate) == 0) return true;
    if (time.now_us() - start >= kAtomicFirstWaitUs) return false;
    time.delay_us(kAtomicFirstPollUs);
  }
}

LegacyPllResult AmdRadeonLegacyCrtc::program_pll(uint32_t crtc, const LegacyPllSettings& p) {
  LegacyPllResult result;
  if (crtc > 1) [[unlikely]] {
    result.status = LegacyPllStatus::BadCrtc;
    return result;
  }
  uint32_t code = 0;
  if (!legacy_post_div_code(p.post_div, &code)) [[unlikely]] {
    result.status = LegacyPllStatus::BadPostDivider;
    return result;
  }
  const uint32_t gain = pll_gain(p.reference_freq, p.fb_div, p.ref_div);
  const uint32_t ref_div = p.ref_div & kRefDivMask, fb_div = p.fb_div & kFbDivMask;
  const AmdRadeonChip& chip = access_.chip();
  driver::ITimeSource& time = access_.time();

  if (crtc == 0) {
    if (chip.mobility()) {
      const uint32_t current_ref = access_.pll_read(kPpllRefDiv) & kRefDivMask;
      const uint32_t current_div = access_.pll_read(kPpllDiv3);
      if (current_ref == ref_div && (current_div & kPostDivMask) >> 16 == code && (current_div & kFbDivMask) == fb_div) {
        access_.select_pll_divider_set(3);
        result.status = LegacyPllStatus::Unchanged;
        return result;
      }
    }
    access_.pll_update(kVclkEcpCntl, kClockSourceMask, 0);
    access_.pll_update(kPpllCntl, kPllReset | kPllAtomicEn | kPllVgaAtomicEn | kPllGainMask,
                       kPllReset | kPllAtomicEn | kPllVgaAtomicEn | gain << 11);
    access_.select_pll_divider_set(3);
    const bool acc_field = chip.r300_class() || chip.is(Family::RS300) || chip.is(Family::RS400) || chip.is(Family::RS480);
    if (acc_field) {
      access_.pll_update(kPpllRefDiv, kR300RefDivAccMask, ref_div << kR300RefDivAccShift);
    } else {
      access_.pll_update(kPpllRefDiv, kRefDivMask, ref_div);
    }
    access_.pll_update(kPpllDiv3, kFbDivMask, fb_div);
    access_.pll_update(kPpllDiv3, kPostDivMask, code << 16);
    result.first_wait_timed_out = !wait_atomic_clear(kPpllRefDiv, 0);
    access_.pll_update(kPpllRefDiv, kPllAtomicUpdate, kPllAtomicUpdate);
    result.second_wait_timed_out = !wait_atomic_clear(kPpllRefDiv, kAtomicSecondPolls);
    access_.pll_write(kHtotalCntl, p.htotal_cntl);
    access_.pll_update(kPpllCntl, kPllReset | kPllSleep | kPllAtomicEn | kPllVgaAtomicEn, 0);
    time.delay_us(kPllLockUs);
    access_.pll_update(kVclkEcpCntl, kClockSourceMask, kClockFromPll);
    return result;
  }
  access_.pll_update(kPixclksCntl, kClockSourceMask, 0);
  access_.pll_update(kP2pllCntl, kPllReset | kPllAtomicEn | kPllGainMask, kPllReset | kPllAtomicEn | gain << 11);
  access_.pll_update(kP2pllRefDiv, kRefDivMask, ref_div);
  access_.pll_update(kP2pllDiv0, kFbDivMask, fb_div);
  access_.pll_update(kP2pllDiv0, kPostDivMask, code << 16);
  result.first_wait_timed_out = !wait_atomic_clear(kP2pllRefDiv, 0);
  access_.pll_update(kP2pllRefDiv, kPllAtomicUpdate, kPllAtomicUpdate);
  result.second_wait_timed_out = !wait_atomic_clear(kP2pllRefDiv, kAtomicSecondPolls);
  access_.pll_write(kHtotal2Cntl, p.htotal_cntl);
  access_.pll_update(kP2pllCntl, kPllReset | kPllSleep | kPllAtomicEn, 0);
  time.delay_us(kPllLockUs);
  access_.pll_update(kPixclksCntl, kClockSourceMask, kClockFromPll);
  return result;
}

bool AmdRadeonLegacyCrtc::rmx_mode_set(const LegacyMode& mode, RmxMode rmx, uint32_t panel_width, uint32_t panel_height) {
  LegacyTiming timing;
  if (!pack_timing(mode, &timing) || (panel_width != 0 && panel_width < 8)) [[unlikely]] return false;
  if (rmx == RmxMode::Center && (mode.hblank_end < mode.hblank_start || mode.vblank_end < mode.vblank_start ||
                                 mode.hsync_start < mode.hblank_start || mode.vsync_start < mode.vblank_start)) [[unlikely]] {
    return false;
  }
  const AmdRadeonChip& chip = access_.chip();
  uint32_t horz = access_.read(kFpHorzStretch) & kHorzKeep;
  uint32_t vert = access_.read(kFpVertStretch) & kVertKeep;
  uint32_t more = chip.is(Family::RS100) || chip.is(Family::RS200) ? kMoreHCutoffActive : 0;
  uint32_t active = 0;
  uint32_t fp_h_total = timing.h_total_disp, fp_v_total = timing.v_total_disp;
  uint32_t fp_h_sync = timing.h_sync_strt_wid, fp_v_sync = timing.v_sync_strt_wid;

  const uint32_t nh = panel_width, nv = panel_height;
  const uint32_t xres = nh != 0 && mode.hdisplay > nh ? nh : mode.hdisplay;
  const uint32_t yres = nv != 0 && mode.vdisplay > nv ? nv : mode.vdisplay;
  const bool hscale = nh != 0 && xres < nh;
  const bool vscale = nv != 0 && yres < nv;
  const uint32_t h_size_field = ((xres / 8 - 1) & 0x1ff) << 16;
  const uint32_t v_size_field = ((yres - 1) & 0xfff) << 12;

  switch (rmx) {
    case RmxMode::Full:
    case RmxMode::Aspect:
      if (hscale) {
        const uint32_t inc = (horz & kAutoRatioInc) != 0 ? 1 : 0;
        const uint32_t ratio = static_cast<uint32_t>(((uint64_t{xres} + inc) * 4096) / nh + 1) & 0xffff;
        horz |= ratio | kStretchBlend | kStretchEnable | ((nh / 8 - 1) & 0x1ff) << 16;
      } else {
        horz |= h_size_field;
      }
      if (vscale) {
        const uint32_t inc = (vert & kAutoRatioInc) != 0 ? 1 : 0;
        const uint32_t ratio = static_cast<uint32_t>(((uint64_t{yres} + inc) * 4096) / nv + 1) & 0xfff;
        vert |= ratio | kStretchEnable | kStretchBlend | ((nv - 1) & 0xfff) << 12;
      } else {
        vert |= v_size_field;
      }
      break;
    case RmxMode::Center: {
      horz |= h_size_field;
      vert |= v_size_field;
      more |= kMoreAutoHorzCenter | kMoreAutoVertCenter;
      const uint32_t hblank = (mode.hblank_end - mode.hblank_start) / 8;
      fp_h_total = (hblank < 110 ? hblank : 110) | ((mode.hdisplay / 8 - 1) & 0x1ff) << 16;
      fp_h_sync = hsync_word((mode.hsync_start - mode.hblank_start) / 8, mode);
      fp_v_total = ((mode.vblank_end - mode.vblank_start) & 0xffff) | ((mode.vdisplay - 1) & 0xffff) << 16;
      fp_v_sync = vsync_word(mode.vsync_start - mode.vblank_start, mode);
      active = (nv & 0xfff) | ((nh / 8) & 0x1ff) << 16;
      break;
    }
    case RmxMode::None:
    default:
      horz |= h_size_field;
      vert |= v_size_field;
      break;
  }
  access_.write(kFpHorzStretch, horz);
  access_.write(kFpVertStretch, vert);
  access_.write(kCrtcMoreCntl, more);
  access_.write(kFpHorzVertActive, active);
  access_.write(kFpHSyncStrtWid, fp_h_sync);
  access_.write(kFpVSyncStrtWid, fp_v_sync);
  access_.write(kFpCrtcHTotalDisp, fp_h_total);
  access_.write(kFpCrtcVTotalDisp, fp_v_total);
  return true;
}

}  // namespace hardware::amd_radeon
