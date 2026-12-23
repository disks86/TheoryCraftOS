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

// The pixel engine (GCSeries.md section 11 "Pixel engine and framebuffer", "Multisampling"): colour target 0 in the legacy states,
// the per-pipe addresses (or one address with SINGLE_BUFFER, or PE_COLOR_ADDR before HALTI0 and on GC880), render targets 1-7, the
// "no colour target" form, the RGBA16 integer substitution, depth (format, normalisation, no hierarchical Z), PE_LOGIC_OP with its
// SINGLE_BUFFER and SMALL_MSAA fields, blending, the alpha test, stencil, the HALTI5 per-target blend states, and the 2x / 4x MSAA tables.
//
// A surface is one level and layer of an image laid out by VivGcLayout (its address, padded size and row stride). Same conventions as
// VivGc3d.hpp: false (writer failed) for a request the core cannot take.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcLayout.hpp"

namespace hardware::viv_gc {

struct VivGcSurfaceDesc {
  uint32_t format = 0;              // index into kFormats
  Tiling tiling = Tiling::Linear;
  uint32_t address = 0;             // GPU address of the level and layer
  uint32_t stride = 0;              // bytes of one pixel row of the padded width (LevelLayout::stride)
  uint32_t padded_width = 0, padded_height = 0;   // pixels, sample-scaled
  uint32_t bpp = 4;                 // bytes per pixel as stored
  uint32_t samples = 1;             // 1, 2 or 4
  bool srgb = false;
  constexpr uint64_t layer_size() const { return uint64_t{stride} * padded_height; }
};

// The address each pixel pipe writes for `surface`: base + p x (layer size / pipes), or the base for every pipe with SINGLE_BUFFER.
uint32_t pipe_address(const VivGc3dCaps& caps, const VivGcSurfaceDesc& surface, uint32_t pipe);
// The PE format code of `format` on this core (RGBA16 integer as R32G32_UINT without PE_RGBA16I_FIX); empty when the PE cannot render it.
Optional<uint32_t> pe_format(const VivGc3dCaps& caps, uint32_t format);

struct VivGcColorTarget {
  VivGcSurfaceDesc surface;
  uint8_t write_mask = 0xF;          // COMPONENTS: bit 0 R ... bit 3 A
  bool blend_reads_destination = false;
  bool compressed = false;           // its tile status compresses (TS state, VivGcTileStatus)
};

enum class CompareFunc : uint8_t { Never = 0, Less = 1, Equal = 2, LessEqual = 3, Greater = 4, NotEqual = 5, GreaterEqual = 6, Always = 7 };
struct VivGcStencilFace {
  CompareFunc func = CompareFunc::Always;
  uint8_t fail = 0, depth_fail = 0, pass = 0;   // STENCIL_OP_* (reg::kStencilOp*)
  uint8_t ref = 0, value_mask = 0xFF, write_mask = 0xFF;
};
struct VivGcDepthStencil {
  bool depth_test = false;
  bool depth_write = false;
  CompareFunc depth_func = CompareFunc::Always;
  bool early_z = true;               // the shader neither discards nor writes depth (off on NO_EARLY_Z cores)
  bool stencil = false;
  bool two_sided = false;
  VivGcStencilFace front, back;
  bool alpha_test = false;
  CompareFunc alpha_func = CompareFunc::Always;
  uint8_t alpha_ref = 0;             // 8-bit, target 0
  uint16_t alpha_ref_half = 0;       // the same reference as half-float bits, for targets 1-7 on HALTI5
};

struct VivGcBlendTarget {
  bool enable = false;
  uint8_t src_rgb = 1, dst_rgb = 0, eq_rgb = 0;      // BLEND_FUNC_* / BLEND_EQ_*
  uint8_t src_alpha = 1, dst_alpha = 0, eq_alpha = 0;
};
struct VivGcBlendColor {
  uint8_t r8 = 0, g8 = 0, b8 = 0, a8 = 0;            // PE_ALPHA_BLEND_COLOR
  uint16_t r16 = 0, g16 = 0, b16 = 0, a16 = 0;       // half-float bits (PE_ALPHA_COLOR_EXT0/1)
};

struct VivGcPixelState {
  ArrayView<const VivGcColorTarget> colors;           // 0..8 targets
  const VivGcSurfaceDesc* depth = nullptr;            // Z16, D24S8 (X8Z24 / S8Z24) or S8 (with S8)
  uint32_t dummy_address = 0;                         // a valid address the PE may touch when there is no colour target
  uint32_t samples = 1;                               // of the framebuffer: 1, 2 or 4
  bool logic_op = false;                              // OP from `rop` (LOGIC_OP cores); COPY otherwise
  uint8_t rop = 0xC;                                  // LOGIC_OP_* (reg::kLogicOp*)
  VivGcBlendTarget blend[8];
  VivGcBlendColor blend_color;
  VivGcDepthStencil zsa;
};

// Every state of the pixel engine for `state`. Refused: more targets than the core has, a format the PE cannot render or a depth format
// it cannot store, targets of different sample counts, a split layout the core cannot use, a write mask on target 1-7 before HALTI5 (no
// per-target mask state) or blend states differing between targets there, MSAA other than 2x / 4x or without MSAA, a logic op without
// LOGIC_OP, no colour target and no dummy address.
[[nodiscard]] bool emit_pixel_state(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcPixelState& state);

// GL_MULTI_SAMPLE_CONFIG, RA_MULTISAMPLE_UNK00E04, RA_MULTISAMPLE_UNK00E10(0..3) and RA_CENTROID_TABLE(0..15) for 1, 2 or 4 samples.
[[nodiscard]] bool emit_msaa(VivGcCommandWriter& w, const VivGc3dCaps& caps, uint32_t samples);

}  // namespace hardware::viv_gc
