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

// Rendering state of Mali Utgard (docs/Hardware/Arm/MaliUtgard.md 11.1, 11.2, 11.5-11.10 and MaliUtgard.Descriptors.md): attribute and varying
// descriptors and the GP output layout, the GP uniform buffer, the render state word (RSW), texture descriptors, the PP frame words and write-back
// units, the render-target formats, and the static PP buffer with its clear and reload programs and the reload draw.
//
// Every float is an IEEE-754 binary32 bit pattern computed with integer code or emulation::softfloat: the AArch64 kernel has no floating-point
// registers. The structures are packed through the generated field table (MaliUtgardDescriptorFields.hpp), so a layout cannot drift from the
// document. Pure functions over caller-owned memory.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDescriptorFields.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPp.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardTiling.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_utgard {

// ------------------------------------------------------------------------------------------------------------------------------------ fields
// Stores `value` into field `f` of `words`, after the field's modifiers (shift: the low bits must be zero; minus: value >= minus; log2: a power of two).
// False, changing nothing, when the value does not fit or a modifier's condition fails, or the field lies outside `words`.
[[nodiscard]] bool put_field(ArrayView<uint32_t> words, desc::DescriptorField f, uint64_t value);
// The stored bits, and the value they stand for (the modifiers undone).
uint64_t raw_field(ArrayView<const uint32_t> words, desc::DescriptorField f);
uint64_t field_value(ArrayView<const uint32_t> words, desc::DescriptorField f);

// Conversions of binary32 bit patterns (Descriptors.md conventions): unorm = round(clamp(f, 0, 1) x 255 or 65535); ulod / slod = round(f x 16),
// clamped to an unsigned / two's-complement field of `bits` bits (returned as the field's bits). NaN gives 0. Round to nearest even.
uint32_t unorm8_of(uint32_t f32);
uint32_t unorm16_of(uint32_t f32);
uint32_t ulod_of(uint32_t f32, uint32_t bits);
uint32_t slod_of(uint32_t f32, uint32_t bits);
// round(f x 16) as a signed integer, saturated to +-2^20 (NaN: 0): LOD values in 1/16 units for the arithmetic of 11.6.
int32_t sixteenths_of(uint32_t f32);

// ------------------------------------------------------------------------------------------------------------------------------------ 11.1
// An 8-byte attribute or varying descriptor.
struct VertexDescriptor {
  uint32_t w0 = 0, w1 = 0;
};

enum class AttributeType : uint16_t {
  Float32 = 0,
  Int32 = 1,
  Uint32 = 2,
  Float16 = 3,
  Int16 = 4,
  Uint16 = 5,
  Int8 = 6,
  Uint8 = 7,
  Int8Normalized = 8,
  Uint8Normalized = 9,
  Int16Normalized = 0xA,
  Uint16Normalized = 0xB,
  Int32Normalized = 0xD,
  Uint32Normalized = 0xE,
  Fixed16_16 = 0x101,
};
bool attribute_type_valid(uint32_t type);
inline constexpr uint32_t kMaxDescriptorStride = (1u << 21) - 1;   // word 1 bits 31:11

// Word 0 = the attribute of the first vertex, word 1 = stride << 11 | type << 2 | (components - 1). False for components outside 1-4, a stride
// that does not fit, or an unlisted type.
[[nodiscard]] bool attribute_descriptor(uint32_t va, uint32_t stride, AttributeType type, uint32_t components, VertexDescriptor* out);
inline constexpr VertexDescriptor position_varying(uint32_t va) { return VertexDescriptor{va, 0x8020}; }    // 16 bytes per vertex
inline constexpr VertexDescriptor point_size_varying(uint32_t va) { return VertexDescriptor{va, 0x2021}; }  // 4 bytes per vertex
// Another varying: stride << 11 | (components - 1) | 0x0C when stored as float16.
[[nodiscard]] bool varying_descriptor(uint32_t va, uint32_t stride, uint32_t components, bool fp16, VertexDescriptor* out);

