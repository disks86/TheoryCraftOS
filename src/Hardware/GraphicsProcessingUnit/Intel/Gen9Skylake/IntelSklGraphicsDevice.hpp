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

// The 3D device of a Gen9 GPU (graphics::IGraphicsDevice; docs/Hardware/DriverArchitecture.md 4.3 and 4.4; docs/Hardware/Intel/
// Gen9Skylake.md 7.3, 10.5, 11.1 to 11.6 and the Gen8/Gen7 pipeline facts section 11 refers to), status file J11:
//
//   - Memory: every buffer, image, the job memory, the instruction heap and the scratch space are IntelSklClientBuffers: bound in the
//     GGTT and mapped at the same address in the GT's kernel address space, where the client contexts' batches run. The CPU reads and
//     writes them in place (buffers_in_place()).
//   - Shader modules are TGSI programs compiled by the ExecutionUnitIsa unit's back end (IntelSklInstance::shader_backend(): SIMD8 vertex
//     and fragment kernels) into the instruction heap, 64-byte aligned, the back end's prefetch padding after each kernel.
//   - A render pass is one batch in the job memory (surface state: binding tables and RENDER_SURFACE_STATEs; dynamic state: viewports,
//     blend, colour calculator, samplers and border colours, push constants, the clear's vertices; the commands). It opens with the 11.4
//     render context setup (J4: PIPELINE_SELECT, L3, STATE_BASE_ADDRESS, the absolute constant addresses, the push-constant split), the VF
//     and texture invalidations, the target and depth packets; the targets are cleared with a draw (one triangle over them, the colour
//     from CONST[0], the depth written with the test Always); the recorded draws follow with their whole state each (the URB of J1 when
//     the VUE size changes, the stages, setup, rasteriser, blend, depth, push constants committed by the binding table pointers of 11.6,
//     the VF cache tracker of 11.6, the vertex fetch and 3DPRIMITIVE); it ends with the render target, depth and DC flushes. The batch
//     runs on RCS0 through an IntelSklClientContext of the device's own (made from the golden image) and is waited for.
//   - copy_image runs on BCS0 (J10: XY_FAST_COPY_BLT between linear images of one format) through a second client context.
//   - present() copies a B8G8R8A8 / R8G8B8A8 image to the display (IGraphicsProcessingUnit::blit, then present()).
//
// What it takes (info()): triangle, line and point lists, indexed (16- and 32-bit) or not, instanced (per-instance attributes with any
// step rate, 0 included); up to eight colour targets of B8G8R8A8Unorm or R8G8B8A8Unorm (linear) and a D32Float depth target (Y-tiled,
// without stencil, not read back); the depth test with every compare function and depth write, culling and winding, depth clip or
// clamp, scissors, the whole blend state per target with the constant colour (not dual-source); every vertex format of the interface
// from eight vertex buffers; sixteen 2D textures of the colour formats (one level), nearest or linear filters, every address mode and
// border colour; push constants up to 1024 bytes (CONST[0..63]); sixteen varyings.
//
// Not offered (feature bits clear, the calls refused): compute (the EU back end compiles no compute stage, status file R6), geometry and
// tessellation shaders, stream output, queries, multisampling, stencil, mip levels, layered and float targets, resolves.
//
// Thread-safety: the caller serialises the calls (contract 4.3). suspend() and resume() may come from the power path at any time; they
// take the device lock that submit() and present() hold, so a submit in progress finishes first and later ones are refused until resume.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklClient.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklL3Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklSurface.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_skl {

