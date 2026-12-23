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

// The DCE CRTC and graphics surface of docs/Hardware/AMD/DisplayCore.md 12.2.6 and 9.3 (DCE 6.0 to 12.1): the timing through the VBIOS
// SetCRTC_UsingDTDTiming with the front-porch minimum of section 16, CRTC_HORZ_COUNT_BY2_EN written by the driver, EnableCRTC with the
// master-update mode and lock cleared first; the surface (GRPH_ENABLE, GRPH_CONTROL tiling per generation with the depth/format codes,
// the GRPH_SWAP_CNTL crossbars, PRESCALE_GRPH_CONTROL for FP16, start/end, pitch in pixels, HW_ROTATION) and flips under
// GRPH_UPDATE_LOCK with the H-retrace (immediate) option, the high address before the low one, and the stereo secondary surface.
// Every value is checked against its field before anything is written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// The parameters of the VBIOS SetCRTC_UsingDTDTiming table as 12.2.6 names them (h_sync_start = h_active + right border + front porch).
struct AmdVbiosDtdTiming {
  uint8_t crtc = 0;
  uint32_t h_total = 0, h_addressable = 0, h_sync_start = 0, h_sync_width = 0;
  uint32_t v_total = 0, v_addressable = 0, v_sync_start = 0, v_sync_width = 0;
  uint32_t h_border_left = 0, h_border_right = 0, v_border_top = 0, v_border_bottom = 0;   // overscan
  bool h_sync_negative = false, v_sync_negative = false, interlaced = false, h_count_by_two = false;
};

// The DCE CRTC command tables (AtomBios.md; the AtomBios unit implements this beside IAmdDisplayVbios). False when the table is
// missing or reports a failure.
class IAmdDisplayDceCrtcVbios {
 public:
  virtual bool set_crtc_using_dtd_timing(const AmdVbiosDtdTiming& timing) = 0;
  virtual bool enable_crtc(uint32_t crtc, bool enable) = 0;

 protected:
  IAmdDisplayDceCrtcVbios() = default;
  ~IAmdDisplayDceCrtcVbios() = default;
};

struct AmdDceTiming {
  uint32_t h_total = 0, h_active = 0, h_front_porch = 0, h_sync_width = 0, h_border_left = 0, h_border_right = 0;
  uint32_t v_total = 0, v_active = 0, v_front_porch = 0, v_sync_width = 0, v_border_top = 0, v_border_bottom = 0;
  bool h_sync_negative = false, v_sync_negative = false, interlaced = false;
  bool h_count_by_two = false;   // CRTC_HORZ_COUNT_BY2_EN (the caller's choice, as for the OTG's horizontal divide)
};

// The DTD parameters of a timing: the front-porch minimum (1 line, 2 interlaced) applied, the sync starts computed. BadArgument when
// the parts do not fit the totals or a sync does not fit the blank after its front porch.
[[nodiscard]] AmdDisplayStatus amd_dce_dtd_timing(uint32_t crtc, const AmdDceTiming& timing, AmdVbiosDtdTiming* out);

// GRPH_CONTROL depth/format pairs of 9.3.
enum class AmdDceGrphFormat : uint8_t { Palette8, Argb1555, Rgb565, Argb8888, Argb2101010, Argb16161616, Argb16161616Float };
// Component order: ARGB (crossbars 0), ABGR (red and blue crossbars 2), RGBA (all four crossbars 3; 32-bit 8888 only).
enum class AmdDceComponentOrder : uint8_t { Argb, Abgr, Rgba };

// The GFX tiling of the surface (9.3): DCE 6 to 11 take the GFX6-8 fields, DCE 12 the GFX9 swizzle; fields of the other form must be 0.
struct AmdDceTiling {
  // DCE 6 to 11
  uint8_t array_mode = 0, num_banks = 0, bank_width = 0, bank_height = 0, macro_tile_aspect = 0, tile_split = 0, pipe_config = 0;
  uint8_t micro_tile_mode = 0;   // DCE 8 and later
  // DCE 12 (log2 values)
  uint8_t sw_mode = 0, num_shader_engines = 0, num_pipes = 0;
  bool se_enable = false;
};

enum class AmdDceRotation : uint8_t { None = 0, Rotate90 = 1, Rotate180 = 2, Rotate270 = 3 };

struct AmdDceSurface {
  AmdDceGrphFormat format = AmdDceGrphFormat::Argb8888;
  AmdDceComponentOrder order = AmdDceComponentOrder::Argb;
  AmdDceTiling tiling;
  uint32_t width = 0, height = 0;   // GRPH_X_END / GRPH_Y_END (swapped for 90 and 270 degrees)
  uint32_t pitch_pixels = 0;
  AmdDceRotation rotation = AmdDceRotation::None;
  uint64_t address = 0;             // 256-byte aligned GPU (MC) address
};

class AmdDisplayDceScanout {
 public:
  AmdDisplayDceScanout(AmdDisplayRegisterMap& map, AmdDisplayVersion version) : map_(map), version_(version) {}

  // 12.2.6: the timing through the VBIOS, then CRTC_HORZ_COUNT_BY2_EN. Failed when the VBIOS table fails (nothing written then).
  [[nodiscard]] AmdDisplayStatus program_timing(IAmdDisplayDceCrtcVbios& vbios, uint32_t crtc, const AmdDceTiming& timing);
  // Enable: CRTC_MASTER_UPDATE_MODE = 0 and CRTC_MASTER_UPDATE_LOCK = 0 (where the version lists them), then EnableCRTC; disable:
  // EnableCRTC with the disable action.
  [[nodiscard]] AmdDisplayStatus enable_crtc(IAmdDisplayDceCrtcVbios& vbios, uint32_t crtc, bool enable);

  // Surface set-up of 12.2.6 and 9.3, then the address as a flip at the next vertical sync.
  [[nodiscard]] AmdDisplayStatus program_surface(uint32_t pipe, const AmdDceSurface& surface);
  // A flip: GRPH_UPDATE_LOCK = 1, GRPH_SURFACE_UPDATE_H_RETRACE_EN = immediate, primary (and, for stereo, secondary) high then low,
  // GRPH_UPDATE_LOCK = 0. `secondary` 0 = no stereo. The lock is released on every path once taken.
  [[nodiscard]] AmdDisplayStatus flip(uint32_t pipe, uint64_t primary, uint64_t secondary, bool immediate);
  // GRPH_UPDATE.GRPH_SURFACE_UPDATE_PENDING.
  [[nodiscard]] AmdDisplayStatus flip_pending(uint32_t pipe, bool* pending);
  // Turns the surface off (GRPH_ENABLE = 0).
  [[nodiscard]] AmdDisplayStatus disable_surface(uint32_t pipe);

 private:
  [[nodiscard]] bool dce() const;
  [[nodiscard]] bool dce12() const { return version_ == AmdDisplayVersion::Dce120 || version_ == AmdDisplayVersion::Dce121; }
  [[nodiscard]] AmdDisplayStatus write_fields(AmdDisplayReg reg, uint32_t instance, ArrayView<const AmdFieldValue> fields);
  [[nodiscard]] bool fits_all(ArrayView<const AmdFieldValue> fields) const;
  [[nodiscard]] AmdDisplayStatus check_address(AmdDisplayField high, uint64_t address) const;
  [[nodiscard]] AmdDisplayStatus write_address(uint32_t pipe, bool secondary, uint64_t address);

  AmdDisplayRegisterMap& map_;
  AmdDisplayVersion version_;
};

}  // namespace hardware::amd_display
