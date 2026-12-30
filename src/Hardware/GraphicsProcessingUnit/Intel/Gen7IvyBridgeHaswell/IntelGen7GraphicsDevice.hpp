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

// The 3D device of Ivy Bridge, Bay Trail and Haswell (graphics::IGraphicsDevice; docs/Hardware/DriverArchitecture.md 4.3, 4.4;
// docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11 and implementation checklist step 18), status file G13:
//
//   - Memory: the device has an address space of its own (an IntelGen7Ppgtt, 2 GiB, its directory in GGTT slots). Every buffer and
//     image is DMA memory mapped there (Gen7Usage::Shared, LLC-cached on the LLC chips); the CPU reads and writes it in place. Below
//     the first 64 KiB nothing is mapped (address 0 means "none" in the state).
//   - Shader modules are TGSI programs compiled by the ExecutionUnitIsa unit's back end (SIMD4x2 vertex kernels, SIMD16 fragment kernels)
//     into the kernel heap (1 MiB, the instruction base), 64-byte aligned with the back end's prefetch padding after each.
//   - A render pass is one batch (IntelGen7FrameEncoder in the frame memory, 1 MiB): the targets, the clear as a rectangle with the
//     device's constant-colour kernel, the recorded draws with their whole state, the flushes and the end of a render batch. Each
//     submission runs two batches through the device's own render context (a context image of its own, started from the golden image):
//     first the privileged start-up batch made at initialize() (STATE_SIP, the L3 configuration of the default weights, the absolute
//     constant addresses of Ivy Bridge / Bay Trail, the push-constant split), then the pass's batch from the PPGTT, unprivileged. The
//     submission is waited for before the next pass (the frame memory is reused).
//   - present() copies a B8G8R8A8 / R8G8B8A8 image to the display (IGraphicsProcessingUnit::blit, then present()).
//
// What it takes (info()): triangle lists, drawn or indexed (16- and 32-bit), instanced (per-instance attributes with any step rate, 0
// included: kFeatureInstancing); one colour target of B8G8R8A8Unorm or R8G8B8A8Unorm (linear) and an optional D32Float depth target
// (Y-tiled, without stencil, not read back); the depth test (LEQUAL) and depth write, culling and winding, scissors, source-over
// blending; Float1 .. Float4 attributes from vertex buffer 0, up to 16 vertex inputs; two 2D textures of the colour formats (one level)
// with nearest or linear filters and every address mode with the border colours (kFeatureAddressModes); push constants of 128 bytes
// (CONST[0..7]) for both stages; 16 varyings.
//
// Not offered (feature bits clear, the calls refused): line and point topologies, the blend state, several targets, float / sRGB /
// integer formats, mipmaps, multisampling, stencil, queries, compute, geometry and tessellation shaders, stream output, programs that
// spill (scratch space), vertex formats other than floats.
//
// Thread-safety: the caller serialises the calls (contract 4.3); suspend() and resume() come from the instance's power path and take
// the device lock that submit() and present() hold.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Frame.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Ppgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Surface.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint32_t kGdMaxDimension = kMaxSurfaceDimension;   // RENDER_SURFACE_STATE and 3DSTATE_DEPTH_BUFFER: 14-bit fields
inline constexpr uint32_t kGdVertexInputs = 16;                   // IN[0..15]
inline constexpr uint32_t kGdVaryings = 16;                       // 3DSTATE_SBE's 16 attribute overrides
inline constexpr uint32_t kGdTextureUnits = kFrameMaxTextures;
inline constexpr uint32_t kGdPushConstantBytes = kFrameMaxConstantBytes;
inline constexpr uint64_t kGdSpaceStart = 64u << 10;              // nothing is mapped below
inline constexpr uint64_t kGdHeapBytes = 1u << 20;                // the kernel heap
inline constexpr uint64_t kGdWaitUs = 2'000'000;                  // what submit() waits for one pass
inline constexpr uint32_t kGdSetupBytes = 4096;                   // the privileged start-up batch

