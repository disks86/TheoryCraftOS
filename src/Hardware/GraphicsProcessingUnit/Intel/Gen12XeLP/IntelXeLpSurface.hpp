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

// Surface layout rules of Gen12 (docs/Hardware/Intel/Gen12XeLP.md 9.7, with the fast-clear rules of 11.4 that depend on the layout):
//
//  - whether a surface may have a CCS: Y or Ys main surface only, 64 KiB aligned, a scan-out main pitch that is a multiple of 512 bytes,
//    no CCS on a 3D Ys surface of 64 bits per pixel or more, depth only with HiZ (and not multisampled with HiZ write-through), stencil
//    not multisampled, the mip tail of a 3D Ys/Yf surface kept within slot 11 (Wa_1207137018);
//  - fast clear and in-place resolve (none on 3D surfaces on 12.0; the slow clear of small surfaces, Wa_18020603990);
//  - the image alignment: depth 8x4 (16-bit depth 8x8 at 1, 4, 16 samples, 16x4 at 2, 8), stencil 16x8, Ys/Yf colour the tile shape
//    (with Ys's division for multisampling), the rest by the Gen9 rules (docs/Hardware/Intel/Gen9Skylake.md 11.2);
//  - the framebuffer modifiers 6, 7 and 8 (render compression, media compression, render compression with clear colour): the plane
//    layout this unit gives a new buffer, and the check of a layout user space gives (pitches, offsets, sizes, CCS pitch = main / 8);
//  - the 32-byte clear-colour block of modifier 8.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

enum class XeLpTiling : uint8_t { Linear, X, Y, Yf, Ys };
enum class XeLpSurfaceKind : uint8_t { Color, Depth, Stencil };
enum class XeLpDimension : uint8_t { D1, D2, D3 };

struct XeLpSurfaceDesc {
  XeLpTiling tiling = XeLpTiling::Y;
  XeLpSurfaceKind kind = XeLpSurfaceKind::Color;
  XeLpDimension dimension = XeLpDimension::D2;
  uint32_t bits_per_pixel = 32;     // of an element (a compression block for block-compressed formats)
  uint32_t samples = 1;             // 1, 2, 4, 8 or 16
  bool block_compressed = false;    // BC/ETC/ASTC: alignment in blocks (Gen9 rule)
  bool hiz = false;                 // depth: has a HiZ buffer
  bool hiz_write_through = false;   // depth: HiZ write-through (depth data valid for sampling)
  bool scanout = false;             // will be scanned out compressed
  bool may_have_aux = true;         // colour: the Gen9 alignment with or without an auxiliary surface
  bool atomics = false;             // may be accessed with memory atomics (a storage image that may be viewed as 32-bit integer)
  uint8_t mip_tail_last_slot = 0xFF;   // the highest mip-tail slot used (0xFF: no mip tail)
  uint64_t address = 0;             // graphics address of the main surface
  uint32_t width = 0, height = 0;   // level 0, in pixels
  uint32_t pitch = 0;               // bytes
};

enum class XeLpCcsVerdict : uint8_t {
  Allowed,
  NotYTiled,              // linear, X or Yf
  Misaligned,             // not 64 KiB aligned
  ScanoutPitch,           // scan-out main pitch not a multiple of 512 bytes
  Ys3dWide,               // 3D Ys with 64 bits per pixel or more
  DepthWithoutHiz,
  MultisampledWriteThrough,   // HiZ write-through with more than one sample
  MultisampledStencil,
  MipTailTooLong,         // Wa_1207137018: a 3D Ys/Yf mip tail beyond slot 11
  Atomics,                // 16.5: memory atomics on CCS-compressed data are undefined on 12.0
  BadArgument,            // bits per pixel 0, samples not a power of two up to 16
};
XeLpCcsVerdict ccs_allowed(const XeLpSurfaceDesc& surface);

// 9.7 / 11.4: fast clear needs a CCS (ccs_allowed), is not available on 3D surfaces on 12.0, and is replaced by a slow clear for
// surfaces up to 256x256 at 32 bits per pixel or less (Wa_18020603990).
bool fast_clear_allowed(const XeLpSurfaceDesc& surface);
// In-place resolve: not on 3D surfaces on 12.0.
bool resolve_in_place_allowed(const XeLpSurfaceDesc& surface);
// Wa_14013111325: a fast-cleared multisampled surface of 8 or 16 bits per pixel is resolved before it is sampled.
bool resolve_before_sampling(const XeLpSurfaceDesc& surface, bool fast_cleared);

// Wa_1607794140 (16.5): Tiger Lake up to stepping C0 and DG1 use the variant of CCS_E that writes fast-clear values through (FCV).
enum class XeLpColorAux : uint8_t { CcsE, FcvCcsE };
XeLpColorAux color_ccs_usage(const XeLpIdentity& identity);

