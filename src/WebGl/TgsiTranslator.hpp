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

// Turns a vertex and a fragment shader (GLSL ES 1.00/3.00 modules from Glsl.cpp), and the geometry and tessellation stages between them (desktop GLSL: see
// translate_program_to_tgsi), into TGSI text for a 3D device that runs shaders itself (virgl).
//
// What is handled: float, integer and boolean scalars and vectors and float matrices (integers are raw 32-bit patterns in the registers; booleans are 0.0 / 1.0 as floats); arithmetic,
// comparisons, `if`, `for` / `while` / `do` loops with break and continue, user functions (inlined at each call, with in / out / inout parameters and returns
// anywhere), local arrays and uniform arrays indexed by constants or variables, discard, the common built-in functions; uniforms, attributes and (also flat)
// varyings of those types, gl_FragCoord and gl_FrontFacing; and in a fragment shader texture2D()/texture() of a uniform sampler2D. Anything else (bitwise
// integer operators, switch, other textures, derivatives, uniform blocks, structures in GLSL arrays, recursion ...) makes the translation fail and the draw then
// runs on the CPU rasterizer.
//
// The output follows the conventions of graphics::ShaderModuleDesc::tgsi: attributes are IN[0..], varyings GENERIC[0..], and the uniforms of both stages share one
// block of CONST rows (at most TgsiLimits::const_rows, the device's push constants). Clip space is converted from GL's (-w <= z <= w) to the device's (0 <= z <= w) at
// the end of the vertex shader; x and y are left alone because the device renders GL's bottom-up window rows as its own rows.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "WebGl/Shader.hpp"

