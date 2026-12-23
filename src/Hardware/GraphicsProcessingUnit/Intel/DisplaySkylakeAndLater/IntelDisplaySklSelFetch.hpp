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

// PSR2 selective fetch and manual tracking, version 12+ (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.11.4):
//
//   compute_su_area          the selective-update area of a commit: the union of the planes' damage as full-width lines, the full
//                            update cases, the start-at-line-0 and version 30 Panel Replay workarounds, the alignment to the SU Y
//                            granularity (or the DSC slice height), and the early-transport growth around the cursor
//   sel_fetch_plane_regs     SEL_FETCH_PLANE_POS/OFFSET/SIZE of one plane for an area
//   man_trk_value            PSR2_MAN_TRK_CTL for an area per version
//   IntelDisplaySklSelFetch  the per-commit writes (also what a DSB would carry): PSR2_MAN_TRK_CTL, the early-transport registers, the
//                            planes and the cursor, and turning selective fetch off
//
// Pure functions and register writes of one pipe's commit: not synchronised (a pipe belongs to its commit).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

// A rectangle in pipe (screen) coordinates, x2/y2 exclusive.
struct SfRect {
  int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
  constexpr bool empty() const { return x2 <= x1 || y2 <= y1; }
};

inline constexpr uint8_t kSelFetchPlanes = 6;   // SEL_FETCH_PLANE_* exist for planes 1-6 (index 0-5)

struct SfPlane {
  uint8_t plane = 0;                // universal plane index, 0 = plane 1
  bool visible = false;             // in the new state
  bool was_visible = false;         // in the old state
  SfRect dst, old_dst;              // the new and old destination rectangles
  bool changed = false;             // moved, appeared, disappeared or changed alpha: the old and new rectangles are damaged
  SfRect damage;                    // otherwise: the merged damage clips in screen space (empty: none)
  bool scaled = false, rotated = false;
  uint32_t surface_x = 0, surface_y = 0, src_width = 0;   // the source origin and width
  bool uv_plane = false;            // the UV plane of a planar format (its offset y counts half lines)
  int8_t linked_uv = -1;            // a planar format's linked Y plane: the index (in the same array) of its UV plane
};

struct SfCursor {
  bool visible = false;
  SfRect dst;
  bool changed = false;             // moved or changed: its old and new rectangles are damaged
  SfRect old_dst;
  uint32_t ctl = 0;                 // the cursor control value (SEL_FETCH_CUR_CTL takes it)
  uint32_t pos = 0;                 // the CURPOS value (CURPOS_ERLY_TPT with early transport)
};

struct SfContext {
  uint8_t pipe = 0, transcoder = 0;
  uint32_t width = 0, height = 0;   // the pipe's active size
  uint16_t y_granularity = 4;       // PsrConfig::su_y_granularity
  uint32_t dsc_slice_height = 0;    // DSC on: the slice height (0: no DSC)
  uint8_t dsc_engines = 1;          // DSC engines on the pipe (1 or 2)
  bool early_transport = false;
  bool pipe_scaler = false, async_flip = false;
  bool start_at_line0 = false;      // eDP MSO on Tiger Lake/ADL-P/MTL A-B (PSR2), or Wa_16029024088 (scanline indication without ET)
  bool pr_external_v30 = false;     // version 30 Panel Replay SU on external DP
  bool uhbr = false, ycbcr420 = false;
};

struct SuArea {
  bool full_update = false;
  uint32_t y1 = 0, y2 = 0;          // [y1, y2): empty when equal
  constexpr bool empty() const { return !full_update && y2 <= y1; }
};

enum class [[nodiscard]] SfStatus : uint8_t { Ok, NoSelectiveFetch, NoSuchPipe, BadInput };
[[nodiscard]] const char* sf_status_name(SfStatus status);

[[nodiscard]] SfStatus compute_su_area(const DisplayInfo& info, const SfContext& ctx, ArrayView<const SfPlane> planes,
                                       const SfCursor& cursor, SuArea* out);

struct SfPlaneRegs {
  bool enable = false;
  uint32_t pos = 0, offset = 0, size = 0;
};
// The plane's part of `area` (for a linked Y plane, `area_plane` is its UV plane; otherwise the plane itself).
[[nodiscard]] SfPlaneRegs sel_fetch_plane_regs(const SfPlane& plane, const SfPlane& area_plane, const SuArea& area, bool early_transport);
[[nodiscard]] uint32_t man_trk_value(const DisplayInfo& info, const SuArea& area);

class IntelDisplaySklSelFetch {
 public:
  static constexpr uint32_t kPlaneCtlEnable = 1u << 31;

  IntelDisplaySklSelFetch(driver::IRegisterSpace& registers, const DisplayInfo& info) : r_(registers), info_(info) {}

  // The writes of a commit. `cff_active`: an invalidate's continuous full frame is in force (IntelDisplaySklPsr), so below version 20
  // PSR2_MAN_TRK_CTL is left alone.
  [[nodiscard]] SfStatus program(const SfContext& ctx, ArrayView<const SfPlane> planes, const SfCursor& cursor, const SuArea& area,
                                 bool cff_active);
  // Selective fetch off: every plane's and the cursor's enable cleared.
  [[nodiscard]] SfStatus disable(uint8_t pipe);

 private:
  driver::IRegisterSpace& r_;
  DisplayInfo info_;
};

}  // namespace hardware::intel_display_skl