inline constexpr uint32_t kMaxVaryings = 12;   // the RSW holds 12 varying types (11.5); with gl_Position that is Mesa's 13 (11.11)
struct VaryingFormat {
  uint8_t components = 4;   // 1-4
  bool fp16 = false;
};
// Mesa's GP output buffer for `vertices` vertices (11.1): positions (16 bytes each) at 0; the varyings interleaved from align(16 n, 0x40), each
// float32 varying 16-byte aligned and each float16 one 8-byte aligned in the record, the record (stride) aligned to 16; point sizes (4 bytes each)
// after the varyings at a 0x40 boundary.
struct GpOutputLayout {
  uint32_t vertices = 0, varying_count = 0;
  bool point_size = false;
  uint32_t varyings_offset = 0;     // from the start of the buffer
  uint32_t offset[kMaxVaryings] = {};   // of varying i inside the record
  uint32_t stride = 0;              // the record; also RSW word 13 (stride >> 3)
  uint32_t point_size_offset = 0;
  uint32_t total_bytes = 0;
  uint32_t descriptor_count() const { return 1 + varying_count + (point_size ? 1 : 0); }
};
// False for more than 12 varyings, a component count outside 1-4, zero or more than 65535 vertices, or a record longer than the RSW stride field
// holds (248 bytes).
[[nodiscard]] bool plan_gp_outputs(uint32_t vertices, ArrayView<const VaryingFormat> varyings, bool point_size, GpOutputLayout* out);
// The varying descriptors for a buffer at `buffer_va` laid out by `layout`, in the order the shader stores them: gl_Position (index 0), the varyings
// (1..n), gl_PointSize last. `out` receives descriptor_count() descriptors. False when `out` is too small or `buffer_va` is not 64-byte aligned.
[[nodiscard]] bool write_varying_descriptors(const GpOutputLayout& layout, ArrayView<const VaryingFormat> varyings, uint32_t buffer_va,
                                             ArrayView<VertexDescriptor> out);
// The RSW varying type of a varying (11.5, Mesa's choice): vec2 when it has at most two components, fp16 or fp32 as stored.
uint32_t rsw_varying_type(const VaryingFormat& v);

// ------------------------------------------------------------------------------------------------------------------------------------ 11.2
inline constexpr uint32_t kMaxGpUniformVec4 = 304;   // 11.11
struct GpUniformLayout {
  uint32_t application_vec4 = 0;
  uint32_t viewport_vec4 = 0;    // the slot of the scale vec4; translate follows
  uint32_t constants_vec4 = 0;   // the compiler's literal constants
  uint32_t total_vec4 = 0;
  uint32_t bytes() const { return total_vec4 * 16; }
};
// The application's uniforms, then scale (x, y, z, 0) and translate (x, y, z, 0), then the constants. False past 304 vec4.
[[nodiscard]] bool plan_gp_uniforms(uint32_t application_vec4, uint32_t constants_vec4, GpUniformLayout* out);
// Fills `out` (at least layout.bytes()): the application bytes (at most application_vec4 x 16; the rest of that part zeroed), the viewport vec4s from
// the binary32 `scale` and `translate`, the constants (at most constants_vec4 x 16). False, writing nothing, when something does not fit.
[[nodiscard]] bool write_gp_uniforms(const GpUniformLayout& layout, ConstByteView application, const uint32_t (&scale)[3],
                                     const uint32_t (&translate)[3], ConstByteView constants, ByteView out);

// ------------------------------------------------------------------------------------------------------------------------------------ 11.5
inline constexpr uint32_t kRswWords = desc::render_state::kWords;   // 16
// Mesa's uniform count code for an fp16 uniform block of `bytes` bytes: the smallest c with bytes <= 8 x 2^c, 0 below 8 bytes, at most 0xF.
uint32_t uniform_count_code(uint32_t bytes);

