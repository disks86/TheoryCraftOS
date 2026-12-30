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
// The 3D device of an Xe2, Xe3 or Xe3P GPU (graphics::IGraphicsDevice, DriverArchitecture.md 4.3; checklist G6;
// docs/Hardware/Intel/Xe2Xe3.md 9.5, 9.6, 11.1 to 11.6) on the render queue (IntelXe2RenderQueue: the xe backend's memory and one
// render exec queue) and the EU shader back end (ExecutionUnitIsa.md, Xe2 and later: 64-byte registers, SIMD16 vertex kernels, SIMD16
// or SIMD32 pixel kernels).
//
// Memory. Buffers, images, kernels and the per-batch state heap are system memory mapped into the queue's VM with the write-back PAT
// index (9.5); every surface and command uses MOCS index 1 (9.6, Mesa's choice on version 20 and later). The CPU's lines are written
// back before a batch and dropped before a read.
//
// Batches. A command buffer is recorded by graphics::CommandRecorder and replayed by submit() into render batches. The start-of-context
// state of 11.2 is in every context's ring already (IntelXe2Submission emits IntelXe2ContextStart); each batch starts with a flush and
// invalidation, STATE_BASE_ADDRESS (surface, dynamic and bindless state at the batch's heap; general, indirect and instruction state at
// 0, so kernel pointers are GPU addresses), 3DSTATE_BINDING_TABLE_POOL_ALLOC over the heap (required from Xe-HPG on: binding-table
// pointers are offsets from the pool base), the push-constant split, the URB split of 11.5 for the device's VUE, the disabled stages
// and the state shared by every draw. There is no PIPELINE_SELECT (11.1). Per draw it writes the draw's surfaces, samplers, viewport,
// scissor, blend and constants into the heap and emits every packet. A draw that does not fit the batch or its heap starts the next
// batch after the full one ran; submit() waits for every batch.
//
// Shaders. Modules are TGSI text compiled by IntelEuShaderBackend for the device's generation (eu_device_traits): vertex kernels SIMD16,
// pixel kernels SIMD16 (the back end's default from Xe2); the payloads are those of ExecutionUnitIsa.md 11.12.1 and 11.12.6 as its
// metadata gives them. From Xe3 the shader states carry the kernel's register blocks (11.3, variable register threads). A kernel that
// spills is refused: from Xe-HPG scratch space is a SURFTYPE_SCRATCH surface the stage state names by surface-state offset, and the
// document does not give that surface's layout (status file, open gap).
//
// Images. Colour images (B8G8R8A8 / R8G8B8A8 UNORM) and D32 depth images are Tile4 (IntelXe2Surface's layout of 11.1). Nothing is
// compressed: on Xe2 compression is chosen by the PAT index of the pages (flat CCS), and the queue maps with the uncompressed
// write-back index (status file). Clears are a rectangle draw (RECTLIST) of the device's clear kernels: the colour from a push
// constant, the depth as the rectangle's z with the depth test ALWAYS.
//
// What it takes (DeviceInfo): the base interface: triangle lists, 32-bit float vertex attributes from one vertex buffer, 16- and 32-bit
// indices, 128 bytes of push constants, up to 16 sampled textures (nearest or linear, repeat, clamp to edge, mirror), the LEQUAL depth
// test, culling and source-over blending, one colour target. No feature bits are set. present() is refused: the display engine is
// checklist item H1, not done.
//
// Not thread-safe (ScheduledDevice serialises the calls).
#pragma once
// The interface header (IGraphicsDevice.hpp) needs floating-point registers that the AArch64 kernel is built without
// (-mgeneral-regs-only): on AArch64 this file is empty and the instance offers no graphics_device() (status file, integration request).
#if !defined(__aarch64__)
#define INTEL_XE2_3D_DEVICE 1
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Surface.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint32_t kXe2GdMaxDimension = 16384;          // RENDER_SURFACE_STATE width and height (14 bits)
inline constexpr uint32_t kXe2GdPushConstantBytes = 128;       // eight vec4 rows, pushed to both kernels (3DSTATE_CONSTANT_ALL)
inline constexpr uint32_t kXe2GdTextureUnits = 16;             // binding table entries 8 to 23, sixteen samplers
inline constexpr uint32_t kXe2GdVaryings = 16;                 // VUE slots 2 to 17
inline constexpr uint32_t kXe2GdVertexAttributes = 16;
inline constexpr uint32_t kXe2GdVueSlots = 2 + kXe2GdVaryings; // header, position, varyings
inline constexpr uint32_t kXe2GdBindingTableEntries = intel_eu::kShaderTextureBindingBase + kXe2GdTextureUnits;
inline constexpr uint64_t kXe2GdHeapBytes = 1u << 20;          // the state heap of one batch
inline constexpr uint32_t kXe2GdDrawDwords = 700;              // the most dwords one draw's packets take
inline constexpr uint64_t kXe2GdDrawHeapBytes = 8192;          // the most heap one draw's state takes
// The push-constant space (Gen12XeLP.md 11.2, the layout the URB keeps on later parts): its first 32 KiB, half to the vertex stage.
inline constexpr uint32_t kXe2GdPushKib = 32;
inline constexpr uint32_t kXe2GdVsPushKib = 16;
inline constexpr uint32_t kXe2GdUrbChunkBytes = 8192;          // URB space is handed out in 8 KiB chunks

