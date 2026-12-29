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

// The 3D device of a Gen3 chip (graphics::IGraphicsDevice, DriverArchitecture.md 4.3) on the GEM objects of section 17 (IntelGen3Gem), the
// state emitter of 11.2 (IntelGen3StateEmitter), the fragment program compiler of 11.10 (compile_fragment), the texture layouts of 11.13 and the
// software vertex pipeline of 11.7 (Gen3 has no vertex hardware).
//
// Resources. Every buffer and image is a GEM object, pinned in the GGTT for its whole life (so a batch is written with final addresses and the
// execbuffer needs no relocation). Images are linear (no fence register is ever spent on them): B8G8R8A8 and R8G8B8A8 colour images in the 2D
// layout of 11.13 for the chip (mip levels for sampled images), D32Float depth images kept as 24-bit fixed depth with an 8-bit stencil plane
// (format 2 of 11.4). The CPU reads and writes them through the object's pages after GEM's set-domain (which waits for the GPU).
//
// Shaders. A fragment module is TGSI text compiled twice by compile_fragment: once for B8G8R8A8 targets (the hardware order) and once with the
// output swizzle of 11.10 for R8G8B8A8 targets. A vertex module is a native function (ShaderModuleDesc::vertex_function) that the device runs
// on the CPU for every vertex: its clip-space output goes through SoftwareVertexPipeline (clipping, the viewport, packing in the order of
// 11.7) and reaches the hardware as inline primitives. The fragment program's GENERIC inputs are the vertex shader's varyings (GENERIC[n] is
// varying n), its POSITION and FACE inputs are filled by the vertex pipeline.
//
// Submission. A command buffer is recorded by graphics::CommandRecorder; submit() replays it into batches of kGdBatchBytes (the reference's
// 4096-byte batches, 10.3): the state emitter sends what changed (with the flushes of 11.2), clears are the clear rectangles of 11.12, and
// draws are inline triangle, line or point lists cut at whole primitives where a batch fills up. A full batch ends with MI_BATCH_BUFFER_END
// and goes through GEM's execbuffer with every object it uses; submit() waits for each batch before it writes the next one into the same
// object, so submit() returns when the work is done. present() copies the image into the scanout surface set by set_present_surface with
// XY_SRC_COPY_BLT (10.4).
//
// What it takes (DeviceInfo): the blend state with every factor but the dual-source ones, the constant colour, the depth comparison
// (kFeatureBlendState); triangles, lines and points (kFeatureLines); the address modes mirror, clamp to border and mirror once
// (kFeatureAddressModes, the three border colours); the stencil test on a depth image with a stencil plane (limits.stencil); one colour target;
// float vertex attributes from one vertex buffer; 16-bit and 32-bit indices; images up to 2048 pixels each way (11.4: drawing coordinates and
// map sizes stop there; max_image_dimension says 2048 where the interface asks for 4096, see the status file). Not offered, as the hardware
// cannot: integer formats and integer shader operations (the fragment ALU computes in floating point only), several colour targets,
// multisampling, compute, geometry and tessellation stages, queries.
//
// Not thread-safe (ScheduledDevice serialises the calls). x86-64 only, like the unit.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Blit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gem.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Vertex.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_gen3 {

inline constexpr uint32_t kGdMaxDimension = 2048;          // 11.4 drawing coordinates, 11.8 MS3 width and height
inline constexpr uint32_t kGdPushConstantBytes = 512;      // 32 constant registers (11.10): the compiler refuses a program that needs more
inline constexpr uint32_t kGdTextureUnits = 16;            // 16 maps and samplers (11.8, 11.9)
inline constexpr uint32_t kGdVaryings = 8;                 // GENERIC inputs arrive in T0 to T7 (11.10)
inline constexpr uint32_t kGdBatchBytes = 4096;            // 10.3: the reference's batch size
inline constexpr uint32_t kGdChunkPrimitives = 32;         // primitives whose vertices are shaded together before they are clipped and packed
inline constexpr int64_t kGdWaitNs = 10'000'000'000;       // what submit() waits for one batch

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,       // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,           // a pass without a colour image of this device, images of different sizes, a target bound as a texture
  BadDraw,           // a draw outside a pass, without a pipeline or vertex buffer, reading past its buffers, constants missing
  StateRefused,      // a state the packet encoders refuse, or a batch that cannot hold one primitive after the state
  TextureRefused,    // a bound texture the sampler cannot read with the given sampler state, or an unbound unit the program samples
  OutOfMemory,
  SubmitRefused,     // GEM's execbuffer refused the batch
  BatchFailed,       // the batch did not complete (a hang, a lost device, the wait ran out)
  Unsupported,       // a command whose feature the device does not offer (queries, compute, resolves, copies, ...)
};
const char* gd_failure_name(GdFailure failure);

