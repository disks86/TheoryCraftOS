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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScanout.hpp"

namespace hardware::amd_radeon {

namespace {

// 5.3: DCE4 and later (CRTC 0; add the CRTC offset).
constexpr uint32_t kDce4CrtcOffsets[6] = {0x0000, 0x0c00, 0x9800, 0xa400, 0xb000, 0xbc00};
constexpr uint32_t kDce4VgaControl[6] = {0x0330, 0x0338, 0x03e0, 0x03e4, 0x03e8, 0x03ec};
constexpr uint32_t kGrphEnable = 0x6800, kGrphControl = 0x6804, kGrphLut10BitBypass = 0x6808, kGrphSwapControl = 0x680c,
                   kGrphPrimary = 0x6810, kGrphSecondary = 0x6814, kGrphPitch = 0x6818, kGrphPrimaryHigh = 0x681c,
                   kGrphSecondaryHigh = 0x6820, kGrphOffsetX = 0x6824, kGrphOffsetY = 0x6828, kGrphXStart = 0x682c,
                   kGrphYStart = 0x6830, kGrphXEnd = 0x6834, kGrphYEnd = 0x6838, kGrphUpdate = 0x6844, kGrphFlipControl = 0x6848;
constexpr uint32_t kDesktopHeight = 0x6b04, kLbDesktopHeight = 0x6b0c, kViewportStart = 0x6d70, kViewportSize = 0x6d74,
                   kMasterUpdateMode = 0x6ef8, kCrtcVBlankStartEnd = 0x6e34, kCrtcStatusPosition = 0x6e90;
constexpr uint32_t kLutRwMode = 0x69e0, kLutRwIndex = 0x69e4, kLut30Color = 0x69f0, kLutWriteEnMask = 0x69f8, kLutControl = 0x6a00,
                   kLutBlackBlue = 0x6a04, kLutWhiteBlue = 0x6a10;
constexpr uint32_t kInputGammaControl = 0x6840, kPrescaleGrphControl = 0x68b4, kPrescaleOvlControl = 0x68c4,
                   kInputCscControl = 0x68d4, kOutputCscControl = 0x68f0, kDenormControl = 0x6940, kDegammaControl = 0x6960,
                   kGamutRemapControl = 0x6964, kRegammaControl = 0x6a80, kAlphaControl = 0x6af0;
constexpr uint32_t kPrescaleBypass = 0x10, kCursorAlphaBlend = 0x2;
// 5.3: AVIVO (CRTC 2 at +0x800).
constexpr uint32_t kAvivoVgaControl[2] = {0x0330, 0x0338};
constexpr uint32_t kD1GrphEnable = 0x6100, kD1GrphControl = 0x6104, kD1GrphLutSel = 0x6108, kD1GrphSwapControl = 0x610c,
                   kD1GrphPrimary = 0x6110, kD1GrphSecondary = 0x6118, kD1GrphPitch = 0x6120, kD1GrphOffsetX = 0x6124,
                   kD1GrphOffsetY = 0x6128, kD1GrphXStart = 0x612c, kD1GrphYStart = 0x6130, kD1GrphXEnd = 0x6134,
                   kD1GrphYEnd = 0x6138, kD1GrphUpdate = 0x6144, kD1GrphFlipControl = 0x6148;
constexpr uint32_t kR700PrimaryHigh[2] = {0x6914, 0x6114}, kR700SecondaryHigh[2] = {0x691c, 0x611c};   // Registers companion
constexpr uint32_t kD1ModeMasterUpdateMode = 0x60e4, kD1ModeDesktopHeight = 0x652c, kD1ModeViewportStart = 0x6580,
                   kD1ModeViewportSize = 0x6584, kD1CrtcVBlankStartEnd = 0x6024, kD1CrtcStatusPosition = 0x60a0;
constexpr uint32_t kDcLutRwSelect = 0x6480, kDcLutRwMode = 0x6484, kDcLutRwIndex = 0x6488, kDcLut30Color = 0x6494,
                   kDcLutWriteEnMask = 0x649c, kDcLutaControl = 0x64c0, kDcLutaBlackBlue = 0x64c4, kDcLutaWhiteBlue = 0x64d0;
// 5.3: legacy.
constexpr uint32_t kCrtcStatus[2] = {0x005c, 0x03fc}, kCrtcVTotalDisp[2] = {0x0208, 0x0308}, kCrtcVlineCrntVline[2] = {0x0210, 0x0310};
// Fields.
constexpr uint32_t kUpdatePending = 0x4, kUpdateLock = 0x10000, kLutBypassBit = 0x100;
constexpr uint32_t kArrayMode1D = 2, kArrayMode2D = 4, kArrayModeShift = 20;
constexpr uint32_t kAvivoSwapRb = 0x10000, kAvivoTiled = 0x100000, kAvivoMacroAddressMode = 0x200000;
constexpr uint32_t kCrossbarSwap = 2u << 4 | 2u << 8;   // red and blue crossbars = 2

constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;

struct FormatCode {
  uint8_t depth;
  uint8_t format;
  bool valid;
};

// 12.6 table (DCE4 and later) and the AVIVO codes.
FormatCode dce4_format(ScanoutFormat f) {
  switch (f) {
    case ScanoutFormat::C8: return {0, 0, true};
    case ScanoutFormat::Rgb4444: return {1, 2, true};
    case ScanoutFormat::Rgb1555: return {1, 0, true};
    case ScanoutFormat::Bgr5551: return {1, 5, true};
    case ScanoutFormat::Rgb565: return {1, 1, true};
    case ScanoutFormat::Rgb8888: return {2, 0, true};
    case ScanoutFormat::Rgb2101010: return {2, 1, true};
    case ScanoutFormat::Bgr1010102: return {2, 4, true};
  }
  return {0, 0, false};
}

FormatCode avivo_format(ScanoutFormat f) {
  switch (f) {
    case ScanoutFormat::C8: return {0, 0, true};
    case ScanoutFormat::Rgb1555: return {1, 0, true};
    case ScanoutFormat::Rgb565: return {1, 1, true};
    case ScanoutFormat::Rgb4444: return {1, 2, true};
    case ScanoutFormat::Rgb8888: return {2, 0, true};
    case ScanoutFormat::Rgb2101010: return {2, 1, true};
    case ScanoutFormat::Bgr5551:
    case ScanoutFormat::Bgr1010102: return {0, 0, false};
  }
  return {0, 0, false};
}

bool lut_bypass_format(ScanoutFormat f) { return f == ScanoutFormat::Rgb2101010 || f == ScanoutFormat::Bgr1010102; }

uint32_t endian_swap(uint32_t bytes_per_pixel) {
  if (!kBigEndianHost) return 0;
  return bytes_per_pixel == 2 ? 1u : bytes_per_pixel == 4 ? 2u : 0u;
}

uint32_t lut_word(uint16_t red, uint16_t green, uint16_t blue) {
  return uint32_t{static_cast<uint16_t>(red >> 6)} << 20 | uint32_t{static_cast<uint16_t>(green >> 6)} << 10 | (blue >> 6);
}

}  // namespace

uint32_t scanout_bytes_per_pixel(ScanoutFormat format) {
  switch (format) {
    case ScanoutFormat::C8: return 1;
    case ScanoutFormat::Rgb4444:
    case ScanoutFormat::Rgb1555:
    case ScanoutFormat::Bgr5551:
    case ScanoutFormat::Rgb565: return 2;
    case ScanoutFormat::Rgb8888:
    case ScanoutFormat::Rgb2101010:
    case ScanoutFormat::Bgr1010102: return 4;
  }
  return 0;
}

bool AmdRadeonScanout::crtc_valid(const AmdRadeonChip& chip, uint32_t crtc) {
  if (!chip.has_display()) [[unlikely]] return false;
  return crtc < chip.crtc_count() && crtc < (chip.dce4() ? 6u : 2u);
}

uint32_t AmdRadeonScanout::dce4_offset() const { return kDce4CrtcOffsets[crtc_]; }

ScanoutStatus AmdRadeonScanout::compute(const ScanoutSurface& s, const AmdRadeonInfoFacts& facts, ScanoutWords* out) const {
  const AmdRadeonChip& chip = access_.chip();
  if (!crtc_valid(chip, crtc_) || !chip.avivo()) [[unlikely]] return ScanoutStatus::BadCrtc;
  const uint32_t bpp = scanout_bytes_per_pixel(s.format);
  const FormatCode code = chip.dce4() ? dce4_format(s.format) : avivo_format(s.format);
  if (!code.valid || bpp == 0 || (s.format == ScanoutFormat::C8 && s.swap_red_blue)) [[unlikely]] return ScanoutStatus::BadFormat;
  // Sizes: everything non-zero, within the chip's frame-buffer limit, the viewport inside the frame buffer.
  const uint32_t limit = chip.max_framebuffer_dimension();
  if (s.width == 0 || s.height == 0 || s.mode_width == 0 || s.mode_height == 0 || s.width > limit || s.height > limit ||
      s.pitch_pixels < s.width || s.pitch_pixels > limit || s.x > s.width - s.mode_width || s.mode_width > s.width ||
      s.mode_height > s.height || s.y > s.height - s.mode_height) [[unlikely]] {
    return ScanoutStatus::BadSize;
  }
  // Addresses: 40 bits from RV770 (the high registers), 32 before; DCE4 and later take bits 31:8 only.
  const uint64_t address_limit = chip.at_least(Family::RV770) ? 1ull << 40 : 1ull << 32;
  if (s.address >= address_limit || (chip.dce4() && (s.address & 0xff) != 0)) [[unlikely]] return ScanoutStatus::BadAddress;

  ScanoutWords w;
  w.control = code.depth | uint32_t{code.format} << 8;
  w.lut_bypass = lut_bypass_format(s.format);
  if (chip.dce4()) {
    w.swap = endian_swap(bpp) | (s.swap_red_blue ? kCrossbarSwap : 0);
    if (s.tiling.mode == ScanoutTileMode::Tiled2D) {
      const ScanoutTiling& t = s.tiling;
      if (t.bank_width > 3 || t.bank_height > 3 || t.macro_tile_aspect > 3 || t.tile_split > 6) [[unlikely]] {
        return ScanoutStatus::BadTiling;
      }
      uint32_t banks = 0;
      if (chip.before(Family::Tahiti)) {
        const uint32_t config = (facts.tile_config >> 4) & 0xf;   // 0 → 4 banks, 1 → 8, 2 → 16
        if (config > 2) [[unlikely]] return ScanoutStatus::BadTiling;
        banks = config + 1;
      } else if (chip.before(Family::Bonaire)) {
        const uint32_t entry = bpp == 1 ? 10 : bpp == 2 ? 11 : 12;
        banks = (facts.tile_mode_array[entry] >> 20) & 0x3;
      } else {
        const uint32_t split_bytes = 64u << t.tile_split, pixel_bytes = 64u * bpp;
        const uint32_t tile_bytes = split_bytes < pixel_bytes ? split_bytes : pixel_bytes;
        const uint32_t index = static_cast<uint32_t>(__builtin_ctz(tile_bytes / 64));   // tile_bytes / 64 is a power of two >= 1
        if (index >= 16) [[unlikely]] return ScanoutStatus::BadTiling;
        banks = (facts.macrotile_mode_array[index] >> 6) & 0x3;
      }
      w.control |= banks << 2 | t.bank_width << 6 | t.bank_height << 11 | t.tile_split << 13 | t.macro_tile_aspect << 18 |
                   kArrayMode2D << kArrayModeShift;
    } else if (s.tiling.mode == ScanoutTileMode::Tiled1D) {
      w.control |= kArrayMode1D << kArrayModeShift;
    }
    // Pipe configuration (micro-tile mode "display" is 0 on CIK).
    if (chip.at_least(Family::Bonaire)) {
      w.control |= ((facts.tile_mode_array[10] >> 6) & 0x1f) << 24;
    } else if (chip.is(Family::Tahiti) || chip.is(Family::Pitcairn)) {
      w.control |= 10u << 24;   // P8_32x32_8x16
    } else if (chip.at_least(Family::Tahiti)) {
      w.control |= 4u << 24;    // P4_8x16 (Verde, Oland, Hainan)
    }
  } else {
    const bool r600 = chip.at_least(Family::R600);
    if (r600) {
      w.swap = endian_swap(bpp) | (s.swap_red_blue ? kCrossbarSwap : 0);
      if (s.tiling.mode == ScanoutTileMode::Tiled2D) w.control |= kArrayMode2D << kArrayModeShift;
      else if (s.tiling.mode == ScanoutTileMode::Tiled1D) w.control |= kArrayMode1D << kArrayModeShift;
    } else {
      w.control |= s.swap_red_blue ? kAvivoSwapRb : 0;
      w.control |= s.tiling.mode == ScanoutTileMode::Tiled2D ? kAvivoMacroAddressMode : 0;
      w.control |= s.tiling.mode != ScanoutTileMode::Linear ? kAvivoTiled : 0;
    }
  }
  w.viewport_start = (s.x & ~3u) << 16 | (s.y & ~1u);
  uint32_t height = (s.mode_height + 1) & ~1u;
  height = chip.dce8() && s.interlaced ? height * 2 : height;
  w.viewport_size = s.mode_width << 16 | height;
  *out = w;
  return ScanoutStatus::Ok;
}

ScanoutStatus AmdRadeonScanout::set_surface(const ScanoutSurface& s, const AmdRadeonInfoFacts& facts) {
  ScanoutWords w;
  const ScanoutStatus status = compute(s, facts, &w);
  if (status != ScanoutStatus::Ok) [[unlikely]] return status;
  const AmdRadeonChip& chip = access_.chip();
  AmdRadeonRegisterAccess& a = access_;
  const uint32_t high = static_cast<uint32_t>(s.address >> 32) & 0xff;
  if (chip.dce4()) {
    const uint32_t o = dce4_offset();
    a.write(kDce4VgaControl[crtc_], 0);
    a.write(kGrphFlipControl + o, 0);
    a.write(kGrphPrimaryHigh + o, high);
    a.write(kGrphSecondaryHigh + o, high);
    a.write(kGrphPrimary + o, static_cast<uint32_t>(s.address) & 0xffffff00u);
    a.write(kGrphSecondary + o, static_cast<uint32_t>(s.address) & 0xffffff00u);
    a.write(kGrphControl + o, w.control);
    a.write(kGrphSwapControl + o, w.swap);
    (void)a.update(kGrphLut10BitBypass + o, kLutBypassBit, w.lut_bypass ? kLutBypassBit : 0);
    a.write(kGrphOffsetX + o, 0);
    a.write(kGrphOffsetY + o, 0);
    a.write(kGrphXStart + o, 0);
    a.write(kGrphYStart + o, 0);
    a.write(kGrphXEnd + o, s.width);
    a.write(kGrphYEnd + o, s.height);
    a.write(kGrphPitch + o, s.pitch_pixels);
    a.write(kGrphEnable + o, 1);
    a.write((chip.at_least(Family::Bonaire) ? kLbDesktopHeight : kDesktopHeight) + o, s.height);
    a.write(kViewportStart + o, w.viewport_start);
    a.write(kViewportSize + o, w.viewport_size);
    a.write(kMasterUpdateMode + o, 0);
    return ScanoutStatus::Ok;
  }
  const uint32_t o = avivo_offset();
  a.write(kAvivoVgaControl[crtc_], 0);
  a.write(kD1GrphFlipControl + o, 0);
  if (chip.at_least(Family::RV770)) {
    a.write(kR700PrimaryHigh[crtc_], high);
    a.write(kR700SecondaryHigh[crtc_], high);
  }
  a.write(kD1GrphPrimary + o, static_cast<uint32_t>(s.address));
  a.write(kD1GrphSecondary + o, static_cast<uint32_t>(s.address));
  a.write(kD1GrphControl + o, w.control);
  if (chip.at_least(Family::R600)) a.write(kD1GrphSwapControl + o, w.swap);
  (void)a.update(kD1GrphLutSel + o, kLutBypassBit, w.lut_bypass ? kLutBypassBit : 0);
  a.write(kD1GrphOffsetX + o, 0);
  a.write(kD1GrphOffsetY + o, 0);
  a.write(kD1GrphXStart + o, 0);
  a.write(kD1GrphYStart + o, 0);
  a.write(kD1GrphXEnd + o, s.width);
  a.write(kD1GrphYEnd + o, s.height);
  a.write(kD1GrphPitch + o, s.pitch_pixels);
  a.write(kD1GrphEnable + o, 1);
  a.write(kD1ModeDesktopHeight + o, s.height);
  a.write(kD1ModeViewportStart + o, w.viewport_start);
  a.write(kD1ModeViewportSize + o, w.viewport_size);
  a.write(kD1ModeMasterUpdateMode + o, 3);
  return ScanoutStatus::Ok;
}

bool AmdRadeonScanout::flip(uint64_t address, uint32_t pitch_bytes, uint32_t bytes_per_pixel, bool async) {
  const AmdRadeonChip& chip = access_.chip();
  if (!crtc_valid(chip, crtc_) || !chip.avivo()) [[unlikely]] return false;
  const bool bpp_ok = bytes_per_pixel == 1 || bytes_per_pixel == 2 || bytes_per_pixel == 4 || bytes_per_pixel == 8;
  if (!bpp_ok || pitch_bytes == 0 || pitch_bytes % bytes_per_pixel != 0) [[unlikely]] return false;
  const uint32_t pitch = pitch_bytes / bytes_per_pixel;
  if (pitch > chip.max_framebuffer_dimension()) [[unlikely]] return false;
  const uint64_t address_limit = chip.at_least(Family::RV770) ? 1ull << 40 : 1ull << 32;
  if (address >= address_limit || (chip.dce4() && (address & 0xff) != 0)) [[unlikely]] return false;
  AmdRadeonRegisterAccess& a = access_;
  const uint32_t high = static_cast<uint32_t>(address >> 32) & 0xff;
  const uint32_t low = static_cast<uint32_t>(address);
  if (chip.dce4()) {
    const uint32_t o = dce4_offset();
    a.write(kGrphFlipControl + o, async ? 1 : 0);
    a.write(kGrphPitch + o, pitch);
    a.write(kGrphPrimaryHigh + o, high);
    a.write(kGrphPrimary + o, low);
    (void)a.read(kGrphPrimary + o);   // post the writes
    return true;
  }
  const uint32_t o = avivo_offset();
  (void)a.update(kD1GrphUpdate + o, kUpdateLock, kUpdateLock);
  a.write(kD1GrphFlipControl + o, async ? 1 : 0);
  a.write(kD1GrphPitch + o, pitch);
  if (chip.at_least(Family::RV770)) {
    a.write(kR700SecondaryHigh[crtc_], high);
    a.write(kR700PrimaryHigh[crtc_], high);
  }
  a.write(kD1GrphSecondary + o, low);
  a.write(kD1GrphPrimary + o, low);
  bool pending = false;
  for (uint32_t i = 0; i < kFlipPolls && !pending; ++i) {
    pending = (a.read(kD1GrphUpdate + o) & kUpdatePending) != 0;
    if (!pending) a.time().delay_us(kFlipPollUs);
  }
  if (!pending) [[unlikely]] ++flip_timeouts_;
  (void)a.update(kD1GrphUpdate + o, kUpdateLock, 0);
  return true;
}

bool AmdRadeonScanout::flip_pending() {
  const AmdRadeonChip& chip = access_.chip();
  if (!crtc_valid(chip, crtc_) || !chip.avivo()) [[unlikely]] return false;
  const uint32_t reg = chip.dce4() ? kGrphUpdate + dce4_offset() : kD1GrphUpdate + avivo_offset();
  return (access_.read(reg) & kUpdatePending) != 0;
}

bool AmdRadeonScanout::load_lut(ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue,
                                uint32_t output_csc) {
  const AmdRadeonChip& chip = access_.chip();
  if (!crtc_valid(chip, crtc_) || !chip.avivo()) [[unlikely]] return false;
  if (red.size() != kLutEntries || green.size() != kLutEntries || blue.size() != kLutEntries || output_csc > 5) [[unlikely]] {
    return false;
  }
  AmdRadeonRegisterAccess& a = access_;
  kernel::ScopedMutex guard(shared_.lut_lock);
  if (!chip.dce4()) {
    const uint32_t lut = avivo_offset();   // LUT B for CRTC 2
    a.write(kDcLutaControl + lut, 0);
    for (uint32_t i = 0; i < 3; ++i) a.write(kDcLutaBlackBlue + lut + 4 * i, 0);        // blue, green, red
    for (uint32_t i = 0; i < 3; ++i) a.write(kDcLutaWhiteBlue + lut + 4 * i, 0xffff);
    a.write(kDcLutRwSelect, crtc_);
    a.write(kDcLutRwMode, 0);
    a.write(kDcLutWriteEnMask, 0x3f);
    a.write(kDcLutRwIndex, 0);
    for (uint32_t i = 0; i < kLutEntries; ++i) a.write(kDcLut30Color, lut_word(red[i], green[i], blue[i]));
    (void)a.update(kD1GrphLutSel + avivo_offset(), 0x1, crtc_);
    return true;
  }
  const uint32_t o = dce4_offset();
  if (chip.dce5()) {
    a.time().delay_us(kColourPipelineDelayUs);
    a.write(kInputCscControl + o, 0);
    a.write(kPrescaleGrphControl + o, kPrescaleBypass);
    a.write(kPrescaleOvlControl + o, kPrescaleBypass);
    a.write(kInputGammaControl + o, 0);
  }
  a.write(kLutControl + o, 0);
  for (uint32_t i = 0; i < 3; ++i) a.write(kLutBlackBlue + o + 4 * i, 0);
  for (uint32_t i = 0; i < 3; ++i) a.write(kLutWhiteBlue + o + 4 * i, 0xffff);
  a.write(kLutRwMode + o, 0);
  a.write(kLutWriteEnMask + o, 0x7);
  a.write(kLutRwIndex + o, 0);
  for (uint32_t i = 0; i < kLutEntries; ++i) a.write(kLut30Color + o, lut_word(red[i], green[i], blue[i]));
  if (chip.dce5()) {
    a.write(kDegammaControl + o, 0);
    a.write(kGamutRemapControl + o, 0);
    a.write(kRegammaControl + o, 0);
    a.write(kOutputCscControl + o, output_csc & 0x7);
    a.write(kDenormControl + o, 0);
    if (chip.dce8()) a.write(kAlphaControl + o, kCursorAlphaBlend);
  }
  return true;
}

bool AmdRadeonScanout::position(ScanoutPosition* out) {
  const AmdRadeonChip& chip = access_.chip();
  const bool valid = chip.avivo() ? crtc_valid(chip, crtc_) : chip.has_display() && crtc_ < chip.crtc_count() && crtc_ < 2;
  if (!valid) [[unlikely]] return false;
  ScanoutPosition p;
  if (chip.avivo()) {
    const uint32_t blank_reg = chip.dce4() ? kCrtcVBlankStartEnd + dce4_offset() : kD1CrtcVBlankStartEnd + avivo_offset();
    const uint32_t position_reg = chip.dce4() ? kCrtcStatusPosition + dce4_offset() : kD1CrtcStatusPosition + avivo_offset();
    const uint32_t blank = access_.read(blank_reg);
    const uint32_t position = access_.read(position_reg);
    p.vblank_start = blank & 0x1fff;
    p.vblank_end = (blank >> 16) & 0x1fff;
    p.vpos = position & 0x1fff;
    p.hpos = (position >> 16) & 0x1fff;
    p.has_hpos = true;
    // The active lines are [blank end, blank start): anything else is in the vertical blank.
    p.in_vblank = !(p.vpos < p.vblank_start && p.vpos >= p.vblank_end);
  } else {
    const uint32_t total_disp = access_.read(kCrtcVTotalDisp[crtc_]);
    p.vblank_start = ((total_disp >> 16) & 0x7ff) + 1;   // display end
    p.vblank_end = (total_disp & 0x7ff) + 1;             // total
    p.vpos = (access_.read(kCrtcVlineCrntVline[crtc_]) >> 16) & 0x7ff;
    p.in_vblank = (access_.read(kCrtcStatus[crtc_]) & 0x1) != 0;
  }
  *out = p;
  return true;
}

}  // namespace hardware::amd_radeon
