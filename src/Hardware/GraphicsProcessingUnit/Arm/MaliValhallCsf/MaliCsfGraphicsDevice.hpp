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

// The 3D device of a Mali CSF GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the render-pass encoders of
// docs/Hardware/Arm/MaliValhallCsf.md 10.9, 10.10 and 11 (I3d and I4f of the status file):
//
//   - Everything lives in a kernel-owned GPU context (MaliCsfContext: a user VM, one group, one queue). Buffers and images are context memory the
//     CPU reads and writes in place; shader code is one read-only buffer; the descriptors of a submit live in one arena and its command stream in
//     one stream buffer, both reused by the next submit. A tiler heap of the context's VM (10.10, MaliCsfDevice::create_heap) holds the vertex
//     packets and the polygon lists.
//   - Shader modules are TGSI programs compiled by the MaliIsa Valhall back end (mali_isa::MaliIsaValhallBackend, its "interface with the device").
//     A vertex program gets the viewport transform appended before it is compiled: the tiler reads positions in framebuffer coordinates (x and y in
//     pixels, z in the depth range, w = 1/w), which the hardware document leaves to the compiler (status file); the scale and offset are FAU rows 30
//     and 31 of every draw.
//   - submit() turns the whole recording into one user command stream, submitted through MaliCsfDevice::submit (10.8) and waited for on the queue's
//     fence. Per render pass: the TILER_OOM exception handler (incremental rendering, MaliCsfIncremental) installed with SET_EXCEPTION_HANDLER,
//     HEAP_OPERATION vertex/tiler started, one RUN_IDVS / RUN_IDVS2 per draw (MaliCsfDraw) with its resource tables (1 attributes, 2 vertex buffers,
//     3 samplers, 4 textures; MaliCsfShaderState), FINISH_TILING, then the fragment job with the "last" framebuffer after incremental renders or
//     the normal one (encode_final_fragment), and a cache flush that makes the pass's writes visible to the next pass and to the CPU.
//   - The framebuffers of a pass: the normal one (also the "first" of an incremental render: it clears or loads as the pass says) and the
//     continuing one (the "middle" and "last"), which loads every colour target with the pre-frame shader (pre-frame 0, mode Intersect, a TGSI
//     program that samples each target at its pixel through an unnormalized nearest sampler) and the depth with Z Preload. A pass that does not
//     clear its colour targets loads them the same way.
//   - submit_start() builds and submits the stream; submit_finish() waits for it (submit() is the two). present() is refused: this GPU has no
//     display engine (the SoC's display controller scans out, sections 12 and 13).
//
// What it takes (info()): triangle, line and point lists, indexed (16- and 32-bit) or not, instanced (per-instance attributes with any step rate);
// up to eight colour targets of B8G8R8A8Unorm or R8G8B8A8Unorm (linear, one level, one sample) and a D32Float depth target without stencil; depth
// test (LessEqual) and write, culling and winding, scissors; source-over blending (fixed function, MaliValhallJm.md 11.7); Float1 to Float4
// vertex attributes from eight vertex buffers; sixteen textures of the colour formats with nearest or linear filters and every address mode with
// the border colours; push constants up to 480 bytes (FAU rows 0 to 29). Varyings the back end reads with LD_VAR_BUF (GENERIC[0..15]).
// Compute is not offered: the back end compiles no compute TGSI (status file, integration request R5); MaliCsfContext::submit_dispatch runs compute.
//
// Not thread-safe (the caller serialises the calls, contract 4.3). The interface header has float members that the AArch64 kernel
// (-mgeneral-regs-only) cannot compile: on AArch64 this file is empty and the instance offers no graphics_device() (status file, integration
// request R6). Nothing here computes with floating-point registers: floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define MALI_CSF_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfFramebuffer.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kGdMaxDimension = 4096;
inline constexpr uint32_t kGdViewportRow = 30;                         // CONST[30] the viewport scale, CONST[31] its offset
inline constexpr uint32_t kGdPushConstantBytes = kGdViewportRow * 16;  // 480: CONST[0..29]
inline constexpr uint32_t kGdColourTargets = 8;
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexAttributes = 16;
inline constexpr uint32_t kGdVaryings = 16;
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint64_t kGdCodeBytes = uint64_t{256} << 10;          // every shader's code
inline constexpr uint64_t kGdArenaBytes = uint64_t{2} << 20;           // the descriptors of one submit
inline constexpr uint64_t kGdStreamBytes = uint64_t{256} << 10;        // its command stream and the OOM handlers
inline constexpr uint64_t kGdHandlerBytes = 1024;                      // one pass's TILER_OOM handler (128 instructions)
inline constexpr uint32_t kGdPassesPerSubmit = 32;                     // handlers kept at the end of the stream buffer
inline constexpr uint64_t kGdWaitUs = 2'000'000;                       // what submit_finish() waits for the job
// The tiler heap (10.10): chunks of 512 KiB, two at first, up to 64.
inline constexpr uint32_t kGdChunkBytes = 512 * 1024, kGdInitialChunks = 2, kGdMaxChunks = 64;

