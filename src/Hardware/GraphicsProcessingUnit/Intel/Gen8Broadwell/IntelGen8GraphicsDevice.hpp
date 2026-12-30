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

// The 3D device of Broadwell and Cherryview (graphics::IGraphicsDevice; docs/Hardware/DriverArchitecture.md 4.3, 4.4;
// docs/Hardware/Intel/Gen8Broadwell.md 9, 10, 11, 16.3), checklist G7:
//
//   - Memory: every buffer, image, the kernel heap, the frame memory and the scratch space are Gen8GgttBuffers (DMA memory bound into
//     the GGTT, cached, 9.2). The frame's batch runs as a privileged GGTT batch (9.1: every address in it is a GGTT address), so the
//     device needs no address space of its own. The CPU reads and writes buffers in place (buffers_in_place()).
//   - Shader modules are TGSI programs compiled by the ExecutionUnitIsa unit's back end for the device's generation (SIMD8 vertex and
//     SIMD8 fragment kernels; Cherryview's traits for Cherryview) into the kernel heap (the instruction base), 64-byte aligned with the
//     back end's prefetch padding behind each.
//   - A render pass is one frame (IntelGen8FrameEncoder): the render-context sequence of 11.2, the pass's clears as a first draw of the
//     device's clear kernels (a rectangle over the pass with the clear colour in every target and the clear depth written with the test
//     ALWAYS), the recorded draws with their whole state, the end-of-pipe sync of 11.4 rule 10. It is submitted on the device's own
//     render context through IntelGen8Gt::submit and waited for (the request framing of 10.8 invalidates the caches before it, so a
//     pass reads what the one before it drew). A pass whose wait fails (a hang the GT resets, a timeout) fails the submit; its context
//     is destroyed (the GT drains or resets the engine first) and made again at the next submit, so no request is left that reads the
//     frame memory.
//   - present() copies a colour image to the display (IGraphicsProcessingUnit::blit, then present()).
//
// What it takes (info()): triangle lists, drawn or indexed (16- and 32-bit indices, the base vertex), instanced (per-instance
// attributes with any step rate, 0 included: kFeatureInstancing); up to eight colour targets (kFeatureMultipleTargets) of
// B8G8R8A8Unorm, R8G8B8A8Unorm and their sRGB forms (kFeatureSrgbFormats), linear, and an optional D32Float depth target (Y-tiled,
// without stencil); the depth test with every comparison, depth write, culling and winding, the depth clip, the provoking vertex,
// scissors, viewports; blending with every factor but the dual-source ones, every operation, write masks, the blend constant
// (kFeatureBlendState, blend_constant) and per target (kFeatureIndependentBlend); vertex attributes of the Float, 32-bit integer and
// Unorm8x4 formats from up to seven vertex buffers, up to 16 vertex inputs (the VertexID / InstanceID element included); 16 textures
// of the colour formats (one level) with nearest or linear filters, the LOD bias and clamps, every address mode with the border
// colours (kFeatureAddressModes); push constants of 2 KiB (CONST[0..127]) for both stages; 16 varyings; kernels that spill (scratch).
//
// Not offered (feature bits clear, the calls refused): line and point topologies, mipmaps, other texture kinds, float, integer and
// compressed formats, multisampling, stencil, queries, compute, geometry and tessellation shaders, stream output, storage buffers and
// images, image copies and resolves, dual-source blending and logic operations.
//
// Thread-safety: the caller serialises the calls (contract 4.3); suspend(), resume() and shutdown() come from the instance and take the
// device lock that submit() and present() hold.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Frame.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GraphicsPart.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Objects.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen8 {

inline constexpr uint32_t kGdMaxDimension = 16384;                 // RENDER_SURFACE_STATE Width / Height (14 bits)
inline constexpr uint32_t kGdVertexInputs = kFrameMaxElements;     // 3DSTATE_VERTEX_ELEMENTS (the SGV element counted)
inline constexpr uint32_t kGdVertexBuffers = kFrameMaxVertexBuffers - 1u;   // the last slot is the null buffer of SGV-only kernels
inline constexpr uint32_t kGdVaryings = kFrameMaxSetupInputs;
inline constexpr uint32_t kGdTextureUnits = kFrameMaxTextures;
inline constexpr uint32_t kGdColorTargets = kFrameMaxColorTargets;
inline constexpr uint32_t kGdPushConstantBytes = 2048;             // 64 pushed registers (3DSTATE_CONSTANT_xS buffer 0)
inline constexpr uint64_t kGdHeapBytes = 2u << 20;                 // the kernel heap
inline constexpr uint64_t kGdMaxBufferBytes = 1ull << 30;
inline constexpr uint64_t kGdMaxScratchBytes = 64ull << 20;        // per stage
inline constexpr uint64_t kGdWaitUs = 2'000'000;                   // what submit() waits for one pass
inline constexpr uint32_t kGdKernelAlignment = 64;