namespace webgl {

// The most any device takes (array sizes); what one device takes is a TgsiLimits.
constexpr uint32_t kTgsiMaxConstRows = 1024;
constexpr uint32_t kTgsiMaxAttributes = 16;
constexpr uint32_t kTgsiMaxVaryings = 16;
constexpr uint32_t kTgsiMaxControlVaryings = 32;   // (from a tessellation control stage)
constexpr uint32_t kTgsiMaxSamplers = 16;

// What the device the shaders are for takes: CONST rows (its push constants), vertex inputs, varyings and fragment samplers. The defaults are what every device has.
struct TgsiLimits {
  uint32_t const_rows = 8, attributes = 4, varyings = 4, samplers = 2;
  uint32_t control_varyings = 0;   // the registers per control point from a tessellation control stage to the evaluation stage (0: `varyings`)
  uint32_t colors = 1;             // the colour outputs a fragment shader may have (OUT[0 .. colors - 1], COLOR[n]: draw buffer n)
};

// A colour output of a fragment shader: its slot in the shader's private region, the draw buffer (location) the program's link gave it, and its type.
struct TgsiOutput {
  uint32_t slot = 0;
  int32_t location = 0;
  shader::Base base = shader::Base::Float;
};
constexpr uint32_t kTgsiMaxColors = 8;

// A varying the vertex shader writes and the fragment shader reads: their private slots and the number of floats.
struct TgsiLink {
  uint32_t vs_slot, fs_slot, count;
  bool saturate = false;   // written clamped to [0, 1] (a clamped vertex colour)
  bool flat = false;       // not interpolated: the provoking (last) vertex's value
};

// How the values of a uniform or attribute become the values the device's registers hold (integers as their raw bits; booleans as float 0.0 / 1.0).
enum : uint8_t { kTgsiAsIs = 0, kTgsiFromInt = 1, kTgsiFromUint = 2, kTgsiFromBool = 3 };

// Where a CONST row gets its values: `comps` floats from `slot` of the shared (uniform) region of a stage.
struct TgsiConstant {
  uint8_t stage;   // 0 vertex, 1 fragment, 2 geometry, 3 tessellation control, 4 evaluation (ProgramObj::stage_shared's numbers), kTgsiPatchLevels
  uint16_t row;
  uint8_t comps;
  uint32_t slot;
  uint8_t convert = kTgsiAsIs;   // int / uint raw bits, or bool bits made float 0.0 / 1.0
};

// Which vertex input a program attribute is: the private slot of the vertex shader's global (GLSL) or the shader location (WGSL), and its component count (the
// input is always a vec4 on the device).
// TgsiAttribute::slot of the input a program without attributes is given (the device draws with one at least): it reads nothing, and zeros are sent.
constexpr uint32_t kTgsiNoAttribute = 0xFFFFFFFFu;
// ... and of gl_VertexID: the draw's number of each vertex (the index with the base vertex, or first + i), as raw integer bits.
constexpr uint32_t kTgsiVertexId = 0xFFFFFFFEu;

struct TgsiAttribute {
  uint32_t slot;   // (the key)
  uint8_t comps;
  uint8_t convert = kTgsiAsIs;   // an int / uint input: read as integers, sent as raw bits
};

// What the fragment shader samples: SAMP[i] is samplers[i]. GLSL: a sampler1D / 2D / 2DRect uniform (or its shadow kind), and the texture unit it names is the value in `slot`
// of the fragment shader's shared region; the device texture is a 2D one whatever the GL texture is (a 1D one is w x 1, read at t = 0.5). WGSL: a texture and a sampler
// binding, the handles in `slot` (texture) and `sampler_slot` (sampler) of the region.
struct TgsiSampler {
  uint32_t slot;
  uint32_t sampler_slot;
  bool wgsl;
  uint8_t dim = 0;       // shader::kDim2D, kDim1D, kDimRect ... or kDimBuffer (a samplerBuffer: SVIEW[i], BUFFER)
  // A depth comparison (a shadow sampler): the device texture is a float one with the texture's depth in R, read with nearest filtering. The comparison is the
  // shader's, by the four CONST rows from `params` (TgsiConstant stage kTgsiSamplerParams): (weight of reference < depth, of ==, of >, 1 for linear filtering - four
  // taps then), (w, h, 1 / w, 1 / h), and the vec4 that shadow1D / shadow2D give, r * row 2 + row 3 (GL_DEPTH_TEXTURE_MODE).
  bool shadow = false;
  int32_t params = -1;   // the first of those rows, when the sampler has them (shadow, or a rectangle: row 1 turns texels into the device's coordinates)
  // texelFetch reads it (TXF of a level, a sample of a multisampled texture): the device's texture has all of the texture's levels, whatever its filter
  bool fetch = false;
  shader::Base texel = shader::Base::Float;   // what a sample of the texture is: Float, Int or Uint
};
// TgsiConstant::stage of the samplers' rows (TgsiSampler::params): slot 4 i + r is row r of sampler i.
constexpr uint8_t kTgsiSamplerParams = 7;

// TgsiConstant::stage of the rows that hold the default tessellation levels (glPatchParameterfv) a program without a control stage uses: slots 0 .. 3 the outer levels,
// 4 and 5 the inner ones.
constexpr uint8_t kTgsiPatchLevels = 5;
// ... and of the user clip planes (glClipPlane, eye space) a program with clip distances compares its gl_ClipVertex or gl_Position with: slot 4 i is plane i.
constexpr uint8_t kTgsiClipPlanes = 6;
// ... and of the alpha test's reference value (glAlphaFunc): slot 0.
constexpr uint8_t kTgsiAlphaRef = 8;
// ... and of the polygon stipple's pattern rows (slot: row 0 .. 31, four chunks of 8 bits as float values 0 .. 255).
constexpr uint8_t kTgsiPolygonStipple = 9;
// ... and of the polygon stipple's scale (slot 0: 1 / target supersample; fragment window coordinates times it).
constexpr uint8_t kTgsiStippleScale = 10;

// One two-sided colour pair: the last stage's output slots of the front and back variables, and whether the back colour is saturated.
struct TgsiBackColor {
  uint32_t front_slot = 0, back_slot = 0;
  bool saturate = false, flat = false;
};

// The stages of a desktop GL program between its vertex and fragment shaders (nullptr: not there), and the patch size its draws use (GL_PATCH_VERTICES: what the
// control stage takes, or the evaluation stage without one).
// One captured output (transform feedback): floats src .. src + count - 1 of the last pre-raster stage's private region, written into `binding` at
// byte `offset` of each record of `stream`.
struct TgsiCapture {
  uint32_t src = 0, count = 0;
  uint32_t binding = 0, offset = 0, stream = 0;
};

struct TgsiStages {
  const shader::Module* gs = nullptr;
  const shader::Module* tcs = nullptr;
  const shader::Module* tes = nullptr;
  uint32_t patch_vertices = 0;
  ArrayView<const TgsiCapture> captures;
  uint32_t stream_output_stride[4] = {};
  // The last stage before the rasterizer puts out eight clip distances (CLIPDIST[0], CLIPDIST[1]), as the CPU path has them: its gl_ClipDistance, or the user planes
  // against its gl_ClipVertex, or (compatibility) its gl_Position; +1 (inside) when it has none of them.
  bool clip = false;
  // The alpha test (glAlphaFunc's function and reference, when GL_ALPHA_TEST is on): the fragment shader kills fragments whose alpha fails (kTgsiAlphaRef row).
  bool alpha_test = false;
  uint32_t alpha_func = 0x0207;   // GL_ALWAYS
  // The polygon stipple (compatibility): discard filled polygons where the 32 x 32 pattern has a zero bit.
  bool polygon_stipple = false;
  // How many draw primitives make one GL primitive (DesktopState::primitive_id_divisor): 2 for quads drawn as two triangles, 0 for a polygon (one primitive).
  uint32_t prim_id_divisor = 1;
  // Two-sided colour (compatibility): the fragment stage selects the back colour for back-facing triangles (gl_FrontFacing).
  ArrayView<const TgsiBackColor> back_colors;
  // The fragment shader's colour outputs by draw buffer (ProgramObj::outputs). Empty: its first colour output is draw buffer 0 and the others are not written.
  ArrayView<const TgsiOutput> outputs;
  // A legacy gl_FragColor fragment shader: its colour goes to every draw buffer the device has (ProgramObj::frag_writes_all).
  bool frag_color_broadcast = false;
};

// A stream output entry of the device's pipeline, and where its components sit in the record (for checking that the device's contiguous writes match).
struct TgsiStreamOutput {
  uint8_t stream = 0, buffer = 0, output = 0, start_component = 0, component_count = 0;
  uint32_t record_offset = 0;
};

struct TgsiProgram {
  explicit TgsiProgram(allocators::IAllocator& a) : vs(a), fs(a), gs(a), tcs(a), tes(a), constants(a), attributes(a), samplers(a), stream_output(a) {}
  String vs, fs;
  String gs, tcs, tes;              // the other stages (empty: not there); a program with an evaluation stage always has a control one (made when the GLSL has none)
  List<TgsiConstant> constants;
  List<TgsiAttribute> attributes;   // IN[i] of the vertex shader is attributes[i]
  List<TgsiSampler> samplers;       // SAMP[i] of the fragment shader (WGSL: textureSample)
  List<TgsiStreamOutput> stream_output;   // the entries of a captured program (empty: no transform feedback outputs)
  uint32_t stream_output_stride[4] = {};
  uint32_t const_rows = 0;
  uint32_t varyings = 0;
  bool uses_frag_coord = false;   // the fragment shader reads gl_FragCoord (in the device's pixels: the target must not be supersampled)
  bool no_color = false;          // the fragment shader writes no color (the CPU then writes none: the draw masks every channel, and only the depth changes)
  // When the translation failed: the source line of the shader it was in and that shader's stage (0 vertex, 1 fragment, then the module's stage numbers; 0xFF none).
  uint32_t fail_line = 0;
  uint8_t fail_stage = 0xFF;
  uint32_t color_outputs = 1;     // the fragment shader's colour outputs: OUT[0 .. color_outputs - 1] are COLOR[0 ..] (draw buffers 0 ..); gl_FragDepth comes after them
  uint8_t color_kind[kTgsiMaxColors] = {};   // per draw buffer: 0 float, 1 int, 2 uint (the type of its COLOR output)
  uint32_t point_size_reg = 0xFFFFFFFFu;   // the last stage's gl_PointSize output register (0xFFFFFFFF: none)
  int32_t point_coord_in = -1;    // a fragment shader's gl_PointCoord input (PCOORD)
  int32_t prim_id_in = -1;        // a fragment shader's gl_PrimitiveID input (PRIM_ID)
  // What the device must know of the other stages, as graphics::GeometryPrimitive, GeometryTopology, TessDomain, TessPartitioning and TessOutput numbers.
  uint8_t gs_input = 2, gs_output = 2;
  uint32_t gs_max_vertices = 0, gs_invocations = 1;
  uint32_t patch_vertices = 0, tcs_vertices = 0;
  uint8_t tess_domain = 1, tess_partitioning = 0, tess_output = 1;
};

// False when the pair cannot run on the device (see the file comment); `why` (optional) then says what stopped it.
bool translate_to_tgsi(allocators::IAllocator& a, const shader::Module& vs, const shader::Module& fs, ArrayView<const TgsiLink> links, TgsiProgram* out,
                       const char** why = nullptr, const TgsiLimits& limits = TgsiLimits());

// The same for a program with geometry or tessellation stages (desktop GLSL 1.50 and later): `links` are then the varyings of the last stage before the rasterizer
// (geometry, else evaluation, else vertex: vs_slot is that stage's) that the fragment shader reads. The stages pass their varyings to each other as GENERIC (per
// vertex) and PATCH (per patch) registers, the positions as POSITION and the tessellation levels as TESSOUTER / TESSINNER; the clip space conversion is the last
// stage's. In the geometry stage EmitVertex() writes the outputs and EMITs, EndPrimitive() is ENDPRIM. A control stage's invocation writes its own control
// point's outputs at the end (an output of another invocation must not be read: such a shader is refused, as are reads of the patch outputs), and its patch outputs
// when it has written them. A geometry stage's gl_Layer / gl_ViewportIndex outputs are LAYER / VIEWPORT_INDEX outputs, and a fragment stage
// reads its linked gl_Layer / gl_ViewportIndex as a flat vary. Not taken: the built-in inputs and outputs other than gl_Position, gl_Layer
// and gl_ViewportIndex, arrays of arrays per vertex, and anything the vertex and fragment translation refuses.
bool translate_program_to_tgsi(allocators::IAllocator& a, const shader::Module& vs, const shader::Module& fs, const TgsiStages& stages, ArrayView<const TgsiLink> links,
                               TgsiProgram* out, const char** why = nullptr, const TgsiLimits& limits = TgsiLimits());

// The same for a WGSL render pipeline: the vertex and fragment entry points (function indexes in their modules). Attributes are keyed by @location; the vertex
// outputs with a @location become the varyings, the fragment shader's inputs are matched to them by location, and the vertex shader's @builtin(position) and the
// fragment shader's @location(0) vec4 are the only built-in output and color. textureSample of a texture_2d<f32> with a (non-comparison) sampler is translated like texture2D. Clip space is WebGPU's (0 <= z <= w) with y negated for the device.
bool translate_wgsl_to_tgsi(allocators::IAllocator& a, const shader::Module& vs, int32_t vs_fn, const shader::Module& fs, int32_t fs_fn, TgsiProgram* out,
                            const char** why = nullptr, const TgsiLimits& limits = TgsiLimits());

}  // namespace webgl
