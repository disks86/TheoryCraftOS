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

// The two CRTCs of the legacy (R100 to RS480) display engine (docs/Hardware/AMD/RadeonKmsCore.md 12.3 and the LegacyDisplay companion
// sections 1 to 4): the timing registers and the mode-set control bits, CRTC on and off, the scan-out surface (base, pitch, tiling),
// the palette, the two pixel PLLs and the panel scaler (RMX) of CRTC 1.
//
// Every call is a register sequence on the AmdRadeonRegisterAccess it is given; the caller (the family unit's mode-set code) holds its
// own mode-set lock around a whole mode set, so two calls on the same CRTC never interleave. The PLL waits are bounded (12.3 step 8 and
// LegacyDisplay 4: the first atomic-update wait at 10 ms, the second at 10000 reads) and a wait that ran out is reported in the
// result, the sequence going on as the companion recommends. The vertical-blank interrupt references of 1.1 belong to the caller
// (AmdRadeonIrq): release before crtc_off, take after crtc_on.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// A display mode as the CRTC sees it (after double-scan and interlace adjustment), in pixels and lines.
struct LegacyMode {
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  uint32_t hblank_start = 0, hblank_end = 0, vblank_start = 0, vblank_end = 0;   // used by the RMX centre mode
  bool hsync_negative = false, vsync_negative = false;
  bool interlace = false, double_scan = false, composite_sync = false;
};

// The pixel format code of CRTC_GEN_CNTL bits 11:8.
enum class LegacyFormat : uint8_t { C8 = 2, Xrgb1555 = 3, Rgb565 = 4, Rgb888 = 5, Xrgb8888 = 6 };
uint32_t legacy_format_bits_per_pixel(LegacyFormat format);   // 8, 16, 16, 24, 32

struct LegacyTiming {
  uint32_t h_total_disp = 0, h_sync_strt_wid = 0, v_total_disp = 0, v_sync_strt_wid = 0;
};

struct LegacySurface {
  uint64_t address = 0;          // GPU address of the frame buffer
  uint64_t vram_start = 0;       // GPU address of VRAM
  uint32_t pitch_pixels = 0;
  LegacyFormat format = LegacyFormat::Xrgb8888;
  uint32_t x = 0, y = 0;         // the first visible pixel
  bool macro_tiled = false;
  bool micro_tiled = false;
};

enum class LegacySurfaceStatus : uint8_t { Ok, BadCrtc, BadFormat, OutsideScanoutWindow, MicroTiled, BadPitch };

struct LegacyPllSettings {
  uint32_t reference_freq = 0;   // 10 kHz
  uint32_t ref_div = 0, fb_div = 0, post_div = 0;   // post_div is the divider (1, 2, 3, 4, 6, 8, 12, 16)
  uint32_t htotal_cntl = 0;      // htotal & 7, or 0 for a COMBIOS panel with its own dividers, or the TV-out value
};

enum class LegacyPllStatus : uint8_t { Ok, Unchanged, BadPostDivider, BadCrtc };
struct LegacyPllResult {
  LegacyPllStatus status = LegacyPllStatus::Ok;
  bool first_wait_timed_out = false;    // the atomic-update bit was still set before the update (went on, as the companion says)
  bool second_wait_timed_out = false;   // the bit did not clear within 10000 reads after the update
};

enum class RmxMode : uint8_t { None, Full, Aspect, Center };

class AmdRadeonLegacyCrtc {
 public:
  static constexpr uint32_t kScanoutWindow = 128u << 20;          // 2: the CRTC offset field is 27 bits
  static constexpr uint64_t kAtomicFirstWaitUs = 10'000;           // 12.3 step 8: bound of the first wait
  static constexpr uint64_t kAtomicFirstPollUs = 10;
  static constexpr uint32_t kAtomicSecondPolls = 10'000;
  static constexpr uint64_t kPllLockUs = 50'000;                   // 12.3 step 11, LegacyDisplay 4 step 8

  explicit AmdRadeonLegacyCrtc(AmdRadeonRegisterAccess& access) : access_(access) {}

  // LegacyDisplay 1: the four timing words; false for a mode that cannot be packed (zero or inverted values, fields too wide).
  [[nodiscard]] static bool pack_timing(const LegacyMode& mode, LegacyTiming* out);

  // LegacyDisplay 1: the timing registers and the mode-set control bits of a CRTC (0 or 1), the overscan registers cleared.
  [[nodiscard]] bool mode_set(uint32_t crtc, const LegacyMode& mode, LegacyFormat format);
  // LegacyDisplay 1.1.
  void crtc_on(uint32_t crtc);
  void crtc_off(uint32_t crtc);

  // LegacyDisplay 2: the scan-out surface. Nothing is written unless the status is Ok.
  [[nodiscard]] LegacySurfaceStatus set_surface(uint32_t crtc, const LegacySurface& surface);
  static uint32_t pitch_register(uint32_t pitch_pixels, uint32_t bits_per_pixel);

  // 12.3: the palette of a CRTC, 256 entries of 16-bit red, green and blue (the top 10 bits are used). False (nothing written) when a
  // view does not hold 256 entries.
  [[nodiscard]] bool load_lut(uint32_t crtc, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue);

  // 12.3 steps 1 to 11 (P1PLL, CRTC 1) and LegacyDisplay 4 (P2PLL, CRTC 2).
  [[nodiscard]] LegacyPllResult program_pll(uint32_t crtc, const LegacyPllSettings& settings);
  static uint32_t pll_gain(uint32_t reference_freq, uint32_t fb_div, uint32_t ref_div);

  // LegacyDisplay 3: the panel scaler of CRTC 1 for a native panel size (0: unknown). False (nothing written) for a mode pack_timing
  // refuses, a panel narrower than 8 pixels, or centre-mode blanking that starts after it ends.
  [[nodiscard]] bool rmx_mode_set(const LegacyMode& mode, RmxMode rmx, uint32_t panel_width, uint32_t panel_height);

 private:
  bool wait_atomic_clear(uint32_t ref_div_reg, uint32_t polls_or_zero);

  AmdRadeonRegisterAccess& access_;
};

}  // namespace hardware::amd_radeon