struct StencilFace {
  uint8_t func = desc::compare_func::kAlways;
  uint8_t fail = desc::stencil_op::kKeep, depth_fail = desc::stencil_op::kKeep, pass = desc::stencil_op::kKeep;
  uint8_t reference = 0, mask = 0xFF, write_mask = 0xFF;
};

struct RenderStateDesc {
  // Blending (word 2); colour factors are desc::blend_factor_color values (5 bits), alpha factors desc::blend_factor_alpha values (4 bits; give the
  // colour enumeration's value and bit 4 is dropped), functions desc::blend_func.
  bool blend = false;
  uint8_t rgb_func = desc::blend_func::kAdd, alpha_func = desc::blend_func::kAdd;
  uint8_t rgb_src = desc::blend_factor_color::kOne, rgb_dst = desc::blend_factor_color::kZero;
  uint8_t alpha_src = desc::blend_factor_alpha::kOne, alpha_dst = desc::blend_factor_alpha::kZero;
  bool logic_op = false;
  uint8_t logic_op_code = desc::logic_op::kCopy;
  uint8_t color_mask = 0xF;                              // bit 0 R .. bit 3 A
  uint32_t blend_constant[4] = {0, 0, 0, 0};             // binary32 R, G, B, A
  bool reload = false;                                   // word 2 bits 27:24: 0 for the reload draw, 0xC otherwise
  // Depth (words 3, 4).
  bool depth_test = false, depth_write = false;
  uint8_t depth_func = desc::compare_func::kLess;
  bool depth_clip_near = true, depth_clip_far = true;
  uint32_t depth_near = kFloatZero, depth_far = kFloatOne;   // binary32
  uint32_t offset_factor = kFloatZero, offset_units = kFloatZero;   // binary32 polygon offset
  // Stencil (words 5-7).
  bool stencil = false;
  StencilFace front, back;
  bool two_sided = false;                                // false: the back face copies the front
  // Alpha test and multisampling (words 7, 8).
  bool alpha_test = false;
  uint8_t alpha_test_func = desc::compare_func::kAlways;
  uint32_t alpha_reference = kFloatZero;                 // binary32
  bool multisample = false, alpha_to_coverage = false, alpha_to_one = false;
  uint8_t sample_mask = 0xF;
  PrimitiveMode mode = PrimitiveMode::Triangles;
  // The fragment shader (words 8, 9, 13).
  uint32_t shader_va = 0;                                // 32-byte aligned
  uint32_t first_instruction_length = 0;                 // 1-31 words (ShaderIsa: the first instruction's length field)
  uint8_t color_register = 0, color1_register = 0;
  bool writes_depth = false, writes_stencil = false;
  bool writes_depth_stencil = false;                     // word 3 bit 10 (the depth/stencil reload, 11.10)
  uint8_t depth_register = 0;
  bool discards = false;                                 // the shader may discard (no early Z, no pixel kill)
  // Varyings (words 10, 11, 13, 15).
  uint32_t varying_count = 0;                            // 0-12 (not counting gl_Position and gl_PointSize)
  uint8_t varying_types[kMaxVaryings] = {};
  uint32_t varyings_va = 0, varying_stride = 0;          // 16-byte aligned address; stride a multiple of 8, at most 248
  // Uniforms and textures (words 11-14).
  uint32_t uniforms_va = 0;                              // the 4-byte array holding the uniform block's VA (11.5); 16-byte aligned; 0: none
  uint32_t uniform_bytes = 0;                            // the fp16 uniform block
  uint32_t textures_va = 0, sampler_count = 0;           // the texture list (11.6); 16-byte aligned
  bool front_ccw = true, dithering = false;
};
enum class RswError : uint8_t { None, BadField, BadAlignment };
// Fills the 16 words as Mesa does for a draw (11.5 "How Mesa fills the RSW"); MIN and MAX blending get the factors ONE and ZERO they need.
[[nodiscard]] RswError build_render_state(const RenderStateDesc& d, ArrayView<uint32_t> out);
// Whether early Z (word 13 bit 9) and pixel kill (bit 12) are allowed (11.5).
bool early_z_allowed(const RenderStateDesc& d);
bool pixel_kill_allowed(const RenderStateDesc& d);

