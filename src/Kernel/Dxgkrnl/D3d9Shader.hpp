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

// Direct3D 9 shader bytecode (the vs_1_1 / vs_2_0 / vs_3_0 and ps_2_0 / ps_3_0 token streams a D3D9 runtime hands its driver) for the devices that cannot take it as it is.
//
// The software device runs shaders as native functions, so the bytecode is decoded and checked once (D3d9Program::compile) and then interpreted per vertex / pixel;
// D3d9Binding gives such a program a native function to be called as (a device's shader function has no context pointer, so each program takes one of a fixed number
// of pre-built trampolines that find it again).
//
// What maps to what (the contract with the user-mode driver):
//  - Vertex inputs: register vN is vertex attribute location N (N < 4). Outputs go to the varyings by meaning: oD0 / oD1 (or a COLOR0 / COLOR1 output of a 3.0 shader)
//    to varying 0 / 1, oT0 / oT1 (TEXCOORD0 / TEXCOORD1) to varying 2 / 3, so a pixel shader's v0 / v1 / t0 / t1 pick them up. Clip space is Direct3D's (+Y up, depth 0..1);
//    the program flips Y for the device (Vulkan's +Y down), so a pipeline made for these shaders uses FrontFace::Clockwise for Direct3D's default winding.
//  - Constants: c0..c7 are the push constants (8 x float4, set with PushConstants); `def` constants of the shader are its own. A shader using another constant register
//    (other than through a relative address, which reads 0 there) is refused.
//  - Pixel shaders write oC0 and may write oDepth (SV_Depth in DXBC, the scalar in component x); samplers s0 / s1 are texture units 0 / 1 (2D only).
//  - Supported: the arithmetic, dot-product, matrix, comparison and sincos / pow / exp / log / lit / dst / lrp / cmp / dp2add instructions, texld (with the project flag) and
//    texkill, if / else / endif (on a def'd boolean or with ifc), relative addressing of constants with a0 in vertex shaders, write masks, swizzles, source modifiers
//    (negate, bias, sign, complement, x2, abs), result saturate and shift. Not supported (refused when the shader is made): loops, calls, rep, predication, integer and
//    boolean registers other than defb, ps_1_x, fog outputs, cube and volume samplers. The point size output (oPts, a Shader Model 3 output of usage PSIZE) is
//    graphics::ShaderIo::point_size (the adapter's kFeature3PointSize).
#pragma once
#include "Kernel/Dxgkrnl/DxgTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace dxgk {

// The line of D3d9Dxbc.cpp where the last Direct3D 10/11/12 shader was refused as not supported (0: none yet): for the log of refused shaders.
uint32_t dxbc_refused_line();

// Which of the two fixed pixel kernels of a device without a shader compiler (Intel Gen9) a pixel shader is exactly: the interpolated varying as the colour, or one texture sample at
// the interpolated varying (first two components) with unit 0.
enum class FragmentKernel : uint8_t { None, Colored, Textured };

// Whether a vertex shader is exactly the transform the fixed vertex kernel of such a device does (the built-in coloured vertex shader: clip = M * (position, 1), the second attribute
// to a varying), and with the matrix as columns (c0..c3 are the columns: what the built-in shader takes) or as rows (c0..c3 are what dp4 takes: the transpose).
enum class VertexKernel : uint8_t { None, MatrixColumns, MatrixRows };

class D3d9Program {
 public:
  static constexpr uint32_t kMaxTokens = 8192;              // a Direct3D 9 token stream
  static constexpr uint64_t kMaxDxbcBytes = 4u << 20;       // a DXBC container
  static constexpr uint32_t kMaxInstructions = 65536;
  static constexpr uint32_t kMaxSteps = 1u << 20;   // instructions one run may execute
  static constexpr uint32_t kPushConstantRegisters = 8;
  static constexpr uint32_t kMaxBoundConstantRegisters = graphics::kMaxBoundConstantBytes / 16;   // a bound constant buffer (compile_dxbc's bound_mask): 4096 vec4s
  static constexpr uint32_t kMaxConstantRegisters = graphics::kMaxPushConstantBytes / 16;   // a program made from DXBC may declare constant buffers up to this much in all (the push constants: 960 vec4s)

