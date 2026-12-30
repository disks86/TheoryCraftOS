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

// The 3D device of a Sandy Bridge GPU (graphics::IGraphicsDevice, DriverArchitecture.md 4.3; checklist G10; docs/Hardware/Intel/
// Gen6SandyBridge.md section 11) over the render engine (IntelGen6RenderEngine.hpp) and the 3D encoders of the unit (G1 to G9).
//
// Memory. Every buffer, image, kernel, command buffer and state buffer is engine memory (IIntelGen6RenderEngine::allocate): bound at
// the same address in the GGTT and the aliasing PPGTT at the LLC level, so the CPU's writes reach the GPU and the GPU's reach the CPU
// without cache maintenance (9.4), and buffers are used in place.
//
// Batches (11.1 to 11.3). A command buffer is recorded by graphics::CommandRecorder and replayed by submit() into render batches: a
// command buffer and a state buffer per batch, the set-up of 11.2 with the bracketed STATE_BASE_ADDRESS (surface and dynamic state at
// the state buffer, instruction base 0: kernel pointers are the kernels' GPU addresses), then per draw every state item of 11.4 in its
// order (all of them, as a clear does: the state buffer is written afresh for every batch, so nothing would be saved by tracking), and
// 3DPRIMITIVE. A draw that does not fit the batch or its state buffer is assembled again in a fresh batch after the full one ran.
// submit() waits for every batch (the buffers are used again), so the work is done when it returns. A render pass's end flushes the
// render and depth caches and invalidates the texture cache, so a later pass may sample what it drew.
//
// Shaders. Modules are TGSI text compiled by the ExecutionUnitIsa back end for Gen6 (IntelGen6Shaders.hpp): vertex kernels SIMD4x2,
// pixel kernels SIMD8. A pipeline links its two modules (the SF input table from the VUE slots) and keeps a copy of both kernels in GPU
// memory (with the prefetch padding the back end names) and the per-thread scratch the kernels spill to.
//
// Clears. Colour: a rectangle draw (11.11) with the device's clear kernel, the colour from its push constant. Depth: the HiZ depth clear
// of 11.7 over the whole level (a render pass clears its whole target), the value kept with the image for 3DSTATE_CLEAR_PARAMS. A depth
// image is a Y-tiled D32_FLOAT buffer with its HiZ buffer (the unit binds the two together, 11.7), tracked by HizTracker.
//
// Clip space is the interface's (Vulkan's): +Y down, z from 0 to w (3DSTATE_CLIP API mode D3D). Flat varyings take the first vertex
// unless the pipeline asks for the last or the module is the GL translator's.
//
// What it takes (DeviceInfo): blending with every factor but the dual-source ones, the blend constant, the depth comparisons
// (kFeatureBlendState); the address modes mirror, clamp to border and mirror once (kFeatureAddressModes); triangle, line and point lists
// (kFeatureLines: one-pixel lines without the last pixel, one-pixel points); one colour target of B8G8R8A8 or R8G8B8A8; mipmapped 2D
// textures; vertex attributes of the formats the fetcher converts by itself from up to eight vertex buffers; 16- and 32-bit indices.
// Not offered (feature bits clear, the calls refused): instancing, stencil, multisampling, queries, several colour targets, user clip
// planes, geometry, tessellation and compute stages, depth textures (see the status file).
//
// Present: present() copies an image into the surface set_present_surface gave, with XY_SRC_COPY_BLT on the blitter ring (section 13.3).
// On the pre-production parts whose blitter section 16 rules out, the copy is a rectangle draw on the render ring instead (11.11): the
// image sampled texel for texel (nearest, at the pixel centres) by the device's copy kernel into the surface bound as a render target.
//
// Not thread-safe (ScheduledDevice serialises the calls). x86-64 only, like the unit.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Blit3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Blitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6RenderEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Shaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Surface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Vertex.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_gen6 {

inline constexpr uint32_t kGdMaxDimension = PipelineLimits::kMax2dSize;   // 8192 (section 1)
inline constexpr uint32_t kGdPushConstantBytes = 128;                     // eight vec4 rows, pushed to both kernels (11.4)
inline constexpr uint32_t kGdTextureUnits = 16;                           // sixteen samplers per stage (11.4)
inline constexpr uint32_t kGdVaryings = 16;                               // 3DSTATE_SF has sixteen inputs
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint32_t kGdCommandBytes = 64u << 10;
inline constexpr uint32_t kGdStateBytes = kStateBufferMaxBytes;           // 64 KiB (11.1)

// Why the last submit() or present() failed.
enum class GdFailure : uint8_t {
  None = 0,
  NotRecorded,     // not one of this device's command buffers, or its recording failed
  BadPass,         // a pass without an image of this device, images of different sizes, a target bound as a texture, a pass not ended
  BadDraw,         // a draw outside a pass, without a pipeline, a vertex or index buffer missing, misaligned or too small
  StateRefused,    // an encoder refused the state (a value against the document), or one draw does not fit an empty batch
  TextureRefused,  // a texture unit the pixel kernel samples is not bound, or bound with a sampler the hardware cannot do
  OutOfMemory,
  BatchFailed,     // the batch did not complete (a hang the engine recovered from, a wedged GPU, the engine gone)
  Unsupported,     // a command whose feature the device does not offer
};
const char* gd_failure_name(GdFailure failure);

// Where present() copies images: a 32-bit B8G8R8A8 surface in the GGTT that the display scans out.
struct GdPresentSurface {
  uint32_t address = 0;   // GGTT address of the visible origin
  uint32_t pitch = 0;     // bytes
  uint32_t width = 0, height = 0;
  BltTiling tiling = BltTiling::Linear;   // linear or X (the scanout tilings)
};

