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

// The display paths of R300-R500 and RS4xx-RS7xx that the bring-up and command paths touch (docs/Hardware/AMD/R300.md 12.1 and
// 12.4): the scanout base and page flip of the legacy CRTCs (CRTC_OFFSET with the offset lock and the GUI-trigger poll, CRTC_PITCH)
// and of the AVIVO graphics surfaces (D1GRPH_UPDATE lock, flip control, pitch, secondary then primary address, the pending poll),
// whether a flip is still pending, and the AVIVO encoder bit-depth control (truncation or spatial dithering for 6- and 8-bit sinks).
// Thread context; one flip per CRTC at a time (the caller serialises per CRTC).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"

namespace hardware::amd_r300 {

namespace display_reg {
// Legacy (CRTC 2 at +0x100).
inline constexpr uint32_t kCrtcOffset = 0x0224, kCrtcOffsetCntl = 0x0228, kCrtcPitch = 0x022C, kLegacyCrtc2Stride = 0x100;
inline constexpr uint32_t kOffsetLock = 1u << 31, kGuiTrigOffset = 1u << 30;
// AVIVO (CRTC 2 at +0x800).
inline constexpr uint32_t kD1GrphPrimarySurfaceAddress = 0x6110, kD1GrphSecondarySurfaceAddress = 0x6118, kD1GrphPitch = 0x6120;
inline constexpr uint32_t kD1GrphUpdate = 0x6144, kD1GrphFlipControl = 0x6148, kAvivoCrtc2Stride = 0x800;
inline constexpr uint32_t kSurfaceUpdatePending = 1u << 2, kUpdateLock = 1u << 16, kFlipAtHorizontalRetrace = 1u << 0;
// AVIVO encoder bit-depth control.
inline constexpr uint32_t kDdiaBitDepthControl = 0x7214, kTmdsaBitDepthControl = 0x7894, kDvoaBitDepthControl = 0x7988;
inline constexpr uint32_t kLvtmaBitDepthControl = 0x7A94;
inline constexpr uint32_t kTruncateEnable = 1u << 0, kTruncateDepth = 1u << 4, kSpatialDitherEnable = 1u << 8;
inline constexpr uint32_t kSpatialDitherDepth = 1u << 12;
}  // namespace display_reg

enum class FlipStatus : uint8_t {
  Ok,
  BadCrtc,       // a CRTC index other than 0 or 1
  BadSurface,    // a base the register cannot hold, or a pitch of 0 or beyond the field
  Timeout,       // the new base was never latched for the update (the lock is released anyway)
};
const char* flip_status_name(FlipStatus status);

struct FlipRequest {
  uint32_t crtc = 0;
  // Legacy: the offset from the frame-buffer start (DISPLAY_BASE_ADDR, 9.2), below 2^30. AVIVO: the GPU address, below 4 GiB.
  uint64_t base = 0;
  uint32_t pitch_pixels = 0;
  bool immediate = false;        // AVIVO: flip at the horizontal retrace instead of the vertical blank
};
// 12.1: program the new scanout base. On legacy parts it takes effect at the next vertical blank; on AVIVO parts at the next blank
// (or horizontal retrace for an immediate flip).
[[nodiscard]] FlipStatus page_flip(AmdR300Access& access, const FlipRequest& request);
// True while the CRTC has not latched the last base yet (legacy CRTC_OFFSET bit 30, AVIVO D1GRPH_UPDATE bit 2).
bool flip_pending(AmdR300Access& access, uint32_t crtc);
// The legacy CRTC_PITCH value of a pitch: p | p << 16 with p = pixels / 8 rounded up.
uint32_t legacy_crtc_pitch(uint32_t pitch_pixels);

// 12.4: the AVIVO encoders with a bit-depth control register.
enum class AvivoEncoder : uint8_t { Tmdsa, Lvtma, Dvoa, Ddia };
uint32_t bit_depth_control_register(AvivoEncoder encoder);
// The register value for a sink of `bits_per_component`: 6 or 8 bits get truncation or (with `dither`) spatial dithering, 8 with the
// depth-select bit; anything else 0.
uint32_t bit_depth_control_value(uint32_t bits_per_component, bool dither);
// Writes the encoder's control; false on chips without the AVIVO display (their dithering belongs to the legacy encoders).
[[nodiscard]] bool set_output_dither(AmdR300Access& access, AvivoEncoder encoder, uint32_t bits_per_component, bool dither);

}  // namespace hardware::amd_r300
