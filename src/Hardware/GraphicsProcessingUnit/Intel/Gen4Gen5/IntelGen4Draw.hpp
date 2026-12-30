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

// A draw put together from the parts of docs/Hardware/Intel/Gen4Gen5.md section 11 (checklist G12e): the kernels of one pipeline in a
// program image (the "program cache" of 11.1), and per draw the unit states, viewports, CURBE, surfaces, binding table and samplers in
// a state heap of GPU memory, then the commands of 11.1 to 11.5 in the batch.
//
// The program image (`build_program`): the vertex kernel and the pixel kernel from the EU unit's back end (IntelGen4Shaders), the setup
// kernel linked to them (`link_setup`, `build_sf_kernel`) and the clip kernel for the VUE (`build_clip_kernel`), each at a 64-byte
// offset (kernel pointers are 64-byte aligned, 11.1) and followed by the back end's prefetch padding. The image goes into GPU memory
// once; a draw names its GGTT address.
//
// Addressing (11.1, the reference setting): general state base 0, so unit-state pointers and, on 965/G4X, kernel pointers are absolute
// GGTT addresses; the surface state base is the state heap's start (binding tables and surface states are offsets from it); on Ironlake
// the instruction base is 0 as well, so kernel pointers are GGTT addresses there too (the document lets the base be the start of the
// program cache; one cache per pipeline makes 0 the base that covers them all).
//
// A draw (`IntelGen4DrawBuilder::draw`), in the order 11.1 and 11.3 require:
//   - the URB split for the VUE size, the setup output and the CURBE (`allocate_urb`, 11.3);
//   - the CURBE: WM constants, then VS constants (at least one unit, 11.4), no clip planes (user clip planes are not offered);
//   - VS_STATE, CLIP_STATE with CLIP_VIEWPORT (guard band of 11.8), SF_STATE with SF_VIEWPORT and the scissor, WM_STATE, COLOR_CALC_STATE
//     with CC_VIEWPORT, per-thread scratch where a kernel spills (1 KiB aligned, size * threads);
//   - the pixel binding table: entry 0 the render target (or the null surface), entries up to the kernel's texture base the null
//     surface, then one surface per texture; SAMPLER_STATE per texture with its SAMPLER_BORDER_COLOR_STATE;
//   - commands: the draw-state block (pipelined pointers, binding tables, URB_FENCE, CS_URB_STATE, CONSTANT_BUFFER), drawing rectangle,
//     depth buffer (the null one without depth), constant colour, vertex buffers and elements, index buffer, 3DPRIMITIVE.
// Every refusal leaves the batch writer as it was (the commands are written into a scratch writer first); the heap may have advanced.
//
// Vertex and instance IDs: the program's system-value element (IntelGen4Program::system_values) fetches the vertex ID from the caller's
// identity buffer (DrawState::system_buffer) and stores the instance ID with control 6; instancing is 3DPRIMITIVE's instance count with
// the caller's per-instance vertex buffers (VertexBuffer::per_instance, step rate).
//
// Limits of this version (status file): no user clip planes, no geometry decomposition (quads, quad strips, polygons and line loops are
// converted by the caller).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4ClipKernel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pipeline.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Shaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4SurfaceState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4UnitState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4VertexFetch.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_gen4 {

enum class DrawStatus : uint8_t {
  Ok,
  BadArgument,    // a description the state encoders refuse, or kernels of another group or stage
  Unsupported,    // something this version does not draw (see the header comment)
  TooLarge,       // the VUE or the setup output does not fit the URB entry limits of 11.3
  OutOfMemory,    // the program image could not grow
  NoHeap,         // the state heap is full
  NoSpace,        // the batch is full
  Kernel,         // a fixed-function kernel was refused (a bug: the descriptions are built here)
};
const char* draw_status_name(DrawStatus status);

// GPU memory the builder places state in: a CPU view and the GGTT address of its first byte (4 KiB aligned, below 4 GiB).
class GpuHeap {
 public:
  GpuHeap() = default;
  GpuHeap(ByteView cpu, uint32_t gpu) : cpu_(cpu), gpu_(gpu) {}
  // `bytes` at `alignment` (a power of two up to 4096), zeroed: the GGTT address and the CPU view. False when it does not fit.
  [[nodiscard]] bool take(uint32_t bytes, uint32_t alignment, uint32_t* gpu, ByteView* cpu);
  // Dwords copied in at `alignment`.
  [[nodiscard]] bool put(ArrayView<const uint32_t> dwords, uint32_t alignment, uint32_t* gpu);
  uint32_t base() const { return gpu_; }
  uint32_t used() const { return used_; }
  uint64_t capacity() const { return cpu_.size(); }
  void reset() { used_ = 0; }
  // Gives back what was taken after `mark` (an earlier used()); a later mark is ignored.
  void rewind(uint32_t mark) { used_ = mark < used_ ? mark : used_; }

