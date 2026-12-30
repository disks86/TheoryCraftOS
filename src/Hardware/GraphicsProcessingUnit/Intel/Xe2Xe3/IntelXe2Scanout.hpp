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
// Where the graphics core and the display engine meet (docs/Hardware/Intel/Xe2Xe3.md 12 and 12.1):
//
//   - the DRM modifiers a framebuffer of this family may carry, and the display unit's modifier for each: linear, X (display
//     versions below 30), Tile4, Intel modifier 16 (Tile4 LNL CCS: integrated parts, display 20 and later) and 17 (Tile4 BMG CCS:
//     discrete parts, display 14 and later); Crescent Island has no display;
//   - the formats a compressed plane accepts (the 8:8:8:8, 2:10:10:10 and 16-bit float RGB formats; no YUV, RGB565 or C8);
//   - the rules a framebuffer must meet before it is handed to the display: GGTT-mapped below 4 GiB, no Tile64, a compressed pitch of
//     at least four Tile4 tiles (and a multiple of it), 16 KiB surface alignment for a compressed plane, Battlemage's local memory in
//     physically contiguous, 64 KiB aligned units with a size that is a multiple of 64 KiB, and a render PAT index whose compression
//     matches the modifier;
//   - the PAT index of a scanout mapping in a VM (6, or 11 compressed: 9.5);
//   - the transient-display flush of 9.7 before a flip of a framebuffer rendered with the transient display L3 policy;
//   - where the driver's own boot console framebuffer goes (the Lunar Lake display variant of workaround 22019338487: never stolen).
//
// The framebuffer is handed over as the display unit's `intel_display_skl::PlaneState` (only its header is used here: the display
// unit is built for x86-64 alone, so it is not a `needs:` of this unit; see the status file, request R12). The display unit's own
// check_plane() still applies to the state this file fills (sizes, plane limits, the position and colour fields).
//
// Threading: pure functions; flush_before_flip() is as thread-safe as IntelXe2Flush.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Flush.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Surface.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

// DRM framebuffer modifiers: fourcc_mod_code(INTEL, n) = (1 << 56) | n (DisplaySkylakeAndLater.md 9.2).
constexpr uint64_t intel_modifier(uint32_t n) { return (uint64_t(1) << 56) | n; }
inline constexpr uint64_t kModLinear = 0;
inline constexpr uint64_t kModXTiled = intel_modifier(1);
inline constexpr uint64_t kModTile4 = intel_modifier(9);
inline constexpr uint64_t kModTile4LnlCcs = intel_modifier(16);
inline constexpr uint64_t kModTile4BmgCcs = intel_modifier(17);

inline constexpr uint8_t kPatScanout = 6;              // 9.5: display transient, no promote
inline constexpr uint8_t kPatCompressedScanout = 11;   // 9.5: the same, compressed
inline constexpr uint32_t kScanoutTile4Bytes = 128;    // Tile4 is 128 bytes x 32 rows
inline constexpr uint32_t kScanoutTile4Rows = 32;
inline constexpr uint32_t kScanoutXTileBytes = 512;    // X is 512 bytes x 8 rows
inline constexpr uint32_t kScanoutXTileRows = 8;
inline constexpr uint32_t kCompressedPitchTiles = 4;   // 12.1: the pitch is at least, and a multiple of, four Tile4 tiles
inline constexpr uint32_t kCompressedSurfaceAlignment = 16u * 1024u;
inline constexpr uint32_t kScanoutPageAlignment = 4096;   // PLANE_SURF bits 31:12
inline constexpr uint64_t kBmgCcsUnit = 64u * 1024u;   // 12.1: Battlemage's contiguity unit
inline constexpr uint64_t kScanoutAddressLimit = uint64_t(1) << 32;   // PLANE_SURF is a 32-bit GGTT address

enum class [[nodiscard]] Xe2ScanoutStatus : uint8_t {
  Ok,
  NoDisplay,        // Crescent Island, or an identity without a display version
  BadModifier,      // not a modifier of this family, or not on this part (16 on discrete, 17 on integrated, X from display 30)
  BadFormat,        // the format is not taken compressed (12.1), or not a display format
  BadTiling,        // Tile64 or HiZ for scanout, or a tiling the modifier does not name
  BadSize,          // zero width, height or pitch, or the buffer does not hold the rows
  BadStride,        // the pitch is not a whole number of tiles, below the row, or not four Tile4 tiles for a compressed plane
  BadAlignment,     // the GGTT address is not page aligned (16 KiB for a compressed plane)
  NotMappable,      // the surface reaches above 4 GiB of GGTT
  BadPlacement,     // Battlemage CCS: not in local memory, not in 64 KiB contiguous units, or a size that is not a multiple of 64 KiB
  BadPatIndex,      // a render PAT index whose compression does not match the modifier, or one the table does not list
};
const char* scanout_status_name(Xe2ScanoutStatus status);

