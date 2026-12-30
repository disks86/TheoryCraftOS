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

// The 3D device of a Gen4, G4X or Ironlake GPU (graphics::IGraphicsDevice, DriverArchitecture.md 4.3; checklist G13, document section
// 18.15) on the running IntelGen4Core and the draw assembly of section 11 (IntelGen4Draw).
//
// Memory. Every buffer, image, program image, the batch buffer and the state heap is a block of DMA memory below 4 GiB, mapped into the
// GGTT for its whole life with uncached entries (9.1), so batches are written with final addresses. The CPU sees the memory through its
// cacheable mapping: what the CPU wrote is cleaned out of its caches and the chipset write buffer flushed (section 6) before a batch runs,
// and an image the GPU drew into is invalidated before the CPU reads it.
//
// Images. B8G8R8A8 and R8G8B8A8 colour images are linear, laid out as 9.3 says for a 2D surface (mip levels for sampled images); they are
// render targets (level 0), textures and, B8G8R8A8 only, presentable. D32Float images are Y-tiled depth buffers (9.2: depth is Y only),
// drawn into and never read by the CPU: D32_FLOAT, or D32_FLOAT_S8X24_UINT (8 bytes a pixel) when the image has a stencil plane.
// Buffers carry kFetchSlack bytes after their end for the vertex fetcher.
//
// Shaders. Modules are TGSI text compiled by the EU unit's back end (compile_gen4_shader): a vertex module once, a fragment module again
// for each depth/stencil state a pipeline draws with (the Gen4 pixel kernel is compiled for it, ExecutionUnitIsa.md 11.12.9). A pipeline's
// program (the vertex and pixel kernels with the setup and clip kernels linked to them, build_program) comes from the device's program
// cache: pipelines with the same modules, depth state and provoking-vertex convention share one program image in GPU memory.
//
// Clip space is the interface's (Vulkan's): +Y down, z from 0 to w. Flat varyings take the first vertex unless the module is the GL
// translator's (ShaderModuleDesc::tgsi_gl: the last) or the pipeline asks for the last (GraphicsPipelineDesc::provoking_last).
//
// Submission. A command buffer is recorded by graphics::CommandRecorder; submit() replays it into a batch: the prologue of 11.2, then per
// draw the state the draw builder places in the state heap and the draw commands. Clears are draws of a rectangle over the target with
// the device's clear program (colour from a constant, depth from the viewport's z translation; the BLT engine cannot write Y-tiled depth,
// 11.17). The render-cache flush of 11.15 comes before a texture is sampled that an earlier pass of the batch drew into. A full batch or
// heap is run and the draw repeated in a fresh one. submit() waits for every batch (the batch buffer and heap are used again), so it
// returns when the work is done. present() copies an image into the surface set_present_surface gave, with XY_SRC_COPY_BLT.
//
// What it takes (DeviceInfo): blending with every factor but the dual-source ones and the constant colour, the depth comparisons
// (kFeatureBlendState); the address modes mirror, clamp to border and mirror once (kFeatureAddressModes); triangle, line and point
// lists (kFeatureLines: one-pixel aliased lines without the last pixel, one-pixel points; each pipeline has a program per class);
// instancing; occlusion queries; the stencil test of one state for both faces on images with a stencil plane; up to eight colour targets
// with one blend state and write mask (kFeatureMultipleTargets); vertex attributes of every graphics::VertexFormat (kFeatureVertexFormats;
// Half3 and the three-component 8- and 16-bit integers fetched one component wider) from up to eight vertex buffers; 16- and 32-bit indices; up to 16 textures with separate minification and
// magnification filters, anisotropy and any border colour (kFeature2SeparateFilters, kFeature2SamplerState); logic operations in place
// of blending (kFeature2LogicOps); flat varyings from the last vertex (kFeature3ProvokingVertexLast); B8G8R8A8 and R8G8B8A8 sRGB images
// as textures and colour targets (kFeatureSrgbFormats); R16G16B16A16 float and R32G32B32A32 float images on Ironlake (kFeatureFloatFormats)
// and R16G16B16A16 UNORM images on G4X and Ironlake (kFeatureUnorm16Formats), one level each; BC1 to BC3 textures, UNORM and sRGB,
// with levels (kFeatureCompressedFormats). Not offered (feature bits clear, the calls
// refused with Unsupported): smooth, quadrilateral or sized lines and points, two-sided stencil, multisampling, the statistics queries,
// independent blending, dual-source blending, clip and cull distances, geometry, tessellation and compute stages (see the status file
// for each cause).
//
// Not thread-safe (ScheduledDevice serialises the calls). x86-64 only, like the unit.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Blt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Core.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Draw.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_gen4 {

