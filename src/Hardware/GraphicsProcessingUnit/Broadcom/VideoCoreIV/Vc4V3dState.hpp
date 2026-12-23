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

// The rendering state of V3D 2.x (docs/Hardware/Broadcom/VideoCoreIV.md section 11 and the state rows of section 16) as pure functions from a
// description to the words the hardware takes:
//  - 11.2: the shader record and its attribute records, the attribute VPM layout (consecutive, align(size, 4)), the dummy attribute of a draw
//    without attributes, the extended record for strides above 255, and the GL_SHADER_STATE word;
//  - 11.3: CONFIGURATION_BITS with the early-Z rules and the oversample mask (HW-2905), DEPTH_OFFSET as float top halves with units * 2, the point
//    size clamp (HW-2726), the clip window never below 1x1, and the viewport packets with the uniforms of the unit's own shaders;
//  - 11.4: the stencil setup words, Z as a 24-bit integer, and the clear values (565 packed as RGBA8888, section 16);
//  - 11.7: the texture parameters P0..P3 and the format table, and the shadow copy of a raster texture into a tiled one (section 16).
//
// Floats cross every interface as their IEEE-754 bit patterns, and all arithmetic on them is done with emulation::softfloat (the AArch64 kernel is
// built without floating-point registers). A host test links src/Emulation/SoftFloat.cpp.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dTiling.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_v3d {

enum class StateError : uint8_t {
  None,
  TooManyAttributes,   // more than eight (one record holds at most eight)
  BadAttribute,        // size outside 1..256, or read by neither shader
  AttributesTooLarge,  // a shader's total attribute size above 255 bytes
  BadAddress,          // a code or uniforms address not 8-byte aligned, a record not 16-byte aligned
  BufferTooSmall,
  BadValue,            // a field outside its range
  BadType,             // a texture type the kernel rejects (BW1, A4, A1, RGBA64, YUV422R) or one outside the table
  NeedsShadowCopy,     // RGBA32R: raster textures cannot be sampled on the Pi (section 16): copy into a tiled texture
  BadSize,             // a texture side outside 1..2048, or more mip levels than the size has
  Unaligned,           // a texture base or cube stride not on 4 KiB
  BadFormat,           // a format the table does not have, or one that cannot be used as asked (sampled, rendered)
};
const char* state_error_name(StateError error);

// ------------------------------------------------------------------------------------------------------------------------------------------------
// 11.2 Shader record

inline constexpr uint32_t kMaxAttributes = 8;
inline constexpr uint32_t kShaderRecordBytes = 36;           // before the attribute records
inline constexpr uint32_t kAttributeRecordBytes = 8;
inline constexpr uint32_t kExtendedRecordBytes = 100;        // eight attribute slots, then one stride word per attribute
inline constexpr uint32_t kDummyAttributeBytes = 16;
inline constexpr uint32_t kMaxAttributeBytes = 256;
inline constexpr uint32_t kMaxTotalAttributeBytes = 255;
inline constexpr uint32_t kShaderRecordAlignment = 16;

struct AttributeDesc {
  uint32_t address = 0;   // of the element of vertex 0
  uint32_t bytes = 0;     // 1..256 bytes per vertex
  uint32_t stride = 0;
  bool vs = true;         // fetched for the vertex shader
  bool cs = false;        // ... for the coordinate shader
};

struct ShaderRecordDesc {
  bool fs_single_threaded = true;
  bool point_size = false;          // the shaded vertex carries a point size
  bool clipping = false;
  uint8_t fs_varyings = 0;
  uint32_t fs_code = 0, fs_uniforms = 0;
  uint32_t vs_code = 0, vs_uniforms = 0;
  uint32_t cs_code = 0, cs_uniforms = 0;
  ArrayView<const AttributeDesc> attributes;
  uint32_t dummy_address = 0;       // a draw without attributes fetches kDummyAttributeBytes from here (stride 0) for both shaders
};

struct ShaderRecordLayout {
  uint32_t attributes = 0;          // records written (with the dummy one)
  bool dummy = false;
  bool extended = false;            // a stride above 255
  uint8_t vs_select = 0, cs_select = 0;
  uint8_t vs_size = 0, cs_size = 0;   // total attribute bytes per vertex in the VPM
  uint8_t vs_offset[kMaxAttributes] = {}, cs_offset[kMaxAttributes] = {};
  uint32_t bytes = 0;               // of the record
};

// The VPM layout of the attributes (Mesa's: each shader's selected attributes consecutively, align(bytes, 4) each).
[[nodiscard]] StateError layout_shader_record(const ShaderRecordDesc& desc, ShaderRecordLayout* out);
// Writes the record (36 + 8n bytes, or 100 + 4n extended) to the start of `out`.
[[nodiscard]] StateError write_shader_record(const ShaderRecordDesc& desc, ByteView out, ShaderRecordLayout* layout);
// GL_SHADER_STATE: record address bits 31:4, extended bit 3, attribute arrays 2:0 (8 encoded as 0).
uint32_t gl_shader_state_word(uint32_t record_address, uint32_t attributes, bool extended);

