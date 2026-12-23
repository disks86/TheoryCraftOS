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

// The binning and rendering control lists of docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 11.3 and 11.4, with the workarounds of
// section 16 that concern them: SWVC5-718 (transform feedback disabled at the end of every BCL), GFXH-1742 (two dummy tiles per RCL layer),
// GFXH-1461 (no partial depth/stencil clear in the tile buffer), GFXH-1689 (never the store's clear bit for depth/stencil; Clear Tile Buffers
// with both bits), GFXH-1918 (no early Z with odd frame sizes or 16-bit depth loads under MSAA, 4.2), GFXH-1559 (the first transform
// feedback spec, 4.2), GFXH-1888/1895 (no control-list cache flush packets: the builders never emit them).
//
// Every packet goes through the checked encoder (Vc6V3dPacketCodec), so a value that does not fit its field fails the build instead of
// producing a list the GPU misreads. Floating-point values are IEEE-754 single bit patterns (the AArch64 kernel has no FP registers).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPacketCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dTiles.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc6_v3d {

enum class ControlListError : uint8_t {
  None,
  UnsupportedVersion,   // not 4.2 or 7.1
  BadFrame,             // zero or oversize frame, too many layers, impossible tile configuration
  WrongOrder,           // a call before begin(), after end(), or begin() twice
  NotStateLayout,       // state() was given a packet that is not per-draw state
  BadDraw,              // a draw the packets cannot express
  BadTransformFeedback, // too many specs, or GFXH-1559 on 4.2
  Misaligned,
  BadRenderTarget,      // a target number, bpp or type that the version does not have
  BadLoadStore,         // a load or store of a buffer that does not exist in the frame
  Encode,               // the codec refused a value: codec_error() says why
};
const char* control_list_error_name(ControlListError error);

// Single-precision helpers on bit patterns (no FP registers in the kernel).
// The single nearest to numerator * 2^-shift (round to nearest, ties to even). Exact for |numerator| < 2^24.
uint32_t float_bits_scaled(int64_t numerator, uint32_t shift);
// |value| < 0.01 for a finite single given as its bits (section 11.3: the 7.1 no-guard-band Z packet).
bool float_magnitude_below_hundredth(uint32_t bits);

// ---- 11.3 Binning control list

struct BinningFrame {
  uint32_t width = 0, height = 0;   // pixels
  uint32_t layers = 1;              // 1 .. 256; Number of Layers is emitted above 1
  TileConfig tiles;                 // render targets, their bpp, MSAA, double-buffer
};

// A viewport in 1/256 pixel units. Height may be negative (a flipped Y axis). Z values are single bit patterns.
struct Viewport {
  int64_t x_256 = 0, y_256 = 0;
  int64_t width_256 = 0, height_256 = 0;
  uint32_t z_scale = 0, z_offset = 0;   // clip Z to window Z
  uint32_t z_min = 0, z_max = 0x3F800000u;   // Clipper Z min/max clipping planes (0.0, 1.0)
};

enum class DrawKind : uint8_t { Arrays, Indexed, IndirectArrays, IndirectIndexed };
enum class ShaderStateKind : uint8_t { Plain, Geometry };

struct Draw {
  DrawKind kind = DrawKind::Arrays;
  uint32_t mode = cl::primitive::kTriangles;   // the Primitive enumeration (the _TF variants with transform feedback)
  // The shader state (Vc6V3dShaderState: ShaderStateResult)
  ShaderStateKind shader_kind = ShaderStateKind::Plain;
  uint32_t shader_state_address = 0;           // 32-byte aligned
  uint32_t attribute_count = 0;                // 0 .. 31
  uint32_t vcm_binning = 2, vcm_rendering = 2; // VpmConfig: 2 .. 4 (GFXH-1744)
  // Arrays and Indexed
  uint32_t first = 0;                          // first vertex (Arrays) or the byte offset of the first index (Indexed)
  uint32_t count = 0;                          // vertices or indices per instance
  uint32_t instances = 1;
  uint32_t base_vertex = 0, base_instance = 0;
  // Indexed and IndirectIndexed
  uint32_t index_bytes = 2;                    // 1, 2 or 4
  uint32_t index_buffer_address = 0;
  uint32_t index_buffer_size = 0;              // bytes
  bool primitive_restart = false;
  // IndirectArrays and IndirectIndexed
  uint32_t indirect_address = 0;               // 4-byte aligned draw records
  uint32_t indirect_count = 0;
  uint32_t indirect_stride = 0;                // bytes, a multiple of 4 up to 1020
};