// Where present() copies images: a 32-bit surface in the GGTT that the display scans out (the display unit says where).
struct PresentSurface {
  uint64_t address = 0;   // GGTT address of the visible origin
  uint32_t pitch = 0;     // bytes
  uint32_t width = 0, height = 0;
  uint64_t bytes = 0;     // bound bytes from the origin on
  Tiling tiling = Tiling::None;
  bool fenced = false;    // a fence register covers it (required when tiled, 10.4)
};

// What one batch may hold (the tests use smaller batches to cut draws and states).
struct GdLimits {
  uint32_t batch_bytes = kGdBatchBytes;   // 256 to kGdBatchBytes * 16, a multiple of 8
};

class IntelGen3GdBuffer;
class IntelGen3GdImage;
class IntelGen3GdShaderModule;
class IntelGen3GdPipeline;
class IntelGen3GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class IntelGen3GraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  IntelGen3GraphicsDevice(allocators::IAllocator& allocator, IntelGen3Gem& gem, const GdLimits& limits = {});
  ~IntelGen3GraphicsDevice();
  IntelGen3GraphicsDevice(const IntelGen3GraphicsDevice&) = delete;
  IntelGen3GraphicsDevice& operator=(const IntelGen3GraphicsDevice&) = delete;

  // The batch buffer and the clear program (the batch's GEM object is made by the first batch). False: not a Gen3 chip, or memory ran
  // out; nothing works then.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() copies images. BadArgument when the blitter cannot write the surface (blit_check_surface); nothing changed then.
  [[nodiscard]] Status set_present_surface(const PresentSurface& surface);
  void clear_present_surface() { present_valid_ = false; }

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
  bool buffers_in_place() const override { return true; }

  // --- For the tests and the log.
  GdFailure failure() const { return failure_; }
  uint64_t batches_submitted() const { return batches_; }
  // The GGTT address of a resource of this device (0 for anything else).
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  // The compiler's message for the last create_shader_module() or create_graphics_pipeline() that failed ("" when none did).
  const char* last_message() const { return message_; }
  IntelGen3Gem& gem() { return gem_; }

 private:
  struct PassState;
  friend class IntelGen3GdBuffer;
  friend class IntelGen3GdImage;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  // A pinned GEM object of `bytes`; false (nothing kept) when GEM refuses.
  [[nodiscard]] bool allocate_object(uint64_t bytes, uint32_t* handle, uint64_t* address);
  void release_object(uint32_t handle);

  // The batch being written.
  void reset_batch();
  // `handle` is used by the batch (`write`: the GPU writes it).
  [[nodiscard]] bool use_object(uint32_t handle, bool write);
  // Ends the batch and runs it, waiting until it is done; nothing to do for an empty batch.
  [[nodiscard]] bool flush_batch();
  // Emits `state` into the batch; a full batch is run and the state sent again in a fresh one.
  [[nodiscard]] bool emit_state(const RenderState& state);

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool clear_pass(PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool build_state(PassState& s, RenderState* state);
  [[nodiscard]] bool fetch_vertex(PassState& s, uint32_t vertex, ClipVertex* out);
  [[nodiscard]] bool emit_primitives(PassState& s, const RenderState& state, PrimitiveType type, uint32_t unit, ArrayView<const uint32_t> words,
                                     uint32_t vertex_dwords);

  allocators::IAllocator& allocator_;
  IntelGen3Gem& gem_;
  Chip chip_;
  uint32_t batch_dwords_;
  bool ready_ = false;
  uint32_t batch_handle_ = 0;
  uint64_t batch_address_ = 0;
  List<uint32_t> batch_;                 // the words of the batch being written (batch_dwords_)
  intel_mem::IntelMemCommandWriter writer_;
  List<GemExecObject> exec_;             // the objects of the batch being written (the batch object last)
  IntelGen3StateEmitter emitter_;
  SoftwareVertexPipeline vertices_;
  FragmentProgram clear_program_;
  FragmentProgram draw_program_;         // the program of the draw being emitted, with its constants filled in
  RenderState state_;                    // the state of the draw or clear being emitted (members, not stack: 2 KiB)
  List<ClipVertex> shaded_;              // one chunk's vertices after the vertex shader
  List<uint32_t> packed_;                // one chunk's vertices after clipping, packed for the hardware
  PresentSurface present_;
  bool present_valid_ = false;
  Hive<IntelGen3GdBuffer> buffers_;
  Hive<IntelGen3GdImage> images_;
  Hive<IntelGen3GdShaderModule> modules_;
  Hive<IntelGen3GdPipeline> pipelines_;
  Hive<IntelGen3GdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t batches_ = 0;
  const char* message_ = "";
};

}  // namespace hardware::intel_gen3
