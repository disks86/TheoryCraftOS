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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCursor.hpp"

namespace hardware::amd_radeon {

namespace {

// 5.3: legacy CRTC block.
constexpr uint32_t kCrtcGenCntl = 0x0050, kCrtc2GenCntl = 0x03f8;
constexpr uint32_t kCrtcCurEn = 0x10000, kCrtcCurModeMask = 0x700000, kCrtcCurModeShift = 20, kCrtcCurMode24bpp = 2;
constexpr uint32_t kCurOffset = 0x0260, kCurHorzVertPosn = 0x0264, kCurHorzVertOff = 0x0268, kLegacyCrtc2Delta = 0x0100;
constexpr uint32_t kCurLock = 0x80000000u;
// 5.3: AVIVO block (CRTC 2 at +0x800).
constexpr uint32_t kD1CurControl = 0x6400, kD1CurSurfaceAddress = 0x6408, kD1CurSize = 0x6410, kD1CurPosition = 0x6414,
                   kD1CurHotSpot = 0x6418, kD1CurUpdate = 0x6424, kAvivoCrtcDelta = 0x0800;
constexpr uint32_t kR700CurSurfaceAddressHigh[2] = {0x6c0c, 0x640c};   // Registers companion: D1 and D2 (not 0x800 apart)
// 5.3: DCE4 and later (CRTC 0; add the CRTC offset).
constexpr uint32_t kCurControl = 0x6998, kCurSurfaceAddress = 0x699c, kCurSize = 0x69a0, kCurSurfaceAddressHigh = 0x69a4,
                   kCurPosition = 0x69a8, kCurHotSpot = 0x69ac, kCurUpdate = 0x69b8;
constexpr uint32_t kDce4CrtcOffsets[6] = {0x0000, 0x0c00, 0x9800, 0xa400, 0xb000, 0xbc00};
// 12.13: control words.
constexpr uint32_t kCurEnable = 0x1, kCurMode24Plus8 = 2u << 8, kCurUrgentHalf = 4u << 24, kCurUpdateLock = 0x10000;

constexpr uint32_t pack(int64_t high, int64_t low) {
  return static_cast<uint32_t>((static_cast<uint64_t>(high) & 0xffff) << 16 | (static_cast<uint64_t>(low) & 0xffff));
}

}  // namespace

bool AmdRadeonCursor::crtc_valid(const AmdRadeonChip& chip, uint32_t crtc) {
  if (!chip.has_display()) [[unlikely]] return false;
  const uint32_t layout_limit = chip.dce4() ? 6u : 2u;
  return crtc < chip.crtc_count() && crtc < layout_limit;
}

uint32_t AmdRadeonCursor::reg(uint32_t dce4_reg, uint32_t avivo_reg, uint32_t legacy_reg) const {
  const AmdRadeonChip& chip = access_.chip();
  if (chip.dce4()) return dce4_reg + kDce4CrtcOffsets[crtc_];
  if (chip.avivo()) return avivo_reg + crtc_ * kAvivoCrtcDelta;
  return legacy_reg + crtc_ * kLegacyCrtc2Delta;
}

uint32_t AmdRadeonCursor::control_reg() const {
  if (access_.chip().legacy_display()) return crtc_ == 0 ? kCrtcGenCntl : kCrtc2GenCntl;
  return reg(kCurControl, kD1CurControl, 0);
}

uint32_t AmdRadeonCursor::update_reg() const { return reg(kCurUpdate, kD1CurUpdate, kCurOffset); }

void AmdRadeonCursor::lock(bool on) {
  const bool legacy = access_.chip().legacy_display();
  const uint32_t bit = legacy ? kCurLock : kCurUpdateLock;
  (void)access_.update(update_reg(), bit, on ? bit : 0);
}

void AmdRadeonCursor::write_control(bool enable) {
  const AmdRadeonChip& chip = access_.chip();
  const uint32_t control = control_reg();
  if (chip.legacy_display()) {
    // CRTC_GEN_CNTL / CRTC2_GEN_CNTL bit 16, mode field 22:20 = 2 when shown; hiding clears the enable only.
    uint32_t value = access_.read_through_index(control);
    value = enable ? (value & ~kCrtcCurModeMask) | kCrtcCurEn | kCrtcCurMode24bpp << kCrtcCurModeShift : value & ~kCrtcCurEn;
    access_.write_through_index(control, value);
  } else if (chip.dce4()) {
    access_.write_through_index(control, (enable ? kCurEnable : 0) | kCurMode24Plus8 | kCurUrgentHalf);
  } else {
    access_.write_through_index(control, (enable ? kCurEnable : 0) | kCurMode24Plus8);
  }
  placement_.hardware_shown = enable;
}

void AmdRadeonCursor::write_address() {
  const AmdRadeonChip& chip = access_.chip();
  if (chip.legacy_display()) return;   // CUR_OFFSET depends on the hot spot: program_position writes it
  const uint32_t high = static_cast<uint32_t>(address_ >> 32);
  if (chip.dce4()) {
    access_.write(kCurSurfaceAddressHigh + kDce4CrtcOffsets[crtc_], high);
    access_.write(kCurSurfaceAddress + kDce4CrtcOffsets[crtc_], static_cast<uint32_t>(address_));
    return;
  }
  if (chip.at_least(Family::RV770)) access_.write(kR700CurSurfaceAddressHigh[crtc_], high);
  access_.write(kD1CurSurfaceAddress + crtc_ * kAvivoCrtcDelta, static_cast<uint32_t>(address_));
}

void AmdRadeonCursor::program_position() {
  const AmdRadeonChip& chip = access_.chip();
  const bool avivo = chip.avivo();
  int64_t x = x_, y = y_;
  int64_t width = width_;
  const int64_t height = height_;
  const int64_t pan_x = avivo ? view_.pan_x : 0, pan_y = avivo ? view_.pan_y : 0;
  x += pan_x;
  y += pan_y;

  // 12.13: wholly outside the visible area → hidden until it comes back. A view without a mode (a show before the first move) is
  // not tested.
  const bool known = view_.mode_width != 0 && view_.mode_height != 0;
  bool outside = known && (x <= pan_x - width || y <= pan_y - height || x >= pan_x + view_.mode_width ||
                           y >= pan_y + view_.mode_height);
  // 12.13: AVIVO before DCE6 with more than one CRTC on: the image must not end on a 128-pixel boundary or past the CRTC's frame.
  if (!outside && known && avivo && !chip.dce6() && view_.enabled_crtcs > 1) {
    const int64_t cursor_end = x + width;
    const int64_t frame_end = pan_x + view_.mode_width;
    if (cursor_end >= frame_end) {
      width -= cursor_end - frame_end;
      width -= (frame_end & 0x7f) == 0;
    } else if (cursor_end <= 0) {
      outside = true;
    } else {
      width -= (cursor_end & 0x7f) == 0;
    }
    outside |= width <= 0;
  }
  if (outside) {
    if (placement_.hardware_shown) {
      lock(true);
      write_control(false);
      lock(false);
    }
    return;
  }

  // Hot-spot clipping at the left and top edges.
  const int64_t max_origin = static_cast<int64_t>(max_size(chip)) - 1;
  const int64_t x_origin = x < 0 ? (-x < max_origin ? -x : max_origin) : 0;
  const int64_t y_origin = y < 0 ? (-y < max_origin ? -y : max_origin) : 0;
  x = x < 0 ? 0 : x;
  y = y < 0 ? 0 : y;

  lock(true);
  if (chip.legacy_display()) {
    const int64_t programmed_y = view_.double_scan ? y * 2 : y;
    const uint32_t delta = crtc_ * kLegacyCrtc2Delta;
    access_.write(kCurHorzVertOff + delta, kCurLock | pack(x_origin, y_origin));
    access_.write(kCurHorzVertPosn + delta, kCurLock | pack(x, programmed_y));
    const uint64_t offset = address_ - view_.display_base + static_cast<uint64_t>(y_origin) * kLegacyLineBytes;
    access_.write(kCurOffset + delta, kCurLock | static_cast<uint32_t>(offset));
    placement_.y = static_cast<int32_t>(programmed_y);
  } else {
    access_.write(reg(kCurPosition, kD1CurPosition, 0), pack(x, y));
    access_.write(reg(kCurHotSpot, kD1CurHotSpot, 0), pack(x_origin, y_origin));
    access_.write(reg(kCurSize, kD1CurSize, 0), pack(width - 1, height - 1));
    placement_.y = static_cast<int32_t>(y);
  }
  if (visible_ && !placement_.hardware_shown) {
    write_address();
    write_control(true);
  }
  lock(false);
  placement_.x = static_cast<int32_t>(x);
  placement_.x_origin = static_cast<uint32_t>(x_origin);
  placement_.y_origin = static_cast<uint32_t>(y_origin);
  placement_.width = static_cast<uint32_t>(width);
  placement_.height = static_cast<uint32_t>(height);
}

CursorStatus AmdRadeonCursor::set_image(uint64_t address, uint32_t width, uint32_t height) {
  const AmdRadeonChip& chip = access_.chip();
  if (!crtc_valid(chip, crtc_)) [[unlikely]] return CursorStatus::BadCrtc;
  const uint32_t limit = max_size(chip);
  if (width == 0 || height == 0 || width > limit || height > limit) [[unlikely]] return CursorStatus::BadSize;
  // Legacy: CUR_OFFSET is 31 bits relative to the display base (checked at the move); AVIVO before RV770 has a 32-bit address,
  // RV770 and later a high register (40-bit GPU addresses).
  const uint64_t address_limit = chip.legacy_display() || !chip.at_least(Family::RV770) ? 1ull << 32 : 1ull << 40;
  if (address >= address_limit) [[unlikely]] return CursorStatus::BadAddress;
  if (!chip.legacy_display() && (address & (kAddressAlign - 1)) != 0) [[unlikely]] return CursorStatus::BadAddress;
  kernel::ScopedMutex guard(lock_);
  if (chip.legacy_display() && have_position_ && (address < view_.display_base || address - view_.display_base >= kCurLock))
      [[unlikely]] {
    return CursorStatus::BadAddress;
  }
  address_ = address;
  width_ = width;
  height_ = height;
  have_image_ = true;
  if (placement_.hardware_shown || (visible_ && have_position_)) {
    lock(true);
    write_address();
    lock(false);
    program_position();
  }
  return CursorStatus::Ok;
}

CursorStatus AmdRadeonCursor::move(int32_t x, int32_t y, const CursorCrtcView& view) {
  const AmdRadeonChip& chip = access_.chip();
  if (!crtc_valid(chip, crtc_)) [[unlikely]] return CursorStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  if (chip.legacy_display() && have_image_ && (address_ < view.display_base || address_ - view.display_base >= kCurLock))
      [[unlikely]] {
    return CursorStatus::BadAddress;
  }
  x_ = x;
  y_ = y;
  view_ = view;
  have_position_ = true;
  if (have_image_) program_position();
  return CursorStatus::Ok;
}

CursorStatus AmdRadeonCursor::show() {
  const AmdRadeonChip& chip = access_.chip();
  if (!crtc_valid(chip, crtc_)) [[unlikely]] return CursorStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  if (!have_image_) [[unlikely]] return CursorStatus::BadAddress;
  if (chip.legacy_display() && (address_ < view_.display_base || address_ - view_.display_base >= kCurLock)) [[unlikely]] {
    return CursorStatus::BadAddress;
  }
  visible_ = true;
  if (!placement_.hardware_shown) program_position();
  return CursorStatus::Ok;
}

void AmdRadeonCursor::hide() {
  if (!crtc_valid(access_.chip(), crtc_)) [[unlikely]] return;
  kernel::ScopedMutex guard(lock_);
  visible_ = false;
  if (!placement_.hardware_shown) return;
  lock(true);
  write_control(false);
  lock(false);
}

}  // namespace hardware::amd_radeon
