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

// The 3D device of V3D 2.x (graphics::IGraphicsDevice, contract section 4.3) on Vc4V3dDevice (docs/Hardware/Broadcom/VideoCoreIV.md sections 9-11
// and 16). Every submit goes through the same door a client's job does: the device builds the three client streams of `drm_vc4_submit_cl` (the
// binning list, the shader records with their buffer indices, the uniform streams with their texture indices) and the surfaces of the frame, and
// Vc4V3dDevice validates them (10.6), lays the job out (10.7), builds the rendering list (10.4) and runs it; submit() waits for its fence.
//
// What a render pass becomes: one job (more when HW-2116's draw limit or the 128 MiB rule of section 16 ends one early: the pass goes on in a new
// job that loads its targets). The binning list has the shape of 10.3: TILE_BINNING_MODE_CONFIG over the target in 64 x 64 tiles,
// START_TILE_BINNING, PRIMITIVE_LIST_FORMAT, and per draw the state packets (CLIP_WINDOW, CONFIGURATION_BITS, POINT_SIZE, LINE_WIDTH,
// CLIPPER_XY_SCALING, CLIPPER_Z_SCALING, VIEWPORT_OFFSET), then GL_SHADER_STATE and GL_ARRAY_PRIMITIVE (or GEM_HANDLES and GL_INDEXED_PRIMITIVE) for
// each piece; INCREMENT_SEMAPHORE and FLUSH at the end. A pass without draws is a render-only job (its clears); one that neither clears nor draws
// is not run.
//
// Shaders. V3D 2.x has no shader compiler in the OS: a module names the built-in program it stands for. ShaderModuleDesc::qpu_program
// ColoredVertex / ColoredFragment is the coloured pair of BuiltinShaders; the textured pair has no QpuProgram value yet (integration request R3),
// so its modules are recognised by their EuProgram TexturedVertex / TexturedFragment, which names the same built-in programs. A TGSI-only module is
// refused (there is no TGSI-to-QPU compiler; the status file lists it). The vertex half of both pairs (the 4 x 4 matrix of the first 64 bytes of
// push constants applied to (x, y, z, 1)) runs on the CPU at submit, with emulation::softfloat, into a staging buffer of clip-space positions and
// varyings; the QPUs then run the unit's coordinate and vertex shaders (screen-space transform, 11.5) and its fragment shaders: VaryingColor
// (the four colour varyings packed into B8G8R8A8) or Textured (texture unit 0 through TMU0), each with the Z payload written when the pass tests
// depth, and with source-over blending in the shader when the pipeline blends (alpha_blend).
//
// What it takes (DeviceInfo): triangle, line and point lists (kFeatureLines; one-pixel lines and points); array and indexed draws (16- and 32-bit
// indices, any vertex offset: an indexed draw whose vertices span at most 65536 is drawn with 16-bit indices, a wider one is expanded into an
// array draw) of any length (GFXH-515's split of array draws); one instance per draw; one vertex buffer of Float1..Float4 attributes (location 0
// the position, location 1 the colour or the texture coordinate); one colour target of B8G8R8A8 or R8G8B8A8 (both kept as B8G8R8A8: the CPU
// sees 0xAARRGGBB either way); a D32Float depth target (kept as the tile buffer's 24-bit Z with 8 bits of stencil, never read by the CPU); the
// depth test with LessEqual (no kFeatureBlendState) and depth writes; culling and winding; viewport and scissor; textures of the colour formats
// up to 2048 x 2048 with mip levels (power-of-two sides when there is more than one), nearest or linear filters with or without mipmaps,
// repeat and clamp-to-edge. Images are laid out as the hardware samples and renders them (T or LT, section 9), so any colour image can be both.
//
// Conventions: the interface's (Vulkan's: clip-space Z 0..1, +Y down, winding as seen on screen). Nothing here computes in floating point: floats
// are read as their bit patterns and handled with emulation::softfloat, as in Vc4V3dState.
//
// Not thread-safe (ScheduledDevice serialises the calls). The interface header needs floating-point registers that the AArch64 kernel is built
// without (-mgeneral-regs-only): on AArch64 this file is empty and Vc4V3dRegistration offers no graphics_device() (integration request R2), as
// the AdrenoA2xx and VivGc units do.
#pragma once

#if !defined(__aarch64__)
#define VC4_V3D_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dControlList.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dState.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::vc4_v3d {

inline constexpr uint32_t kGdMaxDimension = kMaxTextureExtent;   // 2048: every image can be a texture (render targets could be 4096)
inline constexpr uint32_t kGdPushConstantBytes = 64;             // the matrix of the built-in vertex shaders
inline constexpr uint32_t kGdTileBytes = 64;                     // a non-MSAA tile is 64 x 64 pixels (10.3)
inline constexpr uint64_t kGdWaitUs = 10'000'000;                // what submit() waits for one job

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,       // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,           // a pass without a colour or depth image of this device, images of different sizes, a layer, level or extra target
  BadDraw,           // a draw outside a pass, without a pipeline, vertex buffer or matrix, or reading past its buffers
  StateRefused,      // a state the packets cannot hold (a viewport outside the s12.4 range, NaN, infinity)
  TextureRefused,    // an unbound unit the pipeline samples, an image that is not a sampled one or is the pass's target, a sampler state not offered
  OutOfMemory,
  SubmitRefused,     // Vc4V3dDevice::submit did not take the job
  JobFailed,         // the job hung (and was recovered) or its wait timed out
  Unsupported,       // a command whose feature the device does not offer (queries, compute, resolves, copies, instancing, ...)
};
const char* gd_failure_name(GdFailure failure);

