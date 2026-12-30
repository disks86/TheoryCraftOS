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

// The 3D device of an Xe-LP GPU (graphics::IGraphicsDevice, DriverArchitecture.md 4.3; checklist I6; docs/Hardware/Intel/Gen12XeLP.md
// section 11) on the render queue (IntelXeLpGraphicsQueue.hpp) and the EU shader back end (ExecutionUnitIsa.md, Gen12).
//
// Memory. Buffers, images, kernels and the per-batch state heap are device memory mapped into the queue's PPGTT (write-back: the LLC keeps
// the CPU and the GPU coherent; the CPU's cache lines are still written back before a batch and dropped before a read, so that a
// non-coherent path cannot show stale data).
//
// Batches (11.1, 11.5). A command buffer is recorded by graphics::CommandRecorder and replayed by submit() into render batches. Every batch
// runs in a fresh context from the default image, so it starts with the whole start-up sequence of 11.1 (emit_context_startup: pipeline
// select, L3, STATE_BASE_ADDRESS, the start-up registers, pixel hashing, sample pattern, push-constant split, the aux-table base), then
// the invalidation of 9.6 (with the aux TLB), the URB split of 11.2 for the device's fixed VUE size, and the state of the disabled stages.
// Per draw it writes all the draw state into the batch's state heap and emits every packet (nothing is tracked between draws except the
// surface heap: the binding table always sits at offset 0 of the surface-state base, so a draw whose render target or textures differ
// from the previous one gets a fresh STATE_BASE_ADDRESS; that makes the two readings of GT_MODE's binding-table format agree, see the
// status file). A draw that does not fit the batch or its heap starts the next batch after the full one ran. submit() waits for every
// batch, so the work is done when it returns.
//
// Shaders. Modules are TGSI text compiled by IntelEuShaderBackend for Gen12: vertex kernels SIMD8, pixel kernels SIMD8 (the back end's
// Gen12 default), the VUE and payload layouts as its metadata gives them (ExecutionUnitIsa.md 11.12). A pipeline links them through
// 3DSTATE_SBE / SBE_SWIZ (VS output slot to PS setup input) and owns the per-thread scratch its kernels spill to.
//
// Images. Colour images (B8G8R8A8 / R8G8B8A8 UNORM) and D32 depth images are Y-tiled. A colour attachment that ccs_allowed() accepts is
// compressed (11.4 CCS_E, or FCV_CCS_E where Wa_1607794140 applies): 64 KiB aligned, its CCS mapped through the aux table (9.4), its
// render-target surface state in mode 5. Before the CPU reads or writes such an image a full resolve runs (3DSTATE_PS render target
// resolve type FULL over the whole image, between the RHWO optimisation toggles of Wa_1508744258), so the main surface holds the pixels
// and the CCS is all zero again. Sampling a compressed image goes through the CCS (the texture's surface state carries the aux mode).
//
// Clears. A render pass clears with a rectangle draw (RECTLIST) of the device's clear kernels: the colour from a push constant, the depth
// as the rectangle's z with the depth test ALWAYS. Fast clears are not used (status file).
//
// What it takes (DeviceInfo): the base interface: triangle lists, 32-bit float vertex attributes from one vertex buffer, 16- and 32-bit
// indices, 128 bytes of push constants, up to 16 sampled textures (nearest or linear, repeat, clamp, mirror), the LEQUAL depth test, culling
// and source-over blending, one colour target. No feature bits are set (status file). present() is refused: the display unit is not
// reachable from this unit (integration request R11).
//
// Not thread-safe (ScheduledDevice serialises the calls).
#pragma once
// The interface header (IGraphicsDevice.hpp) needs floating-point registers that the AArch64 kernel is built without
// (-mgeneral-regs-only): on AArch64 this file is empty and the instance offers no graphics_device() (integration request R12 in the
// status file). Nothing here computes in floating point: floats are read as their bit patterns.
#if !defined(__aarch64__)
#define INTEL_XELP_3D_DEVICE 1
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLp3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpAuxTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGraphicsQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPipeline.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRender.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSurface.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_xelp {

inline constexpr uint32_t kGdMaxDimension = 16384;          // RENDER_SURFACE_STATE width and height
inline constexpr uint32_t kGdPushConstantBytes = 128;       // eight vec4 rows, pushed to both kernels (3DSTATE_CONSTANT_ALL)
inline constexpr uint32_t kGdTextureUnits = 16;             // binding table entries 8 to 23, sixteen samplers
inline constexpr uint32_t kGdVaryings = 16;                 // VUE slots 2 to 17
inline constexpr uint32_t kGdVertexAttributes = 16;
inline constexpr uint32_t kGdVueSlots = 2 + kGdVaryings;    // header, position, varyings
inline constexpr uint32_t kGdBindingTableEntries = 8 + kGdTextureUnits;
inline constexpr uint64_t kGdHeapBytes = 1u << 20;          // the state heap of one batch
inline constexpr uint32_t kGdDrawDwords = 900;              // the most dwords one draw's packets take
inline constexpr uint64_t kGdDrawHeapBytes = 8192;          // the most heap one draw's state takes

// Why the last submit() failed (last_submit_failure() gives the source line).
enum class GdFailure : uint8_t {
  None = 0,
  NotRecorded,     // not one of this device's command buffers, or its recording failed
  BadPass,         // a pass with images of different sizes or not of this device, a pass inside a pass, a draw outside one
  BadDraw,         // no pipeline, a vertex or index buffer missing or too small, an attribute outside its buffer
  TextureRefused,  // a texture unit the pixel kernel samples is not bound, or bound with a sampler the device cannot express
  StateRefused,    // an encoder refused the state (a value against the document)
  Unsupported,     // a topology, command or vertex buffer slot of a feature the device does not offer
  OutOfMemory,
  BatchFailed,     // the GPU did not complete a batch (the queue's status in last_status())
};
const char* gd_failure_name(GdFailure failure);

class IntelXeLpGraphicsDevice;

class IntelXeLpGdBuffer final : public graphics::IBuffer {
 public:
  IntelXeLpGdBuffer(uint64_t size, uint32_t usage) : size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.memory.view().first(size_); }
  // The CPU's writes are written back to memory (the GPU reads memory, not the CPU's caches).
  void unmap() override { memory_.memory.clean(); }
  uint64_t gpu() const { return memory_.gpu; }
  uint32_t usage() const { return usage_; }

 private:
  friend class IntelXeLpGraphicsDevice;
  XeLpGpuMemory memory_;
  uint64_t size_ = 0;
  uint32_t usage_ = 0;
};

