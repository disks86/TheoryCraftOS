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

// The 3D hardware behind WebGL and WebGPU. When the machine has a GPU whose 3D engine the OS can drive (graphics::SystemGraphics::accelerated()), the OS installs
// an IAccelerator here and the canvas contexts hand it the draws it can run (shaders that translate to TGSI, see TgsiTranslator.hpp, and state the device has);
// every other draw, and every context when there is no accelerator, runs on the software rasterizer in this directory. A context never depends on the choice
// for correctness: the accelerator may refuse any call, and the context then does that work itself.
//
// An accelerator owns render targets (a color image and a depth image). The picture stays on the device between draws - nothing is read back per draw - and
// the context reads it back with read_color() only when something on the CPU needs it (presenting the canvas, readPixels, a draw the device cannot do).
// The device's color image can only be read, not written, so a context uses a target only while the target is at least as new as its own copy of the image.
//
// Calls come from whichever thread runs the page's script; an implementation serialises them.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Utility/SharedPointer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace webgl {

// How a texture is read: nearest or linear filtering, and for each axis wrap around or take the edge texel.
struct AccelSampler {
  bool linear = false;            // (minification's filter within a level; magnification's too unless separate_mag)
  bool repeat_s = true, repeat_t = true;
  // A mipmapped image (create_image with levels): the filter between levels (0 none: level 0 only, 1 the nearest level, 2 linear between two) and the levels' range.
  uint8_t mip = 0;
  float min_lod = 0, max_lod = 1000, lod_bias = 0;
  bool mirror_s = false, mirror_t = false;   // (with repeat: GL_MIRRORED_REPEAT)
  // AccelLimits::sampler_state: in place of the above for an axis, the border colour outside the image (GL_CLAMP_TO_BORDER; `border`, the channels as the texture
  // reads them) or mirror once then the edge (GL_MIRROR_CLAMP_TO_EDGE); magnification by its own filter; anisotropic filtering of up to `anisotropy` lookups.
  bool border_s = false, border_t = false;
  bool mirror_once_s = false, mirror_once_t = false;
  float border[4] = {0, 0, 0, 0};
  bool separate_mag = false, mag_linear = false;
  uint8_t anisotropy = 1;
};
constexpr uint32_t kAccelMaxTextures = 16;

// What an accelerator's programs may have (IAccelerator::limits): CONST rows, vertex attributes, varyings and textures. The defaults are what every device has.
struct AccelLimits {
  uint32_t const_rows = 8, attributes = 4, varyings = 4, textures = 2;
  bool blend_state = false;   // AccelState's custom blending, colour mask and depth functions
  bool lines = false;         // AccelState::topology lines and points
  bool geometry = false;      // programs with a geometry stage (AccelStages::gs), and the adjacency topologies
  bool tessellation = false;  // programs with tessellation stages (AccelStages::tcs / tes), and patches
  bool clip_distances = false;  // AccelState::clip_mask: the CLIPDIST outputs of the last stage cut the primitives
  bool float_textures = false;  // create_texture_float (what a depth texture is sent as)
  uint32_t control_varyings = 0;  // tessellation: the registers per control point from the control to the evaluation stage (0: `varyings`)
  bool color_upload = false;      // write_color
  // Device images (create_image): what draws render into (draw_images) and sample later, so a framebuffer object's pictures stay on the device. 0 colours: none.
  uint32_t image_colors = 0;      // colour images one draw_images may render into at once
  // AccelAttachments::colors[i] may be 0 (a draw buffer with no image: fragment output i is discarded), and draw_images / clear_images may have such gaps among their images
  bool draw_buffer_gaps = false;
  bool float_images = false;      // AccelFormat::Rgba16F / Rgba32F images
  bool srgb_images = false;       // AccelFormat::Rgba8Srgb images
  bool snorm_images = false;      // signed normalised images (AccelFormat::*Snorm)
  bool snorm_textures = false;    // signed normalised textures (AccelFormat::*Snorm)
  bool integer_images = false;    // integer images (AccelFormat::*Uint / *Sint)
  bool integer_textures = false;  // integer textures (AccelFormat::*Uint / *Sint)
  bool single_channel_formats = false;   // AccelFormat::R32Uint / R32Sint
  bool sampled_depth = false;     // a Depth image can be sampled too (its depth in R)
  // create_image_layers: Depth images of several layers - drawn into and cleared a layer at a time (AccelAttachments::depth_layer), sampled as a 2D array
  // (the depth in R), read and written a layer at a time (read_image_layer / write_image_layer): the shadow maps of a cascade.
  bool layered_depth = false;
  bool mip_images = false;        // create_image with more than one level (sampled only)
  bool instancing = false;        // AccelState::instances and per-instance attributes (AccelState::instanced)
  bool independent_blend = false; // AccelState::per_target
  bool layered_textures = false;  // create_layered: 3D, cube and 2D array textures
  bool depth_bias = false;        // AccelState::depth_bias_*
  bool stencil = false;           // AccelFormat::DepthStencil images and AccelState::stencil_*
  bool logic_ops = false;         // AccelState::logic_op_enable / logic_op
  bool line_modes = false;        // AccelState::line_mode other than Aliased
  bool point_size = false;        // AccelState::points (sized points and point sprites)
  bool provoking_last = false;    // AccelState::provoking_last (the device respects flat first/last selection)
  bool polygon_modes = false;     // AccelState::fill_mode other than Solid
  bool polygon_point = false;     // AccelState::fill_mode Point
  bool separate_fill_modes = false;   // AccelState::separate_fill (front and back fill modes apart)
  bool blend_constant = false;    // AccelState::blend_constant with the constant BlendFactor values
  bool occlusion_queries = false; // begin_query/end_query/query_result: occlusion queries drawn on the device
  bool conditional_render = false; // begin_conditional_render/end_conditional_render: draws and clears follow a device query's result
  // write_image / read_image of Depth and DepthStencil images, and write_depth / read_depth of a target: the device's depth (and stencil) can be written and read,
  // so a draw the CPU makes in between does not leave the device's depth out of date
  bool depth_transfer = false;
  bool sampler_state = false;     // AccelSampler's border, mirror-once, separate magnification and anisotropy
  uint8_t max_anisotropy = 1;
  // create_texture_levels: sampled textures of every kind with levels (and their formats: colour, float, blocks the device takes - takes_blocks)
  bool texture_levels = false;
  bool kept_vertices = false;   // keep_vertices: vertex data the device holds, drawn again without being sent again (AccelState::kept_vertices)
  bool resident_buffers = false;   // create_buffer / write_buffer / destroy_buffer and AccelState::use_streams (GL buffers used in place)
  uint32_t vertex_buffers = 1;     // vertex buffer slots (AccelStreams)
  bool depth_clamp = false;        // AccelState::depth_clamp (GL_DEPTH_CLAMP: no near/far clipping, depths clamped to the view depth range)
  bool stream_output = false;      // create_buffer kAccelBufferStreamOutput, AccelStages stream output entries and AccelState::stream_output
  bool statistics_queries = false; // begin_stream_query/end_query/query_result: stream output primitive queries on the device
  bool time_queries = false;      // begin_time_query/end_query/query_result: GL_TIME_ELAPSED and GL_TIMESTAMP on the device
  // Multisampled images (create_image_samples): the largest sample count a pixel can have (0: none), and whether shaders can texelFetch their samples (and
  // arrays of them, depth images). Draws into them use AccelState::multisample and their samples resolve to single-sample images (resolve_image).
  uint32_t multisample = 0;
  bool multisample_textures = false, multisample_arrays = false, multisample_depth_textures = false;
  // Sampler buffer textures (AccelState::texture_buffer_mask / texel_buffers): buffers created with kAccelBufferTexelBuffer.
  bool texel_buffers = false;
  // create_image_layers: colour images of several layers - drawn into and cleared a layer at a time or as a layered pass (AccelAttachments::color_layers,
  // color_layer_counts), sampled as a 2D array, read and written a layer at a time (read_image_layer / write_image_layer): colour array framebuffer targets.
  bool layered_colors = false;
};

