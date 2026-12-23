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

// Plane watermarks and the allocation of a pipe's DBUF range to its planes (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.9.1,
// 12.9.3, 12.9.5 "plane allocation", 12.9.4 "can a pipe tolerate SAGV", 12.9.6, 15.5 IPC):
//
//   1. wm_plane_params()      the per-colour-plane parameters (block size, minimum scan lines, blocks per line in 16.16 fixed point)
//   2. wm_compute_plane()     every level (methods 1 and 2, the selection rules, the version 9 workarounds, the minimum allocation),
//                             the transition watermark (IPC only), the SAGV level 0 and its transition watermark (12+, not Rocket Lake)
//   3. wm_compute_pipe()      the planes and the cursor of one pipe, the vblank check (prefill), the cursor's fixed allocation at the
//                             end of the range, the highest level whose minimums fit, the proportional distribution of the rest, the
//                             disabled levels (with the copied values of the disabled-level workarounds) and the SAGV verdict
//   4. register values        PLANE_WM / CUR_WM, the transition and SAGV registers, PLANE_BUF_CFG, PLANE_NV12_BUF_CFG (9/10),
//                             PLANE_MIN_BUF_CFG (30+), WM_LINETIME, LNL_PKG_C_LATENCY, DISP_ARB_CTL2.DISP_IPC_ENABLE
//   5. ddb_update_order()     the order in which pipes may take their new ranges (12.9.5 "update order")
//
// Everything but the register writes is pure computation over the inputs, done in the commit's check phase; the results are small
// fixed-size structures the caller keeps per pipe. Not synchronised.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] WmStatus : uint8_t {
  Ok,
  InvalidPlane,      // a plane's parameters cannot be computed (zero rate or width, an 8-byte format rotated by 90/270, ...)
  VblankTooShort,    // not even level 0 fits into the vblank with the pipe's prefill (12.9.3 "vblank check")
  DdbTooSmall,       // not even level 0's minimum allocations fit into the pipe's DBUF range (12.9.5 step 2)
  OrderImpossible,   // ddb_update_order(): no pipe can take its new range without overlapping another's current one
};
const char* wm_status_name(WmStatus status);

// 16.16 fixed point, held in 64 bits so that the intermediate products of 12.9.3 never wrap.
using Fixed16 = uint64_t;
inline constexpr Fixed16 kFixedOne = 1u << 16;

// What the watermark code needs beyond the platform, read once at initialisation (IntelDisplaySklMemory).
struct WmContext {
  DisplayInfo info;
  WmLatency latency;            // after finish_latency()
  uint16_t sagv_block_us = 0;   // 0: no SAGV
  bool ipc = false;             // DISP_IPC_ENABLE is set (wm_ipc_allowed())
};

enum class WmTiling : uint8_t { Linear, X, Y, Yf, Tile4 };
// One colour plane as the watermark sees it.
struct WmPlaneDesc {
  uint32_t width = 0;            // source width of this colour plane in pixels (a planar UV plane: half the Y width)
  uint32_t pixel_rate_khz = 0;   // the plane's adjusted pixel rate (wm_adjusted_rate())
  uint8_t cpp = 0;               // bytes per pixel of this colour plane
  WmTiling tiling = WmTiling::Linear;
  bool render_compressed = false;   // a CCS surface (version 9 Display WA #1125)
  bool rotated_90 = false;          // 90 or 270 degrees
  bool x_pan = false;               // a non-zero x pan offset (version 30+ blocks-per-line rule)
  bool async_flip = false;          // the plane does an asynchronous flip (13-20: level 0 only)
};
// The pipe's pixel rate scaled by a plane's down-scale factors (source larger than destination), or a data rate the same way.
[[nodiscard]] uint64_t wm_adjusted_rate(uint64_t rate, uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h);

struct WmParams {
  Fixed16 blocks_per_line = 0, y_tile_minimum = 0;
  uint32_t bytes_per_line = 0, pixel_rate_khz = 0, linetime_us = 0;
  uint16_t block_bytes = 512;
  uint8_t cpp = 0, y_min_scanlines = 4;
  bool y_tiled = false, x_tiled = false, render_compressed = false, async_minimal = false;
};
[[nodiscard]] WmStatus wm_plane_params(const WmContext& ctx, uint32_t htotal, const WmPlaneDesc& desc, WmParams* out);
// The latency of a level as used for a plane (12.9.2 "at use": +4 µs with IPC on Kaby/Coffee/Comet Lake, +15 µs for X-tiled planes
// with the memory-bandwidth workaround of version 9); 0 stays 0.
[[nodiscard]] uint32_t wm_level_latency(const WmContext& ctx, uint8_t level, const WmParams& params);