inline constexpr uint32_t kGdMaxDimension = 16384;               // RENDER_SURFACE_STATE width and height (11.2)
inline constexpr uint32_t kGdColourTargets = 8;                  // binding table entries 0 to 7 (EU back end)
inline constexpr uint32_t kGdTextureUnits = 16;                  // SAMP[0..15]: binding table entries 8 to 23
inline constexpr uint32_t kGdVertexAttributes = 16;              // IN[0..15]
inline constexpr uint32_t kGdVaryings = 16;                      // 3DSTATE_SBE_SWIZ's 16 attributes
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint32_t kGdPushConstantBytes = 1024;           // CONST[0..63]
inline constexpr uint32_t kGdMaxElements = 33;                   // 3DSTATE_VERTEX_ELEMENTS (34 with the SGV element, Gen8 11.5)
// The job memory: surface state (binding table pointers reach 64 KiB), dynamic state, the commands.
inline constexpr uint64_t kGdSurfaceBytes = 64 * 1024;
inline constexpr uint64_t kGdDynamicBytes = uint64_t{1} << 20;
inline constexpr uint64_t kGdBatchBytes = uint64_t{1} << 20;
inline constexpr uint64_t kGdDynamicOffset = kGdSurfaceBytes;
inline constexpr uint64_t kGdBatchOffset = kGdDynamicOffset + kGdDynamicBytes;
inline constexpr uint64_t kGdJobBytes = kGdBatchOffset + kGdBatchBytes;
inline constexpr uint64_t kGdCodeBytes = uint64_t{2} << 20;      // the instruction heap
inline constexpr uint64_t kGdWaitUs = 2'000'000;                 // what submit() waits for one batch

// Why the last call failed (failure()); last_submit_failure() gives the source line that gave up.
enum class SklGdFailure : uint32_t {
  None = 0,
  NotReady,         // the GT does not run, the device is suspended, or initialize() did not succeed
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without an image of this device, images of different sizes, a target that is not an attachment
  BadDraw,          // a draw outside a pass or without a pipeline, a vertex buffer the pipeline reads is missing, indices past the buffer
  StateRefused,     // an encoder refused a value (a field it does not fit)
  TextureRefused,   // a unit the pipeline samples is unbound, or its image is not a sampled colour image
  ShaderRefused,    // the EU back end did not compile a program (last_shader_message() says why)
  TooLarge,         // the pass does not fit the job memory, or the code does not fit the instruction heap
  OutOfMemory,
  SubmitRefused,    // the client context did not take the batch
  JobFailed,        // the batch did not complete (the engine was reset, or the wait timed out)
  Unsupported,      // a command or value whose feature the device does not offer
  NoDisplay,        // present() without a display, or of an image that cannot be shown
};
const char* skl_gd_failure_name(SklGdFailure failure);

// The VERTEX_ELEMENT_STATE source format of an interface vertex format and the components it supplies (the missing ones are 0 and the
// fourth 1, an integer 1 for the integer formats). Looked up by name in the Formats companion table (IntelSklFormats.hpp) and checked for
// its vertex-buffer capability. False for a format the VF cannot read.
struct SklVertexFormat {
  uint32_t format = 0;
  uint32_t components = 0;   // 1 .. 4 taken from memory
  bool integer = false;
};
[[nodiscard]] bool skl_vertex_format(graphics::VertexFormat format, SklVertexFormat* out);

class IntelSklGraphicsDevice;

class SklGdBuffer final : public graphics::IBuffer {
 public:
  SklGdBuffer(uint64_t size, uint32_t usage) : size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  bool read_back() override {
    memory_.invalidate();
    return true;
  }
  uint64_t address() const { return memory_.address(); }
  uint32_t usage() const { return usage_; }
  IntelSklClientBuffer& memory() { return memory_; }

 private:
  IntelSklClientBuffer memory_;
  uint64_t size_;
  uint32_t usage_;
};