  // Decodes and checks the token stream (little-endian words). kInvalidParameter for a malformed stream, kNotSupported for one that is fine but uses something not supported.
  static NtStatus compile(allocators::IAllocator& allocator, ConstByteView tokens, UniquePointer<D3d9Program>* out);

  // The same for a DXBC container (Shader Model 4.0 / 4.1 / 5.0 vertex and pixel shaders), see D3d9Dxbc.cpp for what maps to what.
  // Pixel shaders of Shader Model 1 (ps_1_0 .. ps_1_4), see D3d9Ps1.cpp; compile() hands them over.
  static NtStatus compile_ps1(allocators::IAllocator& allocator, ConstByteView tokens, UniquePointer<D3d9Program>* out);
  // `constant_base`: where the program's constant buffers begin in the block of constants a pipeline's stages share, in registers (16 bytes each).
  // Direct3D 12 gives every stage the same b0; a Direct3D 11 runtime has constant buffers a stage, and puts the pixel shader's after the vertex shader's.
  // `bound_mask`: the constant buffers (bit n: cb<n>, n below graphics::kMaxBoundConstantBuffers) that are bound buffers of their own (graphics::kFeature3BoundConstantBuffers, the
  // stream's BindConstantBuffer) instead of a part of the block: each may be up to kMaxBoundConstantRegisters, and the others are laid end to end in the block without them. A
  // program given a mask needs the feature (required_features3).
  static NtStatus compile_dxbc(allocators::IAllocator& allocator, ConstByteView container, UniquePointer<D3d9Program>* out, uint32_t constant_base = 0, uint32_t bound_mask = 0);
  // A DXIL container (Shader Model 6.0 .. 6.x vertex, pixel and compute shaders): the LLVM bitcode is translated to the Shader Model 5 tokens of the same shader (DxilTranslate.cpp), which
  // compile_dxbc then takes. compile_dxbc hands such a container over itself.
  static NtStatus compile_dxil(allocators::IAllocator& allocator, ConstByteView container, UniquePointer<D3d9Program>* out, uint32_t constant_base = 0, uint32_t bound_mask = 0);