constexpr uint32_t kAccelMaxStreamBuffers = 8;
struct AccelStreamFormat {
  uint8_t format = 0;      // graphics::VertexFormat
  uint32_t offset = 0;
  uint32_t divisor = 1;    // per-instance step rate (GL divisor)
};
// The resident buffers of a draw: one slot per shader attribute, and an index buffer when indexed. `topology` is the graphics Topology number (0 triangle list,
// 1 strip, 2 fan, 3 line list, 4 line strip, 5 point list); `strip_cut` is the graphics StripCut number (0 none, 3 the index buffer's largest index).
struct AccelStreams {
  uint32_t buffer[kAccelMaxStreamBuffers] = {};
  uint64_t offset[kAccelMaxStreamBuffers] = {};
  uint32_t stride[kAccelMaxStreamBuffers] = {};
  uint8_t buffer_count = 0;
  AccelStreamFormat attrs[16];
  uint8_t attr_count = 0;
  uint32_t index_buffer = 0;
  uint64_t index_offset = 0;
  uint8_t index_32 = 0;
  uint8_t topology = 0;
  uint8_t strip_cut = 0;
  uint32_t first = 0;
  int32_t vertex_offset = 0;
};

// The kinds of device image (create_image). Rgba8 (Srgb: sRGB encoded) has 8-bit channels; Rgba16F and Rgba32F floats; *Snorm signed normalised channels;
// *Uint and *Sint integer channels (in the shape they name: R8 / R8G8 / Rgba8, R16 / R16G16 / Rgba16, R32 / R32G32 / Rgba32, R10G10B10A2Uint); Depth a float
// depth image. Pixels go in and out as w * h * 4 bytes R, G, B, A (Rgba8, Rgba8Srgb), or w * h * 16 bytes of four little-endian 32-bit lanes (Rgba16F,
// Rgba32F: float bits; *Snorm: float bits; *Uint/*Sint: the integer bits), the row of t = 0 (window y 0) first.
enum class AccelFormat : uint8_t {
  Rgba8, Rgba8Srgb, Rgba16F, Rgba32F, Depth, DepthStencil,
  R8Snorm, R8G8Snorm, Rgba8Snorm, R16Snorm, R16G16Snorm, Rgba16Snorm,
  R8Uint, R8Sint, R8G8Uint, R8G8Sint, Rgba8Uint, Rgba8Sint, R16Uint, R16Sint, R16G16Uint, R16G16Sint, Rgba16Uint, Rgba16Sint,
  R32Uint, R32Sint, R32G32Uint, R32G32Sint, Rgba32Uint, Rgba32Sint, R10G10B10A2Uint,
};   // (DepthStencil: AccelLimits::stencil, a depth image with an 8-bit stencil plane)
enum class AccelKind : uint8_t { Volume, Cube, Array, Plain };   // (create_layered; Plain: a 2D texture - create_texture_levels)
// Block-compressed formats a device may sample as they are (IAccelerator::takes_blocks): S3TC/DXT1 (BC1) with alpha, DXT3, DXT5, RGTC1/2 unsigned and signed, BPTC.
enum class AccelBlocks : uint8_t { None, Bc1, Bc1Srgb, Bc2, Bc2Srgb, Bc3, Bc3Srgb, Bc4U, Bc4S, Bc5U, Bc5S, Bc6U, Bc6S, Bc7, Bc7Srgb };
// A sampled texture (create_texture_levels): `kind`, w x h, `layers` (a volume's slices at level 0, a cube's 6, an array's layers, 1 for Plain), `levels` levels, of
// `format` (Rgba8, Rgba8Srgb, Rgba16F, Rgba32F, *Snorm, *Uint, *Sint) or, when `blocks` is not None, of those blocks.
struct AccelTextureDesc {
  uint32_t w = 0, h = 0, layers = 1, levels = 1;
  AccelKind kind = AccelKind::Plain;
  AccelFormat format = AccelFormat::Rgba8;
  AccelBlocks blocks = AccelBlocks::None;
};
constexpr uint32_t kAccelMaxColors = 8;
// The images a draw renders into (draw_images, clear_images): colours[0 .. color_count - 1], fragment output n going to colors[n], and a Depth image (0: none). All
// colour images have one size. color_count may be 0 (a depth-only draw). With AccelLimits::draw_buffer_gaps a colors[i] of 0 is a draw buffer with no image, and
// color_count runs to the last image or gap (a trailing 0 is ignored).
struct AccelAttachments {
  uint32_t colors[kAccelMaxColors] = {};
  uint32_t color_count = 0;
  uint32_t depth = 0;
  // (for each colour image of several layers - create_image_layers - the layer the draw or clear starts at, and how many layers it covers: 1 for one
  // layer, more for a layered pass that draws each primitive into the layer its SV_RenderTargetArrayIndex names; 0 and 1 for a plain image or gap)
  uint32_t color_layers[kAccelMaxColors] = {};
  uint32_t color_layer_counts[kAccelMaxColors] = {1, 1, 1, 1, 1, 1, 1, 1};
  // (the same for the depth image of several layers: depth_layer is its first layer and depth_layer_count how many)
  uint32_t depth_layer = 0;
  uint32_t depth_layer_count = 1;
  // clear_images of a DepthStencil image: its stencil plane to this value (0 .. 255; -1: left as it is)
  int32_t stencil_clear = -1;
};