// Why the last call failed (failure()); last_submit_failure() gives the source line that gave up.
enum class Gen8GdFailure : uint8_t {
  None = 0,
  NotReady,         // the GT does not run, the device is suspended, or initialize() did not succeed
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without an image of this device, targets of different sizes, a depth image smaller than the pass
  BadDraw,          // a draw outside a pass or without a pipeline, a vertex or index buffer missing or too small, a bad viewport
  StateRefused,     // the frame encoder refused a value (a field it does not fit, the frame memory full)
  TextureRefused,   // a unit the pipeline samples is unbound, or its image is not a sampled colour image
  ShaderRefused,    // the EU back end did not compile a program (last_shader_message() says why), or the stages do not link
  TooLarge,         // the code does not fit the kernel heap, a buffer or image is too large, the scratch space would be too large
  OutOfMemory,
  SubmitRefused,    // the GT did not take the frame
  JobFailed,        // the frame did not complete (the engine was reset, or the wait timed out)
  Unsupported,      // a command or value whose feature the device does not offer
  NoDisplay,        // present() without a display, or of an image that cannot be shown
};
const char* gen8_gd_failure_name(Gen8GdFailure failure);

class IntelGen8GraphicsDevice;

class Gen8GdBuffer final : public graphics::IBuffer {
 public:
  Gen8GdBuffer(uint64_t size, uint32_t usage) : size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  bool read_back() override {
    memory_.invalidate();
    return true;
  }
  uint64_t address() const { return memory_.ggtt(); }
  uint32_t usage() const { return usage_; }

 private:
  friend class IntelGen8GraphicsDevice;
  Gen8GgttBuffer memory_;
  uint64_t size_;
  uint32_t usage_;
};

class Gen8GdImage final : public graphics::IImage {
 public:
  explicit Gen8GdImage(const graphics::ImageDesc& desc) : desc_(desc) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;
  bool write_rect(const graphics::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override;

  bool depth() const { return desc_.format == graphics::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  uint64_t address() const { return memory_.ggtt(); }
  uint32_t pitch() const { return pitch_; }
  uint32_t surface_format() const { return surface_format_; }
  uint32_t tile_mode() const { return tile_mode_; }
  ConstByteView memory() const { return memory_.view(); }
  // What the GPU wrote, for the CPU (read_pixels does it itself).
  void invalidate() const { memory_.invalidate(); }

 private:
  friend class IntelGen8GraphicsDevice;
  // Bytes 0 to 3 of a pixel in memory against 0xAARRGGBB: the R8G8B8A8 forms keep red first.
  bool red_first() const { return desc_.format == graphics::Format::R8G8B8A8Unorm || desc_.format == graphics::Format::R8G8B8A8Srgb; }
  graphics::ImageDesc desc_;
  Gen8GgttBuffer memory_;
  uint32_t pitch_ = 0;
  uint32_t surface_format_ = 0;
  uint32_t tile_mode_ = 0;
};

class Gen8GdShaderModule final : public graphics::IShaderModule {
 public:
  explicit Gen8GdShaderModule(graphics::ShaderStage stage) : stage_(stage) {}
  graphics::ShaderStage stage() const override { return stage_; }
  const gpu::ShaderMetadata& metadata() const { return metadata_; }
  uint64_t kernel() const { return kernel_; }   // instruction-base offset
  bool gl() const { return gl_; }
  StringView text() const { return text_ ? text_->view() : StringView(); }

 private:
  friend class IntelGen8GraphicsDevice;
  UniquePointer<String> text_;   // the TGSI text (modules made by create_shader_module)
  graphics::ShaderStage stage_;
  gpu::ShaderMetadata metadata_;
  uint64_t kernel_ = 0;
  uint32_t users_ = 0;       // pipelines that run this module's kernel
  bool placed_ = false;
  bool gl_ = false;
  bool destroyed_ = false;   // destroy_shader_module was called while pipelines still use it: freed with the last of them
};

// One vertex element of a pipeline: where the kernel's element `e` comes from.
struct Gen8GdElement {
  uint32_t slot = 0;          // vertex buffer slot (VertexAttribute::slot)
  Gen8FrameElement element;   // `buffer` is the slot
};

class Gen8GdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return constant_bytes_; }