  graphics::ShaderStage stage() const { return stage_; }
  // How many bytes of push constants the program reads (a Direct3D 9 program: eight registers; a DXBC one: its constant buffers laid end to end in slot order). A device whose
  // limit is lower cannot run it.
  uint32_t constant_bytes() const { return constant_registers_ * 16; }
  bool uses_textures() const { return uses_textures_; }
  // A compute shader (cs_5_0 DXBC, see D3d9Dxbc.cpp): the size of its thread group, and what it declared each storage buffer slot (u#) to be.
  enum class BufferKind : uint8_t { None, Raw, Structured };
  // A geometry shader (gs_4_0 / gs_5_0 DXBC): what it takes and makes, and the most vertices one invocation emits.
  graphics::GeometryPrimitive geometry_input() const { return geometry_input_; }
  graphics::GeometryTopology geometry_output() const { return geometry_output_; }
  uint32_t geometry_max_vertices() const { return geometry_max_vertices_; }
  uint32_t geometry_instances() const { return geometry_instances_; }
  uint32_t geometry_streams() const { return geometry_streams_; }
  void run_geometry(const graphics::GeometryInputData& input, const uint8_t* constants, graphics::GeometryOutputData* output) const;
  // A hull or domain shader (hs_5_0 / ds_5_0 DXBC, any domain), see D3d9Dxbc.cpp; the tessellator's settings both stages declare.
  uint32_t tess_input_points() const { return tess_input_points_; }
  uint32_t tess_output_points() const { return tess_output_points_; }
  graphics::TessPartitioning tess_partitioning() const { return tess_partitioning_; }
  graphics::TessOutput tess_output() const { return tess_output_; }
  graphics::TessDomain tess_domain() const { return tess_domain_; }
  void run_hull(const graphics::HullInputData& input, const uint8_t* constants, graphics::HullOutputData* output) const;
  void run_domain(const graphics::HullOutputData& patch, float u, float v, float w, const uint8_t* constants, graphics::ShaderIo* out) const;
  // Group-shared memory (dcl_tgsm_raw / dcl_tgsm_structured) and barriers (sync_g...): such a program is run a group at a time by run_compute_group.
  uint32_t shared_bytes(uint32_t n) const { return n < graphics::kMaxSharedMemories ? shared_bytes_[n] : 0; }
  uint32_t shared_total_bytes() const {
    uint32_t total = 0;
    for (uint32_t b : shared_bytes_) total += b;
    return total;
  }
  // (a program with wave operations is run a group at a time too, a wave of its threads together; one with barriers or shared memory keeps the whole group's threads at once)
  bool needs_group() const { return keeps_group() || uses_wave_; }
  bool keeps_group() const { return uses_barrier_ || shared_total_bytes() != 0; }
  bool uses_wave() const { return uses_wave_; }   // (Shader Model 6 wave or quad operations: the lanes of a wave are run together, see WaveRunner in D3d9Shader.cpp)
  void run_compute_group(const graphics::ComputeContext& context, const uint8_t* constants) const;
  uint32_t thread_group(uint32_t axis) const { return axis < 3 ? thread_group_[axis] : 1; }
  BufferKind storage_kind(uint32_t slot) const { return slot < graphics::kMaxStorageBuffers ? uav_kind_[slot] : BufferKind::None; }
  uint32_t storage_stride(uint32_t slot) const { return slot < graphics::kMaxStorageBuffers ? uav_stride_[slot] : 0; }
  // Runs the shader for one thread. `constants` are the push constants; the buffers are the context's.
  void run_compute(const graphics::ComputeContext& context, const uint8_t* constants) const;
  // Storage images (typed unordered access views of textures and of buffers, dcl_uav_typed u#; and typed shader resource views of buffers, dcl_resource_buffer t#, in the image slots from
  // graphics::kTexelBufferSlotBase): what the shader declared slot <slot> to be - its dimension and the type of the values it reads and writes (a float, unorm or snorm view: floats; uint
  // or sint: the integers' bits). A u# register is a storage buffer or an image, never both.
  enum class ImageDim : uint8_t { None, Texture1D, Texture1DArray, Texture2D, Texture2DArray, Texture3D, Buffer };
  enum class ImageReturn : uint8_t { Float, Uint, Sint };
  using ImageMask = graphics::SlotMask<graphics::kMaxImageSlots>;
  ImageDim image_dim(uint32_t slot) const { return slot < graphics::kMaxImageSlots ? image_dim_[slot] : ImageDim::None; }
  ImageReturn image_return(uint32_t slot) const { return slot < graphics::kMaxImageSlots ? image_return_[slot] : ImageReturn::Float; }
  const ImageMask& image_mask() const { return image_mask_; }   // (slot n: a storage image or a typed view of a buffer)
  bool writes_images() const { return writes_images_; }         // (a u# image is declared: the shader may write it)
  // A geometry shader that writes SV_RenderTargetArrayIndex (ShaderIo::layer) or SV_ViewportArrayIndex (ShaderIo::viewport) - or a vertex or domain shader that does (layer_before_geometry).
  bool writes_layer() const { return writes_layer_; }
  // Whether it writes the point size (graphics::ShaderIo::point_size, kFeature3PointSize): Direct3D 9's oPts / a PSIZE output, a DXBC output of kDxbcNamePointSize.
  bool writes_point_size() const { return writes_point_size_; }
  bool writes_viewport() const { return writes_viewport_; }
  // Clip and cull distances (SV_ClipDistance / SV_CullDistance, graphics::ShaderIo::distance, packed as graphics::kMaxClipDistances says: the clip distances first, each kind in the
  // order of its semantic index and then its components in the register): how many of each the program writes (a vertex, hull, domain or geometry shader), and whether it reads any
  // (a pixel shader - interpolated, graphics::FragmentContext::vertex_distances -, or a geometry, hull or domain shader's input vertices).
  uint32_t clip_distance_count() const { return clip_out_; }
  uint32_t cull_distance_count() const { return cull_out_; }
  bool reads_distances() const { return distance_in_count_ != 0; }
  // The graphics::DeviceFeature4 bits the program needs (cull distances).
  uint32_t required_features4() const { return extra_features4_; }
  // The graphics::DeviceFeature2 bits the program needs (storage images; the layer output).
  uint32_t required_features2() const;
  uint32_t required_features3() const { return extra_features3_; }   // graphics::DeviceFeature3 bits the program needs
  // The bound constant buffers the program declares (bit n: cb<n>, read from storage slot graphics::constant_buffer_slot(stage(), n)) and the vec4s each is declared with.
  uint32_t bound_constant_buffers() const { return bound_constant_buffers_; }
  uint32_t bound_constant_rows(uint32_t n) const { return n < graphics::kMaxBoundConstantBuffers ? bound_constant_rows_[n] : 0; }
  // What the pixel shader declared texture unit `unit` to be (a DXBC dcl_resource; the others: 2D). Binding another kind to the unit makes a draw wrong, so the kernel refuses it.
  graphics::TextureKind texture_kind(uint32_t unit) const { return unit < graphics::kMaxTextureUnits ? texture_kind_[unit] : graphics::TextureKind::Texture2D; }
  // The value a DXBC dcl_resource declared the unit reads (Float when the shader does not say). Its bound allocation must have that kind of format.
  ImageReturn texture_return(uint32_t unit) const { return unit < graphics::kMaxTextureUnits ? texture_return_[unit] : ImageReturn::Float; }
  // A pixel shader's inputs (graphics::ShaderModuleDesc::interpolation): how the varying of slot `slot` is interpolated (graphics::interpolation_word) and where the position is taken;
  // whether it runs for each sample (SV_SampleIndex, or an input at the sample) and writes SV_Coverage.
  uint8_t interpolation(uint32_t slot) const { return slot < graphics::kMaxVaryings ? interpolation_[slot] : 0; }
  uint8_t position_location() const { return position_location_; }
  bool sample_shading() const { return sample_shading_; }
  bool writes_coverage() const { return writes_coverage_; }
  bool writes_depth() const { return writes_depth_; }
  // Whether it reads the rasterizer's sample count or positions (sampleinfo / samplepos of rasterizer): a TGSI text then reads the count from the device's constants
  // (graphics::ShaderModuleDesc::sampler_constants, CONST[kRasterizerRegister]).
  bool reads_rasterizer() const { return reads_rasterizer_; }