// The stages of a program between the vertex and the fragment shader (create_program_stages), as TGSI text, and what the device must know of them. The numbers are the
// device's: graphics::GeometryPrimitive, GeometryTopology, TessDomain, TessPartitioning and TessOutput (IGraphicsDevice.hpp).
constexpr uint32_t kAccelMaxStreamOutputBuffers = 4;
constexpr uint32_t kAccelMaxStreamOutputEntries = 16;
// Flags of create_buffer: bit 0 vertex, bit 1 index, bit 3 stream output (graphics::kAllocStreamOutput), bit 4 texel buffer (read by a samplerBuffer).
constexpr uint32_t kAccelBufferStreamOutput = 8;
constexpr uint32_t kAccelBufferTexelBuffer = 16;
// A buffer sampled as a texel buffer: `buffer` (a kAccelBufferTexelBuffer handle) from byte `offset`, `elements` texels of `format` (graphics::TexelFormat).
struct AccelTexelBuffer {
  uint32_t buffer = 0;
  uint64_t offset = 0;
  uint32_t elements = 0, format = 0;
};
// What one stream output entry writes: output 0 is the position (Device StreamOutputEntry), else varyings[output - 1] of the pipeline's last pre-raster stage.
struct AccelStreamOutputEntry {
  uint8_t stream = 0, buffer = 0, output = 0, start_component = 0, component_count = 0;
};

struct AccelStages {
  const char* gs = nullptr;    // a geometry shader, or nullptr
  uint8_t gs_input = 2, gs_output = 2;   // GeometryPrimitive (2 triangles), GeometryTopology (2 a triangle strip)
  uint32_t gs_max_vertices = 0, gs_invocations = 1;
  const char* tcs = nullptr;   // the control and evaluation shaders: both or neither
  const char* tes = nullptr;
  uint32_t patch_vertices = 0;   // the vertices of a patch the draws make (the control shader's input), and of the control shader's output patch
  uint32_t tcs_vertices = 0;
  uint8_t tess_domain = 1, tess_partitioning = 0, tess_output = 1;   // TessDomain (1 triangles), TessPartitioning (0 integer), TessOutput (1 counter-clockwise triangles)
  // Stream output (AccelLimits::stream_output): the entries of every draw of the program that sets AccelState::stream_output, and the bytes per record of
  // each buffer. The device writes the entries of one buffer one after another from the start of the record (no gaps).
  uint32_t stream_output_count = 0;
  AccelStreamOutputEntry stream_output[kAccelMaxStreamOutputEntries];
  uint32_t stream_output_stride[kAccelMaxStreamOutputBuffers] = {};
};

