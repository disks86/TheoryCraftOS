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

// Universal planes and the cursor (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.2, with 9.1 and 9.2):
//
//   formats       the pixel formats of 12.2.1 (DRM fourcc names), their bytes per pixel, and which plane of which version takes them
//                 (HDR planes, the linked NV12 Y planes, #0870)
//   modifiers     the tiling modifiers of 9.2 per version and plane, their PLANE_CTL bits, tile geometry, stride units and the
//                 surface alignment of 9.1
//   check_plane   the size, minimum width (Wa_14011050563), stride, rotation (Y/Yf only, versions 9-12), edge (#1175), odd-x
//                 (Wa_16023981245) and colour-key (Wa_1606054188) rules
//   plane_regs    the register values: PLANE_CTL (format, order, tiling, decompression, rotation with DRM's 90/270 swapped, flip,
//                 key, ADL-P arbitration slots Wa_22012358565, async flip), PLANE_COLOR_CTL (alpha, YUV CSC mode or the input CSC,
//                 range, plane gamma), stride, position, size, offset, the 90/270 remapped view of 12.2.2
//   IntelDisplaySklPlane   the arming order of 12.2.2 (unarmed registers, pixel normalise, PLANE_CTL, PLANE_SURF), the disable,
//                 the asynchronous flip (PLANE_CTL bit 9 below version 30, PLANE_SURF bit 0 from 30), the NV12 Y-plane link
//                 (PLANE_CUS_CTL, bit 19), the firmware framebuffer read-out, and the cursor (CUR_FBC_CTL, CURCNTR, CURPOS, CURBASE)
//
// Watermarks and PLANE_BUF_CFG are 12.9's (F11); the plane input CSC and LUTs are IntelDisplaySklColor's; selective fetch is PSR's.
// Not synchronised: a plane belongs to its pipe's commit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

enum class PixelFormat : uint8_t {
  C8, Rgb565,
  Xrgb8888, Xbgr8888, Argb8888, Abgr8888,
  Xrgb2101010, Xbgr2101010, Argb2101010, Abgr2101010,
  Xrgb16161616F, Xbgr16161616F, Argb16161616F, Abgr16161616F,
  Yuyv, Yvyu, Uyvy, Vyuy, Xyuv8888,
  Nv12, P010, P012, P016,
  Y210, Y212, Y216, Xvyu2101010, Xvyu12_16161616, Xvyu16161616,
  Count,
};
struct FormatInfo {
  uint8_t cpp = 0;          // bytes per pixel of the first (Y or RGB) plane
  bool alpha = false, yuv = false, semi_planar = false;
  bool hdr_only = false;    // version 11+: HDR planes only
  uint8_t min_version = 9;  // first version with it at all
};
[[nodiscard]] FormatInfo format_info(PixelFormat format);

enum class Modifier : uint8_t {
  Linear, XTiled, YTiled, YfTiled, YTiledCcs, YfTiledCcs,
  YTiledGen12RcCcs, YTiledGen12McCcs, YTiledGen12RcCcsCc,
  Tile4, Tile4Dg2RcCcs, Tile4Dg2McCcs, Tile4Dg2RcCcsCc,
  Tile4MtlRcCcs, Tile4MtlMcCcs, Tile4MtlRcCcsCc, Tile4LnlCcs, Tile4BmgCcs,
  Count,
};

// Plane numbering (0 = plane 1).
[[nodiscard]] bool plane_is_hdr(const DisplayInfo& info, uint8_t plane);
[[nodiscard]] bool plane_is_nv12_y(const DisplayInfo& info, uint8_t plane);
// The Y plane linked to a UV plane on 11+: the first (or second) of planes 6/7 (4/5 on Rocket Lake and 13+); 0xFF none.
[[nodiscard]] uint8_t nv12_y_plane(const DisplayInfo& info, uint8_t pipe, uint8_t which);
[[nodiscard]] bool format_supported(const DisplayInfo& info, uint8_t pipe, uint8_t plane, PixelFormat format);
[[nodiscard]] bool modifier_supported(const DisplayInfo& info, uint8_t pipe, uint8_t plane, Modifier modifier);
[[nodiscard]] bool modifier_is_ccs(Modifier modifier);