  // What a device must have for the program to run as written (graphics::DeviceFeature bits): a program that reads system values needs kFeatureSystemInputs (without it they read as
  // zero), one that fetches texels, samples at a level or asks the size of a texture kFeatureTexelAccess.
  uint32_t required_features() const;
  // Whether it has lookups with residency feedback or a clamp (the _s forms of Shader Model 5 for tiled resources): a device needs graphics::kFeature2TileResidency.
  bool uses_feedback() const { return uses_feedback_; }
  bool uses_system_values() const { return uses_system_values_; }
  bool uses_vertex_stores() const { return uses_vertex_stores_; }
  bool uses_geometry_stores() const { return uses_geometry_stores_; }
  bool uses_tessellation_stores() const { return uses_tessellation_stores_; }
  bool uses_fragment_stores() const { return uses_fragment_stores_; }   // a pixel shader that writes buffers
  // How many colour outputs a pixel shader writes (a DXBC one: SV_Target0 .. n-1; the others: one). More than one needs kFeatureMultipleTargets, and `color` of run_fragment is then that many Vec4s.
  uint32_t color_output_count() const { return color_outputs_; }
  // The texture units the shader declares (bit n: unit n) - the device must have them (DeviceLimits::texture_units).
  uint32_t texture_unit_mask() const { return texture_unit_mask_; }
  // A DXBC program reads texture t<n> with sampler s<m> through a unit of its own for each pair it uses: unit n for t<n> with the sampler of its first lookup (and for the lookups that
  // take no sampler: ld, resinfo, sampleinfo), and for each other sampler of t<n> the first unit no t# of the shader is declared at (texture_unit_mask has them too, texture_kind is t<n>'s).
  // What the kernel binds to unit u is texture register texture_register(u) with the sampler of sampler_register(u); the others' units are their own pairs (u, u).
  uint32_t texture_register(uint32_t unit) const { return unit < graphics::kMaxTextureUnits ? unit_texture_[unit] : unit; }
  uint32_t sampler_register(uint32_t unit) const { return unit < graphics::kMaxTextureUnits ? unit_sampler_[unit] : unit; }
  // The units a comparison lookup reads (sample_c, sample_c_lz, gather4_c, gather4_po_c; bit n: unit n): their TGSI text reads the sampler's comparison from the constants
  // (ShaderModuleDesc::sampler_constants).
  uint32_t compare_units() const { return compare_units_; }
  // The units a lookup with a sampler reads (bit n: unit n): their sampler_register is the shader's; the others' (units only loaded from, or not read) is no matter.
  uint32_t sampled_units() const { return sampled_units_; }
  // A DXBC vertex shader: the vertex inputs it declares (v0 .. v<n-1>) - the device must have that many (DeviceLimits::vertex_attributes).
  uint32_t attributes_used() const { return attributes_used_; }
  // The same with the system values (D3d9Binding hands these to the device beside the others).
  void run_vertex_ex(const graphics::Vec4* attributes, const uint8_t* constants, const graphics::VertexContext& context, graphics::ShaderIo* out) const;
  bool run_fragment_ex(const graphics::Vec4* varyings, const graphics::FragmentContext& context, const uint8_t* constants, const graphics::ITextureSet* textures, graphics::Vec4* color) const;

