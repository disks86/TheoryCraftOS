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

// The hardware cursor of R100 to Sea Islands (docs/Hardware/AMD/RadeonKmsCore.md 12.13): show and hide, position with the hot-spot
// clipping at the top and left edges, hiding while the cursor is wholly outside the visible area, the image address, and the AVIVO
// (before DCE6) width quirk with more than one CRTC on. Three register layouts: legacy (CRTC_GEN_CNTL and the CUR_* block, two CRTCs),
// AVIVO (D1CUR_*/D2CUR_*, two CRTCs) and DCE4 and later (CUR_* at the CRTC offsets of section 5.3, up to six CRTCs).
//
// One object per CRTC. Its calls take the object's own lock, so a cursor ioctl and a mode set that moves the cursor again never
// interleave their register writes; every write sequence is bracketed by the cursor's update lock (CUR_UPDATE bit 16, legacy CUR_OFFSET
// bit 31). Only the show/hide writes go through MM_INDEX/MM_DATA (6.1).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

// What the cursor needs to know of its CRTC (from the current mode and surface).
struct CursorCrtcView {
  int32_t pan_x = 0, pan_y = 0;            // the CRTC's panning offset into the surface (AVIVO and later)
  uint32_t mode_width = 0, mode_height = 0;
  bool double_scan = false;                // legacy: the programmed y is doubled
  uint32_t enabled_crtcs = 1;              // CRTCs currently on (the AVIVO quirk applies with more than one)
  uint64_t display_base = 0;               // legacy: the CRTC's DISPLAY_BASE_ADDR (CUR_OFFSET is relative to it)
};

enum class CursorStatus : uint8_t { Ok, BadCrtc, BadSize, BadAddress };

// What the last position update programmed (for the caller's logs and the tests).
struct CursorPlacement {
  bool hardware_shown = false;
  int32_t x = 0, y = 0;                    // the programmed position (after clipping)
  uint32_t x_origin = 0, y_origin = 0;     // the hot-spot offset
  uint32_t width = 0, height = 0;          // the programmed size (after the AVIVO quirk)
};

class AmdRadeonCursor {
 public:
  static constexpr uint32_t kLegacyLineBytes = 256;   // 64 pixels of 4 bytes per image line
  static constexpr uint32_t kAddressAlign = 4096;     // CUR_SURFACE_ADDRESS bits 11:0 do not exist (Registers companion)

  AmdRadeonCursor(AmdRadeonRegisterAccess& access, uint32_t crtc) : access_(access), crtc_(crtc) {}

  // The largest cursor the CRTC scans out: 64 x 64, 128 x 128 on DCE8 (Sea Islands).
  static uint32_t max_size(const AmdRadeonChip& chip) { return chip.dce8() ? 128 : 64; }
  // Whether `crtc` exists on this chip's display engine.
  static bool crtc_valid(const AmdRadeonChip& chip, uint32_t crtc);

  // The image: its GPU address (4 KiB aligned on AVIVO and later; legacy at or above the CRTC's display base, set with the next move)
  // and its size, 1 to max_size() in each direction. Re-programs the hardware when the cursor is shown. Nothing written unless Ok.
  [[nodiscard]] CursorStatus set_image(uint64_t address, uint32_t width, uint32_t height);
  // 12.13: the cursor's top-left corner in CRTC coordinates (legacy) or surface coordinates less the pan (AVIVO and later: the pan
  // is added here). Hides the hardware cursor while it is wholly outside the visible area and shows it again when it comes back.
  [[nodiscard]] CursorStatus move(int32_t x, int32_t y, const CursorCrtcView& view);
  // The user's show/hide. show() needs an image; the hardware cursor stays hidden while the cursor is out of view.
  [[nodiscard]] CursorStatus show();
  void hide();

  bool visible() const { return visible_; }
  CursorPlacement placement() const { return placement_; }

 private:
  // Register offsets of this CRTC.
  uint32_t control_reg() const;
  uint32_t update_reg() const;
  uint32_t reg(uint32_t dce4_reg, uint32_t avivo_reg, uint32_t legacy_reg) const;
  void lock(bool on);
  void write_control(bool enable);
  void write_address();
  void program_position();

  AmdRadeonRegisterAccess& access_;
  uint32_t crtc_;
  kernel::Mutex lock_;
  uint64_t address_ = 0;
  uint32_t width_ = 0, height_ = 0;
  bool have_image_ = false;
  bool visible_ = false;
  bool have_position_ = false;
  int32_t x_ = 0, y_ = 0;
  CursorCrtcView view_;
  CursorPlacement placement_;
};

}  // namespace hardware::amd_radeon