// The fixed-function limits of 11.5 the device programs.
inline constexpr uint32_t kXe2GdVsThreads = 546;
inline constexpr uint32_t kXe2GdPsThreadsPerPsd = 64;

// Why the last submit() failed (last_submit_failure() gives the source line).
enum class Xe2GdFailure : uint8_t {
  None = 0,
  NotRecorded,     // not one of this device's command buffers, or its recording failed
  BadPass,         // a pass with images of different sizes or not of this device, a pass inside a pass, a draw outside one
  BadDraw,         // no pipeline, a vertex or index buffer missing or too small
  TextureRefused,  // a texture unit the pixel kernel samples is not bound, or bound with a sampler the device cannot express
  StateRefused,    // an encoder refused the state (a value against the document)
  Unsupported,     // a topology, command or vertex buffer slot of a feature the device does not offer
  OutOfMemory,
  BatchFailed,     // the GPU did not complete a batch (the queue's status in last_status())
};
const char* xe2_gd_failure_name(Xe2GdFailure failure);

// The memory layout of a URB split (11.5): the push-constant chunks first, then the vertex entries; the other stages get none.
struct Xe2GdUrb {
  uint32_t vs_start = 0;        // in 8 KiB chunks
  uint32_t vs_entries = 0;      // a multiple of 8, within 11.5's limits
  uint32_t vs_entry_size = 0;   // in 64-byte units, minus one (the packet's field)
};
// The split for `urb_kib` KiB of URB and an entry of `vue_slots` 16-byte slots; empty when the limits of 11.5 cannot be met.
Optional<Xe2GdUrb> xe2_gd_urb(RenderGeneration generation, uint32_t urb_kib, uint32_t vue_slots);

class IntelXe2GraphicsDevice;

class IntelXe2GdBuffer final : public graphics::IBuffer {
 public:
  IntelXe2GdBuffer(allocators::IAllocator& allocator, uint64_t size, uint32_t usage) : memory_(allocator), size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  ByteView map() override;
  // The CPU's writes are written back to memory (the GPU reads memory, not the CPU's caches).
  void unmap() override { memory_.clean(); }
  uint64_t gpu() const { return memory_.gpu; }
  uint32_t usage() const { return usage_; }

 private:
  friend class IntelXe2GraphicsDevice;
  Xe2GpuMemory memory_;
  uint64_t size_ = 0;
  uint32_t usage_ = 0;
};

class IntelXe2GdImage final : public graphics::IImage {
 public:
  IntelXe2GdImage(allocators::IAllocator& allocator, const graphics::ImageDesc& desc) : desc_(desc), memory_(allocator) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  // 0xAARRGGBB per pixel, row by row (colour images).
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;