  const Gen8GdShaderModule* vs = nullptr;
  const Gen8GdShaderModule* fs = nullptr;   // the module's kernel, or own_fs
  Gen8GdShaderModule own_fs{graphics::ShaderStage::Fragment};   // compiled for color_target_count above 1
  // The modules whose kernels this pipeline runs (their users_ counted), so that a module destroyed before the pipeline keeps its
  // kernel in the heap until the pipeline goes. used_fs is null when the pipeline runs own_fs.
  Gen8GdShaderModule* used_vs = nullptr;
  Gen8GdShaderModule* used_fs = nullptr;
  Gen8GdElement elements[kFrameMaxElements];
  uint32_t element_count = 0;    // the kernel's elements without the SGV element
  uint32_t slot_mask = 0;        // vertex buffer slots read
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t texture_count = 0;
  uint32_t cull_mode = 1;
  bool front_ccw = true;
  bool provoking_last = false;
  bool depth_clip = true;
  bool depth_test = false, depth_write = false;
  uint32_t depth_function = 4;
  Gen8FrameBlend blend[kFrameMaxColorTargets];
  float blend_constant[4] = {0, 0, 0, 0};
  uint8_t setup_source[kFrameMaxSetupInputs] = {};
  uint32_t flat_inputs = 0;
  uint32_t color_targets = 0;    // the render targets the fragment kernel writes (the highest + 1)
  uint32_t constant_bytes_ = 0;
};

// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class Gen8GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class IntelGen8GraphicsDevice final : public IIntelGen8GraphicsPart {
 public:
  // `gt` is the started GT; it outlives this device (the instance shuts this one down before stopping the GT).
  IntelGen8GraphicsDevice(allocators::IAllocator& allocator, IntelGen8Gt& gt);
  ~IntelGen8GraphicsDevice() { shutdown(); }
  IntelGen8GraphicsDevice(const IntelGen8GraphicsDevice&) = delete;
  IntelGen8GraphicsDevice& operator=(const IntelGen8GraphicsDevice&) = delete;

  // The frame memory, the kernel heap, the clear vertices and kernels, the render context. False: the GT is not running or has no
  // render engine, memory ran out, or the back end did not compile a clear kernel (failure() says which); nothing stays then and every
  // call fails.
  [[nodiscard]] bool initialize() override;
  [[nodiscard]] bool ready() const override { return ready_; }
  // Everything back while the GT is still there; every call fails afterwards. The objects the caller still holds must not be used again.
  void shutdown() override;
  void suspend() override;
  void resume() override;
  bool suspended() const { return __atomic_load_n(&suspended_, __ATOMIC_ACQUIRE); }
  void set_display_source(DisplaySource source, void* context) override {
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
  Gen8GdFailure failure() const { return failure_; }
  MemStatus failure_status() const { return failure_status_; }
  const char* last_shader_message() const { return shader_message_; }
  uint64_t frame_address() const { return frame_.ggtt(); }
  uint64_t heap_address() const { return heap_.ggtt(); }
  ConstByteView frame_memory() const { return frame_.view(); }
  uint64_t vs_scratch_bytes() const { return vs_scratch_ ? vs_scratch_->bytes() : 0; }
  uint64_t ps_scratch_bytes() const { return ps_scratch_ ? ps_scratch_->bytes() : 0; }
  uint64_t vs_scratch_address() const { return vs_scratch_ ? vs_scratch_->ggtt() : 0; }
  uint64_t ps_scratch_address() const { return ps_scratch_ ? ps_scratch_->ggtt() : 0; }
  uint32_t passes() const { return passes_; }
  uint32_t last_draws() const { return last_draws_; }
  uint32_t last_batch_dwords() const { return last_batch_dwords_; }
  uint32_t contexts_made() const { return contexts_made_; }
  bool has_context() const { return static_cast<bool>(context_); }
  uint64_t live_objects() const;

 private:
  struct DrawState;

  [[nodiscard]] bool fail(Gen8GdFailure failure, uint32_t line = __builtin_LINE());
  [[nodiscard]] bool fail_status(MemStatus status, uint32_t line = __builtin_LINE());
  decltype(nullptr) refuse(Gen8GdFailure failure, uint32_t line = __builtin_LINE()) {
    (void)fail(failure, line);
    return nullptr;
  }
  decltype(nullptr) refuse_status(MemStatus status, uint32_t line = __builtin_LINE()) {
    (void)fail_status(status, line);
    return nullptr;
  }
  void begin_call() {
    failure_ = Gen8GdFailure::None;
    failure_status_ = MemStatus::Ok;
    failure_line_ = 0;
    shader_message_ = "";
  }
  bool usable() const { return ready_ && !suspended() && gt_.running(); }
  [[nodiscard]] bool allocate(Gen8GgttBuffer& memory, uint64_t bytes);
  [[nodiscard]] bool compile(Gen8GdShaderModule& module, gpu::ShaderBackendStage stage, StringView text, uint32_t targets = 1);
  void release_kernel(Gen8GdShaderModule& module);
  // One pipeline less for `module`; the module goes when it was destroyed and this was its last pipeline.
  void drop_module_user(Gen8GdShaderModule* module);
  void release_pipeline(Gen8GdPipeline* pipeline);
  [[nodiscard]] bool clear_kernel(uint32_t targets, const Gen8GdShaderModule** out);
  [[nodiscard]] bool ensure_scratch(UniquePointer<Gen8GgttBuffer>& scratch, uint32_t per_thread, uint32_t threads);
  void release_all();
  [[nodiscard]] bool run_pass(const Gen8GdCommands& recording, uint64_t first, uint64_t end, DrawState& state);
  [[nodiscard]] bool make_draw(const DrawState& s, const graphics::RecordedCommand& cmd, Gen8FrameDraw* out, bool* skip);
  [[nodiscard]] bool make_clear(const DrawState& s, const graphics::RenderPassBegin& pass, Gen8FrameDraw* out, bool* any);
  [[nodiscard]] bool run_frame();
  void drop_context();

  allocators::IAllocator& allocator_;
  IntelGen8Gt& gt_;
  const Gen8DeviceInfo& device_;
  Gen8Limits limits_;
  intel_eu::IntelEuShaderBackend backend_;
  uint32_t mocs_ = 0;
  kernel::Mutex lock_;
  bool ready_ = false;
  bool suspended_ = false;   // atomic

  Gen8GgttBuffer frame_, heap_, clear_vertices_;
  UniquePointer<Gen8GgttBuffer> vs_scratch_, ps_scratch_;   // grown by pipelines whose kernels spill (11.6)
  float clear_vs_constants_[4] = {}, clear_ps_constants_[4] = {};   // CONST[0] of the clear kernels (one pass a frame)
  UniquePointer<RangeAllocator<256>> kernels_;
  UniquePointer<IntelGen8Context> context_;
  Gen8GdShaderModule clear_vs_{graphics::ShaderStage::Vertex};
  Gen8GdShaderModule clear_fs_[kGdColorTargets + 1] = {
      Gen8GdShaderModule{graphics::ShaderStage::Fragment}, Gen8GdShaderModule{graphics::ShaderStage::Fragment},
      Gen8GdShaderModule{graphics::ShaderStage::Fragment}, Gen8GdShaderModule{graphics::ShaderStage::Fragment},
      Gen8GdShaderModule{graphics::ShaderStage::Fragment}, Gen8GdShaderModule{graphics::ShaderStage::Fragment},
      Gen8GdShaderModule{graphics::ShaderStage::Fragment}, Gen8GdShaderModule{graphics::ShaderStage::Fragment},
      Gen8GdShaderModule{graphics::ShaderStage::Fragment}};

  Hive<Gen8GdBuffer> buffers_;
  Hive<Gen8GdImage> images_;
  Hive<Gen8GdShaderModule> modules_;
  Hive<Gen8GdPipeline> pipelines_;
  Hive<Gen8GdCommands> recordings_;

  DisplaySource display_source_ = nullptr;
  void* display_context_ = nullptr;

  Gen8GdFailure failure_ = Gen8GdFailure::None;
  MemStatus failure_status_ = MemStatus::Ok;
  uint32_t failure_line_ = 0;
  const char* shader_message_ = "";
  uint32_t passes_ = 0, last_draws_ = 0, last_batch_dwords_ = 0, contexts_made_ = 0;
};

// The instance's factory (IntelGen8GraphicsPart.hpp).
UniquePointer<IIntelGen8GraphicsPart> gen8_make_graphics(allocators::IAllocator& allocator, IntelGen8Gt& gt);

}  // namespace hardware::intel_gen8