struct TransformFeedbackSpec {
  uint32_t first_value = 0;   // first shaded vertex value to output (8 bits)
  uint32_t count = 1;         // consecutive values (1 .. 16)
  uint32_t buffer = 0;        // 0 .. 3
  uint32_t stream = 0;        // 0 .. 3
};

struct BinningEpilogue {
  bool primitive_counts = false;     // emit Primitive Counts Feedback (a primitives-generated query); always when TF was enabled
  uint32_t primitive_counts_address = 0;   // 32-byte aligned
  uint32_t primitive_counts_op = 0;  // 0 store, 1 store and zero, 2 store buffer state, 3 store buffer state CL, 8 load buffer state
  bool primitive_counts_64byte = false;
};

class BinningListBuilder {
 public:
  BinningListBuilder(uint32_t version, ByteView out) : writer_(version, out) {}

  // Steps 1-5: Number of Layers (layered only), Tile Binning Mode Cfg (initial block size 128 bytes, block size 64 bytes), Flush VCD Cache,
  // Occlusion Query Counter 0, Start Tile Binning.
  [[nodiscard]] ControlListError begin(const BinningFrame& frame);

  // Step 6 state: emits the packet only when its bytes differ from the last one of the same packet (and key: Stencil Cfg per face, Blend Cfg
  // per render-target mask, Transform Feedback Buffer per buffer). The per-draw state packets of 11.3 only.
  [[nodiscard]] ControlListError state(uint16_t layout, ArrayView<const cl::FieldValue> values);
  [[nodiscard]] ControlListError state(uint16_t layout, std::initializer_list<cl::FieldValue> values) {
    return state(layout, ArrayView<const cl::FieldValue>(values.begin(), values.size()));
  }
  // Clipper XY Scaling (half extent in 1/256 or 1/64 pixel), Viewport Offset (fine and coarse), Clipper Z Scale and Offset (7.1: the
  // no-guard-band variant when |scale| < 0.01), Clipper Z min/max.
  [[nodiscard]] ControlListError viewport(const Viewport& viewport);
  // Flat-shade, non-perspective or centroid flags for `varyings` varyings (bit i = varying i, up to 384): Zero All when none is set, else one
  // packet per non-zero group of 24, the first zeroing the others. Emitted only when the set changed.
  enum class VaryingFlags : uint8_t { FlatShade, NonPerspective, Centroid };
  [[nodiscard]] ControlListError varying_flags(VaryingFlags kind, ArrayView<const uint32_t> bits);
  // Transform Feedback Specs (enabled) followed by its Output Data Specs; an empty list disables it.
  [[nodiscard]] ControlListError transform_feedback(ArrayView<const TransformFeedbackSpec> specs);
  // VCM Cache Size, GL Shader State (or the GS variant), Base Vertex Base Instance, Index Buffer Setup, the primitive packet. A draw of zero
  // vertices or instances emits nothing.
  [[nodiscard]] ControlListError draw(const Draw& draw);
  // Step 7: Primitive Counts Feedback (when asked or when transform feedback was used), Transform Feedback Specs disabled (SWVC5-718), Flush.
  [[nodiscard]] ControlListError end(const BinningEpilogue& epilogue);

  ConstByteView written() const { return writer_.written(); }
  cl::CodecError codec_error() const { return writer_.error() != cl::CodecError::None ? writer_.error() : codec_error_; }
  const TileSize& tile() const { return tile_; }
  const FrameTiles& frame_tiles() const { return frame_; }
  bool transform_feedback_used() const { return tf_used_; }

 private:
  struct Cached {
    uint16_t layout = 0;
    uint32_t key = 0;
    uint8_t size = 0;
    uint8_t bytes[16] = {};
  };
  static constexpr uint32_t kCacheEntries = 48;
  static constexpr uint32_t kMaxVaryingWords = 12;   // 384 varyings: the 4-bit V0 offset times 24

  ControlListError emit(uint16_t layout, ArrayView<const cl::FieldValue> values);
  ControlListError emit(uint16_t layout, std::initializer_list<cl::FieldValue> values) {
    return emit(layout, ArrayView<const cl::FieldValue>(values.begin(), values.size()));
  }
  ControlListError emit_cached(uint16_t layout, ArrayView<const cl::FieldValue> values, bool version_check);
  ControlListError emit_cached(uint16_t layout, std::initializer_list<cl::FieldValue> values, bool version_check) {
    return emit_cached(layout, ArrayView<const cl::FieldValue>(values.begin(), values.size()), version_check);
  }
  ControlListError ready() const;