struct AccelState {
  // AccelLimits::kept_vertices: the draw's vertex data is what keep_vertices() returned this for (the same bytes as the `vertices` given, which a device that
  // no longer has it draws from instead). 0: none.
  uint32_t kept_vertices = 0;
  // Window coordinates as in GL: origin at the bottom left, rows counted from there (the device image is stored the same way, see GlAccel.cpp).
  float vp_x = 0, vp_y = 0, vp_w = 0, vp_h = 0;
  float depth_near = 0, depth_far = 1;
  bool scissor = false;
  int32_t sc_x = 0, sc_y = 0;
  uint32_t sc_w = 0, sc_h = 0;
  uint8_t cull = 0;          // 0 none, 1 front faces culled, 2 back faces culled
  bool front_ccw = true;     // counter-clockwise in GL window coordinates
  bool depth_test = false;   // passes if closer or equal
  bool depth_write = false;
  bool depth_clamp = false;  // AccelLimits::depth_clamp: clamp depths outside 0 .. 1 instead of clipping the primitive
  bool blend = false;        // source alpha over one minus source alpha (custom_blend false)
  // AccelLimits::blend_state: blending by these factors and equations (enabled by `blend`), the channels written (bit 0 red .. bit 3 alpha) and what the depth test
  // compares with. The numbers are the device's (graphics::BlendFactor, BlendOp, CompareOp in IGraphicsDevice.hpp); custom_blend false is source over destination,
  // every channel written and a depth test that passes when closer or equal.
  bool custom_blend = false;
  uint8_t src_rgb = 1, dst_rgb = 0, src_alpha = 1, dst_alpha = 0;   // graphics::BlendFactor
  uint8_t op_rgb = 0, op_alpha = 0;                                 // graphics::BlendOp
  uint8_t color_mask = 0xF;
  uint8_t depth_compare = 3;                                        // graphics::CompareOp (LessEqual)
  // AccelLimits::lines: what the vertices make, 0 a list of triangles, 1 of lines, 2 of points (one pixel wide); AccelLimits::tessellation: 3 a list of patches of
  // patch_vertices vertices each; AccelLimits::geometry: 4 a list of lines with adjacency (4 vertices each), 5 of triangles with adjacency (6 each). A program with a
  // geometry stage takes the primitives its gs_input names, one with tessellation stages only patches.
  uint8_t topology = 0;
  uint32_t patch_vertices = 0;
  // AccelLimits::clip_distances: the clip distances the program's last stage writes (CLIPDIST[0] .xyzw 0 .. 3, CLIPDIST[1] 4 .. 7) that cut its primitives, bit i distance i.
  uint8_t clip_mask = 0;
  // The textures the program samples, by sampler index (SAMP[i] of its TGSI): texture handles from create_texture() and how each is read. texture_count is what the
  // program was created with.
  uint32_t texture_count = 0;
  uint32_t textures[kAccelMaxTextures] = {};
  AccelSampler samplers[kAccelMaxTextures] = {};
  // AccelLimits::texel_buffers: bit k of texture_buffer_mask is a unit read as a buffer texture, with its AccelTexelBuffer in texel_buffers[k].
  uint32_t texture_buffer_mask = 0;
  AccelTexelBuffer texel_buffers[kAccelMaxTextures] = {};
  // AccelLimits::instancing: the instances of the draw (each runs the vertices again), and the attributes (bit i: IN[i]) that step per instance instead - those take
  // their values from the vertex data after the per-vertex ones: instances x the per-instance attributes, float4 each, in IN[] order.
  uint32_t instances = 1;
  uint32_t instanced = 0;
  // AccelLimits::independent_blend, with custom_blend: each colour image of draw_images blends and masks as targets[n] says (target 0's also in the fields above).
  struct TargetBlend {
    bool blend = false;
    uint8_t src_rgb = 1, dst_rgb = 0, src_alpha = 1, dst_alpha = 0, op_rgb = 0, op_alpha = 0;
    uint8_t color_mask = 0xF;
  };
  bool per_target = false;
  TargetBlend targets[kAccelMaxColors] = {};
  float blend_constant[4] = {0, 0, 0, 0};      // AccelLimits::blend_constant: the Constant* blend factors
  // AccelLimits::polygon_modes / separate_fill_modes: the fill of front and back faces (graphics::FillMode: 0 Solid, 1 Wireframe, 2 Point)
  uint8_t fill_mode = 0, back_fill_mode = 0;
  bool separate_fill = false;
  // AccelLimits::depth_bias: glPolygonOffset's factor and units, applied to the primitives `depth_bias_modes` says (bit 0 filled, 1 lines, 2 points).
  float depth_bias_factor = 0, depth_bias_units = 0;
  uint8_t depth_bias_modes = 0;
  // AccelLimits::stencil, drawing into a DepthStencil image: the stencil test, one state for both faces (graphics::CompareOp and StencilOp numbers)
  bool stencil_test = false;
  uint8_t stencil_compare = 7, stencil_fail = 0, stencil_depth_fail = 0, stencil_pass = 0;
  uint8_t stencil_reference = 0, stencil_read_mask = 0xFF, stencil_write_mask = 0xFF;
  // AccelLimits::logic_ops: a logic operation in place of blending (graphics::LogicOp number)
  bool logic_op_enable = false;
  uint8_t logic_op = 4;      // Noop
  // AccelLimits::line_modes: graphics::LineMode number (0 aliased, 2 quadrilateral wide)
  uint8_t line_mode = 0;
  // AccelLimits::provoking_last: true for the last vertex's flat varyings (GL default), false for the first vertex's
  bool provoking_last = true;
  // AccelLimits::point_size: sized points and point sprites (graphics::PointState)
  bool points = false;
  float point_size = 1.0f, point_min = 0.0f, point_max = 64.0f;
  bool point_lower_left = false;
  // AccelLimits::resident_buffers: the draw reads AccelStreams (vertex_count, vertices and the per-attribute layout come from `streams`).
  bool use_streams = false;
  AccelStreams streams;
  // A pass into multisampled images (AccelLimits::multisample): coverage per sample instead of one sample at the pixel's centre.
  bool multisample = false;
  bool stream_output = false;
  // AccelLimits::stream_output: the draw runs the program's stream output entries, with `stream_output_buffers[b]` bound to buffer b (the allocation of
  // a GL buffer with create_buffer flag kAccelBufferStreamOutput). rasterizer_discard is GL_RASTERIZER_DISCARD: primitives are not rasterized.
  struct StreamOutputBinding {
    uint32_t buffer = 0;
    uint64_t offset = 0, end = 0;   // absolute bytes of the buffer allocation: where this draw starts, and where it stops
  };
  StreamOutputBinding stream_output_buffers[kAccelMaxStreamOutputBuffers];
  uint32_t stream_output_count = 0;
  bool rasterizer_discard = false;
};