// Tile geometry of colour plane 0: width in bytes and height in rows (linear: 64 x 1, the stride unit).
struct TileShape {
  uint32_t width_bytes = 0, height_rows = 0;
};
[[nodiscard]] TileShape tile_shape(Modifier modifier, uint8_t cpp);
// 9.1: the minimum GGTT alignment of the main surface (bytes). `async` ADL-P asynchronous flips, `iommu` VT-d translating display
// accesses on 9-11, `dpt` the surface goes through a DPT (version 12+: x512).
[[nodiscard]] uint32_t surface_alignment(const DisplayInfo& info, Modifier modifier, bool async, bool iommu, bool dpt);
[[nodiscard]] uint32_t cursor_alignment(const DisplayInfo& info, bool iommu);

enum class Rotation : uint8_t { R0, R90, R180, R270 };   // DRM (counter-clockwise) angles
enum class BlendMode : uint8_t { None, Premultiplied, Coverage };
enum class YuvEncoding : uint8_t { Bt601, Bt709, Bt2020 };
enum class ColorKey : uint8_t { None, Source, Destination };

struct PlaneState {
  PixelFormat format = PixelFormat::Xrgb8888;
  Modifier modifier = Modifier::Linear;
  uint32_t fb_width = 0, fb_height = 0;   // the framebuffer
  uint32_t pitch = 0;                     // bytes per row of colour plane 0
  uint32_t src_x = 0, src_y = 0, src_w = 0, src_h = 0;   // the source rectangle in the framebuffer (pixels)
  int32_t crtc_x = 0, crtc_y = 0;         // the position on the pipe
  uint32_t pipe_width = 0;                // for the #1175 edge rule
  Rotation rotation = Rotation::R0;
  bool reflect_x = false;                 // horizontal flip (11+)
  BlendMode blend = BlendMode::Premultiplied;
  YuvEncoding encoding = YuvEncoding::Bt601;
  bool yuv_full_range = false;
  ColorKey key = ColorKey::None;
  bool scaled = false;                    // bound to a scaler: PLANE_POS 0,0
  bool async_flip = false;
  bool pipe_gamma = false, pipe_csc = false;   // before 11: the colour plan's plane bits (IntelDisplaySklColor)
  bool plane_gamma_lut = false, plane_degamma_lut = false, plane_ctm = false;   // the plane colour pipeline (10+)
  uint64_t surface = 0;                   // GGTT address of the surface (or of the rotated view / DPT entry); semi-planar: the Y surface
  uint64_t uv_surface = 0;                // semi-planar: the UV surface (GGTT)
  uint32_t uv_pitch = 0;                  // semi-planar: bytes per row of the UV surface
  uint32_t key_value = 0, key_mask = 0, key_max = 0;   // PLANE_KEYVAL, PLANE_KEYMSK, PLANE_KEYMAX
  uint32_t rotated_height_tiles = 0;      // 90/270: the surface height in tiles (the remapped view's stride)
  uint32_t aux_distance = 0, aux_stride = 0;   // CCS: distance to the CCS (bytes) and, on 9-11, its stride (stride units)
  uint64_t clear_color = 0;               // the converted clear colour (_CC modifiers)
};

enum class [[nodiscard]] PlaneStatus : uint8_t {
  Ok,
  NoSuchPlane,
  BadFormat,          // the plane of this version does not take the format
  BadModifier,        // nor the modifier, or not with the format
  BadSize,            // zero, outside the framebuffer, above the limits of 12.2.1, below the minimum width
  BadStride,          // above the maximum, not a multiple of the unit, CCS pitch rule
  BadRotation,        // 90/270 without Y/Yf, from 13, with CCS or 16-bit formats
  EdgeRestriction,    // Gemini Lake #1175
  OddSourceX,         // Wa_16023981245
  KeyNotAllowed,      // Wa_1606054188
  BadAlignment,       // the surface address is not aligned (9.1)
  NoAsyncFlip,        // the modifier cannot be flipped asynchronously on this version
  NoYPlane,           // a semi-planar format on an SDR plane of 11+ without a free Y plane
  BadCursor,
  DeviceNotAnswering,
};
const char* plane_status_name(PlaneStatus status);