// ------------------------------------------------------------------------------------------------------------------------------------------------
// 11.3 Fixed-function state

enum class CompareFunction : uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
enum class StencilOp : uint8_t { Zero, Keep, Replace, IncrementSaturate, DecrementSaturate, Invert, IncrementWrap, DecrementWrap };

struct StencilFace {
  CompareFunction func = CompareFunction::Always;
  uint8_t reference = 0, value_mask = 0xff, write_mask = 0xff;
  StencilOp fail = StencilOp::Keep, depth_fail = StencilOp::Keep, pass = StencilOp::Keep;
};

struct RasterState {
  bool draw_front = true, draw_back = true;   // false: that face is culled
  bool clockwise_front = false;
  bool depth_offset = false;
  bool antialias = false;
  bool depth_test = false;
  CompareFunction depth_func = CompareFunction::Less;
  bool depth_write = false;
  bool stencil = false, two_sided_stencil = false;
  StencilFace front, back;
  bool fs_writes_depth = false;
  bool msaa = false;                // the frame is 4x MSAA
  uint32_t oversample = 1;          // 0 none, 1 4x, 2 16x: used only when the frame is MSAA
};
// The 24 bits of CONFIGURATION_BITS (Mesa's rules: depth test off is ALWAYS without updates; early Z only for LESS/LEQUAL, stencil off or Z-fail
// KEEP on the used faces, no depth write by the shader and no MSAA (HW-2905); early-Z updates always on; oversample masked off without MSAA).
uint32_t configuration_bits(const RasterState& state);
bool early_z_allowed(const RasterState& state);

// DEPTH_OFFSET: the top 16 bits of factor and of units * 2.
struct DepthOffset {
  uint16_t factor = 0, units = 0;
};
DepthOffset depth_offset(uint32_t factor_bits, uint32_t units_bits);
// POINT_SIZE at least 0.125 (HW-2726); a NaN or negative size becomes 0.125.
inline constexpr uint32_t kMinPointSizeBits = 0x3e000000;   // 0.125
uint32_t point_size_bits(uint32_t size_bits);
// FLAT_SHADE_FLAGS: bit i set = varying component i takes the provoking vertex's value. `flat` has one bit per component of the fragment shader's
// `varyings` (at most 32, the width of the word); empty if a bit names a component the shader does not read.
[[nodiscard]] Optional<uint32_t> flat_shade_flags(uint64_t flat, uint32_t varyings);

// CLIP_WINDOW: the scissor rectangle (pixels from the top left) inside the frame. The hardware hangs on an empty window (section 16): `empty`
// says the draw should be skipped, and the rectangle is then still 1x1 so that a list that holds it is safe.
struct ClipWindow {
  uint16_t left = 0, bottom = 0, width = 1, height = 1;
  bool empty = false;
};
ClipWindow clip_window(int64_t x, int64_t y, int64_t width, int64_t height, uint32_t frame_width, uint32_t frame_height);

// The viewport (floats as bits, the interface's x, y, width, height, min_depth, max_depth) as the packets and the built-in shaders' uniforms take
// it. `zero_to_one`: clip-space Z runs 0..1 (Vulkan) instead of -1..1 (GL). `y_up`: clip-space +Y is up (GL) rather than down.
struct ViewportDesc {
  uint32_t x = 0, y = 0, width = 0, height = 0, min_depth = 0, max_depth = 0x3f800000;
  bool zero_to_one = true;
  bool y_up = false;
};
struct ViewportState {
  uint16_t offset_x = 0, offset_y = 0;             // VIEWPORT_OFFSET: the centre in s12.4
  uint32_t half_width = 0, half_height = 0;        // CLIPPER_XY_SCALING: in 1/16 pixel (float bits)
  uint32_t z_scale = 0, z_offset = 0;              // CLIPPER_Z_SCALING
  uint32_t z_min = 0, z_max = 0;                   // Z_CLIPPING
  uint32_t shader_x_scale = 0, shader_y_scale = 0;   // the built-in shaders' x_scale and y_scale uniforms
};
[[nodiscard]] StateError viewport_state(const ViewportDesc& desc, ViewportState* out);

// ------------------------------------------------------------------------------------------------------------------------------------------------
// 11.4 Stencil and TLB values

struct StencilWords {
  uint32_t words[3] = {};
  uint32_t count = 0;
};
// The tlb_stencil_setup words in the order the shader writes them (none when stencil is off).
StencilWords stencil_setup_words(const RasterState& state);
// A setup word with its reference value replaced (bits 15:8; the reference is put in when the uniforms are built).
constexpr uint32_t stencil_word_with_reference(uint32_t word, uint8_t reference) { return (word & ~0x0000ff00u) | uint32_t{reference} << 8; }
inline constexpr uint32_t kStencilFront = 1u << 30, kStencilBack = 2u << 30, kStencilBoth = 3u << 30;
// tlb_z / CLEAR_COLORS Z: ftoi(depth * 0xffffff), the depth clamped to 0..1 (a NaN gives 0).
uint32_t z24_from_depth(uint32_t depth_bits);