// Whether the part has a display engine (12: Crescent Island has none). Uses the identity's display version.
bool scanout_display_present(const Xe2Identity& identity);
// The display unit's modifier for a DRM modifier on this part.
Xe2ScanoutStatus scanout_modifier(const Xe2Identity& identity, uint64_t drm_modifier, intel_display_skl::Modifier* out);
bool scanout_modifier_compressed(uint64_t drm_modifier);
// 12.1: the formats a plane takes with modifier 16 or 17.
bool scanout_compressed_format(intel_display_skl::PixelFormat format);
// 12: a scanout surface laid out by IntelXe2Surface may not be Tile64 (or HiZ); X only below display version 30.
bool scanout_tiling_allowed(const Xe2Identity& identity, Tiling tiling);
// The tiling of the surface layout that a modifier names.
Tiling scanout_modifier_tiling(uint64_t drm_modifier);
// 9.5, 12: the PAT index of a scanout mapping in a VM (Mesa's): 6, or 11 compressed. kNoPatIndex when the part has no display or
// the PAT table of its graphics version does not list the entry.
uint8_t scanout_pat_index(const Xe2Identity& identity, bool compressed);

enum class Xe2ScanoutMemory : uint8_t { System, Stolen, Local };
struct Xe2PhysExtent {
  uint64_t address = 0, bytes = 0;
};

struct Xe2ScanoutFb {
  intel_display_skl::PixelFormat format = intel_display_skl::PixelFormat::Xrgb8888;
  uint64_t modifier = kModLinear;
  uint32_t width = 0, height = 0;       // pixels
  uint32_t pitch = 0;                   // bytes per row
  uint64_t buffer_bytes = 0;            // the size of the buffer object
  uint64_t ggtt_address = 0;            // where offset 0 of the buffer is mapped in the GGTT
  Xe2ScanoutMemory memory = Xe2ScanoutMemory::System;
  ArrayView<const Xe2PhysExtent> extents;   // the buffer's physical extents in order (checked for Battlemage CCS); may be empty otherwise
  uint8_t render_pat_index = kNoPatIndex;   // the PAT index user space rendered it through; kNoPatIndex when not known
};

// 12.1 and 12 on a framebuffer, in this order: display, modifier, format, sizes and pitch, the buffer holding the rows (tiled surfaces
// in whole tile rows), alignment, the 4 GiB limit, Battlemage's placement, the render PAT index (`pat`: the GT's table; a compressed
// modifier needs a compressed entry, an uncompressed one an uncompressed entry).
Xe2ScanoutStatus check_scanout(const Xe2Identity& identity, const Xe2PatTable& pat, const Xe2ScanoutFb& fb);
// check_scanout(), then the framebuffer fields of `state` (format, modifier, size, pitch, surface; a source rectangle of zero width or
// height becomes the whole framebuffer; no aux distance and no clear colour: the compression state is in the flat CCS). The other
// fields (position, rotation, colour, flip) are left as they are. `state` is written only on success.
Xe2ScanoutStatus scanout_plane_state(const Xe2Identity& identity, const Xe2PatTable& pat, const Xe2ScanoutFb& fb,
                                     intel_display_skl::PlaneState* state);

// 12, 9.7: before the display reads a framebuffer rendered through the transient display L3 policy, the flush of 9.7 (which
// IntelXe2Flush makes a no-op where the part needs none). `render_pat_index` kNoPatIndex (not known) or outside the table flushes too.
[[nodiscard]] FlushStatus flush_before_flip(IntelXe2Flush& flush, const Xe2PatTable& pat, uint8_t render_pat_index);
// Whether a framebuffer rendered through `render_pat_index` needs that flush (the decision of flush_before_flip()).
bool scanout_needs_display_flush(const Xe2PatTable& pat, uint8_t render_pat_index);

// 12: the driver's own boot console framebuffer.
enum class Xe2ConsolePlacement : uint8_t {
  None,                  // no display
  Stolen,                // stolen memory (it fits)
  SystemWriteCombined,   // system memory, write-combined, mapped through the GGTT
  Local,                 // local memory (discrete parts, stolen memory too small)
};
// Lunar Lake (display variant of workaround 22019338487): always system memory. Other parts: stolen memory when `stolen_free_bytes`
// holds it, else system memory on integrated parts and local memory on discrete ones.
Xe2ConsolePlacement console_framebuffer_placement(const Xe2Identity& identity, uint64_t bytes, uint64_t stolen_free_bytes);

}  // namespace hardware::intel_xe2