// ------------------------------------------------------------------------------------------------------------------------------------ 11.6
inline constexpr uint32_t kTextureDescriptorWords = desc::texture_descriptor::kWords;   // 16
inline constexpr uint32_t kTextureMipAddresses = 11;
inline constexpr uint32_t kTextureListPointerBytes = 64;   // the pointer array before the descriptors (16 pointers)
enum class Wrap : uint8_t {
  Repeat = 0,
  ClampToEdge = 1,
  Clamp = 2,            // GL_CLAMP
  ClampToBorder = 3,
  MirrorRepeat = 4,
  MirrorClampToEdge = 5,
  MirrorClamp = 6,
  MirrorClampToBorder = 7,
};
enum class MipFilter : uint8_t { None, Nearest, Linear };
struct TextureDesc {
  uint32_t format = desc::texel_format::kRgba8888;
  bool swap_rb = false, reverse_order = false;
  uint32_t range = desc::texture_range::kUnorm;
  uint32_t width = 1, height = 1, depth = 1;     // the first level used
  uint32_t dimension = desc::sampler_dimension::k2D;
  bool cube = false;                             // sets dimension 3D (11.6)
  bool tiled = false;
  uint32_t stride = 0;                           // linear: the row stride of the first level used
  uint32_t levels = 1;                           // 1-11
  uint32_t mip_va[kTextureMipAddresses] = {};    // 64-byte aligned; level i = first + i
  bool unnormalized = false;
  // The sampler.
  bool min_nearest = false, mag_nearest = false;
  MipFilter mip_filter = MipFilter::None;
  Wrap wrap_s = Wrap::Repeat, wrap_t = Wrap::Repeat, wrap_r = Wrap::Repeat;
  uint32_t min_lod = kFloatZero, max_lod = 0x447A0000, lod_bias = kFloatZero;   // binary32 (max 1000.0)
  uint32_t max_anisotropy = 1;                   // 1, 2, 4, 8 or 16
  uint32_t border[4] = {0, 0, 0, 0};             // binary32 R, G, B, A (already converted to sRGB for sRGB formats)
};
// The sampler quirk (16): GL_CLAMP with nearest minification as clamp-to-edge, mirror clamp as mirror clamp-to-edge.
Wrap effective_wrap(Wrap wrap, bool min_nearest);
// The LOD values in 1/16 units as Mesa programs them (11.6): min, max = min(max, min + levels - 1) (= min without a mip filter), bias + delta.
struct TextureLods {
  int32_t min = 0, max = 0, bias = 0;
};
TextureLods texture_lods(const TextureDesc& t);
[[nodiscard]] bool build_texture_descriptor(const TextureDesc& t, ArrayView<uint32_t> out);

// ------------------------------------------------------------------------------------------------------------------------------------ 11.7-11.9
// Render-target formats (11.8).
enum class RenderFormat : uint8_t { B5G6R5, B5G5R5A1, B4G4R4A4, Bgra8, Rgba8, R8, Rg8, Rgba16F, R16F, Rg16F, Z16, Z24S8 };
struct RenderFormatInfo {
  uint8_t code;
  bool swap_rb;
  uint16_t tilebuffer_layout;   // frame word 22 (4 bits each R, G, B, A); 0 for the float and depth formats
  bool fp16;                    // selects the fp16 tile buffer (frame word 3 bit 0)
  bool depth;
  uint8_t bytes_per_pixel;
};
RenderFormatInfo render_format_info(RenderFormat f);

