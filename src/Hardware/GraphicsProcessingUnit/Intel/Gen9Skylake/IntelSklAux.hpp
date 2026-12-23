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

// Auxiliary surfaces, fast clears and resolves of docs/Hardware/Intel/Gen9Skylake.md 11.3:
//
//  - the HiZ, MCS and CCS surfaces of a main surface (their element, tiling and alignment; laid out by IntelSklSurface) and the
//    auxiliary surface mode of RENDER_SURFACE_STATE, with the CCS_E rules;
//  - the MCS element encoding (clear value, identity value, decoding a sample's plane) and the CCS values;
//  - the fast-clear, resolve and MCS fast-clear rectangles in their scaled-down coordinates;
//  - the clear colour in dwords 12 to 15 of a surface state, written from the CPU or patched from the GPU;
//  - the flushes around fast clears, resolves, HiZ operations and redescribed surfaces, and the HiZ operation sequence;
//  - the ASTC void-extent denormal fix for big-core parts.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

// Auxiliary Surface Mode of RENDER_SURFACE_STATE dword 6 (Structures companion).
inline constexpr uint32_t kAuxNone = 0, kAuxCcsD = 1, kAuxMcs = 1, kAuxHiz = 3, kAuxCcsE = 5;
enum class AuxKind : uint8_t { None, HiZ, Mcs, CcsD, CcsE };
uint32_t aux_mode_value(AuxKind kind);

// CACHE_MODE_1 (0x7004) bits that gate the colour compression (11.3).
inline constexpr uint32_t kCacheMode1 = 0x7004;
inline constexpr uint32_t kCacheMode1DisableMcsCcs = 1u << 5;
inline constexpr uint32_t kCacheMode1DisableSingleSampleCompression = 1u << 15;

// The auxiliary surface of a main surface, to be laid out by compute_surface_layout. BadArgument when the main surface cannot have
// that kind: HiZ only for depth (one sample, the depth's own size: 16 bytes per 8x4 pixels), MCS only for multisampled colour (8 bits
// per pixel at 2x and 4x, 32 at 8x, 64 at 16x), CCS only for single-sampled Y-tiled colour of 32, 64 or 128 bits per pixel (2
// bits per 8x4, 4x4 or 2x4 block). CCS_E further needs a format marked CCS_E, Y tiling and a mip tail that stays within slot 11.
[[nodiscard]] intel_mem::MemStatus aux_surface_desc(AuxKind kind, const SurfaceDesc& main, SurfaceDesc* out);
// Whether `main` (laid out as `layout`, of `format`) may use lossless compression.
bool ccs_e_allowed(const format::FormatInfo& info, const SurfaceDesc& main, const SurfaceLayout& layout);
// The main-surface block one CCS element covers: 8x4 (32 bpp), 4x4 (64 bpp), 2x4 (128 bpp). False for other sizes.
[[nodiscard]] bool ccs_block(uint32_t main_bits, uint32_t* width, uint32_t* height);

// MCS (11.3).
uint32_t mcs_element_bits(uint32_t samples);    // 8, 8, 32, 64 for 2x, 4x, 8x, 16x; 0 otherwise
uint64_t mcs_clear_value(uint32_t samples);     // all ones of the element (the whole dword at 8x)
uint64_t mcs_identity_value(uint32_t samples);  // sample i in plane i ("uncompressed")
enum class McsSample : uint8_t { Plane, Clear };
// What sample `sample` of an element reads. Invalid for a value the encoding does not allow (an 8x value with bits 31:24 set other
// than the clear value, a zero field in the partly-clear form); BadArgument for a bad sample count or index.
[[nodiscard]] intel_mem::MemStatus mcs_decode(uint32_t samples, uint64_t value, uint32_t sample, McsSample* kind, uint32_t* plane);

// CCS values (2 bits per pair of cache lines).
enum CcsValue : uint8_t { kCcsResolved = 0, kCcsCompressed = 1, kCcsInvalid = 2, kCcsClear = 3 };
// Whether a value is allowed: 1 only with CCS_E, 2 never.
bool ccs_value_allowed(uint32_t value, bool lossless);
inline constexpr uint8_t kCcsFillResolved = 0x00;   // a byte of four "resolved" values: fresh CCS memory, or after a full resolve
inline constexpr uint8_t kCcsFillClear = 0xFF;      // four "clear" values