  uint64_t gpu() const { return memory_.gpu; }
  const SurfaceLayout& layout() const { return layout_; }
  const SurfaceDesc& surface() const { return surface_; }
  const graphics::ImageDesc& desc() const { return desc_; }
  uint32_t surface_format() const { return surface_format_; }
  // The byte offset of pixel (x, y) in the Tile4 layout.
  [[nodiscard]] bool pixel_offset(uint32_t x, uint32_t y, uint64_t* out) const;

 private:
  friend class IntelXe2GraphicsDevice;
  graphics::ImageDesc desc_;
  Xe2GpuMemory memory_;
  SurfaceDesc surface_;
  SurfaceLayout layout_;
  uint32_t surface_format_ = 0;
};

class IntelXe2GdShader final : public graphics::IShaderModule {
 public:
  IntelXe2GdShader(allocators::IAllocator& allocator, graphics::ShaderStage stage) : stage_(stage), kernel_(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }
  uint64_t kernel() const { return kernel_.gpu; }
  const gpu::ShaderMetadata& metadata() const { return metadata_; }

 private:
  friend class IntelXe2GraphicsDevice;
  graphics::ShaderStage stage_;
  Xe2GpuMemory kernel_;
  gpu::ShaderMetadata metadata_;
  bool tgsi_gl = false;
};

// What a pipeline fixes for its draws, prepared once.
struct Xe2GdLinkage {
  uint32_t setup_inputs = 0;                 // 3DSTATE_SBE number of SF output attributes
  uint16_t source[32] = {};                  // per setup input: the VUE slot minus 2, or 0xFFFF for (0, 0, 0, 0)
  uint32_t flat_mask = 0;                    // constant interpolation per setup input
  uint32_t read_length = 1;                  // 3DSTATE_SBE / VS output length in pairs of VUE slots (after the header pair)
};
struct Xe2GdElement {
  uint32_t format = 0, offset = 0, components = 0;   // components 0: not fetched, (0, 0, 0, 1)
};
struct Xe2GdBlend {
  bool enable = false;       // the pipeline's alpha_blend: colour SRC_ALPHA / INV_SRC_ALPHA, alpha ONE / INV_SRC_ALPHA, both ADD
  uint8_t write_mask = 0xF;  // bit 0 red .. bit 3 alpha
};

class IntelXe2GdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return constant_bytes_; }

 private:
  friend class IntelXe2GraphicsDevice;
  const IntelXe2GdShader* vs_ = nullptr;
  const IntelXe2GdShader* ps_ = nullptr;
  uint32_t stride_ = 0;
  Xe2GdElement elements_[kXe2GdVertexAttributes + 1] = {};
  uint32_t element_count_ = 0;
  Xe2GdLinkage linkage_;
  graphics::CullMode cull_ = graphics::CullMode::Back;
  graphics::FrontFace front_ = graphics::FrontFace::CounterClockwise;
  bool depth_test_ = false, depth_write_ = false;
  Xe2GdBlend blend_;
  uint32_t texture_count_ = 0;
  uint32_t constant_bytes_ = 0;
  bool last_vertex_flat_ = false;            // the GL translator's text: flat inputs take the last vertex
};

class IntelXe2GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

struct Xe2GdConfig {
  uint32_t urb_kib = 0;         // the URB size from the hardware configuration table; 0: Mesa's offline default of 11.5
  uint8_t fragment_simd = 0;    // the pixel kernels' dispatch width: 16 or 32; 0: the back end's default (SIMD16 from Xe2)
};