// The built-in programs of the device: what a shader module names.
enum class GdProgram : uint8_t { Colored, Textured };

class Vc4V3dGdBuffer;
class Vc4V3dGdImage;
class Vc4V3dGdShaderModule;
class Vc4V3dGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class Vc4V3dGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class Vc4V3dGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  Vc4V3dGraphicsDevice(allocators::IAllocator& allocator, Vc4V3dDevice& device);
  ~Vc4V3dGraphicsDevice();
  Vc4V3dGraphicsDevice(const Vc4V3dGraphicsDevice&) = delete;
  Vc4V3dGraphicsDevice& operator=(const Vc4V3dGraphicsDevice&) = delete;

  // The unit's programs assembled and placed in shader buffers (validated by the device, 11.9). False: the device is not started or memory ran
  // out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images (V3D has no display engine: the SoC's HVS, the Vc4Display unit). Null: present() refuses.
  void set_display(hardware::IGraphicsProcessingUnit* display) { display_ = display; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kGdMaxDimension; }

  graphics::IBuffer* create_buffer(uint64_t size, uint32_t usage) override;
  void destroy_buffer(graphics::IBuffer* buffer) override;
  graphics::IImage* create_image(const graphics::ImageDesc& desc) override;
  void destroy_image(graphics::IImage* image) override;
  graphics::IShaderModule* create_shader_module(const graphics::ShaderModuleDesc& desc) override;
  void destroy_shader_module(graphics::IShaderModule* module) override;
  graphics::IPipeline* create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) override;
  void destroy_pipeline(graphics::IPipeline* pipeline) override;
  graphics::ICommandBuffer* create_command_buffer() override;
  void destroy_command_buffer(graphics::ICommandBuffer* commands) override;

  bool submit(graphics::ICommandBuffer* commands) override;
  uint32_t last_submit_failure() const override { return failure_line_; }
  bool present(graphics::IImage* image) override;

  // --- For the tests and the log.
  GdFailure failure() const { return failure_; }
  uint64_t jobs_submitted() const { return jobs_; }
  // The streams of the last job handed to Vc4V3dDevice::submit (kept until the next job is built).
  ConstByteView last_bin_list() const { return bcl_.bytes(); }
  ConstByteView last_shader_records() const { return records_.view(); }
  ConstByteView last_uniforms() const { return uniforms_.view(); }
  const Vc4V3dSubmit& last_submit() const { return submit_; }
  ArrayView<Vc4V3dBuffer* const> last_job_buffers() const { return job_buffers_.view(); }
  // The staging bytes of the last job (clip-space positions and varyings, then 16-bit index lists), as they were copied to the GPU.
  ConstByteView last_staging() const { return staging_.view(); }
  // The GPU buffer behind an image of this device (null for anything else), and the shader buffer of a program.
  Vc4V3dBuffer* image_buffer(const graphics::IImage* image) const;
  // The shader buffers: [0] coordinate, [1] vertex with 4 varyings, [2] vertex with 2, then the fragment shaders (fragment_shader_index()).
  static constexpr uint32_t kShaderCount = 11;
  Vc4V3dBuffer* shader_buffer(uint32_t index) const { return index < kShaderCount ? shaders_[index] : nullptr; }
  static constexpr uint32_t fragment_shader_index(GdProgram program, bool depth, bool blend) {
    return 3 + (program == GdProgram::Textured ? 4u : 0u) + (depth ? 2u : 0u) + (blend ? 1u : 0u);
  }
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct PassState;
  struct DrawSource;
  friend class Vc4V3dGdImage;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  void release_shaders();

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass);
  // Starts the streams of a job (nothing is emitted until its first draw).
  void start_job(PassState& s);
  // Runs the job built so far (nothing when it neither clears nor draws); `first` is whether it is the pass's first job (the clears).
  [[nodiscard]] bool run_job(PassState& s);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c, bool indexed);
  // The vertices of one draw into staging_ (transformed), at a 16-byte aligned offset; `vertices` gives the source vertex of each output vertex.
  [[nodiscard]] bool stage_vertices(const PassState& s, const DrawSource& source, uint64_t first, uint64_t count, bool from_indices, int64_t base,
                                    uint64_t* offset);
  // One piece: GL_SHADER_STATE, its record and uniform streams. `vertex_offset`: where the piece's vertex 0 is in staging_.
  [[nodiscard]] bool emit_record(PassState& s, uint64_t vertex_offset);
  [[nodiscard]] bool emit_draw_state(PassState& s);
  // The index of a GPU buffer in the job's list (added on first use); UINT32_MAX when memory runs out.
  uint32_t job_buffer(Vc4V3dBuffer* buffer);

  allocators::IAllocator& allocator_;
  Vc4V3dDevice& device_;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  bool ready_ = false;
  Vc4V3dBuffer* shaders_[kShaderCount] = {};
  uint32_t uniform_bytes_[kShaderCount] = {};   // what each program's uniform stream holds (the validator's uniforms_src_size)

  // The job being built (and, after it ran, the last job's streams).
  Vc4V3dControlList bcl_;
  ByteBuffer records_;
  ByteBuffer uniforms_;
  ByteBuffer staging_;
  List<Vc4V3dBuffer*> job_buffers_;
  Vc4V3dSubmit submit_;
  Vc4V3dJobBudget budget_;
  uint32_t record_count_ = 0;
  uint32_t job_draws_ = 0;

  Hive<Vc4V3dGdBuffer> buffers_;
  Hive<Vc4V3dGdImage> images_;
  Hive<Vc4V3dGdShaderModule> modules_;
  Hive<Vc4V3dGdPipeline> pipelines_;
  Hive<Vc4V3dGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::vc4_v3d

#endif  // !__aarch64__