// The images of a window's default framebuffer (GlSurface): colour front and back, depth-stencil and accumulation allocations (DxgAccelerator only).
struct AccelSurfaceDesc {
  uint32_t width = 1, height = 1;
  bool double_buffered = true;
  bool depth = false, stencil = false, accum = false;
};

// A surface's colour images as the accelerator keeps them (IAccelerator::surface_buffers): handle 0 when it has no such allocations. `fence` is raised after
// each swap (0: none). `format` is the dxgk::Format number of the images.
struct AccelSurfaceBuffers {
  uint32_t front = 0, back = 0;
  uint32_t fence = 0;
  uint32_t width = 0, height = 0;
  uint32_t format = 0;
};

// The adapter's capabilities that OpenGL reports its version, limits and extensions from (docs/OpenGLOnDxgkrnl.md section 7). The fields are
// dxgk::AdapterCaps' (the DeviceFeature bits in features .. features4); an accelerator that has none leaves adapter_caps() false and GL assumes the
// CPU renderer's full capabilities.
struct AccelCaps {
  uint32_t max_texture_dimension = 0;
  uint32_t max_vertex_attributes = 0;
  uint32_t max_varyings = 0;
  uint32_t max_texture_units = 0;
  uint32_t max_color_targets = 0;
  uint32_t max_vertex_buffers = 0;
  uint32_t max_push_constant_bytes = 0;
  uint32_t sample_counts = 0;
  uint32_t features = 0, features2 = 0, features3 = 0, features4 = 0;
  bool mipmaps = false;
  bool stencil = false;
  bool accelerated = false;
};

class IAccelerator {
 public:
  virtual const char* name() const = 0;
  virtual AccelLimits limits() const { return AccelLimits(); }
  // The installed adapter's capabilities, for GL's version, limits and extension reporting. False: not described (the CPU renderer's capabilities).
  virtual bool adapter_caps(AccelCaps* out) const {
    (void)out;
    return false;
  }
  // True when both accelerators make allocations on the same device (two bound views of one DxgAccelerator on one process's device).
  virtual bool same_device(const IAccelerator* other) const { return other == this; }
  // Moves this accelerator's GL work onto a Dxgkrnl client's existing device and context (the transport's context). Null: not supported; the caller then uses
  // this accelerator as it is. The view belongs to the accelerator and stays until the process exits.
  virtual IAccelerator* bind_transport_context(uint64_t pid, uint64_t device, uint64_t context) {
    (void)pid, (void)device, (void)context;
    return nullptr;
  }
  // Closes the dxgk devices of a process that exits (the transport's Dxg layer also does; closing twice does nothing).
  virtual void release_process(uint64_t pid) { (void)pid; }
  // Creates a Dxgkrnl device and OpenGL context for an in-kernel client (the browser's WebGL contexts and the 3D test) on this accelerator's adapter.
  // Null when the accelerator has no kernel clients. The returned view belongs to the accelerator and stays until the process exits.
  virtual IAccelerator* bind_kernel_client(uint64_t pid) {
    (void)pid;
    return nullptr;
  }
  // Moves this context (the current binding) from a hardware adapter to the CPU-renderer adapter: the device is made on the CPU adapter and the context's
  // objects are copied once. False when there is no CPU adapter, the context is already on one, or the switch was already made. `reason` is for the log.
  virtual bool ensure_fallback(const char* reason) {
    (void)reason;
    return false;
  }
  virtual const char* fallback_reason() const { return nullptr; }

  // Occlusion queries (AccelLimits::occlusion_queries): begins a query of the draws recorded from now on (`predicate`: 1 if any sample passed,
  // else 0, instead of the number of samples), ends it, and reads its count once the work has run. 0 from begin_query: not supported.
  virtual uint32_t begin_query(bool predicate) {
    (void)predicate;
    return 0;
  }
  virtual bool end_query(uint32_t query) {
    (void)query;
    return false;
  }
  virtual bool query_result(uint32_t query, uint64_t* value) {
    (void)query, (void)value;
    return false;
  }
  virtual void destroy_query(uint32_t query) { (void)query; }
  // Stream output primitive queries (AccelLimits::statistics_queries): like begin_query, counting the primitives the draws write to stream `stream`
  // (`written`) or all primitives they generate (else). The result is read and ended like an occlusion query's.
  virtual uint32_t begin_stream_query(bool written, uint32_t stream) {
    (void)written, (void)stream;
    return 0;
  }
  // Time queries (AccelLimits::time_queries): begins a query of the device's clock in nanoseconds, ended and read like an occlusion query's.
  // `elapsed`: the result is the time from begin to end; otherwise the time the query ends (GL_TIMESTAMP, ended right away). 0: not supported.
  virtual uint32_t begin_time_query(bool elapsed) {
    (void)elapsed;
    return 0;
  }
  // Conditional rendering (AccelLimits::conditional_render): from now until end_conditional_render, draws and clears the device records
  // are left out when `query`'s result is 0 (1 when `inverted`: the GL modes pass on a nonzero or true result).
  virtual bool begin_conditional_render(uint32_t query, bool inverted = false) {
    (void)query, (void)inverted;
    return false;
  }
  virtual void end_conditional_render() {}