inline constexpr uint16_t kWmUnusable = 0xFFFF;   // min_ddb of a level that cannot be used
struct WmLevel {
  uint16_t blocks = 0, lines = 0;
  uint16_t min_ddb = 0;         // blocks of DBUF the level needs; kWmUnusable for an unusable level
  uint16_t latency_us = 0;
  bool enable = false, ignore_lines = false, auto_min_alloc = false;
  constexpr bool operator==(const WmLevel&) const = default;
};
// One level (12.9.3 "level computation"). `previous` is the level below (the version 9 monotonic rule); for level 0 pass itself.
[[nodiscard]] WmLevel wm_compute_level(const WmContext& ctx, uint32_t htotal, const WmParams& params, uint8_t level, uint32_t latency_us,
                                       const WmLevel& previous);
// The transition watermark from level 0 (only with IPC, never on version 9); disabled otherwise.
[[nodiscard]] WmLevel wm_compute_transition(const WmContext& ctx, const WmParams& params, const WmLevel& level0);
// Rocket Lake and versions below 12 have no SAGV watermark. Where it exists without the hardware registers (version 12, discrete 13+),
// it replaces level 0 and the transition watermark in PLANE_WM / PLANE_WM_TRANS while SAGV is allowed.
constexpr bool wm_has_sagv_wm(const DisplayInfo& info) { return info.version >= 12 && info.platform != Platform::RocketLake; }

struct WmPlane {
  WmLevel wm[8];
  uint16_t uv_min_ddb[8] = {};  // version 9/10 planar: the UV colour plane's minimum per level
  WmLevel trans, sagv0, sagv_trans;
  bool enabled = false;
  bool planar = false;          // version 9/10 planar: two DBUF ranges
};
// A plane's watermarks: `desc` is colour plane 0 (Y of a planar format); `uv` the UV colour plane on version 9/10 (null otherwise).
[[nodiscard]] WmStatus wm_compute_plane(const WmContext& ctx, uint32_t htotal, const WmPlaneDesc& desc, const WmPlaneDesc* uv, WmPlane* out);

// The pipe's prefill (12.9.3 vblank check): lines needed before the first active line besides the level's latency.
struct WmPrefill {
  uint32_t vblank_lines = 0;       // the vblank (or VRR guard band) length in lines
  uint8_t framestart_delay = 1;    // lines (TRANSCONF frame-start delay + 1)
  uint8_t scalers = 0;             // pipe and plane scalers in use
  bool panel_fitter = false;       // one of them is the pipe's panel fitter
  bool dsc = false;                // DSC adds 1.5 lines
  Fixed16 scaler1_adjust = kFixedOne, scaler2_adjust = kFixedOne;   // the scalers' worst-case down-scale factors
  Fixed16 cdclk_adjust = kFixedOne;  // pixel rate / (CD clock x pixels per clock) when above 1
};

inline constexpr uint32_t kWmMaxPlanes = 8;
struct WmPlaneInput {
  bool enabled = false;
  WmPlaneDesc desc;
  bool planar = false;          // version 9/10 planar format: `uv` is the UV colour plane
  WmPlaneDesc uv;
  uint64_t data_rate = 0;       // relative data rate (width x height x cpp after the scaling ratio) of `desc`
  uint64_t uv_data_rate = 0;    // and of `uv`
};
struct WmPipeInput {
  uint32_t htotal = 0;
  uint32_t pixel_rate_khz = 0;  // the pipe's pixel rate (the cursor's)
  uint32_t mode_clock_khz = 0;  // the mode's pixel clock (prefill time to lines)
  uint8_t active_pipes = 1;     // count of active pipes (cursor allocation)
  DdbRange range;               // the pipe's DBUF range (dbuf_pipe_range())
  bool interlaced = false, inherited = false;   // SAGV cannot be tolerated by either
  uint8_t planes = 0;           // universal planes of the pipe
  WmPlaneInput plane[kWmMaxPlanes];
  bool cursor_enabled = false;
  uint32_t cursor_width = 0;    // the cursor's width now
  uint32_t cursor_max_width = 256;   // the largest cursor (the fixed allocation)
  WmPrefill prefill;
};
struct WmPipeResult {
  WmPlane plane[kWmMaxPlanes];
  WmPlane cursor;
  DdbRange ddb[kWmMaxPlanes], ddb_y[kWmMaxPlanes];   // ddb_y: the version 9/10 planar Y range (PLANE_NV12_BUF_CFG)
  DdbRange cursor_ddb;
  uint16_t min_ddb[kWmMaxPlanes] = {};               // version 30+: PLANE_MIN_BUF_CFG
  uint8_t level = 0;                                 // the highest level the allocation reached
  bool level_limited_by_vblank = false;              // a level was disabled by the vblank check (PSR, Wa_14015648006)
  bool sagv_ok = false;                              // the pipe tolerates SAGV
};
// Step 3 for one active pipe.
[[nodiscard]] WmStatus wm_compute_pipe(const WmContext& ctx, const WmPipeInput& in, WmPipeResult* out);
// The cursor's fixed allocation: the largest usable level's minimum for an ARGB8888 linear cursor of the maximum width, at least 32
// blocks with one active pipe and 8 otherwise.
[[nodiscard]] uint16_t wm_cursor_allocation(const WmContext& ctx, uint32_t htotal, uint32_t pixel_rate_khz, uint32_t max_width,
                                            uint8_t active_pipes);