inline constexpr uint32_t kGdMaxDimension = kMaxSurfaceSize;   // 11.12: surface width and height
inline constexpr uint32_t kGdMax3dDimension = 2048;   // 9.3: a volume's width and height (its depth: graphics::kMaxTextureLayers)
inline constexpr uint32_t kGdPushConstantBytes = 128;          // eight vec4 rows, read by both kernels from the CURBE (11.4)
inline constexpr uint32_t kGdTextureUnits = 16;                // 11.13: sixteen samplers per pixel kernel
inline constexpr uint32_t kGdVaryings = 7;                     // 11.3: a VUE of five rows = header, NDC, position and seven slots
inline constexpr uint32_t kGdVertexBuffers = 8;
inline constexpr uint32_t kGdBatchBytes = 64 * 1024;
inline constexpr uint32_t kGdHeapBytes = 256 * 1024;
inline constexpr uint64_t kGdWaitUs = 2'000'000;               // what submit() waits for one batch before it checks for a hang
inline constexpr uint32_t kGdMaxVertexIds = 1u << 22;
inline constexpr uint32_t kGdQueryBytes = graphics::kMaxOcclusionQueries * 16;   // a start and an end snapshot for each query slot          // fetch indices a draw that reads VERTEXID may reach (16 MiB identity buffer)

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint8_t {
  None = 0,
  NotRecorded,     // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,         // a pass without an image of this device, images of different sizes, a target bound as a texture, a pass not ended
  BadDraw,         // a draw outside a pass, without a pipeline, a vertex buffer or index buffer missing, misaligned or too small
  StateRefused,    // the draw builder refused the state (the step is failed_step()), or one draw does not fit an empty batch and heap
  TextureRefused,  // a texture unit the program samples is not bound, or bound with a sampler the hardware cannot do
  OutOfMemory,
  SubmitRefused,   // the core did not take the batch
  BatchFailed,     // the batch did not complete (a hang the core recovered from, a lost device, the wait ran out)
  Unsupported,     // a command whose feature the device does not offer
  BadQuery,        // a query slot begun twice, an end without an open query, a query left open at the end
};
const char* gd_failure_name(GdFailure failure);

// Where present() copies images: a 32-bit B8G8R8A8 surface in the GGTT that the display scans out (the display side says where).
struct GdPresentSurface {
  uint32_t address = 0;   // GGTT address of the visible origin
  uint32_t pitch = 0;     // bytes
  uint32_t width = 0, height = 0;
  Tiling tiling = Tiling::Linear;   // linear or X (11.17: the blitter cannot write Y tiles)
};

// What one batch and one state heap hold (the tests use smaller ones to make draws spill into further batches).
struct GdLimits {
  uint32_t batch_bytes = kGdBatchBytes;   // 4 KiB to 1 MiB, a multiple of 4 KiB
  uint32_t heap_bytes = kGdHeapBytes;     // 16 KiB to 4 MiB, a multiple of 4 KiB
};

class IntelGen4GdBuffer;
class IntelGen4GdImage;
class IntelGen4GdShaderModule;
class IntelGen4GdPipeline;
struct IntelGen4GdProgram;
class IntelGen4GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

// A block of DMA memory mapped into the GGTT.
struct GdMemory {
  driver::DmaBuffer dma;
  uint32_t gpu = 0;   // 0: not mapped
};

