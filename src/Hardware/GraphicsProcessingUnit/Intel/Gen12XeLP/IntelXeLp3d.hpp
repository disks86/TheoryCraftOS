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

// The encoders of the 3D device (checklist I6) for the draw-time state of section 11 and the Gen9/Gen11 pipeline Xe-LP inherits: packets
// and state structures built field by field from the generated layouts (IntelXeLpPackets.hpp), Y-tiled addressing (9.7: 128-byte x 32-row
// tiles whose 16-byte columns are stored one after the other), RENDER_SURFACE_STATE for 2D render targets and textures (11.4), SAMPLER_STATE,
// the viewport, scissor and blend structures, and the vertex formats the vertex fetcher reads.
//
// Floats travel as IEEE single-precision bit patterns and are computed with emulation::softfloat: the unit is also built for AArch64 with
// -mgeneral-regs-only, where no float arithmetic may appear.
#pragma once
// The interface header (IGraphicsDevice.hpp) needs floating-point registers that the AArch64 kernel is built without
// (-mgeneral-regs-only): on AArch64 this file is empty and the instance offers no graphics_device() (integration request R12 in the
// status file). Nothing here computes in floating point: floats are read as their bit patterns.
#if !defined(__aarch64__)
#define INTEL_XELP_3D_DEVICE 1
#include <stdint.h>
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpFields.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSurfaceState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

// The bits of a float the interface hands over (never computed with here).
inline uint32_t f32_bits(const float& value) { return __builtin_bit_cast(uint32_t, value); }
inline constexpr uint32_t kF32One = 0x3F800000u, kF32Half = 0x3F000000u;

// --- Y tiling (9.7) ---------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kYTileBytes = 4096, kYTileWidth = 128, kYTileHeight = 32, kYTileColumn = 16;
// The byte offset of byte `x_bytes` of row `y` in a Y-tiled surface of `pitch` bytes (a multiple of 128): the tile (row-major across the
// surface), then the 16-byte column inside the tile (column-major), then the row inside the column.
constexpr uint64_t y_tiled_offset(uint32_t x_bytes, uint32_t y, uint32_t pitch) {
  const uint64_t tile = uint64_t{y / kYTileHeight} * (pitch / kYTileWidth) + x_bytes / kYTileWidth;
  const uint32_t in_tile_x = x_bytes % kYTileWidth;
  return tile * kYTileBytes + uint64_t{in_tile_x / kYTileColumn} * (kYTileHeight * kYTileColumn) + uint64_t{y % kYTileHeight} * kYTileColumn +
         in_tile_x % kYTileColumn;
}

// --- packets and structures --------------------------------------------------------------------------------------------------------------

// A packet or state structure being built from its generated layout. A field that does not fit marks it bad; emit() and copy_to() then
// refuse it, so an out-of-range value never reaches the GPU.
class XeLpDwords {
 public:
  static constexpr uint32_t kMax = 72;
  // A structure of `dwords` zeroed dwords.
  explicit XeLpDwords(uint32_t dwords) : count_(dwords <= kMax ? dwords : 0), ok_(dwords <= kMax && dwords != 0) {}
  // A packet: `header` (the generated kHeader, whose length field is that of the packet's fixed size) with its length field set for
  // `dwords` dwords (variable-length packets) and the length bias of 3D and MI commands, 2.
  static XeLpDwords packet(uint32_t header, uint32_t dwords, uint32_t bias = 2);

  XeLpDwords& set(Field f, uint64_t value) {
    ok_ = ok_ && put_field(view(), f, value);
    return *this;
  }
  XeLpDwords& set_dword(uint32_t index, uint32_t value) {
    if (index >= count_) [[unlikely]] {
      ok_ = false;
      return *this;
    }
    d_[index] = value;
    return *this;
  }
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(d_, count_); }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(d_, count_); }
  uint32_t count() const { return count_; }
  bool ok() const { return ok_; }
  void fail() { ok_ = false; }
  [[nodiscard]] intel_mem::MemStatus emit(intel_mem::IntelMemCommandWriter& w) const;
  // Into `out` (its size at least count()). False for a bad structure or too small a destination.
  [[nodiscard]] bool copy_to(ArrayView<uint32_t> out) const;

 private:
  uint32_t d_[kMax] = {};
  uint32_t count_ = 0;
  bool ok_ = false;
};

// --- surfaces (11.4) ---------------------------------------------------------------------------------------------------------------------