// Why the last call failed (failure()); last_submit_failure() gives the source line that gave up.
enum class Gen7GdFailure : uint8_t {
  None = 0,
  NotReady,         // the GT does not run, the device is suspended, or initialize() did not succeed
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without an image of this device, a depth image smaller than the pass, a target that is not an attachment
  BadDraw,          // a draw outside a pass or without a pipeline, a vertex or index buffer missing or too small
  StateRefused,     // an encoder refused a value (a field it does not fit, the frame memory full)
  TextureRefused,   // a unit the pipeline samples is unbound, or its image is not a sampled colour image
  ShaderRefused,    // the EU back end did not compile a program (last_shader_message() says why)
  TooLarge,         // the code does not fit the kernel heap, an image or buffer the address space
  OutOfMemory,
  SubmitRefused,    // the GT did not take the batches
  JobFailed,        // the batches did not complete (the engine was reset, or the wait timed out)
  Unsupported,      // a command or value whose feature the device does not offer
  NoDisplay,        // present() without a display, or of an image that cannot be shown
};
const char* gen7_gd_failure_name(Gen7GdFailure failure);

class IntelGen7GraphicsDevice;

class Gen7GdBuffer final : public graphics::IBuffer {
 public:
  Gen7GdBuffer(uint64_t size, uint32_t usage) : size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  bool read_back() override {
    memory_.invalidate();
    return true;
  }
  uint32_t address() const { return address_; }
  uint32_t usage() const { return usage_; }

 private:
  friend class IntelGen7GraphicsDevice;
  driver::DmaBuffer memory_;
  uint64_t size_;
  uint32_t usage_;
  uint32_t address_ = 0;   // PPGTT
  uint64_t mapped_ = 0;    // bytes mapped (whole pages)
};

class Gen7GdImage final : public graphics::IImage {
 public:
  explicit Gen7GdImage(const graphics::ImageDesc& desc) : desc_(desc) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;

  bool depth() const { return desc_.format == graphics::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  uint32_t address() const { return address_; }
  uint32_t pitch() const { return layout_.row_pitch; }
  uint16_t surface_format() const { return surface_format_; }
  const SurfaceLayout& layout() const { return layout_; }
  ConstByteView pixels() const { return memory_.view(); }
  void invalidate() const { memory_.invalidate(); }

 private:
  friend class IntelGen7GraphicsDevice;
  graphics::ImageDesc desc_;
  SurfaceLayout layout_;
  uint16_t surface_format_ = 0;
  driver::DmaBuffer memory_;
  uint32_t address_ = 0;
  uint64_t mapped_ = 0;
};

class Gen7GdShaderModule final : public graphics::IShaderModule {
 public:
  explicit Gen7GdShaderModule(graphics::ShaderStage stage) : stage_(stage) {}
  graphics::ShaderStage stage() const override { return stage_; }
  const gpu::ShaderMetadata& metadata() const { return metadata_; }
  uint32_t kernel() const { return kernel_; }   // instruction-base offset

 private:
  friend class IntelGen7GraphicsDevice;
  graphics::ShaderStage stage_;
  gpu::ShaderMetadata metadata_;
  uint32_t kernel_ = 0;
  uint32_t heap_bytes_ = 0;
};

class Gen7GdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return constant_bytes_; }

  const Gen7GdShaderModule* vs = nullptr;
  const Gen7GdShaderModule* fs = nullptr;
  Gen7FrameAttribute attributes[kGdVertexInputs];
  uint32_t attribute_count = 0;
  uint32_t stride = 0;
  uint32_t texture_count = 0;
  CullMode cull = CullMode::None;
  bool front_ccw = true;
  bool depth_test = false, depth_write = false, blend = false;
  uint32_t vs_entry_size = 1;
  uint32_t constant_bytes_ = 0;
};

// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class Gen7GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class IntelGen7GraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `device` is the started GT; it outlives this device (the instance destroys this one before stopping the GT).
  IntelGen7GraphicsDevice(allocators::IAllocator& allocator, IntelGen7Device& device);
  ~IntelGen7GraphicsDevice();
  IntelGen7GraphicsDevice(const IntelGen7GraphicsDevice&) = delete;
  IntelGen7GraphicsDevice& operator=(const IntelGen7GraphicsDevice&) = delete;

  // The address space, the frame memory, the kernel heap, the context image and the start-up batch; the clear kernel compiled. False:
  // the GT is not running, memory ran out, or the back end did not compile the clear kernel (failure() says which); nothing stays then
  // and every call fails.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Everything back while the GT is still there; every call fails afterwards. The objects the caller still holds must not be used again.
  void shutdown();
  void suspend();
  void resume();
  bool suspended() const { return __atomic_load_n(&suspended_, __ATOMIC_ACQUIRE); }

  // Where present() shows images: `source(context)` is asked at each present() (null: no display now).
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
  Gen7GdFailure failure() const { return failure_; }
  intel_mem::MemStatus failure_status() const { return failure_status_; }
  const char* last_shader_message() const { return shader_message_; }
  const IntelGen7Ppgtt* space() const { return ppgtt_.get(); }
  uint32_t frame_address() const { return frame_address_; }
  uint32_t heap_address() const { return heap_address_; }
  uint32_t setup_batch() const { return setup_.ggtt; }
  uint32_t setup_bytes() const { return setup_bytes_; }
  uint32_t context_image() const { return context_.ggtt; }
  uint32_t passes() const { return passes_; }
  uint32_t last_draws() const { return last_draws_; }
  uint32_t last_batch_bytes() const { return last_batch_bytes_; }
  ConstByteView frame_memory() const { return frame_.view(); }
  ConstByteView heap_memory() const { return heap_.view(); }
  uint32_t clear_kernel() const { return clear_.kernel(); }

 private:
  struct DrawState;

  [[nodiscard]] bool fail(Gen7GdFailure failure, uint32_t line = __builtin_LINE());
  [[nodiscard]] bool fail_status(intel_mem::MemStatus status, uint32_t line = __builtin_LINE());
  // The same for the calls that return an object: nullptr.
  decltype(nullptr) refuse(Gen7GdFailure failure, uint32_t line = __builtin_LINE()) {
    (void)fail(failure, line);
    return nullptr;
  }
  decltype(nullptr) refuse_status(intel_mem::MemStatus status, uint32_t line = __builtin_LINE()) {
    (void)fail_status(status, line);
    return nullptr;
  }
  void begin_call() {
    failure_ = Gen7GdFailure::None;
    failure_status_ = intel_mem::MemStatus::Ok;
    failure_line_ = 0;
  }
  bool usable() const { return ready_ && !suspended() && device_.running(); }
  [[nodiscard]] bool map_memory(driver::DmaBuffer& memory, uint64_t bytes, uint32_t* address, uint64_t* mapped);
  void unmap_memory(driver::DmaBuffer& memory, uint32_t address, uint64_t mapped);
  [[nodiscard]] bool compile(Gen7GdShaderModule& module, gpu::ShaderBackendStage stage, StringView text);
  void release_kernel(Gen7GdShaderModule& module);
  [[nodiscard]] bool build_setup();
  void release_all();
  [[nodiscard]] bool run_pass(const Gen7GdCommands& recording, uint64_t first, uint64_t end, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool encode_draw(IntelGen7FrameEncoder& encoder, const DrawState& s, const graphics::RecordedCommand& draw);
  [[nodiscard]] bool run_frame(uint32_t batch_bytes);

  allocators::IAllocator& allocator_;
  IntelGen7Device& device_;
  Gen7Variant variant_;
  intel_eu::IntelEuShaderBackend backend_;
  kernel::Mutex lock_;
  bool ready_ = false;
  bool suspended_ = false;   // atomic

  IntelGen7PpgttScratch scratch_;
  Optional<IntelGen7GgttDirectorySlots> slots_;
  UniquePointer<IntelGen7Ppgtt> ppgtt_;
  UniquePointer<RangeAllocator<1024>> addresses_;
  UniquePointer<RangeAllocator<256>> kernels_;
  driver::DmaBuffer frame_, heap_, pad_;
  uint32_t frame_address_ = 0, heap_address_ = 0, pad_address_ = 0;
  uint64_t frame_mapped_ = 0, heap_mapped_ = 0, pad_mapped_ = 0;
  Gen7GgttObject context_, setup_;
  bool context_valid_ = false;
  uint64_t l3_generation_ = 0;
  Gen7ContextHangState hang_;
  uint32_t setup_bytes_ = 0;
  uint32_t urb_kib_ = 0;
  Gen7GdShaderModule clear_{graphics::ShaderStage::Fragment};

  Hive<Gen7GdBuffer> buffers_;
  Hive<Gen7GdImage> images_;
  Hive<Gen7GdShaderModule> modules_;
  Hive<Gen7GdPipeline> pipelines_;
  Hive<Gen7GdCommands> recordings_;

  DisplaySource display_source_ = nullptr;
  void* display_context_ = nullptr;

  Gen7GdFailure failure_ = Gen7GdFailure::None;
  intel_mem::MemStatus failure_status_ = intel_mem::MemStatus::Ok;
  uint32_t failure_line_ = 0;
  const char* shader_message_ = "";
  uint32_t passes_ = 0, last_draws_ = 0, last_batch_bytes_ = 0;
};

}  // namespace hardware::intel_gen7