struct XeLpAlignment {
  uint32_t width = 0, height = 0;   // in elements
};
// The image (mip level) alignment. BadArgument for bits per pixel that are not 8, 16, 32, 64 or 128 on a Ys/Yf colour surface, an
// illegal sample count, or an unknown 16-bit depth sample count.
[[nodiscard]] intel_mem::MemStatus image_alignment(const XeLpSurfaceDesc& surface, XeLpAlignment* out);

// ---------------------------------------------------------------- framebuffer modifiers (9.7)

// fourcc_mod_code(INTEL, n): vendor 1 in bits 63:56.
inline constexpr uint64_t kModifierIntelVendor = uint64_t{1} << 56;
inline constexpr uint64_t kModYTiledGen12RcCcs = kModifierIntelVendor | 6;
inline constexpr uint64_t kModYTiledGen12McCcs = kModifierIntelVendor | 7;
inline constexpr uint64_t kModYTiledGen12RcCcsCc = kModifierIntelVendor | 8;

inline constexpr uint32_t kYTileWidthBytes = 128, kYTileRows = 32;
inline constexpr uint32_t kCcsMainPitchAlign = 512;      // 4 Y tiles
inline constexpr uint32_t kCcsPitchDivisor = 8;          // CCS pitch = main pitch / 8
inline constexpr uint64_t kCcsMainAlign = 64 * 1024;     // a CCS-capable surface is 64 KiB aligned
inline constexpr uint32_t kCcsLineBytes = 64;            // one CCS line covers 4x1 Y tiles
inline constexpr uint32_t kFbClearColorBytes = 32;
inline constexpr uint32_t kClearColorPitch = 64;   // (kFbClearColorBytes: the framebuffer clear-colour plane; the aux table's kClearColorBytes is its block in a buffer)

enum class XeLpFbFormat : uint8_t {
  Packed,   // one plane of `bits_per_pixel` (RGB, or packed YUV 4:2:2 with media compression)
  Nv12,     // two planes, 8-bit Y and interleaved UV at half height
  P01x,     // two planes, 16-bit Y and interleaved UV at half height (P010, P012, P016)
};
struct XeLpFbRequest {
  uint64_t modifier = kModYTiledGen12RcCcs;
  XeLpFbFormat format = XeLpFbFormat::Packed;
  uint32_t bits_per_pixel = 32;    // Packed only: 8, 16, 32 or 64
  uint32_t width = 0, height = 0;  // pixels, 1 to 16384
};
struct XeLpFbPlane {
  uint64_t offset = 0;
  uint32_t pitch = 0;
  uint64_t bytes = 0;   // what the plane needs from offset on
};
struct XeLpFbLayout {
  uint32_t planes = 0;
  XeLpFbPlane plane[4];
  uint64_t total_bytes = 0;
};
// What the planes of a modifier are: RC 6 (main, CCS), MC 7 (main, CCS; two-plane YUV: Y, UV, Y CCS, UV CCS), RC_CC 8 (main, CCS,
// clear colour). Main planes Y-tiled with the pitch rounded up to 512 bytes and the height to a tile row, each at a 64 KiB boundary;
// CCS planes linear with pitch main / 8 and one line per main tile row, at a 4 KiB boundary; the clear-colour block 64 bytes. Unsupported
// for a modifier this file does not know or a format the modifier does not allow (two-plane YUV with 6 or 8); BadArgument for a size of
// 0, above 16384, or a packed bits per pixel other than 8, 16, 32, 64.
[[nodiscard]] intel_mem::MemStatus framebuffer_layout(const XeLpFbRequest& request, XeLpFbLayout* out);
// Checks a layout given with a buffer of `buffer_bytes` (for example by user space's ADDFB2): the plane count of the modifier, main
// pitches multiples of 512 and big enough for the width, main offsets 64 KiB aligned, CCS pitch = main pitch / 8 and CCS offsets on a
// 64-byte line, the clear-colour plane 64-byte aligned with a pitch that is a multiple of 64, every plane inside the buffer (sizes from the
// pitch and the tile-row-aligned height), no two planes overlapping. Invalid with the first rule broken; Unsupported / BadArgument as
// framebuffer_layout.
[[nodiscard]] intel_mem::MemStatus check_framebuffer(const XeLpFbRequest& request, const XeLpFbLayout& layout, uint64_t buffer_bytes);

// ---------------------------------------------------------------- the clear-colour block (9.7, 11.4)

struct XeLpClearColor {
  uint32_t raw[4] = {};        // R, G, B, A as 32-bit values
  uint64_t converted = 0;      // the hardware's converted colour (low dword first): what the display engine reads
  uint64_t flags_3d = 0;       // 3D-only flags (the display ignores them)
};
// Writes / reads the 32 bytes (little endian). False when the view holds fewer than 32 bytes.
[[nodiscard]] bool write_clear_color(ArrayView<uint8_t> block, const XeLpClearColor& color);
[[nodiscard]] bool read_clear_color(ArrayView<const uint8_t> block, XeLpClearColor* out);

}  // namespace hardware::intel_xelp