  // Runs the program. `attributes` are the vertex attributes by location, `constants` the 128-byte push-constant block.
  void run_vertex(const graphics::Vec4* attributes, const uint8_t* constants, graphics::ShaderIo* out) const;
  // `varyings` has graphics::kMaxVaryings Vec4s (a program reads any of them). `textures` may be null when uses_textures() is false. `color` has room for color_output_count() Vec4s (kMaxColorTargets is always enough). False: the pixel was killed.
  bool run_fragment(const graphics::Vec4* varyings, const uint8_t* constants, const graphics::ITextureSet* textures, graphics::Vec4* color) const;

  // The same program as TGSI text for a device that runs shaders on a GPU (virgl), following ShaderModuleDesc::tgsi: vertex inputs IN[n] are attribute locations, varyings
  // GENERIC[0..3] are the four of the mapping above, CONST[0..7] the push constants and the shader's `def`s immediates, the position gets the same Y flip as run_vertex. kNotSupported for
  // what the text cannot say (see D3d9Tgsi.cpp), kNoMemory.
  // `varyings`: how many interpolants the host's vertex and pixel shaders declare (DeviceLimits::varyings).
  // `bindings` (or null): where the text's BUFFER, IMAGE and buffer SVIEW registers are bound (graphics::TgsiBindings).
  // `d3d_sample_order`: the device numbers a multisampled image's samples as Direct3D does (DeviceInfo::d3d_sample_order); else 4x indexes are turned around for virgl's host.
  // `features2`: the device's graphics::DeviceFeature2 bits - what the text may say besides what virgl's host takes (SV_ViewID as VIEWINDEX, SV_Barycentrics as
  // BARYCENTRIC inputs, GetAttributeAtVertex as a pixel shader's per-vertex inputs, SV_ShadingRate as SHADINGRATE: the Venus device's reader takes them).
  NtStatus emit_tgsi(String* out, uint32_t varyings = graphics::kBaseVaryings, graphics::TgsiBindings* bindings = nullptr, bool d3d_sample_order = false,
                     uint32_t features2 = 0) const;

  // For a vertex shader: whether it is the matrix transform of the fixed vertex kernel, found by running it on test vectors against the built-in shader. `colour_varying` is the varying
  // the colour attribute goes to.
  VertexKernel classify_vertex(uint8_t* colour_varying) const;
  // For a pixel shader: the fixed kernel it is, and the varying that kernel reads (see D3d9Devices.cpp).
  FragmentKernel classify_fragment(uint8_t* varying) const;
  // The shader as the tokens the VMware SVGA3D device wants (the vs_2_0 / ps_2_0 token stream the host runs): from the Direct3D 9 stream the program was made of. A vertex shader gets
  // the device's declarations (input 0 position, 1 colour, the rest texture coordinates) and its position multiplied by the constant c31 (1, -1, 1, 1) the device supplies, so that
  // +Y comes out right. kNotSupported for what the device cannot run: other models than 2.0 / 3.0, a vertex shader with no temporary left for the position, a `def c31`, a program
  // made from DXBC (write it with emit_d3d9_tokens first).
  NtStatus emit_svga_tokens(ConstByteView original, List<uint32_t>* out) const;
  // A program made from DXBC as a Direct3D 9 token stream (vs_2_0 / ps_2_0, or the 3.0 versions when it branches on a register or writes fragment depth as oDepth), in the contract above - see D3d9Emit.cpp.
  // kNotSupported for a Direct3D 9 program, one that needs more temporaries or constants than the model has, or uses what cannot be written.
  NtStatus emit_d3d9_tokens(List<uint32_t>* out) const;

