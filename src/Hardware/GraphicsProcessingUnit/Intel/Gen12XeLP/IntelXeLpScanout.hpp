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

// Scan-out of Gen12 framebuffers by the display engine (docs/Hardware/Intel/Gen12XeLP.md 12, with the modifiers of 9.7):
//
//  - the caching of a scan-out buffer: MOCS 61 (the table's displayable index, 9.5; DG1's own) and PAT index 2 (the kernel's
//    "display" level of 9.2) or 1 (Mesa's scan-out and write-combined index);
//  - the hand-over of a framebuffer to the DisplaySkylakeAndLater unit's plane (`intel_display_skl::PlaneState`): the Intel modifier
//    6, 7 or 8 as the display's Gen12 CCS modifier, the main surface, its pitch, the CCS plane as the separate AUX distance (the
//    display engine does not use the aux table) and, for modifier 8, the converted clear colour read from the clear-colour plane.
//
// Only the plane-state structure of the display unit is used (a header-only type), so this file builds on every architecture of the
// unit; the display unit's own checks (`check_plane`, `plane_regs`) run on the result in the display unit.
// Stateless functions: no synchronisation.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

// ---------------------------------------------------------------- caching (12, 9.2, 9.5)

struct XeLpScanoutCaching {
  uint8_t mocs = 0;   // the MOCS index of the buffer's surface state / blits
  uint8_t pat = 0;    // the private PAT index of its GGTT / PPGTT mapping
};
// MOCS: 61 on the integrated parts; DG1's table (9.5) has no index 61, so DG1 takes the index `mocs_usage` reports for it (5).
// `mesa_mapping`: the user-mode driver's mapping (PAT 1); otherwise the kernel's (PAT 2). The document states the PAT indices for the
// integrated parts; DG1 takes the same ones (status file, open gap "DG1 scan-out caching").
[[nodiscard]] XeLpScanoutCaching scanout_caching(const XeLpFeatures& features, bool mesa_mapping);

// ---------------------------------------------------------------- the framebuffer handed to the display (12)

// The DRM fourcc of the display unit as this unit's framebuffer format: Packed with its bits per pixel, Nv12, or P01x.
struct XeLpScanoutFormat {
  XeLpFbFormat format = XeLpFbFormat::Packed;
  uint32_t bits_per_pixel = 0;   // Packed only
};
// False for PixelFormat::Count or above.
[[nodiscard]] bool scanout_format(intel_display_skl::PixelFormat format, XeLpScanoutFormat* out);

// The display unit's modifier for an Intel modifier of 9.7 (6, 7, 8). Unsupported for any other value.
[[nodiscard]] intel_mem::MemStatus scanout_modifier(uint64_t drm_modifier, intel_display_skl::Modifier* out);

struct XeLpScanoutFb {
  intel_display_skl::PixelFormat format = intel_display_skl::PixelFormat::Xrgb8888;
  uint64_t modifier = kModYTiledGen12RcCcs;
  uint32_t width = 0, height = 0;
  XeLpFbLayout layout;                          // the planes at their offsets in the buffer (framebuffer_layout or user space's)
  uint64_t buffer_bytes = 0;                    // the size of the buffer object
  uint64_t ggtt_address = 0;                    // where the buffer is mapped in the GGTT (offset 0 of the layout)
  ArrayView<const uint8_t> clear_color_block;   // modifier 8: the CPU's view of the clear-colour plane (32 bytes); else empty
};

// Fills the framebuffer fields of `state` (format, modifier, framebuffer size, pitch, surface, aux distance, clear colour; a source
// rectangle of zero width or height becomes the whole framebuffer) and leaves the others (position, rotation, colour, flip) as they
// are. Checks, in order:
//  - the modifier is 6, 7 or 8 (Unsupported otherwise), the display format is one this unit lays out (BadArgument otherwise);
//  - the layout obeys 9.7 for the format and size (`check_framebuffer`: Invalid / Unsupported / BadArgument as there);
//  - two-plane YUV with media compression: Unsupported. The display unit's plane state carries one AUX distance, and its Gen12 path
//    programs the linked Y plane without the Y plane's CCS (status file, request R10);
//  - the GGTT address is 64 KiB aligned (a CCS-capable surface, 9.7) and every plane ends below 4 GiB (PLANE_SURF and AUX_DIST are
//    32-bit): BadArgument;
//  - the CCS plane follows its main plane at a whole number of 4 KiB pages (AUX_DIST bits 31:12): BadArgument;
//  - modifier 8: the clear-colour view holds the 32-byte block (BadArgument otherwise), whose converted colour goes to PLANE_CC_VAL.
// `state` is written only on success.
[[nodiscard]] intel_mem::MemStatus scanout_plane_state(const XeLpScanoutFb& fb, intel_display_skl::PlaneState* state);

}  // namespace hardware::intel_xelp