// The prefill in 16.16 lines for a latency (exposed for the VRR guard band, 12.12).
[[nodiscard]] Fixed16 wm_prefill_lines(const WmPrefill& prefill, uint32_t mode_clock_khz, uint32_t htotal, uint16_t wm0_lines,
                                       uint32_t latency_us);

// ------------------------------------------------------------------ registers (12.9.1)
[[nodiscard]] uint32_t wm_level_value(const WmLevel& level);
[[nodiscard]] uint32_t wm_ddb_value(const DdbRange& range);    // bits 28:16 end - 1, 12:0 start; 0 for an empty range
[[nodiscard]] uint32_t wm_min_buf_value(uint16_t min_blocks);  // PLANE_MIN_BUF_CFG: bit 31 and the minimum, 0 for none
// Writes a plane's watermark and buffer registers (levels, transition, the SAGV pair where the hardware has it, PLANE_BUF_CFG,
// PLANE_NV12_BUF_CFG on 9/10, PLANE_MIN_BUF_CFG on 30+). They latch with the plane's surface write. `sagv_on` (SAGV allowed): the
// hardware SAGV registers get the SAGV values, else level 0 and the transition watermark (12.9.3); without those registers the SAGV
// values go into level 0 and the transition register instead.
void wm_write_plane(driver::IRegisterSpace& r, const WmContext& ctx, uint8_t pipe, uint8_t plane, const WmPipeResult& result, bool sagv_on);
void wm_write_cursor(driver::IRegisterSpace& r, const WmContext& ctx, uint8_t pipe, const WmPipeResult& result, bool sagv_on);

// WM_LINETIME: the line time in 1/8 µs (at most 0x1FF), halved on Broxton/Gemini Lake with IPC (Display WA #1135).
[[nodiscard]] uint32_t wm_linetime_value(const WmContext& ctx, uint32_t htotal, uint32_t pixel_rate_khz);
// LNL_PKG_C_LATENCY (version 20+, 12.9.6 with Wa_22020299601 / Wa_22020432604). `max_linetime_us`: the longest line time of the
// active pipes (0: none); `flipq_exec_us`: the DMC's flip-queue execution time when flip queues are in use (else 0).
[[nodiscard]] uint32_t wm_pkgc_latency_value(const WmContext& ctx, uint32_t max_linetime_us, bool any_vrr, uint32_t flipq_exec_us);
// IPC (12.9.2): never on Skylake; on Kaby/Coffee/Comet Lake only with symmetric memory; otherwise allowed.
[[nodiscard]] bool wm_ipc_allowed(const DisplayInfo& info, const DramInfo& dram);
void wm_set_ipc(driver::IRegisterSpace& r, bool enable);

// SAGV tolerance of a pipe (12.9.4) from its computed watermarks.
[[nodiscard]] bool wm_pipe_tolerates_sagv(const WmContext& ctx, const WmPipeInput& in, const WmPipeResult& result);

// 12.9.5 update order: `old_ranges` / `new_ranges` per pipe, `pipes` the pipes being updated. `order` receives them in an order where
// each new range overlaps no other pipe's still-current range; `wait_after[i]` is set when the caller must wait a vblank of order[i]
// before the next pipe (its range shrank or moved and more pipes follow).
[[nodiscard]] WmStatus ddb_update_order(const DdbRange (&old_ranges)[4], const DdbRange (&new_ranges)[4], uint8_t pipes, uint8_t (&order)[4],
                                        bool (&wait_after)[4], uint8_t* count);

}  // namespace hardware::intel_display_skl