// 12.2.1 limits.
[[nodiscard]] uint32_t plane_max_width(const DisplayInfo& info, uint8_t plane, Modifier modifier, PixelFormat format);
[[nodiscard]] uint32_t plane_max_height(const DisplayInfo& info);
[[nodiscard]] uint32_t plane_min_width(const DisplayInfo& info, PixelFormat format);
[[nodiscard]] uint32_t plane_max_stride_bytes(const DisplayInfo& info, PixelFormat format, Rotation rotation);
[[nodiscard]] bool async_flip_allowed(const DisplayInfo& info, Modifier modifier);

[[nodiscard]] PlaneStatus check_plane(const DisplayInfo& info, PchType pch, uint8_t pipe, uint8_t plane, const PlaneState& state);

struct PlaneRegisters {
  uint32_t ctl = 0, color_ctl = 0, stride = 0, pos = 0, size = 0, offset = 0, aux_dist = 0, aux_offset = 0, cus_ctl = 0;
  uint32_t keyval = 0, keymsk = 0, keymax = 0;
  bool write_color_ctl = false, write_cus_ctl = false, write_cc = false, write_aux = false, write_aux_offset = false;
  uint64_t cc_val = 0;
  uint32_t surf = 0;                // PLANE_SURF without the async bit
  bool pixel_normalize = false;     // FP16 on an HDR plane with FBC: enable with factor 1.0
};
// Values for a checked state. `y_plane` the linked Y plane for an HDR UV plane (0xFF none), `fbc` the plane is FBC's.
[[nodiscard]] PlaneStatus plane_regs(const DisplayInfo& info, PchType pch, uint8_t pipe, uint8_t plane, const PlaneState& state, uint8_t y_plane,
                                     bool fbc, PlaneRegisters* out);
// The rotated view of 12.2.2 (90/270): stride = height in tiles, size swapped, offset x = height in tiles x tile height - y - h,
// offset y = x.
struct RotatedView {
  uint32_t stride = 0, width = 0, height = 0, offset_x = 0, offset_y = 0;
};
[[nodiscard]] RotatedView rotated_view(uint32_t height_tiles, uint32_t tile_height, uint32_t src_x, uint32_t src_y, uint32_t src_w, uint32_t src_h);

// The firmware's plane (7.2): enough to wrap the framebuffer and take it over.
struct FirmwarePlane {
  bool enabled = false;
  uint32_t format_bits = 0;     // PLANE_CTL format field
  bool rgbx = false;
  uint32_t tiling = 0;          // PLANE_CTL [12:10]
  uint32_t rotation = 0;        // the hardware field
  uint32_t surface = 0;         // GGTT address
  uint32_t stride = 0;          // the register (units)
  uint32_t width = 0, height = 0, x = 0, y = 0;
  PixelFormat format = PixelFormat::Xrgb8888;
  bool format_known = false;
  Modifier modifier = Modifier::Linear;
  uint32_t pitch_bytes = 0;
};

// Cursor (12.2.3).
struct CursorState {
  uint32_t width = 64, height = 64;   // width 64, 128 or 256; height 8..width (non-square through CUR_FBC_CTL on 9-13)
  int32_t x = 0, y = 0;
  bool rotate_180 = false;
  bool pipe_gamma = false, pipe_csc = false;   // before 11
  uint32_t surface = 0;               // GGTT address, linear ARGB8888
};