// Rectangles: [x0, x1) x [y0, y1).
struct AuxRect {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
// Single-sampled fast clear: aligned outward to 16 blocks, divided by 8 blocks. BadArgument for a format size CCS does not cover or an
// empty rectangle.
[[nodiscard]] intel_mem::MemStatus ccs_fast_clear_rect(uint32_t main_bits, const AuxRect& pixels, AuxRect* out);
// Resolve: the near corner divided (rounded down), the far corner rounded up to and divided by 8 blocks wide, 16 blocks high.
[[nodiscard]] intel_mem::MemStatus ccs_resolve_rect(uint32_t main_bits, const AuxRect& pixels, AuxRect* out);
// Multisampled fast clear: x divided by 8 (2x, 4x), 2 (8x), 1 (16x), y by 2, after aligning outward to twice those factors.
[[nodiscard]] intel_mem::MemStatus mcs_fast_clear_rect(uint32_t samples, const AuxRect& pixels, AuxRect* out);

// The clear colour in a RENDER_SURFACE_STATE (dwords 12 to 15: red, green, blue, alpha in the format's representation; for HiZ dword 12
// is the depth as a float and the others are left as they are). BadArgument for a surface state shorter than 16 dwords.
[[nodiscard]] intel_mem::MemStatus write_clear_color(ArrayView<uint32_t> surface_state, const uint32_t (&rgba)[4]);
[[nodiscard]] intel_mem::MemStatus write_depth_clear_value(ArrayView<uint32_t> surface_state, uint32_t depth_float_bits);
// Patches the clear colour of a surface state at GPU address `state_address` (64-byte aligned) from the command stream: two
// PIPE_CONTROL qword write-immediates (dwords 12-13, 14-15), then a PIPE_CONTROL with flush enable and state cache invalidate.
[[nodiscard]] intel_mem::MemStatus emit_clear_color_update(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                           uint64_t state_address, const uint32_t (&rgba)[4], bool ggtt);
// The depth variant: one dword (MI_STORE_DATA_IMM, status file) then the same invalidating PIPE_CONTROL.
[[nodiscard]] intel_mem::MemStatus emit_depth_clear_update(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                           uint64_t state_address, uint32_t depth_float_bits, bool ggtt);

// Flushes (11.3, render engine).
// Before a fast clear or resolve: render target flush and CS stall.
[[nodiscard]] intel_mem::MemStatus emit_aux_op_begin(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w);
// After it: render target flush and CS stall, with the texture cache invalidated so the surface can be sampled.
[[nodiscard]] intel_mem::MemStatus emit_aux_op_end(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w);
// Between rendering a surface as one format and sampling it as another: render target flush, texture invalidate, CS stall.
[[nodiscard]] intel_mem::MemStatus emit_redescribe_flush(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w);

enum class HizOp : uint8_t { DepthClear, DepthResolve, HizResolve };
// 3DSTATE_WM_HZ_OP for the operation over `rect` (pixels, exclusive end, at most 16384) with the sample count, a PIPE_CONTROL with a
// post-sync write-immediate to `scratch_address` (8-byte aligned), then 3DSTATE_WM_HZ_OP with every operation bit clear.
[[nodiscard]] intel_mem::MemStatus emit_hiz_op(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w, HizOp op,
                                               const AuxRect& rect, uint32_t samples, uint64_t scratch_address, bool ggtt);
// Sampling HiZ-compressed depth: single-sampled, the HiZ covering the whole surface. The reference also disables HiZ altogether for
// mip-mapped depth on Gen9 (hiz_allowed).
bool hiz_sampling_allowed(uint32_t samples, bool hiz_covers_surface);
bool hiz_allowed(uint32_t levels);

// The ASTC LDR void-extent fix (11.3, big core only): every LDR void-extent block whose colour components (UNORM16) have the bit
// pattern of an FP16 denormal gets those components flushed to zero (the sign bit kept). `blocks` is whole 16-byte blocks; returns
// how many blocks were changed. Nothing changes on LP parts.
uint32_t astc_fix_void_extent_denormals(ArrayView<uint8_t> blocks, bool big_core);

}  // namespace hardware::intel_skl