  struct Instruction;
  explicit D3d9Program(allocators::IAllocator& allocator);
  ~D3d9Program();

 private:
  friend class TgsiEmitter;
  friend class D3d9Writer;
  struct State;
  void execute(State& s, uint64_t begin = 0, uint64_t end = ~uint64_t{0}) const;
  // The lane model of the wave operations (WaveRunner in D3d9Shader.cpp): the lanes of one wave run together until each has ended or stopped at a barrier, and the results of a wave
  // operation for the lanes that are at it.
  void run_wave(ArrayView<State* const> lanes) const;
  static void wave_compute(const Instruction& ins, ArrayView<State* const> group);
  bool run_fragment_wave(const graphics::Vec4* varyings, const graphics::FragmentContext& context, const uint8_t* constants, const graphics::ITextureSet* textures, graphics::Vec4* color) const;

  allocators::IAllocator& allocator_;
  graphics::ShaderStage stage_ = graphics::ShaderStage::Vertex;
  uint32_t major_ = 0, minor_ = 0;
  bool uses_textures_ = false;
  uint32_t thread_group_[3] = {1, 1, 1};
  uint32_t temp_count_ = 256;   // the temporaries the program names (r0 .. r[n - 1]): what a run sets to zero (count_temps; at most d3d9::kMaxTemps)
  void count_temps();
  graphics::GeometryPrimitive geometry_input_ = graphics::GeometryPrimitive::Triangle;
  graphics::GeometryTopology geometry_output_ = graphics::GeometryTopology::TriangleStrip;
  uint32_t geometry_max_vertices_ = 0;
  uint32_t geometry_instances_ = 1;
  uint32_t geometry_streams_ = 1;
  uint32_t tess_input_points_ = 0, tess_output_points_ = 0;
  graphics::TessPartitioning tess_partitioning_ = graphics::TessPartitioning::Integer;
  graphics::TessOutput tess_output_ = graphics::TessOutput::TriangleCcw;
  // A hull shader's phases: the instruction range of the control point phase (run once per output control point) and of the one fork and the one join phase, and which patch
  // constant registers the tessellation factors are in (-1: not written).
  uint64_t hs_cp_begin_ = 0, hs_cp_end_ = 0, hs_fork_begin_ = 0, hs_fork_end_ = 0, hs_join_begin_ = 0, hs_join_end_ = 0;
  bool hs_pass_through_ = false;   // a hull shader without a control point phase: each output control point is the input one of its number
  int8_t outer_factor_reg_[4] = {-1, -1, -1, -1}, inner_factor_reg_[2] = {-1, -1};
  graphics::TessDomain tess_domain_ = graphics::TessDomain::Triangle;
  BufferKind uav_kind_[graphics::kMaxStorageBuffers + graphics::kMaxSharedMemories] = {};   // (the group-shared memories g0 .. after the u# slots)
  uint32_t uav_stride_[graphics::kMaxStorageBuffers + graphics::kMaxSharedMemories] = {};
  uint32_t shared_bytes_[graphics::kMaxSharedMemories] = {};
  bool uses_barrier_ = false;
  bool uses_wave_ = false;
  uint32_t texture_unit_mask_ = 0, attributes_used_ = 0;
  ImageDim image_dim_[graphics::kMaxImageSlots] = {};
  ImageReturn image_return_[graphics::kMaxImageSlots] = {};
  ImageMask image_mask_;
  bool writes_images_ = false;
  bool writes_layer_ = false, writes_viewport_ = false, layer_before_geometry_ = false;
  bool writes_point_size_ = false;
  // Where the clip and cull distances are (compile_dxbc, from the signatures): distance `index` (packed) is component `component` of register `reg`; the outputs in the order of the
  // packing, distance_out_slot_ the varying slot of the register (>= 0) or kSlotDistance for one of distance_registers_ (the registers that hold nothing else: State::distance_reg).
  struct DistanceComponent {
    uint8_t reg = 0, component = 0, index = 0;
  };
  DistanceComponent distance_out_[graphics::kMaxClipDistances] = {};
  int8_t distance_out_slot_[graphics::kMaxClipDistances] = {};
  uint8_t clip_out_ = 0, cull_out_ = 0;
  uint8_t distance_registers_[2] = {0xFF, 0xFF};
  DistanceComponent distance_in_[graphics::kMaxClipDistances] = {};
  uint8_t distance_in_count_ = 0;
  uint32_t extra_features4_ = 0;
  // The distances of a run's outputs (graphics::ShaderIo::distance; zero past the ones written).
  void distances_out(const State& s, float* out) const;
  // Puts into `value` (input register `reg` as read) the components of it that are distances, from `distances` (the input vertex's packed ones; null: zero) - or, for a pixel shader,
  // interpolated from the primitive's vertices by the perspective-correct barycentrics.
  void distances_in(uint32_t reg, const float* distances, float* value) const;
  void distances_in_fragment(uint32_t reg, const graphics::FragmentContext& context, float* value) const;
  // The graphics::DeviceFeature2 bits of what the front end met besides (SV_Barycentrics and GetAttributeAtVertex: kFeature2Barycentrics; SV_ShadingRate read or written:
  // kFeature2ShadingRate; SV_ViewID needs none: without view instancing it is 0).
  uint32_t extra_features2_ = 0;
  uint32_t extra_features3_ = 0;
  uint32_t bound_constant_buffers_ = 0;
  uint16_t bound_constant_rows_[graphics::kMaxBoundConstantBuffers] = {};
  // The components of their output registers the layer and the viewport are in, and whether the viewport is in the layer's register (both integers packed into one).
  uint8_t layer_component_ = 0, viewport_component_ = 0;
  bool viewport_shares_layer_ = false;
  uint32_t layer_out(const float* layer, const float* viewport) const;   // (the layer of the registers' values; and the viewport: viewport_out)
  uint32_t viewport_out(const float* layer, const float* viewport) const;
  graphics::TextureKind texture_kind_[graphics::kMaxTextureUnits] = {};
  ImageReturn texture_return_[graphics::kMaxTextureUnits] = {};
  uint8_t texture_samples_[graphics::kMaxTextureUnits] = {};   // the sample count a multisampled texture was declared with
  uint8_t interpolation_[graphics::kMaxVaryings] = {};   // (interpolation, position_location, sample_shading, writes_coverage, reads_rasterizer)
  uint8_t position_location_ = 0;
  bool sample_shading_ = false, writes_coverage_ = false, writes_depth_ = false, reads_rasterizer_ = false;
  static_assert(graphics::kMaxTextureUnits == 16, "the pairs below list every unit");
  uint8_t unit_texture_[graphics::kMaxTextureUnits] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};   // (texture_register / sampler_register)
  uint8_t unit_sampler_[graphics::kMaxTextureUnits] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  uint32_t compare_units_ = 0;   // (compare_units)
  uint32_t sampled_units_ = 0;   // (sampled_units)
  bool uses_system_values_ = false, uses_texel_access_ = false, uses_graphics_storage_ = false, uses_fragment_stores_ = false, uses_vertex_stores_ = false, uses_geometry_stores_ = false, uses_tessellation_stores_ = false, uses_feedback_ = false;
  uint32_t color_outputs_ = 1;
  uint32_t constant_registers_ = kPushConstantRegisters;
  List<Instruction> code_;
  struct Def {
    uint16_t number;
    float value[4];
  };
  List<Def> defs_;
  struct DefBool {
    uint16_t number;
    bool value;
  };
  List<DefBool> bools_;
};

// Gives a compiled program a native function to be called as. The slots are a fixed number shared by the whole system.
class D3d9Binding {
 public:
  D3d9Binding() = default;
  ~D3d9Binding() { release(); }
  D3d9Binding(const D3d9Binding&) = delete;
  D3d9Binding& operator=(const D3d9Binding&) = delete;

  // Takes the program and fills in the function of `desc` (vertex_function, fragment_function or textured_fragment_function) and its stage - and for a program that reads system
  // values the vertex_function_ex / fragment_function_ex too. kInsufficientResources when all slots are used.
  NtStatus bind(UniquePointer<D3d9Program> program, graphics::ShaderModuleDesc* desc);
  void release();

 private:
  UniquePointer<D3d9Program> program_;
  int32_t slot_ = -1, slot_ex_ = -1;
  uint8_t kind_ = 0;
};

}  // namespace dxgk