class IntelXe2GraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  IntelXe2GraphicsDevice(allocators::IAllocator& allocator, IntelXe2RenderQueue& queue, const Xe2Identity& identity,
                         const Xe2GdConfig& config = {});
  ~IntelXe2GraphicsDevice();
  IntelXe2GraphicsDevice(const IntelXe2GraphicsDevice&) = delete;
  IntelXe2GraphicsDevice& operator=(const IntelXe2GraphicsDevice&) = delete;

  // The back end, the URB split, the state heap and the clear kernels. NotReady when the identity has no shader back end or the
  // queue is not ready, Invalid when the URB cannot be split, the queue's status otherwise; nothing works then.
  [[nodiscard]] Xe2RenderStatus initialize();
  bool ready() const { return ready_; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kXe2GdMaxDimension; }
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
  // Refused: the display engine is checklist item H1, which this unit does not have yet.
  bool present(graphics::IImage* image) override;
  bool buffers_in_place() const override { return true; }

  // --- for the tests and the log
  Xe2GdFailure failure() const { return failure_; }
  Xe2RenderStatus last_status() const { return last_status_; }
  const char* last_message() const { return message_; }
  uint64_t batches_submitted() const { return batches_; }
  uint64_t heap_address() const { return heap_.gpu; }
  RenderGeneration generation() const { return generation_; }
  const Xe2GdUrb& urb() const { return urb_; }
  const IntelXe2GdShader* clear_vertex_shader() const { return clear_vs_; }
  const IntelXe2GdShader* clear_fragment_shader() const { return clear_ps_; }
  uint64_t image_count() const { return images_.count(); }

 private:
  struct DrawSetup;
  struct PassState;

  bool fail(Xe2GdFailure failure, Xe2RenderStatus status = Xe2RenderStatus::Ok, uint32_t line = __builtin_LINE()) {
    if (failure_ == Xe2GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
      last_status_ = status;
    }
    return false;
  }
  IntelXe2GdShader* compile(graphics::ShaderStage stage, const char* text, bool tgsi_gl);
  [[nodiscard]] bool prepare_pipeline(const graphics::GraphicsPipelineDesc& desc, IntelXe2GdPipeline& p);

  // Batches.
  [[nodiscard]] bool open_batch();
  [[nodiscard]] bool flush_batch();
  [[nodiscard]] bool room_for_draw();
  [[nodiscard]] bool heap_alloc(uint64_t bytes, uint64_t alignment, uint64_t* offset);
  ArrayView<uint32_t> heap_dwords(uint64_t offset, uint64_t dwords);
  [[nodiscard]] bool emit_draw(const DrawSetup& draw);
  [[nodiscard]] bool emit_surfaces(const DrawSetup& draw, uint64_t* binding_table);
  [[nodiscard]] bool emit_depth_buffer(const IntelXe2GdImage* depth);
  [[nodiscard]] bool emit_pass_end();
  [[nodiscard]] bool emit_clear(const PassState& pass);
  [[nodiscard]] bool emit_shaders(const DrawSetup& draw, uint32_t ps_samplers);
  [[nodiscard]] bool emit_vertex_fetch(const DrawSetup& draw);
  [[nodiscard]] bool run_commands(const IntelXe2GdCommands& commands);
  // Writes the register-block count of `shader` into the state (Xe3 and later).
  [[nodiscard]] bool set_blocks(ArrayView<uint32_t> state, ShaderState which, const IntelXe2GdShader& shader);

  allocators::IAllocator& allocator_;
  IntelXe2RenderQueue& queue_;
  const Xe2Identity& identity_;
  Xe2GdConfig config_;
  RenderGeneration generation_ = RenderGeneration::Xe2;
  Optional<intel_eu::IntelEuShaderBackend> backend_;
  Xe2GdUrb urb_;
  bool ready_ = false;

  Hive<IntelXe2GdBuffer> buffers_;
  Hive<IntelXe2GdImage> images_;
  Hive<IntelXe2GdShader> modules_;
  Hive<IntelXe2GdPipeline> pipelines_;
  Hive<IntelXe2GdCommands> recorders_;
  IntelXe2GdShader* clear_vs_ = nullptr;
  IntelXe2GdShader* clear_ps_ = nullptr;

  // The batch being written.
  List<uint32_t> batch_;
  Xe2CommandWriter writer_{ArrayView<uint32_t>()};
  Xe2GpuMemory heap_;
  uint64_t heap_used_ = 0;
  bool batch_open_ = false;

  Xe2GdFailure failure_ = Xe2GdFailure::None;
  uint32_t failure_line_ = 0;
  Xe2RenderStatus last_status_ = Xe2RenderStatus::Ok;
  const char* message_ = "";
  uint64_t batches_ = 0;
};

}  // namespace hardware::intel_xe2

#endif  // !__aarch64__