struct GdLimits {
  uint32_t command_bytes = kGdCommandBytes;   // 8 KiB to 256 KiB, a multiple of 4 KiB
  uint32_t state_bytes = kGdStateBytes;       // 8 KiB to 64 KiB, a multiple of 4 KiB
};

class IntelGen6GdBuffer;
class IntelGen6GdImage;
class IntelGen6GdShaderModule;
class IntelGen6GdPipeline;
class IntelGen6GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class IntelGen6GraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  IntelGen6GraphicsDevice(allocators::IAllocator& allocator, IIntelGen6RenderEngine& engine, const GdLimits& limits = {});
  ~IntelGen6GraphicsDevice();
  IntelGen6GraphicsDevice(const IntelGen6GraphicsDevice&) = delete;
  IntelGen6GraphicsDevice& operator=(const IntelGen6GraphicsDevice&) = delete;

  // The command and state buffers, the scratch target and the clear kernel. NotReady when the engine cannot take work, BadArgument for
  // limits out of range, OutOfMemory or NoSpace otherwise; nothing works then.
  [[nodiscard]] intel_mem::MemStatus initialize();
  bool ready() const { return ready_; }
  // BadArgument when the blitter cannot write the surface (13.3 rules) or, on parts without a usable blitter (section 16), when the
  // 3D pipeline cannot render to it (a linear pitch that is not a multiple of 64 bytes, an X-tiled one not a multiple of 512, an
  // address not 64-byte aligned (linear) or 4 KiB aligned (X)); nothing changed then.
  [[nodiscard]] intel_mem::MemStatus set_present_surface(const GdPresentSurface& surface);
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
  intel_mem::MemStatus last_status() const { return last_status_; }   // the encoder or engine status behind the last failure
  uint64_t batches_submitted() const { return batches_; }
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  // The HiZ buffer of a depth image (0 for anything else).
  uint64_t hiz_address(const graphics::IImage* image) const;
  // The GPU addresses of a pipeline's kernels (0 for anything else).
  uint64_t vertex_kernel(const graphics::IPipeline* pipeline) const;
  uint64_t pixel_kernel(const graphics::IPipeline* pipeline) const;
  uint64_t command_address() const { return commands_.gpu; }
  uint64_t state_address() const { return state_.gpu; }
  uint64_t scratch_address() const { return scratch_.gpu; }
  uint64_t clear_kernel() const { return clear_kernel_.gpu; }
  uint64_t copy_kernel() const { return copy_kernel_.gpu; }
  const char* last_message() const { return message_; }

 private:
  struct PassState;
  friend class IntelGen6GdImage;

  bool fail(GdFailure failure, intel_mem::MemStatus status = intel_mem::MemStatus::Ok, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
      last_status_ = status;
    }
    return false;
  }

  // The batch being written.
  [[nodiscard]] bool open_batch();
  [[nodiscard]] bool flush_batch();
  void drop_batch() { batch_open_ = false; }
  // One unit of work (a draw, a clear, a pass end) built by `build` into a staging writer and the state buffer, then copied into the
  // batch; when the batch or its state buffer is full, the batch runs and the unit is built again in a fresh one.
  template <typename Build>
  [[nodiscard]] bool emit_unit(Build&& build);

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool end_pass(PassState& s);
  [[nodiscard]] bool clear_color(PassState& s, const graphics::Vec4& color);
  [[nodiscard]] bool clear_depth(PassState& s, float value);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] intel_mem::MemStatus build_draw(PassState& s, intel_mem::IntelMemCommandWriter& w);
  [[nodiscard]] intel_mem::MemStatus write_pixel_bindings(PassState& s, uint32_t* binding_table, uint32_t* samplers);
  [[nodiscard]] intel_mem::MemStatus write_constants(const uint32_t* dwords, uint32_t bytes, uint32_t* offset);
  DepthBinding depth_binding(const PassState& s) const;
  // The present surface as a render-target layout (its own pitch); false when the 3D pipeline cannot render to it.
  [[nodiscard]] bool present_layout(const GdPresentSurface& surface, SurfaceLayout* out) const;
  // present() through the 3D pipeline (section 16 parts): one rectangle draw with the copy kernel, then the render-target flush.
  [[nodiscard]] bool present_3d(IntelGen6GdImage& image);

  allocators::IAllocator& allocator_;
  IIntelGen6RenderEngine& engine_;
  GdLimits limits_;
  bool ready_ = false;
  Gen6GpuBuffer commands_;   // the batch's commands
  Gen6GpuBuffer state_;      // the batch's indirect state
  Gen6GpuBuffer scratch_;    // the PIPE_CONTROL write target (8-byte aligned)
  Gen6GpuBuffer blit_;       // the present batch
  Gen6GpuBuffer clear_kernel_;
  gpu::ShaderBinary clear_binary_;
  Gen6GpuBuffer copy_kernel_;     // present on the render ring: samples texture 0 at the interpolated coordinate
  gpu::ShaderBinary copy_binary_;
  RenderBatch batch_;
  StateBuffer state_buffer_;
  UrbState urb_;
  DrawDirty dirty_;
  bool batch_open_ = false;
  List<uint32_t> staging_;   // one unit's commands before they go into the batch
  GdPresentSurface present_;
  bool present_valid_ = false;
  Hive<IntelGen6GdBuffer> buffers_;
  Hive<IntelGen6GdImage> images_;
  Hive<IntelGen6GdShaderModule> modules_;
  Hive<IntelGen6GdPipeline> pipelines_;
  Hive<IntelGen6GdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  intel_mem::MemStatus last_status_ = intel_mem::MemStatus::Ok;
  uint32_t failure_line_ = 0;
  uint64_t batches_ = 0;
  const char* message_ = "";
};

}  // namespace hardware::intel_gen6