struct XeLpSurface2d {
  uint64_t address = 0;         // graphics address, 4 KiB aligned for Y tiling
  uint32_t format = 0;          // pkt::surface_format
  uint32_t width = 0, height = 0;   // pixels, 1 to 16384
  uint32_t pitch = 0;           // bytes; a multiple of 128 when Y-tiled
  uint32_t mocs = 0;            // mocs_field()
  bool y_tiled = true;
  uint32_t halign = 1, valign = 1;   // the HALIGN_/VALIGN_ codes: 1 = 4, 2 = 8, 3 = 16
  XeLpSurfaceAux aux;           // CCS_E for a compressed surface (apply_surface_aux)
};
// The 16 dwords of RENDER_SURFACE_STATE for a single-level, single-sampled 2D surface (Width, Height and Pitch hold the value minus one),
// shader channel selects R, G, B, A, then the auxiliary fields of 11.4. BadArgument (state untouched) for a size, pitch, address or MOCS
// out of range or a misaligned Y-tiled surface; apply_surface_aux's status otherwise.
[[nodiscard]] intel_mem::MemStatus encode_surface_2d(const XeLpSurface2d& surface, ArrayView<uint32_t> state);
// A SURFTYPE_NULL surface of a size (what the unused render-target entries of a binding table point at).
[[nodiscard]] bool encode_null_surface(uint32_t width, uint32_t height, uint32_t mocs, ArrayView<uint32_t> state);

// --- samplers -----------------------------------------------------------------------------------------------------------------------------

// SAMPLER_STATE (4 dwords) for a single-level texture: the filters, mip filter none (the device's images have one level), LOD 0 to 0, the
// LOD bias as s4.8 (clamped to its range), the U and V address modes (W the same as U). False for AddressMode::ClampToBorder, which needs
// the border-colour state the device does not build (status file). The comparison, reduction, anisotropy and unnormalised-coordinate fields
// belong to features the device does not claim and are not read (IGraphicsDevice.hpp: a device without a feature ignores its fields).
[[nodiscard]] bool encode_sampler(const graphics::SamplerDesc& sampler, ArrayView<uint32_t> state);

// --- viewport, scissor, blending ---------------------------------------------------------------------------------------------------------

// SF_CLIP_VIEWPORT (16 dwords): the viewport transform of the interface's convention (clip x, y in -1..1 with +Y down, z in 0..1: m00 =
// width / 2, m30 = x + width / 2, m11 = height / 2, m31 = y + height / 2, m22 = max - min depth, m32 = min depth), a guardband of the
// viewport itself (-1..1) and the viewport's pixel rectangle. False for a NaN or infinite value or an empty viewport.
[[nodiscard]] bool encode_sf_clip_viewport(const graphics::Viewport& viewport, ArrayView<uint32_t> state);
// CC_VIEWPORT (2 dwords): the depth range fragments are clamped to (the smaller of min/max first).
[[nodiscard]] bool encode_cc_viewport(const graphics::Viewport& viewport, ArrayView<uint32_t> state);
// SCISSOR_RECT (2 dwords) of the pixels x0 <= x < x1, y0 <= y < y1 (inclusive maxima in the structure; an empty rectangle is min 1 > max 0).
[[nodiscard]] bool encode_scissor(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, ArrayView<uint32_t> state);

struct XeLpBlend {
  bool enable = false;      // the pipeline's alpha_blend: colour SRC_ALPHA / INV_SRC_ALPHA, alpha ONE / INV_SRC_ALPHA, both ADD
  uint8_t write_mask = 0xF; // bit 0 red .. bit 3 alpha
};
// BLEND_STATE with one BLEND_STATE_ENTRY (3 dwords), and the matching 3DSTATE_PS_BLEND dword 1.
[[nodiscard]] bool encode_blend_state(const XeLpBlend& blend, ArrayView<uint32_t> state);
uint32_t ps_blend_dword(const XeLpBlend& blend);

// --- vertex fetch -------------------------------------------------------------------------------------------------------------------------

// The surface format the vertex fetcher reads an attribute of `format` with and its component count. False for the formats beyond Float1
// .. Float4 (kFeatureVertexFormats, which the device does not offer).
[[nodiscard]] bool vertex_float_format(graphics::VertexFormat format, uint32_t* surface_format, uint32_t* components);
// One VERTEX_ELEMENT_STATE (2 dwords). `components` 1 to 4 from the buffer (the rest 0, the fourth 1.0); 0: no fetch, (0, 0, 0, 1.0).
[[nodiscard]] bool encode_vertex_element(uint32_t buffer, uint32_t offset, uint32_t surface_format, uint32_t components, ArrayView<uint32_t> state);

// The compare function code of 3D_Compare_Function for `op`.
uint32_t compare_function(graphics::CompareOp op);

}  // namespace hardware::intel_xelp

#endif  // !__aarch64__
