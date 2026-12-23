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

// The compression fields of Gen12 surface and depth/stencil state (docs/Hardware/Intel/Gen12XeLP.md 11.4), on the layouts generated from
// the Structures and Commands companions:
//
//  - RENDER_SURFACE_STATE's auxiliary fields for each compression mode of 11.4: the auxiliary surface mode (0 none, 5 CCS_E, 4 MCS_LCE),
//    the MCS surface (base, pitch, QPitch; the CCS is never given there, it comes from the aux table), memory compression for media
//    compressed surfaces, depth-stencil resource for sampled compressed depth or stencil, decompress-in-L3 when the view's channel
//    layout differs from the compressed one, and the clear-value address that every fast-clearable surface needs on Gen12;
//  - the depth, HiZ and stencil packets' compression bits (control surface, depth/stencil compression, HiZ write-through), the null
//    stencil buffer that mirrors the depth buffer, and the sequence after depth/stencil state: the post-sync PIPE_CONTROL of
//    Wa_1408224581 / Wa_14014097488 and the HiZ plane optimisation disable for a single-sampled D16 depth buffer (Wa_1808121037).
//
// The rules that decide whether a surface may be compressed or fast-cleared at all are IntelXeLpSurface.hpp's (9.7, 11.4).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

enum class XeLpAuxUsage : uint8_t {
  None,        // uncompressed
  CcsE,        // colour CCS (render targets write compressed)
  FcvCcsE,     // CCS_E with fast-clear values written through (Wa_1607794140: TGL up to C0, DG1); the same encoding
  Mcs,         // multisampled colour with an MCS only
  McsCcs,      // multisampled colour with an MCS and a CCS
  HizCcs,      // a HiZ + CCS depth surface being sampled (write-through or not)
  StencilCcs,  // a CCS-compressed stencil surface being sampled
  Media,       // media compression (written by the video engines)
};

// The auxiliary surface mode a usage takes (11.4): 0, 5 or 4.
inline constexpr uint32_t kAuxModeNone = 0, kAuxModeMcsLce = 4, kAuxModeCcsE = 5;
uint32_t aux_surface_mode(XeLpAuxUsage usage);

struct XeLpSurfaceAux {
  XeLpAuxUsage usage = XeLpAuxUsage::None;
  bool view_format_differs = false;   // the view's channel layout differs from the format the surface was compressed with
  bool fast_clearable = false;        // the surface can be fast-cleared: the clear value address is required
  uint64_t clear_address = 0;         // graphics address of the CLEAR_COLOR block, 64-byte aligned, below 2^48
  uint64_t mcs_address = 0;           // MCS usages: 4 KiB aligned
  uint32_t mcs_pitch = 0;             // bytes, a multiple of the 128-byte Y tile width, 1 to 512 tiles
  uint32_t mcs_qpitch = 0;            // rows between array slices of the MCS, a multiple of 4 (0 for a single slice)
};
// Writes the auxiliary fields into a 16-dword RENDER_SURFACE_STATE whose other fields are already set (the sample count is read from
// it). Fields of dword 6 that share bits with the YUV plane offsets are written only for MCS usages. BadArgument (state untouched) for
// fewer than 16 dwords, an MCS usage on a single-sampled surface or without an MCS address, a CCS-only usage on a multisampled surface
// other than as MCS, a fast-clearable surface without a 64-byte aligned clear address or with a usage that has no clear colour (none,
// media), a misaligned or out-of-range MCS pitch / QPitch / address.
[[nodiscard]] intel_mem::MemStatus apply_surface_aux(ArrayView<uint32_t> state, const XeLpSurfaceAux& aux);

// ---------------------------------------------------------------- depth and stencil

struct XeLpDepthCompression {
  bool hiz = false;              // 3DSTATE_DEPTH_BUFFER hierarchical depth buffer enable (needs the 3DSTATE_HIER_DEPTH_BUFFER)
  bool ccs = false;              // control surface enable + depth buffer compression enable (needs `hiz`, 9.7)
  bool write_through = false;    // 3DSTATE_HIER_DEPTH_BUFFER write-through (single-sampled only)
  uint32_t samples = 1;
};
// Sets the bits in an 8-dword 3DSTATE_DEPTH_BUFFER and (when `hiz`) a 5-dword 3DSTATE_HIER_DEPTH_BUFFER. BadArgument (nothing changed)
// for CCS without HiZ, write-through without HiZ or with more than one sample, or packets that are too short.
[[nodiscard]] intel_mem::MemStatus apply_depth_compression(ArrayView<uint32_t> depth, ArrayView<uint32_t> hier, const XeLpDepthCompression& c);
// 3DSTATE_STENCIL_BUFFER control surface enable + stencil compression enable.
[[nodiscard]] intel_mem::MemStatus apply_stencil_compression(ArrayView<uint32_t> stencil, bool ccs);
// A null 3DSTATE_STENCIL_BUFFER that mirrors the depth buffer's dimensions (11.4: width, height, depth, LOD, minimum array element, view
// extent, mip-tail LOD; surface type NULL). False for packets that are too short.
[[nodiscard]] bool null_stencil_for_depth(ArrayView<const uint32_t> depth, ArrayView<uint32_t> stencil);

// After depth/stencil state (11.4): Wa_1808121037's COMMON_SLICE_CHICKEN1 HiZ plane optimisation disable (masked; set for a
// single-sampled D16 depth buffer, cleared otherwise), then a PIPE_CONTROL with a post-sync immediate write to `scratch_address`
// (Wa_1408224581, Wa_14014097488). BadArgument for a scratch address of 0, not 8-byte aligned or above 48 bits.
[[nodiscard]] intel_mem::MemStatus emit_after_depth_stencil(IntelMemCommandWriter& w, bool d16_single_sampled, uint64_t scratch_address);

}  // namespace hardware::intel_xelp