// Render target colour formats and the clear values of CLEAR_COLORS (section 16: a 565 colour is packed as RGBA8888 too, both words equal).
enum class ColorTarget : uint8_t { Bgra8888, Rgba8888, Bgr565 };
// The 32-bit pixel the TLB writes for normalised colour bytes, in the target's memory order (B8G8R8A8: 0xAARRGGBB; R8G8B8A8: 0xAABBGGRR; 565:
// as B8G8R8A8, converted by the hardware on store).
uint32_t tlb_color_word(ColorTarget target, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
// The TILE_RENDERING_MODE_CONFIG colour format of a target.
uint16_t render_color_format(ColorTarget target);
struct ClearValues {
  uint32_t color[2] = {};
  uint32_t z = 0;   // 24 bits
  uint8_t stencil = 0;
};
ClearValues clear_values(ColorTarget target, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint32_t depth_bits, uint8_t stencil);

// ------------------------------------------------------------------------------------------------------------------------------------------------
// 11.7 Texture parameters and formats

inline constexpr uint32_t kMaxTextureExtent = 2048;
inline constexpr uint32_t kMaxTextureLevels = 12;
inline constexpr uint32_t kMaxCubeStride = 1u << 30;
inline constexpr uint32_t kTextureTypeCount = 18;
enum class MagFilter : uint8_t { Linear, Nearest };
enum class MinFilter : uint8_t { Linear, Nearest, NearestMipNearest, NearestMipLinear, LinearMipNearest, LinearMipLinear };
enum class Wrap : uint8_t { Repeat, Clamp, Mirror, Border };

struct TextureDesc {
  uint32_t base = 0;            // address of level 0 (4 KiB aligned)
  uint32_t type = 0;            // 0..17
  uint32_t width = 1, height = 1;
  uint32_t levels = 1;          // with level 0 (MIPLVLS = levels - 1)
  bool cube = false;
  uint32_t cube_stride = 0;     // bytes between faces, a multiple of 4 KiB below 1 GiB
  bool bslod = false;           // the bias is the LOD
  bool flip_y = false, etc_flip = false;
  MagFilter mag = MagFilter::Linear;
  MinFilter min = MinFilter::Linear;
  Wrap wrap_s = Wrap::Repeat, wrap_t = Wrap::Repeat;
  bool child = false;           // a child image (P2 type 2 dimensions, P3 type 3 offsets)
  uint32_t child_width = 0, child_height = 0, child_x = 0, child_y = 0;   // 11 bits each
};
struct TextureWords {
  uint32_t p[4] = {};
  uint32_t count = 0;   // 2, 3 (a cube map, or BSLOD) or 4 (a child image)
};
[[nodiscard]] StateError texture_parameters(const TextureDesc& desc, TextureWords* out);
// Bytes per pixel of every type of the table (ETC1: 8 per 4x4 block; BW1, A4, A1: 0), whatever the kernel accepts.
uint32_t texture_type_bits(uint32_t type);

// The formats of Mesa's table that the document gives completely (texture type, shader swizzle, render target).
enum class PixelFormat : uint8_t {
  R8G8B8A8Unorm, R8G8B8X8Unorm, B8G8R8A8Unorm, B8G8R8X8Unorm, B5G6R5Unorm, Etc1Rgb8, S8UintZ24Unorm, X8Z24Unorm, B4G4R4A4Unorm, Count
};
inline constexpr uint8_t kSwizzleX = 0, kSwizzleY = 1, kSwizzleZ = 2, kSwizzleW = 3, kSwizzleZero = 4, kSwizzleOne = 5;
struct FormatInfo {
  uint8_t texture_type = 0;
  uint8_t swizzle[4] = {};            // what the shader takes from the RGBA8888 result for each of r, g, b, a
  bool render_target = false;
  ColorTarget target = ColorTarget::Rgba8888;
  bool depth = false;                 // read as the 24 high bits (value >> 8), nearest filtering only
  uint32_t cpp = 4;                   // bytes per pixel (ETC1: 8 bytes per block)
};
[[nodiscard]] Optional<FormatInfo> format_info(PixelFormat format);

// Section 16: a raster texture cannot be sampled on the Pi. Copies a raster image (rows `pitch` bytes apart) into the level layout `layout` of a
// width x height image of `cpp` bytes per pixel (the destination laid out by layout_size(layout, cpp, width, height)). False, before anything is
// written, if either view is too small or the shape breaks the layout's rules.
[[nodiscard]] bool copy_raster_to_layout(ConstByteView source, uint64_t pitch, uint32_t cpp, uint32_t width, uint32_t height, Layout layout,
                                         ByteView destination);

}  // namespace hardware::vc4_v3d