class IntelGen4GraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  IntelGen4GraphicsDevice(allocators::IAllocator& allocator, IntelGen4Core& core, const GdLimits& limits = {});
  ~IntelGen4GraphicsDevice();
  IntelGen4GraphicsDevice(const IntelGen4GraphicsDevice&) = delete;
  IntelGen4GraphicsDevice& operator=(const IntelGen4GraphicsDevice&) = delete;

  // The batch buffer, the state heap, the clear program and its rectangle. NotReady when the core does not run, BadArgument for limits
  // out of range, OutOfMemory or NoSpace (GGTT) otherwise; nothing works then.
  [[nodiscard]] MemStatus initialize();
  bool ready() const { return ready_; }
  // Where present() copies images. BadArgument when the blitter cannot write the surface; nothing changed then.
  [[nodiscard]] MemStatus set_present_surface(const GdPresentSurface& surface);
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
  // The draw builder's step that refused the last draw ("" when none did).
  const char* failed_step() const { return builder_.failed_step(); }
  // Where the last draw put its state.
  const IntelGen4DrawBuilder::Placement& last_placement() const { return builder_.placement(); }
  uint64_t batches_submitted() const { return batches_; }
  uint32_t programs_cached() const;
  // The GGTT address of a resource of this device (0 for anything else).
  uint32_t gpu_address(const graphics::IBuffer* buffer) const;
  uint32_t gpu_address(const graphics::IImage* image) const;
  // The compiler's or the device's message for the last create_shader_module() or create_graphics_pipeline() that failed ("" when none).
  const char* last_message() const { return message_; }
  uint32_t batch_address() const { return batch_.gpu; }
  // The state heap's GGTT address: the surface state base of every batch (binding table entries are offsets from it).
  uint32_t heap_base() const { return heap_.base(); }

 private:
  struct PassState;
  friend class IntelGen4GdBuffer;
  friend class IntelGen4GdImage;

  [[nodiscard]] bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }

  // `bytes` of DMA memory below 4 GiB mapped into the GGTT (`out` left empty on failure).
  [[nodiscard]] MemStatus allocate(uint64_t bytes, GdMemory& out);
  void release(GdMemory& memory);

  // The program for a pipeline's modules and state, from the cache or built (and its image put into GPU memory). Null with message_.
  IntelGen4GdProgram* acquire_program(const IntelGen4GdShaderModule& vertex, const IntelGen4GdShaderModule& fragment,
                                      const intel_eu::Gen4FragmentState& state, bool first_vertex_convention, DrawClass primitive,
                                      uint32_t color_targets = 1, const ProgramRaster& raster = ProgramRaster{});
  void release_program(IntelGen4GdProgram* program);

  // The batch being written.
  void open_writer();
  [[nodiscard]] bool begin_batch();
  [[nodiscard]] bool flush_batch();
  void drop_batch();
  // One draw into the batch; a full batch or heap is run and the draw made again in a fresh one.
  [[nodiscard]] bool emit_draw(const DrawState& d);

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool clear_pass(PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool base_state(PassState& s, DrawState& d);
  // The identity buffer (dword i holds i) of at least `entries` entries, for the system-value element (VERTEXID); a growth runs the
  // open batch first, whose draws read the old one.
  [[nodiscard]] bool ensure_identity(uint32_t entries);
  // Queries (11.16): a depth-count or timestamp snapshot into the batch, the recorded begin and end, and the results after the batch ran.
  [[nodiscard]] bool snapshot(bool timestamp, uint32_t address);
  [[nodiscard]] bool begin_query(PassState& s, uint32_t slot, uint32_t kind);
  [[nodiscard]] bool end_query(PassState& s, bool by_slot, uint32_t slot);
  [[nodiscard]] bool read_queries(const PassState& s, IntelGen4GdCommands& recorder);
  bool timestamps_offered() const;
  bool float_formats_offered() const;
  bool unorm16_formats_offered() const;
  uint64_t timestamp_ns(uint64_t raw);
  [[nodiscard]] static bool index_range(const IntelGen4GdBuffer& buffer, uint64_t offset, uint32_t bytes, uint32_t first, uint32_t count, int32_t base,
                                        uint64_t* last);
  // Cleans what the CPU wrote out of its caches (every resource marked dirty) and flushes the chipset write buffer.
  void clean_cpu_writes();

  allocators::IAllocator& allocator_;
  IntelGen4Core& core_;
  Group group_;
  GenIndex gen_;
  GdLimits limits_;
  bool ready_ = false;
  GdMemory batch_;
  GdMemory heap_memory_;
  GdMemory clear_vertices_;
  GdMemory identity_;
  uint32_t identity_entries_ = 0;
  GdMemory queries_;
  bool timestamp_seen_ = false;
  uint32_t timestamp_last_ = 0;
  uint64_t timestamp_epochs_ = 0;
  GpuHeap heap_;
  IntelMemCommandWriter writer_;
  bool batch_open_ = false;
  IntelGen4DrawBuilder builder_;
  RenderFlushTracker flushes_;
  IntelGen4GdShaderModule* clear_vs_ = nullptr;
  IntelGen4GdShaderModule* clear_fs_ = nullptr;
  IntelGen4GdProgram* clear_color_ = nullptr;   // writes the colour constant, no depth
  IntelGen4GdProgram* clear_depth_ = nullptr;   // ... and depth (test ALWAYS, write)
  IntelGen4GdProgram* clear_stencil_ = nullptr;         // ... stencil alone (11.14: test ALWAYS, REPLACE), no depth test or write
  IntelGen4GdProgram* clear_depth_stencil_ = nullptr;   // ... depth and stencil
  List<uint32_t> words_;                        // the batch being written (copied into batch_ when it runs)
  uint64_t next_module_id_ = 0;
  GdPresentSurface present_;
  bool present_valid_ = false;
  Hive<IntelGen4GdBuffer> buffers_;
  Hive<IntelGen4GdImage> images_;
  Hive<IntelGen4GdShaderModule> modules_;
  Hive<IntelGen4GdPipeline> pipelines_;
  Hive<IntelGen4GdProgram> programs_;
  Hive<IntelGen4GdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t batches_ = 0;
  const char* message_ = "";
};

}  // namespace hardware::intel_gen4