class SklGdImage final : public graphics::IImage {
 public:
  SklGdImage(const IntelSklGraphicsDevice& owner, const graphics::ImageDesc& desc) : owner_(owner), desc_(desc) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;
  bool write_rect(const graphics::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override;
  bool copies_from(const graphics::IImage& source) const override;

  bool depth() const { return desc_.format == graphics::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  uint64_t address() const { return memory_.address(); }
  uint32_t pitch() const { return layout_.row_pitch; }
  uint32_t surface_format() const { return surface_format_; }
  const SurfaceLayout& layout() const { return layout_; }
  IntelSklClientBuffer& memory() { return memory_; }
  void set_layout(const SurfaceLayout& layout, uint32_t surface_format) {
    layout_ = layout;
    surface_format_ = surface_format;
  }

 private:
  const IntelSklGraphicsDevice& owner_;
  graphics::ImageDesc desc_;
  SurfaceLayout layout_;
  uint32_t surface_format_ = 0;
  IntelSklClientBuffer memory_;
};

// A compiled program: where its kernel is in the instruction heap and what the back end says about it.
struct SklGdProgram {
  gpu::ShaderMetadata metadata;
  uint64_t code_offset = 0;
  uint32_t code_bytes = 0;
  uint32_t colour_targets = 1;
};

class SklGdShaderModule final : public graphics::IShaderModule {
 public:
  SklGdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage) : text(allocator), stage_(stage) {}
  graphics::ShaderStage stage() const override { return stage_; }
  ByteBuffer text;   // the TGSI text, kept to compile the fragment program again for another target count
  SklGdProgram program;

 private:
  graphics::ShaderStage stage_;
};

struct SklGdElement {
  bool valid = false;
  uint32_t buffer = 0;        // VERTEX_BUFFER_STATE index
  uint32_t format = 0;
  uint32_t offset = 0;
  uint32_t components[4] = {};
  bool per_instance = false;
  uint32_t step_rate = 1;
};
struct SklGdSbeInput {
  int32_t vue_slot = -1;      // -1: no vertex output feeds it (0, 0, 0, 0)
  bool flat = false;
};
struct SklGdBlendTarget {
  bool enable = false;
  uint32_t src_color = 1, dst_color = 0x11, src_alpha = 1, dst_alpha = 0x11;   // 3D_Color_Buffer_Blend_Factor
  uint32_t color_op = 0, alpha_op = 0;                                         // 3D_Color_Buffer_Blend_Function
  uint8_t write_mask = 0xF;
};
inline constexpr uint32_t kSklGdNoSgv = 0xFFFFFFFFu;
// Vertex buffer indices of the attributes with a per-instance step rate of 0: pitch 0, from the draw's first instance.
inline constexpr uint32_t kSklGdFixedBufferBase = 16;

class SklGdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return constant_bytes_; }

  SklGdProgram vs, fs;
  SklGdElement elements[kGdMaxElements + 1];
  uint32_t element_count = 0;
  uint32_t sgv_element = kSklGdNoSgv;
  uint32_t vertex_id_component = 0, instance_id_component = 0;
  bool vertex_id = false, instance_id = false;
  uint32_t slot_stride[kGdVertexBuffers] = {};
  uint32_t slots_used = 0;          // bit n: vertex buffer slot n is read with its stride
  uint32_t fixed_slots = 0;         // bit n: slot n is also read through kSklGdFixedBufferBase + n (step rate 0)
  uint32_t vue_slots = 0;
  SklGdSbeInput sbe[kGdVaryings];
  uint32_t sbe_count = 0;
  uint32_t cull = 0;                // 3DSTATE_RASTER cull mode
  bool front_ccw = true;
  bool depth_clip = true;
  bool depth_test = false, depth_write = false;
  uint32_t depth_compare = 0;
  SklGdBlendTarget blend[kGdColourTargets];
  bool independent_alpha = false;
  float blend_constant[4] = {};
  uint32_t texture_count = 0;
  uint32_t scratch_bytes = 0;       // per thread, a power of two from 1 KiB; 0: none
  uint32_t constant_bytes_ = 0;
};

// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class SklGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class IntelSklGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `gt` is the started GT and `backend` the EU compiler of this device (IntelSklInstance::shader_backend()); both outlive the device.
  IntelSklGraphicsDevice(allocators::IAllocator& allocator, IntelSklGt& gt, const gpu::IShaderBackend& backend);
  ~IntelSklGraphicsDevice();
  IntelSklGraphicsDevice(const IntelSklGraphicsDevice&) = delete;
  IntelSklGraphicsDevice& operator=(const IntelSklGraphicsDevice&) = delete;

  // The job memory and the instruction heap; the render and blitter contexts; the clear programs compiled. False: the GT is not
  // running, memory ran out, a context could not be made or the back end did not compile the clear programs; nothing stays then and
  // every call fails.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Everything back while the GT is still there (the instance calls it before the GT stops); every call fails afterwards. The objects
  // the caller still holds must not be used again.
  void shutdown();
  // Submits and presents are refused while suspended; one in progress finishes first.
  void suspend();
  void resume();
  bool suspended() const { return __atomic_load_n(&suspended_, __ATOMIC_ACQUIRE); }

  // Where present() shows images: `source(context)` is asked at each present() (null: no display now). The instance passes its display().
  using DisplaySource = IGraphicsProcessingUnit* (*)(void* context);
  void set_display_source(DisplaySource source, void* context) {
    display_source_ = source;
    display_context_ = context;
  }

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

  // Diagnostics for the tests and the log.
  SklGdFailure failure() const { return failure_; }
  const char* last_shader_message() const { return shader_message_; }
  bool owns_image(const graphics::IImage* image) const;
  uint64_t job_address() const { return job_.address(); }
  uint64_t code_address() const { return code_.address(); }
  uint64_t scratch_address() const { return scratch_ ? scratch_->address() : 0; }
  uint64_t code_offset(const graphics::IShaderModule* module) const;
  uint32_t batches() const { return batches_; }
  uint32_t blits() const { return blits_; }
  uint32_t last_draws() const { return last_draws_; }
  uint32_t last_batch_dwords() const { return last_batch_dwords_; }
  const IntelSklClientContext* render_context() const { return render_.get(); }
  const IntelSklClientContext* blit_context() const { return blit_.get(); }

 private:
  struct DrawState;
  struct Job;

  [[nodiscard]] bool fail(SklGdFailure failure, uint32_t line = __builtin_LINE());
  void begin_call() {
    failure_ = SklGdFailure::None;
    failure_line_ = 0;
  }
  bool usable() const { return ready_ && !suspended() && gt_.accepting(); }
  [[nodiscard]] bool compile_into(SklGdShaderModule& module, graphics::ShaderStage stage, ConstByteView text, uint32_t colour_targets);
  [[nodiscard]] bool ensure_scratch(uint32_t per_thread_bytes);
  [[nodiscard]] SklGdShaderModule* clear_fragment(uint32_t targets);
  void release_memory();

  [[nodiscard]] bool dynamic_alloc(Job& job, uint64_t bytes, uint64_t align, ArrayView<uint32_t>* view, uint32_t* offset);
  [[nodiscard]] bool surface_alloc(Job& job, uint64_t bytes, uint64_t align, ArrayView<uint32_t>* view, uint32_t* offset);
  [[nodiscard]] bool begin_job(Job& job, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool clear_targets(Job& job, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool write_draw(Job& job, const DrawState& s, const SklGdPipeline& p, const graphics::RecordedCommand* draw);
  [[nodiscard]] bool write_stages(Job& job, const SklGdPipeline& p);
  [[nodiscard]] bool write_textures(Job& job, const DrawState& s, const SklGdPipeline& p, uint32_t* table_offset, uint32_t* sampler_offset);
  [[nodiscard]] bool end_job(Job& job);
  [[nodiscard]] bool run_batch(IntelSklClientContext& context, uint64_t dwords);
  [[nodiscard]] bool copy_image(const graphics::RecordedCommand& c);
  [[nodiscard]] bool submit_locked(graphics::ICommandBuffer* commands);

  allocators::IAllocator& allocator_;
  IntelSklGt& gt_;
  const gpu::IShaderBackend& backend_;
  IntelSklLimits limits_;
  intel_mem::IntelMemCommands commands_;
  Hive<SklGdBuffer> buffers_;
  Hive<SklGdImage> images_;
  Hive<SklGdShaderModule> modules_;
  Hive<SklGdPipeline> pipelines_;
  Hive<SklGdCommands> recorders_;
  IntelSklClientBuffer job_, code_;
  UniquePointer<IntelSklClientBuffer> scratch_;   // made by the first pipeline whose kernels spill, grown by later ones
  UniquePointer<IntelSklClientContext> render_, blit_;
  SklGdShaderModule* clear_vs_ = nullptr;
  SklGdShaderModule* clear_fs_[kGdColourTargets] = {};
  uint64_t code_used_ = 0;
  uint32_t scratch_per_thread_ = 0;
  bool ready_ = false;
  bool suspended_ = false;
  bool vertex_formats_ = false;     // every interface vertex format has a VF format (kFeatureVertexFormats)
  kernel::Mutex lock_;              // held by submit() and present(); suspend() takes it
  DisplaySource display_source_ = nullptr;
  void* display_context_ = nullptr;
  SklGdFailure failure_ = SklGdFailure::None;
  uint32_t failure_line_ = 0;
  const char* shader_message_ = "";
  uint32_t batches_ = 0, blits_ = 0, last_draws_ = 0;
  uint64_t last_batch_dwords_ = 0;
};

}  // namespace hardware::intel_skl
