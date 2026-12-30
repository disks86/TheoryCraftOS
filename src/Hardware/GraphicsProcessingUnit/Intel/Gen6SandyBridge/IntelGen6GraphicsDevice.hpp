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
// image is a Y-tiled D32_FLOAT buffer with its HiZ buffer (the unit binds the two together, 11.7), tracked by HizTracker. Stencil: a depth
// image made with ImageDesc::stencil has a separate W-tiled R8 buffer (9.7, 9.8) bound by 3DSTATE_STENCIL_BUFFER; it is cleared by a
// rectangle with the pixel shader off and the test ALWAYS / REPLACE (W-tiled memory cannot be a render target, 11.11).
//
// Images. Colour images are X-tiled (9.7) and read and written by the CPU with the GT's bit-6 swizzle (9.6, IIntelGen6RenderEngine::
// swizzling()); present()'s blit reads them with its tiled bit. Besides 2D images with levels: 2D arrays, cubes (faces +X, -X, +Y, -Y,
// +Z, -Z as layers 0 to 5) and volumes (kFeatureTextureKinds), sampled only and of one level, each unit's image of the kind the
// fragment module declares for it (DCL SVIEW).
//
// Multisampling (kFeatureMultisample, 4x only: 9.8): colour and depth attachments of 4 samples in the interleaved layout of 11.11 (sample S
// of pixel (X, Y) at X' = ((X & ~1) << 1) | ((S & 1) << 1) | (X & 1), Y' = ((Y & ~1) << 1) | (S & 2) | (Y & 1) of a single-sampled view of
// twice the size), Y-tiled depth with HiZ and stencil interleaved alike; 3DSTATE_MULTISAMPLE with the standard positions; triangles of a
// multisample pipeline rasterised at the samples (ON_PATTERN), everything else by the pixel's centre; the kernel once per pixel; alpha
// to coverage. resolve_image combines a pixel's four samples (the average, the per-channel minimum or maximum, or sample 0:
// kFeatureResolveModes) with a rectangle draw whose kernel reads them from the single-sampled view (11.11: Sandy Bridge resolves with
// the 3D pipeline), in pieces of at most 8192 x 8192 view samples; a depth image's (kFeatureDepthResolve) from its Y-tiled memory as
// R32_FLOAT into the destination's memory after a depth resolve of the source, the stencil plane's sample 0 through its Y-tiled view,
// then a HiZ resolve of the destination.
//
// Depth textures (DeviceLimits::sampled_depth): a D32Float image with kImageSampled is sampled as R32_FLOAT (red the depth, then 0, 0, 1)
// after the depth resolve of 11.7 that HizTracker asks for, run before the first draw that samples it. Its stencil plane is not sampled.
//
// Copies (copy_image): a rectangle draw with the copy kernel per copy, the source level sampled texel for texel into the destination level
// bound as the render target (11.11: Sandy Bridge copies with the 3D pipeline), then the render-target flush and texture invalidate.
//
// Sample copies (copy_samples, kFeature2SampleCopies): every sample of a region of an image into another of its format, sample count and
// kind, with rectangle draws over the destination plane's memory bound as a single-sampled render target (11.11), whose kernel maps each
// position back to its pixel and sample, discards the positions outside the region and reads the source's memory at the same sample of
// the shifted pixel: colour through the X-tiled view of the samples, depth through its Y-tiled memory as R32_FLOAT (after depth resolves
// of both images, then a HiZ resolve of the destination: its memory was written without HiZ), a stencil plane through the Y-tiled R8 view
// of W-tiled memory of 11.11 (W-tiled memory can be neither sampled nor rendered). In pieces of at most 4096 x 4096 view elements.
//
// Clip space is the interface's (Vulkan's): +Y down, z from 0 to w (3DSTATE_CLIP API mode D3D). Flat varyings take the first vertex
// unless the pipeline asks for the last or the module is the GL translator's.
//
// What it takes (DeviceInfo): blending with every factor but the dual-source ones, the blend constant, the depth comparisons
// (kFeatureBlendState); the address modes mirror, clamp to border and mirror once (kFeatureAddressModes); triangle, line and point lists
// (kFeatureLines: one-pixel lines without the last pixel, one-pixel points); up to eight colour targets of B8G8R8A8 or R8G8B8A8 with
// independent blending; mipmapped 2D textures, 2D array, cube and 3D textures; every vertex format, instancing; 16- and 32-bit indices;
// the occlusion, statistics and timestamp queries; the stencil test (DeviceLimits::stencil, one state for both faces); sampled depth
// images; copy_image; 4x multisampled colour and depth attachments with resolve_image in every mode, of depth images too;
// copy_samples; stream output of the vertex stage (kFeatureStreamOutput).
// Stream output (11.8): Sandy Bridge has no stream-output stage; a pipeline with entries gets three driver geometry kernels
// (IntelGen6SolKernel: points, lines, triangles) that write each captured component with streamed vertex buffer messages to one buffer
// surface per entry and pass the vertices on. Every such draw starts SVBI 0 at 0 at the unwritten part of each used buffer, with the
// maximum index the records that fit in all of them, so what it writes is known when it is built: the buffers' fill counts are kept
// here, a primitive that does not fit closes every used buffer, and a render cache flush follows the draw. The position goes out with
// y negated (the interface's +Y up); rasterized_stream -1 rejects every primitive in the clipper.
// Not offered (feature bits clear, the calls refused): layered render targets and
// mipmapped layered images, user clip planes, geometry, tessellation and compute stages, depth comparisons and stencil-plane reads (see
// the status file).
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
inline constexpr uint32_t kGdVaryings = 16;
inline constexpr uint32_t kGdColorTargets = graphics::kMaxColorTargets;   // 8: binding table entries 0 to 7 (texture base 8)                               // 3DSTATE_SF has sixteen inputs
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
  BadQuery,        // a query slot begun twice, an end without an open query, a query left open at the end, a stream other than 0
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