 private:
  ByteView cpu_;
  uint32_t gpu_ = 0;
  uint32_t used_ = 0;
};

// The primitive class a pipeline draws (the setup and clip kernels are built for one).
enum class DrawClass : uint8_t { Triangles, Lines, Points };
inline constexpr uint32_t kDrawClasses = 3;

// The rasterizer state the clip kernel carries out (IntelGen4ClipKernel.hpp): depth clipping for every class; for triangles wireframe
// with the culling the kernel then does, and the depth bias (its values are the draw's, DrawState::depth_bias).
struct ProgramRaster {
  bool depth_clip = true;
  bool wireframe = false;
  bool cull_front = false, cull_back = false;   // with wireframe
  bool front_ccw = true;                        // with wireframe
  bool depth_bias = false;
  constexpr bool operator==(const ProgramRaster&) const = default;
};

struct ProgramDesc {
  const gpu::ShaderBinary* vertex = nullptr;     // compile_gen4_shader for the group, vertex stage
  const gpu::ShaderBinary* fragment = nullptr;   // fragment stage, compiled for the CC state the draws program (11.12.9 of the EU document)
  DrawClass primitive = DrawClass::Triangles;
  bool first_vertex_convention = false;          // provoking vertex: false = last (GL), true = first
  bool d3d_depth = false;                        // clip-space z from 0 to w (near plane z >= 0) instead of -w to w
  ProgramRaster raster;                          // wireframe, culling and depth bias only with Triangles (BadArgument otherwise)
};

// The kernels of one pipeline and what the unit states take from them.
class IntelGen4Program {
 public:
  explicit IntelGen4Program(allocators::IAllocator& allocator) : image(allocator) {}
  ByteBuffer image;                    // the kernels at their offsets, padded; goes to 64-byte aligned GPU memory
  Group group = Group::I965G;
  DrawClass primitive = DrawClass::Triangles;
  bool first_vertex_convention = false;
  bool d3d_depth = false;
  ProgramRaster raster;
  // The clip kernel reads the raster constants (wireframe or depth bias): the clip state's mode is "clip non-rejected" and its constant
  // read takes clip_constant_registers from the CURBE's clip part.
  bool clip_raster = false;
  uint32_t clip_constant_registers = 0;
  uint32_t vs_offset = 0, fs_offset = 0, sf_offset = 0, clip_offset = 0;
  VsStateDesc vs;                      // the fields apply_vertex_kernel fills (pointer, constants and the rest per draw)
  WmStateDesc wm;                      // the fields apply_pixel_kernel fills
  uint32_t vue_slots = 3;              // VS output VUE
  uint32_t vertex_elements = 0;        // elements the VS reads: the attributes, then the system-value element if any
  uint32_t attribute_elements = 0;     // of them the attributes: element e is the vertex input IN[element_input[e]]
  uint8_t element_input[kMaxVertexElements] = {};
  // VertexID / InstanceID (11.5): the system-value element after the attributes, the components the kernel reads them from
  // (kNoComponent: not read).
  bool system_values = false;
  uint8_t vertex_id_component = kNoComponent, instance_id_component = kNoComponent;
  uint32_t vs_constant_registers = 0;  // pushed registers (two vec4 rows each)
  uint32_t fs_constant_registers = 0;
  uint32_t vs_constant_rows = 0, fs_constant_rows = 0;   // rows the kernels read (the push constants must cover them)
  uint32_t texture_binding_base = 0;   // the pixel kernel's binding table entry of texture 0
  uint32_t render_target_mask = 0;     // bit n: the pixel kernel writes colour target n (binding table entry n)
  uint32_t textures = 0;               // textures the pixel kernel samples (highest sampler + 1)
  uint32_t fs_setup_inputs = 0;        // the pixel kernel's interpolated inputs (the position's 1/W plane is input 0)
  uint32_t sf_grf = 0, sf_vertex_read_length = 0, sf_attribute_rows = 0;
  uint32_t clip_grf = 0, clip_vertex_read_length = 0;
};

// Builds the program image. BadArgument: binaries of another group or stage, or that do not link; Unsupported: a vertex kernel that wants
// the vertex ID in a component other than 0 (only the 32-bit fetch's own component can hold it); TooLarge: a VUE or setup output beyond
// 11.3's limits.
[[nodiscard]] DrawStatus build_program(allocators::IAllocator& allocator, Group group, const ProgramDesc& desc, IntelGen4Program& out);