enum class WbSource : uint8_t { Disabled = 0, DepthStencil = 1, Color = 2 };
struct WriteBackTarget {
  WbSource source = WbSource::Disabled;
  RenderFormat format = RenderFormat::Bgra8;
  uint32_t va = 0;            // 8-byte aligned; 64 for anything also sampled
  bool tiled = false;         // layout 2 (16x16 u-interleaved) or 0 (linear)
  uint32_t stride = 0;        // linear: bytes, a multiple of 8
  uint32_t width = 0;         // tiled: the frame width in pixels (the pitch counts 16x16 blocks)
  uint32_t samples = 1;       // 4: MRT bits 0xF and the pitch between per-sample copies
  uint32_t mrt_pitch = 0;
};
// The twelve WB words (11.9). False for a misaligned address or stride, or a depth format written as colour (or the other way round).
[[nodiscard]] bool build_write_back(const WriteBackTarget& t, uint32_t (&out)[reg::kWbWords]);

struct ClearValues {
  uint32_t color[4] = {0, 0, 0, 0};   // binary32 R, G, B, A
  uint32_t depth = kFloatOne;         // binary32, to Z24
  uint8_t stencil = 0;
};
struct PpFrameDesc {
  FrameGeometry geometry;              // width, height and the PLB shifts
  uint32_t background_rsw_va = 0;      // the static buffer's RSW (11.10), 64-byte aligned
  ClearValues clear;
  bool fp16_tilebuffer = false;        // a float colour buffer
  uint16_t tilebuffer_layout = 0x8888; // from the colour buffer's format when it is written
  uint32_t stack_va = 0;               // the stacks of all PPs, 64-byte aligned
  uint32_t stack_slots = 0;            // spill slots of the fragment shader: stack size and initial pointer (11.7)
  bool early_z = true;
};
// Frame words 1-22 as Mesa writes them (11.7); words 0 and 12 are per PP (pp_frame_for). False for misaligned addresses or a frame outside the fields.
[[nodiscard]] bool build_pp_frame(const PpFrameDesc& d, PpFrame* out);
// Fragment stack of PP i: base + i x stack size x 0x400 (11.7).
inline uint32_t pp_stack_address(uint32_t base, uint32_t stack_slots, uint32_t pp) { return base + pp * stack_slots * 0x400; }
inline uint32_t pp_stack_bytes(uint32_t stack_slots, uint32_t pp_count) { return pp_count * stack_slots * 0x400; }

// ------------------------------------------------------------------------------------------------------------------------------------ 11.10
inline constexpr uint32_t kStaticBufferBytes = 4096;
inline constexpr uint32_t kStaticRswOffset = 0x000, kClearProgramOffset = 0x040, kReloadProgramOffset = 0x080, kReloadIndicesOffset = 0x0C0,
                          kStaticPositionsOffset = 0x100;
// Fills the static PP buffer at `va` (64-byte aligned): the background RSW, the clear and reload programs, the indices 0, 1, 2 and the three
// positions (4096, 0, 1, 1), (0, 0, 1, 1), (0, 4096, 1, 1). False for a buffer under 4 KiB or a misaligned `va`.
[[nodiscard]] bool write_static_buffer(ByteView out, uint32_t va);

// One reload draw (11.10): the RSW (64 bytes), the three positions (x+w, y), (x, y), (x, y+h) as vec4, and the matching texture coordinates as vec2
// fp32 (stride 8) go to `scratch` at `scratch_va` (aligned to 64; 256 bytes); the texture descriptor list for the old surface follows (64-byte pointer
// array + one descriptor). The PLBU commands go to `plbu`.
struct ReloadDesc {
  uint32_t static_va = 0;               // the static PP buffer
  uint32_t x = 0, y = 0, w = 0, h = 0;  // the rectangle reloaded (pixels)
  FrameGeometry geometry;
  bool depth_stencil = false;           // reload of the depth/stencil buffer (colour otherwise)
  bool z16 = false;                     // depth only: no "shader writes depth and stencil"
  uint32_t sample = 0;                  // MSAA: the RSW sample mask is 1 << sample
  bool multisample = false;
  TextureDesc texture;                  // the old surface; reload_draw() sets the reload sampler state on a copy
};
inline constexpr uint32_t kReloadScratchBytes = 0x200;
[[nodiscard]] DrawResult write_reload_draw(const ReloadDesc& d, ByteView scratch, uint32_t scratch_va, CommandWriter& plbu);