class IntelXeLpGdImage final : public graphics::IImage {
 public:
  IntelXeLpGdImage(IntelXeLpGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  // 0xAARRGGBB per pixel, row by row (colour images; a compressed image is resolved first).
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;

  uint64_t gpu() const { return memory_.gpu; }
  uint32_t pitch() const { return pitch_; }
  bool compressed() const { return ccs_; }
  uint64_t ccs_gpu() const { return memory_.gpu + ccs_offset_; }
  bool needs_resolve() const { return needs_resolve_; }
  const graphics::ImageDesc& desc() const { return desc_; }

 private:
  friend class IntelXeLpGraphicsDevice;
  IntelXeLpGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  XeLpGpuMemory memory_;
  uint32_t pitch_ = 0, rows_ = 0;         // bytes per row, rows (tile aligned)
  uint64_t main_bytes_ = 0;               // the main surface (a whole number of 64 KiB pages when compressed)
  uint64_t ccs_offset_ = 0;
  uint32_t surface_format_ = 0;           // pkt::surface_format (colour)
  bool ccs_ = false;                      // CCS-compressed colour image, its CCS mapped in the aux table
  bool needs_resolve_ = false;            // drawn into compressed since the last resolve
};

class IntelXeLpGdShader final : public graphics::IShaderModule {
 public:
  explicit IntelXeLpGdShader(graphics::ShaderStage stage) : stage_(stage) {}
  graphics::ShaderStage stage() const override { return stage_; }
  uint64_t kernel() const { return kernel_.gpu; }
  const gpu::ShaderMetadata& metadata() const { return metadata_; }

 private:
  friend class IntelXeLpGraphicsDevice;
  graphics::ShaderStage stage_;
  XeLpGpuMemory kernel_;
  gpu::ShaderMetadata metadata_;
  bool tgsi_gl = false;
};

// What a pipeline fixes for its draws, prepared once.
struct XeLpGdLinkage {
  uint32_t setup_inputs = 0;                 // 3DSTATE_SBE number of SF output attributes
  uint16_t source[32] = {};                  // per setup input: the VUE slot minus 2, or 0xFFFF for (0, 0, 0, 0)
  uint32_t flat_mask = 0;                    // constant interpolation per setup input
  uint32_t read_length = 1;                  // 3DSTATE_SBE / VS output length in pairs of VUE slots (after the header pair)
};
struct XeLpGdElement {
  uint32_t format = 0, offset = 0, components = 0;   // components 0: not fetched, (0, 0, 0, 1)
};

class IntelXeLpGdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return constant_bytes_; }

 private:
  friend class IntelXeLpGraphicsDevice;
  const IntelXeLpGdShader* vs_ = nullptr;
  const IntelXeLpGdShader* ps_ = nullptr;
  uint32_t stride_ = 0;
  XeLpGdElement elements_[kGdVertexAttributes + 1] = {};
  uint32_t element_count_ = 0;
  XeLpGdLinkage linkage_;
  graphics::CullMode cull_ = graphics::CullMode::Back;
  graphics::FrontFace front_ = graphics::FrontFace::CounterClockwise;
  bool depth_test_ = false, depth_write_ = false;
  XeLpBlend blend_;
  uint32_t texture_count_ = 0;
  uint32_t constant_bytes_ = 0;
  bool last_vertex_flat_ = false;            // the GL translator's text: flat inputs take the last vertex
  XeLpGpuMemory scratch_;                    // per-thread scratch of the kernels that spill (both stages share it)
  uint32_t scratch_code_ = 0;                // the Per-Thread Scratch Space code: 1 KiB << code
};

class IntelXeLpGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class IntelXeLpGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  IntelXeLpGraphicsDevice(allocators::IAllocator& allocator, XeLpRenderQueue& queue);
  ~IntelXeLpGraphicsDevice();
  IntelXeLpGraphicsDevice(const IntelXeLpGraphicsDevice&) = delete;
  IntelXeLpGraphicsDevice& operator=(const IntelXeLpGraphicsDevice&) = delete;

  // The aux table, the state heap, the scratch qword and the clear kernels. NotReady when the back end does not take Gen12, the queue's
  // or the aux table's status otherwise; nothing works then.
  [[nodiscard]] intel_mem::MemStatus initialize();
  bool ready() const { return ready_; }
  // Whether colour attachments made from now on are compressed where 9.7 allows it (on by default).
  void set_compression(bool on) { compression_ = on; }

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
  // Refused: the display engine is in the display unit, which this unit cannot reach (integration request R11).
  bool present(graphics::IImage* image) override;
  bool buffers_in_place() const override { return true; }

  // --- for the tests and the log
  GdFailure failure() const { return failure_; }
  intel_mem::MemStatus last_status() const { return last_status_; }
  const char* last_message() const { return message_; }
  uint64_t batches_submitted() const { return batches_; }
  uint64_t resolves() const { return resolves_; }
  XeLpAuxTable* aux_table() const { return aux_.get(); }
  uint64_t heap_address() const { return heap_.gpu; }
  uint64_t scratch_address() const { return scratch_.gpu; }
  const IntelXeLpGdShader* clear_vertex_shader() const { return clear_vs_; }
  const IntelXeLpGdShader* clear_fragment_shader() const { return clear_ps_; }
  // Images live and compressed (for the tests' leak checks).
  uint64_t image_count() const { return images_.count(); }

 private:
  friend class IntelXeLpGdImage;
  struct DrawSetup;
  struct PassState;

  bool fail(GdFailure failure, intel_mem::MemStatus status = intel_mem::MemStatus::Ok, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
      last_status_ = status;
    }
    return false;
  }
  IntelXeLpGdShader* compile(graphics::ShaderStage stage, const char* text, bool tgsi_gl);
  [[nodiscard]] bool prepare_pipeline(const graphics::GraphicsPipelineDesc& desc, IntelXeLpGdPipeline& p);

  // Batches.
  [[nodiscard]] bool open_batch();
  [[nodiscard]] bool flush_batch();
  [[nodiscard]] bool room_for_draw();
  [[nodiscard]] bool heap_alloc(uint64_t bytes, uint64_t alignment, uint64_t* offset);
  ArrayView<uint32_t> heap_dwords(uint64_t offset, uint64_t dwords);
  [[nodiscard]] bool emit_draw(const DrawSetup& draw);
  [[nodiscard]] bool emit_surfaces(const DrawSetup& draw);
  [[nodiscard]] bool emit_depth_buffer(const IntelXeLpGdImage* depth);
  [[nodiscard]] bool emit_pass_end();
  [[nodiscard]] bool emit_clear(const PassState& pass);
  [[nodiscard]] bool emit_resolve(IntelXeLpGdImage& image);
  [[nodiscard]] bool resolve(IntelXeLpGdImage& image);
  [[nodiscard]] bool run_commands(const IntelXeLpGdCommands& commands);
  void note_written(IntelXeLpGdImage* image);

  allocators::IAllocator& allocator_;
  XeLpRenderQueue& queue_;
  intel_eu::IntelEuShaderBackend backend_;
  UniquePointer<XeLpAuxTable> aux_;
  XeLpPixelHash hash_;
  XeLpUrbLayout urb_;
  uint32_t mocs_internal_ = 0, mocs_data_ = 0;
  XeLpColorAux color_aux_ = XeLpColorAux::CcsE;
  bool ready_ = false;
  bool compression_ = true;

  Hive<IntelXeLpGdBuffer> buffers_;
  Hive<IntelXeLpGdImage> images_;
  Hive<IntelXeLpGdShader> modules_;
  Hive<IntelXeLpGdPipeline> pipelines_;
  Hive<IntelXeLpGdCommands> recorders_;
  IntelXeLpGdShader* clear_vs_ = nullptr;
  IntelXeLpGdShader* clear_ps_ = nullptr;

  // The batch being written.
  List<uint32_t> batch_;
  intel_mem::IntelMemCommandWriter writer_;
  XeLpGpuMemory heap_;
  XeLpGpuMemory scratch_;   // the qword of the end-of-pipe syncs
  uint64_t heap_used_ = 0;
  bool batch_open_ = false;
  // The surface heap of the last draw: its key (render target, depth, textures and samplers) and base.
  uint64_t surface_key_[2 + 2 * kGdTextureUnits] = {};
  bool surface_valid_ = false;
  List<IntelXeLpGdImage*> written_;   // images drawn into compressed by the batches of this submit

  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  intel_mem::MemStatus last_status_ = intel_mem::MemStatus::Ok;
  const char* message_ = "";
  uint64_t batches_ = 0, resolves_ = 0;
};

}  // namespace hardware::intel_xelp

#endif  // !__aarch64__