// One texture of a draw.
struct DrawTexture {
  RenderSurfaceDesc surface;           // role Texture
  SamplerDesc sampler;                 // border_color is set by the builder
  float border[4] = {0, 0, 0, 0};
};

// Everything one draw needs besides the program.
struct DrawState {
  const IntelGen4Program* program = nullptr;
  uint32_t program_address = 0;        // GGTT address of the program image, 64-byte aligned
  bool has_color = true;
  RenderSurfaceDesc color;             // role RenderTarget: binding table entry 0
  // Colour targets 1 .. n (11.12: the render targets first, one entry each, below the kernel's texture base): entry k + 1 is
  // extra_colors[k]. Each carries its own blend enable and channel write disables (11.11: one blend function for all of them).
  ArrayView<const RenderSurfaceDesc> extra_colors;
  DepthBufferDesc depth;               // present = false: the null depth buffer
  uint32_t fb_width = 1, fb_height = 1;
  SfViewportDesc viewport;             // matrix and scissor
  float min_depth = 0, max_depth = 1;  // CC_VIEWPORT
  SfStateDesc raster;                  // cull, winding, line and point width (kernel, read length and pointer set by the builder)
  CcStateDesc cc;                      // depth, stencil, alpha, blend (viewport pointer set by the builder)
  float constant_color[4] = {0, 0, 0, 0};
  ArrayView<const uint32_t> vs_constants;   // vec4 rows (float bit patterns), CONST[0] first
  ArrayView<const uint32_t> fs_constants;
  ArrayView<const VertexBuffer> vertex_buffers;
  ArrayView<const VertexAttribute> attributes;   // attribute i feeds vertex element i (IN[program->element_input[i]])
  // The program's system-value element reads the vertex ID from this vertex buffer (one of vertex_buffers): an identity buffer whose dword
  // at fetch index i holds i, covering every fetch index of the draw (pitch 4; pitch 0 when only the instance ID is read).
  uint32_t system_buffer = 0;
  bool indexed = false;
  IndexBuffer index;
  Primitive primitive;                 // topology of the program's class
  ArrayView<const DrawTexture> textures;
  bool statistics = false;             // WM and CC statistics (an occlusion query runs)
  // The depth bias of a program with ProgramRaster::depth_bias (graphics::DepthBias: unorm_bits 0 for a float depth format).
  struct DepthBias {
    float constant = 0, slope = 0, clamp = 0;
    uint8_t unorm_bits = 0;
  } depth_bias;
};

class IntelGen4DrawBuilder {
 public:
  explicit IntelGen4DrawBuilder(Group group) : group_(group), gen_(gen_index(group)) {}

  // The batch prologue of 11.2 with the heap's start as surface state base. Every draw of the batch must use the same heap.
  [[nodiscard]] DrawStatus begin_batch(const GpuHeap& heap, IntelMemCommandWriter& batch);
  // One draw. `batch` must be the writer of the whole batch (its dword count is the batch offset the URB_FENCE erratum needs).
  [[nodiscard]] DrawStatus draw(const DrawState& d, GpuHeap& heap, IntelMemCommandWriter& batch);

  // Where the last draw put its state (tests and the log).
  struct Placement {
    uint32_t vs = 0, clip = 0, sf = 0, wm = 0, cc = 0;
    uint32_t clip_viewport = 0, sf_viewport = 0, cc_viewport = 0;
    uint32_t curbe = 0, binding_table = 0, samplers = 0;
    uint32_t vs_scratch = 0, wm_scratch = 0;
    UrbLayout urb;
    CurbeLayout curbe_layout;
  };
  const Placement& placement() const { return placement_; }
  // The step that refused the last draw ("" when it succeeded).
  const char* failed_step() const { return failed_step_; }

 private:
  DrawStatus fail(DrawStatus s, const char* step) {
    failed_step_ = step;
    return s;
  }
  DrawStatus place_state(const DrawState& d, GpuHeap& heap, StateBases bases);
  DrawStatus place_surfaces(const DrawState& d, GpuHeap& heap, StateBases bases);
  // The pixel binding table's size: the render targets, then the kernel's textures from its texture base.
  static uint32_t binding_entries(const DrawState& d);
  DrawStatus emit_commands(const DrawState& d, StateBases bases, IntelMemCommandWriter& batch);

  Group group_;
  GenIndex gen_;
  uint32_t surface_base_ = 0;
  bool begun_ = false;
  Placement placement_;
  const char* failed_step_ = "";
};

}  // namespace hardware::intel_gen4