  // Compiles a TGSI vertex/fragment pair: `attributes` float4 inputs (IN[0..]), `varyings` float4 outputs, and `textures` 2D samplers (SAMP[0..] of the fragment
  // shader, at most limits().textures). 0: the device cannot run it.
  virtual uint32_t create_program(const char* vs_tgsi, const char* fs_tgsi, uint32_t attributes, uint32_t varyings, uint32_t textures) = 0;
  // The same with geometry or tessellation stages (`varyings`: the fragment shader's inputs). The default takes only programs without them.
  virtual uint32_t create_program_stages(const char* vs_tgsi, const char* fs_tgsi, uint32_t attributes, uint32_t varyings, uint32_t textures, const AccelStages& stages) {
    if (stages.gs || stages.tcs || stages.tes || stages.stream_output_count) return 0;
    return create_program(vs_tgsi, fs_tgsi, attributes, varyings, textures);
  }
  virtual void destroy_program(uint32_t program) = 0;

  // A texture of w x h texels (RGBA8, straight alpha, no mipmaps). 0: the device cannot have one (the default: programs with samplers are then refused).
  virtual uint32_t create_texture(uint32_t w, uint32_t h) {
    (void)w;
    (void)h;
    return 0;
  }
  // A texture of w x h texels of four 32-bit floats (AccelLimits::float_textures), read exactly as written with nearest filtering. 0: the device cannot have one.
  virtual uint32_t create_texture_float(uint32_t w, uint32_t h) {
    (void)w;
    (void)h;
    return 0;
  }
  virtual void destroy_texture(uint32_t texture) { (void)texture; }
  // Replaces the contents: w * h * 4 bytes, R, G, B, A of each texel, the first row (t = 0) first.
  virtual bool write_texture(uint32_t texture, ConstByteView rgba) {
    (void)texture;
    (void)rgba;
    return false;
  }
  // The same for a float texture: w * h * 16 bytes, R, G, B, A of each texel as little-endian floats.
  virtual bool write_texture_float(uint32_t texture, ConstByteView rgba32f) {
    (void)texture;
    (void)rgba32f;
    return false;
  }

  // A render target of w x h pixels (RGBA8 color, float depth). 0 on failure.
  virtual uint32_t create_target(uint32_t w, uint32_t h) = 0;
  virtual void destroy_target(uint32_t target) = 0;
  // A window's default framebuffer: named front/back colour allocations, depth-stencil and accumulation, one handle used with the target calls (draw, clear,
  // read_color, write_color). 0: the device cannot keep them (the GL context then uses a plain target).
  virtual uint32_t create_surface(const AccelSurfaceDesc& desc) {
    (void)desc;
    return 0;
  }
  virtual void destroy_surface(uint32_t surface) { (void)surface; }
  virtual void swap_surface(uint32_t surface) { (void)surface; }
  // AccelState::resident_buffers / sync objects: a dxgk fence, signalled after the recorded stream, queried and waited through dxgk. 0: not supported (GL then
  // treats a sync, or a query, as already finished, as it did before).
  virtual uint32_t create_fence() { return 0; }
  virtual void destroy_fence(uint32_t fence) { (void)fence; }
  virtual bool signal_fence(uint32_t fence) {
    (void)fence;
    return false;
  }
  virtual bool query_fence(uint32_t fence, uint64_t* value) const {
    (void)fence, (void)value;
    return false;
  }
  virtual bool wait_fence(uint32_t fence, uint64_t timeout_ns) {
    (void)fence, (void)timeout_ns;
    return false;
  }
  virtual bool wait_fence_gpu(uint32_t fence) {
    (void)fence;
    return false;
  }
  // Clears color (to rgba) and/or depth (to `depth`).
  virtual bool clear(uint32_t target, bool color, const float rgba[4], bool depth, float depth_value) = 0;
  // AccelLimits::stencil, a target with a stencil plane: its stencil to `value` through `write_mask`.
  virtual bool clear_stencil(uint32_t target, int32_t value, uint8_t write_mask) {
    (void)target, (void)value, (void)write_mask;
    return false;
  }
  // A target's stencil plane as bytes (width * height), for the CPU fallback and uploads.
  virtual bool write_stencil(uint32_t target, ConstByteView stencil) {
    (void)target, (void)stencil;
    return false;
  }
  virtual bool read_stencil(uint32_t target, ByteView stencil) {
    (void)target, (void)stencil;
    return false;
  }
  // AccelLimits::kept_vertices: the device's own copy of a draw's vertex data (the bytes draw() takes as `vertices`), for the draws of the same vertices that
  // follow - they name it in AccelState::kept_vertices, and nothing is copied or sent for them. 0: no room for it (the draws send their bytes as before).
  virtual uint32_t keep_vertices(ConstByteView vertices) {
    (void)vertices;
    return 0;
  }
  virtual void release_vertices(uint32_t kept) { (void)kept; }
  // A surface's colour allocations (create_surface / swap_surface): its front and back images, the size of the surface, and the fence raised after each
  // swap. False when the accelerator does not keep surfaces as named allocations.
  virtual bool surface_buffers(uint32_t surface, AccelSurfaceBuffers* out) {
    (void)surface, (void)out;
    return false;
  }
  // Copies the front image on the device into the window's shared picture image, raises the picture fence and tells the window system
  // (window_picture_present). False: the window cannot show it from the device (the caller reads the front back).
  virtual bool present_surface(uint32_t surface, uint64_t window) {
    (void)surface, (void)window;
    return false;
  }
  // The front image of a surface as RGBA bytes, rows as the device has them (the same order as read_color).
  virtual bool read_front(uint32_t surface, ByteView rgba) {
    (void)surface, (void)rgba;
    return false;
  }
  // Submits the draws and clears the device recorded since the last flush (glFlush, a result needed, a swap).
  virtual void flush() {}
  // AccelLimits::resident_buffers: device allocations for GL buffer objects (flags bit 0 vertex, bit 1 index, bit 3 stream output). 0: the device cannot.
  virtual uint32_t create_buffer(uint64_t size, uint32_t flags) {
    (void)size, (void)flags;
    return 0;
  }
  virtual bool write_buffer(uint32_t buffer, uint64_t offset, ConstByteView data) {
    (void)buffer, (void)offset, (void)data;
    return false;
  }
  // Copies bytes of a device buffer back to `data` (after flush: what the device wrote).
  virtual bool read_buffer(uint32_t buffer, uint64_t offset, ByteView data) {
    (void)buffer, (void)offset, (void)data;
    return false;
  }
  // Where the last stream output bound to `buffer` ended, in bytes of the allocation (AccelState::stream_output_buffers).
  virtual bool stream_output_position(uint32_t buffer, uint64_t* offset) {
    (void)buffer, (void)offset;
    return false;
  }
  virtual void destroy_buffer(uint32_t buffer) { (void)buffer; }
  // Draws `vertex_count` vertices (a list of AccelState::topology: triangles by default) of `attributes` float4 each from `vertices`, with `constants` (a multiple of 16 bytes: the CONST rows).
  virtual bool draw(uint32_t target, uint32_t program, const AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) = 0;
  // Copies the color image to `rgba` (width * height * 4 bytes: R, G, B, A of each pixel), the rows in the order the GL window has them - the bottom row first.
  virtual bool read_color(uint32_t target, ByteView rgba) = 0;
  // The other way: the color image becomes `rgba` (as read_color gives it, the bottom row first), its depth is left as it is. False if the device cannot (the default):
  // the context then keeps drawing on the CPU until the next clear.
  virtual bool write_color(uint32_t target, ConstByteView rgba) {
    (void)target;
    (void)rgba;
    return false;
  }
  // AccelLimits::depth_transfer: the depth image of a target as 4-byte floats (little-endian, in 0 .. 1), the rows in read_color's order. False if the device cannot (the default).
  virtual bool write_depth(uint32_t target, ConstByteView depth) {
    (void)target, (void)depth;
    return false;
  }
  virtual bool read_depth(uint32_t target, ByteView depth) {
    (void)target, (void)depth;
    return false;
  }