// Why the last call failed: failure(); last_submit_failure() gives the source line that gave up, for the log.
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without a colour image of this device, images of different sizes, a gap in the targets, a pass never ended
  BadDraw,          // a draw outside a pass or without a pipeline, a vertex buffer a pipeline reads is missing, an index range past its buffer
  StateRefused,     // a descriptor writer or the shader compiler refused a state
  TextureRefused,   // a unit the pipeline samples is unbound, or the texture or sampler cannot be described
  TooLarge,         // the submit does not fit the arena or the stream, or has more passes than handlers
  OutOfMemory,
  SubmitRefused,    // MaliCsfContext::submit did not take the job
  JobFailed,        // the job faulted, was cancelled or its wait timed out
  Busy,             // submit_start() while an earlier submit has not been finished
  Unsupported,      // a command or a state the device does not offer (queries, compute, copies, resolves, ...)
};
const char* gd_failure_name(GdFailure failure);

class MaliCsfGdBuffer;
class MaliCsfGdImage;
class MaliCsfGdShaderModule;
class MaliCsfGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class MaliCsfGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class MaliCsfGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  MaliCsfGraphicsDevice(allocators::IAllocator& allocator, MaliCsfDevice& device);
  ~MaliCsfGraphicsDevice();
  MaliCsfGraphicsDevice(const MaliCsfGraphicsDevice&) = delete;
  MaliCsfGraphicsDevice& operator=(const MaliCsfGraphicsDevice&) = delete;

  // The context, the tiler heap, the code buffer, the arena, the stream buffer and the static descriptors (local storage, the default sampler,
  // the sample positions, the OOM context). The device's status when the GPU is not running or memory ran out; nothing stays allocated then.
  [[nodiscard]] Status initialize();
  bool ready() const { return ready_; }
  // Gives everything back (also done by the destructor). A submit that was started and not finished is waited for first.
  void shutdown();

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
  [[nodiscard]] bool submit_start(graphics::ICommandBuffer* commands) override;
  [[nodiscard]] bool submit_finish(graphics::ICommandBuffer* commands) override;
  uint32_t last_submit_failure() const override { return failure_line_; }
  bool present(graphics::IImage* image) override;
  bool buffers_in_place() const override { return true; }

  // --- For the tests and the log.
  GdFailure failure() const { return failure_; }
  uint64_t jobs_submitted() const { return jobs_; }
  uint64_t passes_run() const { return passes_; }
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t shader_address(const graphics::IShaderModule* module) const;
  MaliCsfContext* context() const { return context_.get(); }
  const ContextMemory* arena() const { return arena_; }
  const ContextMemory* stream() const { return stream_; }
  const ContextMemory* code() const { return code_; }
  const ContextMemory* static_memory() const { return static_; }
  uint32_t stream_bytes() const { return stream_bytes_; }   // the last submit's main stream (from stream()->va)
  uint64_t pending_fence() const { return pending_; }        // the submit started and not finished (0: none)
  const HeapInfo& heap() const { return heap_; }
  uint32_t last_draws() const { return last_draws_; }
  uint32_t last_passes() const { return last_passes_; }
  // The shader compiler's message for the last create_shader_module() or pipeline that failed to compile ("" when none did).
  const char* last_shader_message() const { return shader_message_; }
  // Where the static descriptors are (offsets in static_memory()).
  static constexpr uint64_t kStaticLocalStorage = 0, kStaticSampler = 64, kStaticSamplePositions = 256, kStaticOomContext = 2048;

 private:
  struct Pass;
  struct DrawState;
  class Encoder;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  void begin_call() {
    failure_ = GdFailure::None;
    failure_line_ = 0;
  }
  [[nodiscard]] bool compile_into(MaliCsfGdShaderModule& module, graphics::ShaderStage stage, ConstByteView text, uint32_t colour_targets);
  [[nodiscard]] const MaliCsfGdShaderModule* preload_program(uint32_t targets);
  [[nodiscard]] bool wait_pending();

  allocators::IAllocator& allocator_;
  MaliCsfDevice& device_;
  uint32_t arch_ = 0;          // the architecture major (10..14)
  uint8_t isa_arch_ = 0;       // major << 4 | minor for the back end
  UniquePointer<mali_isa::MaliIsaValhallBackend> backend_;
  UniquePointer<MaliCsfContext> context_;
  bool ready_ = false;
  bool have_heap_ = false;
  HeapInfo heap_;
  TileBudget tile_budget_;
  uint32_t tiler_levels_ = 8;
  FixedString<48> name_;

  ContextMemory* code_ = nullptr;
  uint64_t code_used_ = 0;
  ContextMemory* arena_ = nullptr;
  ContextMemory* stream_ = nullptr;
  ContextMemory* static_ = nullptr;
  uint32_t stream_bytes_ = 0;
  uint64_t pending_ = 0;
  const graphics::ICommandBuffer* pending_commands_ = nullptr;

  Hive<MaliCsfGdBuffer> buffers_;
  Hive<MaliCsfGdImage> images_;
  Hive<MaliCsfGdShaderModule> modules_;
  Hive<MaliCsfGdPipeline> pipelines_;
  Hive<MaliCsfGdCommands> recorders_;
  // The pre-frame programs that load 1 to 8 targets (compiled when first needed, kept in modules_).
  MaliCsfGdShaderModule* preload_[kGdColourTargets] = {};

  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0, passes_ = 0;
  uint32_t last_draws_ = 0, last_passes_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::mali_csf

#endif  // !defined(__aarch64__)