// A screen-aligned rectangle drawn with the static clear program (11.10) and a render state of its own, writing no colour: the full-screen transparent
// quad of DX920 erratum 716303 (16: depth ALWAYS without a write, no stencil), and the depth or stencil clear of a part that reloads the depth/stencil
// buffer but clears one of its planes (depth ALWAYS with a write at `depth`, or stencil ALWAYS with REPLACE of `stencil`). The RSW (64 bytes) and the
// three positions (x+w, y), (x, y), (x, y+h) at `depth` go to `scratch` (kFillScratchBytes, 64-byte aligned); the PLBU commands are the reload draw's
// (11.10) with the depth range 0..1: VIEWPORT (full frame), DEPTH_RANGE_NEAR/FAR, RSW_VERTEX_ARRAY, SCISSORS, UNKNOWN2, UNKNOWN1, INDICES (the
// static buffer's 0, 1, 2), INDEXED_DEST, DRAW_ELEMENTS(0xF, 0, 3).
struct FillDesc {
  uint32_t static_va = 0;               // the static PP buffer
  FrameGeometry geometry;
  uint32_t x = 0, y = 0, w = 0, h = 0;  // the rectangle (pixels)
  uint32_t depth = kFloatOne;           // binary32 z of the rectangle, 0..1
  bool write_depth = false;
  bool write_stencil = false;
  uint8_t stencil = 0;
  bool multisample = false;
};
inline constexpr uint32_t kFillScratchBytes = 0x80;

// The resolve of a 4x surface into a single-sample one: a reload-shaped rectangle (11.10) over (0, 0, w, h) whose fragment program (compiled by the
// caller) averages texture units 0 .. samples-1, unit s being the per-sample copy s of the surface (mip 0 + s x mrt_pitch, 9.6 and 11.6: the
// documented way to read one sample of a 4x surface). The texture coordinates are varying 0 as vec4 fp32 (x, y, 0, 1) at stride 16, unnormalised,
// nearest, clamp-to-edge; blending ONE/ZERO, depth and stencil off. The RSW (64 bytes), the positions, the coordinates, the texture list and its
// `samples` descriptors go to `scratch` (kResolveScratchBytes, 64-byte aligned); the PLBU commands are the reload draw's.
struct ResolveDrawDesc {
  uint32_t static_va = 0;               // the static PP buffer (its indices 0, 1, 2)
  FrameGeometry geometry;
  uint32_t w = 0, h = 0;                // the destination's size (pixels)
  uint32_t shader_va = 0;               // the averaging program, 32-byte aligned
  uint32_t first_instruction_length = 0;
  uint8_t color_register = 0;
  uint32_t samples = 4;                 // 1-4 units
  uint32_t mrt_pitch = 0;               // bytes between the per-sample copies, a multiple of 64
  TextureDesc texture;                  // the copy of sample 0
};
inline constexpr uint32_t kResolveScratchBytes = 0x200;
[[nodiscard]] DrawResult write_resolve_draw(const ResolveDrawDesc& d, ByteView scratch, uint32_t scratch_va, CommandWriter& plbu);
inline constexpr uint32_t fill_draw_commands() { return 13; }
[[nodiscard]] DrawResult write_fill_draw(const FillDesc& d, ByteView scratch, uint32_t scratch_va, CommandWriter& plbu);

}  // namespace hardware::mali_utgard