  // --- Device images (AccelLimits::image_colors). An image is a texture handle (AccelState::textures may name it) that draws can also render into.
  // A w x h image of `format` with `levels` mipmap levels (more than 1: AccelLimits::mip_images, Rgba8 / Rgba8Srgb, sampled only - not rendered into). 0: the device cannot.
  virtual uint32_t create_image(uint32_t w, uint32_t h, AccelFormat format, uint32_t levels = 1) {
    (void)w, (void)h, (void)format, (void)levels;
    return 0;
  }
  // Replaces level `level` (its size: w >> level, h >> level, at least 1) with `pixels` (as AccelFormat says). A Depth image (AccelLimits::depth_transfer only, level 0) takes
  // 4 bytes a texel - the depth as a little-endian float -, a DepthStencil image 8 - the depth, then the stencil in a little-endian word (0 .. 255).
  virtual bool write_image(uint32_t image, uint32_t level, ConstByteView pixels) {
    (void)image, (void)level, (void)pixels;
    return false;
  }
  // Copies level 0 of an image to `pixels` (as AccelFormat says; a Depth or DepthStencil image as write_image takes it, with AccelLimits::depth_transfer only).
  virtual bool read_image(uint32_t image, ByteView pixels) {
    (void)image, (void)pixels;
    return false;
  }
  // An image of `layers` layers, w x h each (AccelLimits::layered_depth for Depth, layered_colors for colour): a 2D array texture a draw can render
  // into, a layer at a time. 0: the device cannot.
  virtual uint32_t create_image_layers(uint32_t w, uint32_t h, uint32_t layers, AccelFormat format) {
    (void)w, (void)h, (void)layers, (void)format;
    return 0;
  }
  // A multisampled image (AccelLimits::multisample): w x h pixels of `samples` samples each, `layers` layers (more than 1: AccelLimits::multisample_arrays),
  // 8-bit colour or depth. Cannot be written or read texel by texel: draws and clears fill it, resolve_image turns it into a single-sample image. 0: the device cannot.
  virtual uint32_t create_image_samples(uint32_t w, uint32_t h, AccelFormat format, uint32_t samples, uint32_t layers = 1) {
    (void)w, (void)h, (void)format, (void)samples, (void)layers;
    return 0;
  }
  // Resolves layer `source_layer` of a multisampled image into the single-sample image `destination` (same size and format, every sample averaged for colour; the
  // sample 0 depth and stencil for depth). False: not done.
  virtual bool resolve_image(uint32_t destination, uint32_t source, uint32_t source_layer = 0) {
    (void)destination, (void)source, (void)source_layer;
    return false;
  }
  // One layer of such an image to or from `pixels`, as write_image and read_image take it (a Depth image: 4 bytes a texel, the depth as a little-endian
  // float), rows as write_image has them.
  virtual bool write_image_layer(uint32_t image, uint32_t layer, ConstByteView pixels) {
    (void)image, (void)layer, (void)pixels;
    return false;
  }
  virtual bool read_image_layer(uint32_t image, uint32_t layer, ByteView pixels) {
    (void)image, (void)layer, (void)pixels;
    return false;
  }
  // A sampled texture of layers (AccelLimits::layered_textures): a volume of `layers` slices, a cube (six faces +X, -X, +Y, -Y, +Z, -Z; `layers` is 6), or an
  // array of `layers` layers, w x h each, 8-bit RGBA, one level. Its layers are filled by write_layer (w * h * 4 bytes, the row of t = 0 first). 0: the device cannot.
  virtual uint32_t create_layered(uint32_t w, uint32_t h, uint32_t layers, AccelKind kind) {
    (void)w, (void)h, (void)layers, (void)kind;
    return 0;
  }
  // AccelLimits::texture_levels: a texture as `desc` says (0: the device cannot), filled by write_level: one layer (a volume's slice of that level, a cube's face, an
  // array's layer; 0 for Plain) of level `level`, the row of t = 0 first - 4 bytes R, G, B, A a texel (Rgba8, Rgba8Srgb), 16 bytes of floats (Rgba16F, Rgba32F), or the
  // blocks, rows of blocks from t = 0. It is destroyed with destroy_texture.
  // Why the last draw, draw_images, clear or create_program_stages that failed did (a constant string, for the draw statistics), or nullptr.
  virtual const char* last_failure() const { return nullptr; }
  // The shader stage of that failure (0 vertex, 1 fragment, 2 geometry, 3 control, 4 evaluation; ~0u when not known).
  virtual uint32_t last_failure_stage() const { return ~0u; }
  virtual bool takes_blocks(AccelBlocks blocks) const {
    (void)blocks;
    return false;
  }
  virtual uint32_t create_texture_levels(const AccelTextureDesc& desc) {
    (void)desc;
    return 0;
  }
  virtual bool write_level(uint32_t texture, uint32_t level, uint32_t layer, ConstByteView data) {
    (void)texture, (void)level, (void)layer, (void)data;
    return false;
  }
  virtual bool write_layer(uint32_t image, uint32_t layer, ConstByteView rgba) {
    (void)image, (void)layer, (void)rgba;
    return false;
  }
  // Clears the colour images of `a` (to rgba) and/or its depth image (to depth_value).
  virtual bool clear_images(const AccelAttachments& a, bool color, const float rgba[4], bool depth, float depth_value) {
    (void)a, (void)color, (void)rgba, (void)depth, (void)depth_value;
    return false;
  }
  // draw() into images: the same, with `a` as the target. An image of `a` may not be one of the textures of `state`.
  virtual bool draw_images(const AccelAttachments& a, uint32_t program, const AccelState& state, ConstByteView vertices, uint32_t vertex_count, ConstByteView constants) {
    (void)a, (void)program, (void)state, (void)vertices, (void)vertex_count, (void)constants;
    return false;
  }