// The memory of one plane of an image seen as a single-sampled 2D surface of `pitch` bytes a row: the colour samples (X-tiled),
// the depth samples (Y-tiled, as R32_FLOAT) or the Y-tiled R8 view of a W-tiled stencil plane (11.11).
struct GdPlaneMemory {
  TileMode tiling = TileMode::X;
  uint16_t format = 0;
  uint32_t bytes_per_element = 4;
  uint32_t pitch = 0;
  uint64_t address = 0, size = 0;   // size: a whole number of tile rows
};
// One plane of a sample copy: pixels [x, x + width) x [y, y + height) of the destination from the source's pixels at (sx, sy), every
// sample (`interleaved`: the destination is 4x, 11.11's interleave; otherwise one sample, the view is the image), each from the same
// sample of the source (sample 0 when the destination has one sample and the source four). `stencil`: both memories are the Y-tiled
// views of W-tiled stencil planes.
struct GdPlaneCopy {
  bool stencil = false, interleaved = false;
  bool source_interleaved = false;   // the source's layout (a resolve reads sample 0 of a 4x plane into a single-sampled one)
  GdPlaneMemory destination, source;
  uint32_t x = 0, y = 0, width = 0, height = 0, sx = 0, sy = 0;
};
// One rectangle draw of a plane copy: the target view (the destination memory from element (target_x, target_y), a tile corner) and
// the texture view (the source memory from (texture_x, texture_y)); the rectangle [x0, x1) x [y0, y1) of the target view.
struct GdPlanePiece {
  const GdPlaneCopy* plane = nullptr;
  SurfaceLayout target, texture;
  uint64_t target_address = 0, texture_address = 0;
  uint32_t target_x = 0, target_y = 0, texture_x = 0, texture_y = 0;
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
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
  // The stencil plane of a depth image made with ImageDesc::stencil (0 for anything else).
  uint64_t stencil_address(const graphics::IImage* image) const;
  // The GPU addresses of a pipeline's kernels (0 for anything else).
  uint64_t vertex_kernel(const graphics::IPipeline* pipeline) const;
  uint64_t pixel_kernel(const graphics::IPipeline* pipeline) const;
  uint64_t command_address() const { return commands_.gpu; }
  uint64_t state_address() const { return state_.gpu; }
  uint64_t scratch_address() const { return scratch_.gpu; }
  uint64_t clear_kernel() const { return clear_kernel_.gpu; }
  uint64_t copy_kernel() const { return copy_kernel_.gpu; }
  uint64_t resolve_kernel() const { return resolve_kernel_.gpu; }
  uint64_t sample_copy_kernel() const { return sample_copy_kernel_.gpu; }
  uint64_t stencil_copy_kernel() const { return stencil_copy_kernel_.gpu; }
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
  // The same for work the queries must not count (clears, HiZ operations, copies, resolves): while a query is open, the unit is
  // bracketed by snapshots of every counter into an exclusion record, and what it added is taken out of the results.
  template <typename Build>
  [[nodiscard]] bool emit_uncounted_unit(PassState& s, Build&& build);
  // Queries (11.10).
  [[nodiscard]] bool begin_query(PassState& s, const graphics::RecordedCommand& c);
  [[nodiscard]] bool end_query(PassState& s, const graphics::RecordedCommand& c);
  [[nodiscard]] intel_mem::MemStatus emit_query_snapshot(intel_mem::IntelMemCommandWriter& w, uint8_t kind, uint64_t base, bool end);
  [[nodiscard]] intel_mem::MemStatus emit_exclusion_snapshot(intel_mem::IntelMemCommandWriter& w, uint64_t base);
  // Reads the exclusion records of the batch that ran into excluded_.
  [[nodiscard]] bool harvest_exclusions();
  // After the last batch: every query's values into the recorder.
  [[nodiscard]] bool finish_queries(PassState& s, IntelGen6GdCommands& recorder);
  uint64_t timestamp_ns_extended(uint64_t raw);

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool end_pass(PassState& s);
  [[nodiscard]] bool clear_color(PassState& s, IntelGen6GdImage& target, const graphics::Vec4& color);
  [[nodiscard]] bool clear_depth(PassState& s, float value);
  [[nodiscard]] bool clear_stencil(PassState& s, uint8_t value);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] intel_mem::MemStatus build_draw(PassState& s, intel_mem::IntelMemCommandWriter& w);
  // The stream output of a pipeline (11.8): its entries, buffers and strides, and the driver's geometry kernels that write them.
  [[nodiscard]] bool link_stream_output(IntelGen6GdPipeline& pipeline, const gpu::ShaderMetadata& vertex);
  // bind_stream_output: buffer b's target from the command (its append offset from the buffer's filled count).
  [[nodiscard]] bool bind_stream_output(PassState& s, const graphics::RecordedCommand& c);
  // Every bound target's filled count into its buffer (set_stream_output_filled).
  void store_stream_output(PassState& s);
  [[nodiscard]] intel_mem::MemStatus write_pixel_bindings(PassState& s, uint32_t* binding_table, uint32_t* samplers);
  [[nodiscard]] intel_mem::MemStatus write_constants(const uint32_t* dwords, uint32_t bytes, uint32_t* offset);
  // The instance IDs of a draw that does not start at instance 0, as (0, first_instance + n) pairs in ids_; their GPU address.
  [[nodiscard]] bool write_instance_ids(uint32_t first_instance, uint32_t instance_count, uint64_t* address);
  DepthBinding depth_binding(const PassState& s) const;
  static DepthBinding image_depth_binding(const IntelGen6GdImage* image);
  // A depth resolve of a depth image a draw samples, when its tracker says the depth buffer is behind HiZ (11.7).
  [[nodiscard]] bool resolve_for_sampling(PassState& s, IntelGen6GdImage& image);
  // The present surface as a render-target layout (its own pitch); false when the 3D pipeline cannot render to it.
  [[nodiscard]] bool present_layout(const GdPresentSurface& surface, SurfaceLayout* out) const;
  // A rectangle of a source level copied texel for texel into a destination level by a draw with the copy kernel (11.11).
  struct Copy3d {
    const SurfaceLayout* source = nullptr;
    uint64_t source_address = 0;
    uint32_t source_level = 0, sx = 0, sy = 0, width = 0, height = 0;
    const SurfaceLayout* destination = nullptr;
    uint64_t destination_address = 0;
    uint32_t destination_level = 0, dx = 0, dy = 0;
  };
  [[nodiscard]] intel_mem::MemStatus build_copy_3d(intel_mem::IntelMemCommandWriter& w, const Copy3d& copy);
  // ICommandBuffer::copy_image (RecordedCommandType::CopyImage).
  [[nodiscard]] bool copy_image(PassState& s, const graphics::RecordedCommand& c);
  // One piece of a resolve (11.11): the pixels of the destination (a single-sampled target: a colour image, or the R32_FLOAT view of
  // a depth image's memory) that `view_x` .. + `view_width`, `view_y` .. + `view_height` of the source plane's single-sampled view of
  // its interleaved samples hold, each the combination of its four samples that `weights` gives (average, min, max, sample 0).
  struct Resolve3d {
    GdPlaneMemory source;
    const SurfaceLayout* destination = nullptr;
    uint64_t destination_address = 0;
    uint32_t view_x = 0, view_y = 0, view_width = 0, view_height = 0;
    float weights[4] = {1.0f, 0.0f, 0.0f, 0.0f};
  };
  [[nodiscard]] intel_mem::MemStatus build_resolve_3d(intel_mem::IntelMemCommandWriter& w, const Resolve3d& piece);
  // ICommandBuffer::resolve_image (RecordedCommandType::Resolve).
  [[nodiscard]] bool resolve_image(PassState& s, const graphics::RecordedCommand& c);
  // ICommandBuffer::copy_samples (RecordedCommandType::CopySamples).
  [[nodiscard]] bool copy_samples(PassState& s, const graphics::RecordedCommand& c);
  // Before and after the copies and resolves of planes: the caches `flags` names flushed (with a CS stall, after the preamble), then
  // the texture cache invalidated, as one uncounted unit.
  [[nodiscard]] bool flush_for_planes(PassState& s, uint32_t flags);
  // The HiZ resolve of a depth image whose memory was written without HiZ (11.7), and its tracker marked.
  [[nodiscard]] bool rebuild_hiz(PassState& s, IntelGen6GdImage& image);
  // One plane of a sample copy in pieces (GdPlaneCopy), each its own unit of work; one piece's draw (GdPlanePiece).
  [[nodiscard]] bool copy_plane(PassState& s, const GdPlaneCopy& plane);
  [[nodiscard]] intel_mem::MemStatus build_plane_piece(intel_mem::IntelMemCommandWriter& w, const GdPlanePiece& piece);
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
  Gen6GpuBuffer ids_;        // instance IDs (write_instance_ids), allocated on first use
  uint64_t ids_used_ = 0;    // bytes of ids_ the draws of the running submit took
  Gen6GpuBuffer queries_;    // the counter snapshots of the queries and the exclusion records, allocated on first use
  List<uint64_t> excluded_;  // per exclusion record harvested, the running totals it brings each counter to (kQueryValues each)
  uint32_t exclusions_pending_ = 0;   // exclusion records in batches that have not run
  uint64_t timestamp_epoch_ = 0, timestamp_last_ = 0;   // the 36-bit timestamp extended (it wraps every 92 minutes)
  Gen6GpuBuffer clear_kernel_;
  gpu::ShaderBinary clear_binary_;
  Gen6GpuBuffer copy_kernel_;     // present on the render ring: samples texture 0 at the interpolated coordinate
  gpu::ShaderBinary copy_binary_;
  Gen6GpuBuffer resolve_kernel_;  // resolve_image: the average of a pixel's four samples in the interleaved view
  gpu::ShaderBinary resolve_binary_;
  Gen6GpuBuffer sample_copy_kernel_;   // copy_samples of colour and depth planes: the sample of the shifted pixel, positions outside killed
  gpu::ShaderBinary sample_copy_binary_;
  Gen6GpuBuffer stencil_copy_kernel_;  // copy_samples of stencil planes: the same through the Y-tiled views of W-tiled memory
  gpu::ShaderBinary stencil_copy_binary_;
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