class IntelDisplaySklPlane {
 public:
  static constexpr uint32_t kCtl = 0x70180, kStride = 0x70188, kPos = 0x7018C, kSize = 0x70190, kKeyVal = 0x70194, kKeyMsk = 0x70198,
                            kSurf = 0x7019C, kKeyMax = 0x701A0, kOffset = 0x701A4, kPixelNormalize = 0x701A8, kSurfLive = 0x701AC,
                            kCcVal = 0x701B4, kAuxDist = 0x701C0, kAuxOffset = 0x701C4, kCusCtl = 0x701C8, kColorCtl = 0x701CC, kWm = 0x70240;
  static constexpr uint32_t kCurCntr = 0x70080, kCurBase = 0x70084, kCurPos = 0x70088, kCurFbcCtl = 0x700A0;
  static constexpr uint32_t kPipeStride = 0x1000, kPlaneStride = 0x100;
  static constexpr uint32_t kEnable = 1u << 31, kAsyncFlip = 1u << 9, kSurfAsync = 1u << 0, kYuv420YPlane = 1u << 19;
  static constexpr uint32_t kNormalizeEnable = 1u << 31, kNormalizeOne = 15360;
  static constexpr uint32_t kCusEnable = 1u << 31, kCusYPlaneSecond = 1u << 30;
  static constexpr uint32_t kCursor64 = 0x27, kCursor128 = 0x22, kCursor256 = 0x23, kCursorModeMask = 0x27, kCursorRotate180 = 1u << 15;
  static constexpr uint32_t kCursorPipeGamma = 1u << 26, kCursorPipeCsc = 1u << 24, kCursorArbShift = 28;
  static constexpr uint32_t kCurFbcEnable = 1u << 31;

  IntelDisplaySklPlane(driver::IRegisterSpace& registers, const DisplayInfo& info, PchType pch) : r_(registers), info_(info), pch_(pch) {}

  static constexpr uint32_t reg(uint32_t base, uint8_t pipe, uint8_t plane) { return base + kPipeStride * pipe + kPlaneStride * plane; }

  // 12.2.2: the unarmed registers in any order, PLANE_PIXEL_NORMALIZE, PLANE_CTL, PLANE_SURF last (it arms). `y_plane` the linked Y
  // plane of a semi-planar format on 11+ (programmed first, with bit 19), 0xFF none.
  [[nodiscard]] PlaneStatus update(uint8_t pipe, uint8_t plane, const PlaneState& state, uint8_t y_plane = 0xFF, bool fbc = false);
  // Watermarks are written by 12.9; here PLANE_CUS_CTL (HDR planes), PLANE_CTL and PLANE_SURF go to 0.
  void disable(uint8_t pipe, uint8_t plane);
  // Only the surface address changes: PLANE_CTL with the async bit then PLANE_SURF (below 30); PLANE_SURF with bit 0 (30+).
  [[nodiscard]] PlaneStatus async_flip(uint8_t pipe, uint8_t plane, const PlaneState& state);
  [[nodiscard]] FirmwarePlane read_firmware(uint8_t pipe, uint8_t plane);

  [[nodiscard]] static bool cursor_ok(const DisplayInfo& info, const CursorState& cursor);
  [[nodiscard]] uint32_t cursor_ctl(const CursorState& cursor) const;
  // CUR_FBC_CTL (9-13), CURCNTR, CURPOS, CURBASE.
  [[nodiscard]] PlaneStatus cursor_update(uint8_t pipe, const CursorState& cursor);
  // Only the position: CURPOS then CURBASE.
  [[nodiscard]] PlaneStatus cursor_move(uint8_t pipe, const CursorState& cursor);
  void cursor_disable(uint8_t pipe);
  [[nodiscard]] static uint32_t cursor_pos(int32_t x, int32_t y);

 private:
  bool exists(uint8_t pipe, uint8_t plane) const { return info_.has_pipe(pipe) && plane < info_.planes_per_pipe[pipe]; }

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  PchType pch_;
};

}  // namespace hardware::intel_display_skl
