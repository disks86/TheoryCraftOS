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

// The scan-out side of an AVIVO or DCE CRTC (docs/Hardware/AMD/RadeonKmsCore.md 12.6): the surface base with its format, swap and
// tiling words (AVIVO RS600 to RV7xx, DCE4 to DCE8), the page flip, the LUT and the DCE5+ colour pipeline, and the scan-out position
// (also of the legacy CRTCs).
//
// One object per CRTC. Its calls run under the caller's mode-set lock for that CRTC; the LUT load also takes the device's shared LUT
// lock (AmdRadeonScanoutShared), because the AVIVO LUT access registers (DC_LUT_RW_*) are one set for both CRTCs.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// 12.6: frame-buffer formats (the alpha and X variants program the same words; swap_red_blue selects the ABGR/XBGR variant).
enum class ScanoutFormat : uint8_t {
  C8,           // 8-bit indexed
  Rgb4444,      // ARGB/XRGB 4444
  Rgb1555,      // ARGB/XRGB 1555
  Bgr5551,      // BGRA/BGRX 5551 (DCE4 and later)
  Rgb565,
  Rgb8888,      // ARGB/XRGB 8888
  Rgb2101010,   // ARGB/XRGB 2101010 (10-bit LUT bypass)
  Bgr1010102,   // BGRA/BGRX 1010102 (DCE4 and later; 10-bit LUT bypass)
};
uint32_t scanout_bytes_per_pixel(ScanoutFormat format);

enum class ScanoutTileMode : uint8_t { Linear, Tiled1D, Tiled2D };
// The buffer's tiling flags (raw field values for GRPH_CONTROL; used for 2D tiling on DCE4 and later).
struct ScanoutTiling {
  ScanoutTileMode mode = ScanoutTileMode::Linear;
  uint32_t bank_width = 0, bank_height = 0, macro_tile_aspect = 0, tile_split = 0;
};

struct ScanoutSurface {
  uint64_t address = 0;            // GPU address of the frame buffer (DCE4 and later: 256-byte aligned)
  ScanoutFormat format = ScanoutFormat::Rgb8888;
  bool swap_red_blue = false;      // ABGR/XBGR
  uint32_t width = 0, height = 0;  // the frame buffer
  uint32_t pitch_pixels = 0;
  ScanoutTiling tiling;
  uint32_t x = 0, y = 0;           // the viewport's start in the frame buffer
  uint32_t mode_width = 0, mode_height = 0;
  bool interlaced = false;
};

enum class ScanoutStatus : uint8_t { Ok, BadCrtc, BadFormat, BadAddress, BadSize, BadTiling };

// The register words of a surface (computed first, then written; exposed for the tests and the family units' logs).
struct ScanoutWords {
  uint32_t control = 0, swap = 0;
  bool lut_bypass = false;
  uint32_t viewport_start = 0, viewport_size = 0;
};

struct ScanoutPosition {
  uint32_t vpos = 0, hpos = 0;
  uint32_t vblank_start = 0, vblank_end = 0;   // AVIVO and DCE: from the blank register; legacy: display end and total
  bool has_hpos = false;                        // legacy CRTCs report the line only
  bool in_vblank = false;
};

// The device-wide state the CRTCs share.
struct AmdRadeonScanoutShared {
  kernel::Mutex lut_lock;
};

class AmdRadeonScanout {
 public:
  static constexpr uint32_t kFlipPolls = 100000, kFlipPollUs = 1;
  static constexpr uint32_t kLutEntries = 256;
  static constexpr uint64_t kColourPipelineDelayUs = 10000;

  AmdRadeonScanout(AmdRadeonRegisterAccess& access, AmdRadeonScanoutShared& shared, uint32_t crtc)
      : access_(access), shared_(shared), crtc_(crtc) {}

  // The control/swap/viewport words for this chip (`facts` gives the tile configuration and tile mode arrays the 2D banks come from).
  [[nodiscard]] ScanoutStatus compute(const ScanoutSurface& surface, const AmdRadeonInfoFacts& facts, ScanoutWords* out) const;
  // 12.6: the surface base, in the document's order. Nothing written unless Ok.
  [[nodiscard]] ScanoutStatus set_surface(const ScanoutSurface& surface, const AmdRadeonInfoFacts& facts);

  // 12.6: a page flip to `address` with the given pitch. DCE4 and later: no lock, posted by a read-back; AVIVO: under the update lock,
  // waiting (bounded) for the update-pending bit. False (nothing written) for a bad CRTC, address or pitch; true otherwise, also when
  // the AVIVO wait timed out (counted in flip_timeouts()).
  [[nodiscard]] bool flip(uint64_t address, uint32_t pitch_bytes, uint32_t bytes_per_pixel, bool async);
  // Whether the last flip is still pending (GRPH_UPDATE bit 2).
  bool flip_pending();
  uint32_t flip_timeouts() const { return flip_timeouts_; }

  // 12.6: the LUT, 256 entries of 16-bit red, green and blue (bits 15:6 used). `output_csc` (DCE5 and later): the CRTC's output colour
  // space code (0 bypass .. 5). False (nothing written) for a bad CRTC, a view that is not 256 entries, or a code above 5.
  [[nodiscard]] bool load_lut(ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue,
                              uint32_t output_csc = 0);

  // 12.6: where the scan-out is. False for a CRTC the chip does not have.
  [[nodiscard]] bool position(ScanoutPosition* out);

  // Whether `crtc` exists on this chip (AVIVO and DCE layouts; legacy for position()).
  static bool crtc_valid(const AmdRadeonChip& chip, uint32_t crtc);

 private:
  uint32_t dce4_offset() const;
  uint32_t avivo_offset() const { return crtc_ * 0x800; }

  AmdRadeonRegisterAccess& access_;
  AmdRadeonScanoutShared& shared_;
  uint32_t crtc_;
  uint32_t flip_timeouts_ = 0;
};

}  // namespace hardware::amd_radeon