  cl::Writer writer_;
  cl::CodecError codec_error_ = cl::CodecError::None;
  Cached cache_[kCacheEntries];
  uint32_t cache_used_ = 0;
  uint32_t varying_cache_[3][kMaxVaryingWords] = {};
  bool varying_known_[3] = {};
  TileSize tile_;
  FrameTiles frame_;
  bool begun_ = false, ended_ = false, tf_used_ = false;
};

// ---- 11.4 Rendering control list

// The Buffer to Store / Buffer to Load values.
enum class TileBuffer : uint8_t { Rt0 = 0, Rt1, Rt2, Rt3, Rt4, Rt5, Rt6, Rt7, None = 8, Z = 9, Stencil = 10, ZStencil = 11 };

struct TileLoadStore {
  TileBuffer buffer = TileBuffer::None;
  uint32_t address = 0;              // layer 0's image
  uint32_t layer_stride = 0;         // bytes from one layer's image to the next
  uint32_t memory_format = cl::memory_format::kRaster;
  uint32_t image_format = cl::output_image_format::kRgba8;
  uint32_t decimate = cl::decimate_mode::kSample0;   // all samples, sample 0, or 4x (a resolve, stores only)
  uint32_t height = 0;               // the packet's Height field
  uint32_t height_in_ub_or_stride = 0;   // padded height in UIF blocks or the raster stride
  bool rb_swap = false, channel_reverse = false, flip_y = false;
  uint32_t dither = cl::dither_mode::kNone;   // stores
  bool force_alpha_1 = false;        // loads
};

struct RenderTarget {
  uint32_t internal_type = cl::internal_type::k8;              // 4.2 Internal Type
  uint32_t clamp = cl::render_target_clamp::kNone;             // 4.2 Render Target Clamp
  uint32_t type_clamp = cl::render_target_type_clamp::k8;      // 7.1 Render Target Type Clamp
  uint32_t clear_color[4] = {};      // the internal format's four words
  bool clear = false;                // the target starts cleared
  // 4.2 Part3 UIF padded height (section 11.2): a UIF target whose padded height exceeds the frame's by 15 UIF blocks or more.
  bool uif = false;
  uint32_t padded_height_ub = 0;     // in UIF blocks
  uint32_t uif_block_height = 0;     // pixels per UIF block row
};

inline constexpr uint32_t kMaxTileLoadStores = 12;

struct RenderingFrame {
  uint32_t width = 0, height = 0;
  uint32_t layers = 1;
  TileConfig tiles;                  // render target count, bpp, MSAA, double-buffer
  RenderTarget targets[kMaxRenderTargets71];
  bool has_depth = false, has_stencil = false;
  uint32_t internal_depth_type = cl::internal_depth_type::kDepth32f;
  bool clear_depth = false, clear_stencil = false;
  uint32_t depth_clear = 0x3F800000u;   // single bits (1.0)
  uint32_t stencil_clear = 0;
  bool early_z = true;               // the draws allow early Z
  bool early_z_greater = false;      // direction GT/GE
  uint32_t tile_allocation_address = 0;   // the bin job's tile allocation buffer (64-byte aligned)
  TileLoadStore loads[kMaxTileLoadStores];
  uint32_t load_count = 0;
  TileLoadStore stores[kMaxTileLoadStores];
  uint32_t store_count = 0;
  // Supertiles outside [x0, x1) x [y0, y1) are skipped (Mesa skips those outside the scissor). x1 = 0 means the whole frame.
  uint32_t scissor_x0 = 0, scissor_y0 = 0, scissor_x1 = 0, scissor_y1 = 0;
};

struct RenderingResult {
  TileSize tile;
  FrameTiles frame;
  bool early_z_disabled = false;     // by the caller or by GFXH-1918
  bool early_depth_stencil_clear = false;
  bool depth_stencil_clear_dropped = false;   // GFXH-1461: the caller must clear with a draw
  uint32_t supertiles = 0;           // Supertile Coordinates emitted per layer
  uint64_t rcl_bytes = 0, sublist_bytes = 0;
  cl::CodecError codec_error = cl::CodecError::None;
};

// Writes the RCL into `rcl` and each layer's generic tile list into `sublists`, which the GPU sees at `sublist_address`.
[[nodiscard]] ControlListError build_rendering_list(uint32_t version, const RenderingFrame& frame, ByteView rcl, ByteView sublists,
                                                    uint32_t sublist_address, RenderingResult* result);

}  // namespace hardware::vc6_v3d