 protected:
  ~IAccelerator() = default;
};

// The device copies of the textures a context (or a WebGPU device) sampled. A texture is named by a key of the caller's; its texels go to the device when it is first
// used and again when they changed (a texture changes in too many places for each to say so, so a hash of the texels is read at each use).
class AccelTextureCache {
 public:
  explicit AccelTextureCache(allocators::IAllocator& a) : entries_(a) {}
  // The device texture holding `rgba` (w * h * 4 bytes; with `floats`, w * h * 16 bytes of floats: a float texture) as texture `key`. 0: the device cannot.
  uint32_t get(IAccelerator& acc, uint64_t key, uint32_t w, uint32_t h, ConstByteView rgba, bool floats = false);
  void forget(IAccelerator& acc, uint64_t key);
  void release(IAccelerator& acc);   // every texture goes

 private:
  struct Entry {
    uint64_t key, hash;
    uint32_t handle, w, h;
    bool floats;
  };
  static constexpr uint64_t kMaxEntries = 64;   // more and the oldest goes
  List<Entry> entries_;
};

// The accelerator all canvas contexts use (nullptr: software only). It must outlive every context.
void set_accelerator(IAccelerator* accelerator);
IAccelerator* accelerator();

// Where a context says why the device refused a program's shaders (the first few of each context): the reason, the stage (0 vertex, 1 fragment, 2 geometry, 3
// control, 4 evaluation), the source line and its text. nullptr: not said.
using AcceleratorLog = void (*)(const char* why, uint32_t stage, uint32_t line, StringView text);
void set_accelerator_log(AcceleratorLog log);
AcceleratorLog accelerator_log();
// A GL context moved to the CPU-renderer adapter (ensure_fallback): its process and the reason the hardware adapter refused it.
using FallbackLog = void (*)(uint64_t pid, const char* reason);
void set_fallback_log(FallbackLog log);
void fallback_log(uint64_t pid, const char* reason);

// Where a presented surface goes on Windows: win32k shows `source` (a shared render target + texture allocation of process `pid`) in `window`, with `fence`
// raised by the context after each frame's copy into it (see Process/Win32k/Win32kWindowPictures.hpp). False when the window cannot show a picture.
using WindowPicturePresent = bool (*)(uint64_t pid, uint64_t window, uint32_t source, uint32_t fence);
void set_window_picture_present(WindowPicturePresent present);
WindowPicturePresent window_picture_present();

}  // namespace webgl
