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

// The 3D device of a Mali Valhall job-manager GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the descriptor writers
// of docs/Hardware/Arm/MaliValhallJm.md section 11 (D1 to D10 of the status file):
//
//   - Buffers and images are DMA memory mapped into the device's own GPU context (MaliValhallJmVm), read and written by the CPU in place.
//   - Shader modules are TGSI programs compiled by the MaliIsa Valhall back end (mali_isa::MaliIsaValhallBackend, section 11.12 conventions) into
//     one executable code buffer. A vertex program gets the viewport transform appended before it is compiled: the tiler reads positions in
//     framebuffer coordinates (x and y in pixels, z in the depth range, w = 1/w), which the hardware document leaves open and Mesa's Valhall
//     compiler produces the same way (status file, open gaps); the scale and offset are FAU rows 30 and 31 of every draw.
//   - A render pass becomes, at submit(), one chain of malloc vertex jobs (11.5, type 11) on job slot 1 and one fragment job (11.8) on job slot
//     0, run one after the other through MaliValhallJmDevice::submit and waited for. Every descriptor of a pass (tiler context, IDVS programs,
//     resource tables with the attribute, buffer, texture and sampler descriptors, FAU arrays, Depth/stencil, Blend, Draw records, framebuffer)
//     lives in one arena that the next pass reuses. A pass that does not clear its colour targets loads them with a pre-frame shader (11.8,
//     pre-frame 0, mode Intersect) compiled from TGSI; a depth target that is not cleared is loaded with Z Preload Enable.
//
// What it takes (info()): triangle, line and point lists, indexed (16- and 32-bit) or not, instanced (per-instance attributes with any step rate,
// 11.4); up to eight colour targets of B8G8R8A8Unorm or R8G8B8A8Unorm (linear, one level, one sample) and a D32Float depth target without stencil;
// depth test (LessEqual) and write, culling and winding, scissors; source-over blending (fixed function, 11.7); Float1 to Float4 vertex
// attributes from eight vertex buffers; sixteen textures of the colour formats with nearest or linear filters and every address mode with the
// border colours; push constants up to 480 bytes (FAU rows 0 to 29). Generic varyings 0 to 15 (the LD_VAR_BUF_IMM range of v9).
//
// Not thread-safe (the caller serialises the calls, contract 4.3). The interface header has float members that the AArch64 kernel
// (-mgeneral-regs-only) cannot compile: on AArch64 this file is empty and the instance offers no graphics_device() (status file: integration
// request R2). Nothing here computes with floating-point registers: floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define MALI_VALHALL_JM_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmMmu.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::mali_valhall_jm {

inline constexpr uint32_t kGdMaxDimension = 4096;
inline constexpr uint32_t kGdViewportRow = 30;                    // CONST[30] the viewport scale, CONST[31] its offset
inline constexpr uint32_t kGdPushConstantBytes = kGdViewportRow * 16;   // 480: CONST[0..29]
inline constexpr uint32_t kGdColourTargets = 8;
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexAttributes = 16;               // IN[0..15] (the parsed TGSI form's inputs)
inline constexpr uint32_t kGdVaryings = 16;                       // GENERIC[0..15]: offsets below 256 bytes, LD_VAR_BUF_IMM on v9
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint64_t kGdCodeBytes = uint64_t{1} << 20;       // the executable buffer all shader code lives in (below 16 MiB, 9.4)
inline constexpr uint64_t kGdArenaBytes = uint64_t{8} << 20;      // the descriptors and jobs of one pass
inline constexpr uint64_t kGdVertexJobBytes = uint64_t{1} << 20;  // the part of the arena that holds the malloc vertex jobs (2730 draws)
inline constexpr uint64_t kGdFragmentJobBytes = 4096;             // the fragment chain
inline constexpr uint64_t kGdHeapBytes = uint64_t{64} << 20;      // the growable tiler heap (9.5)
inline constexpr uint64_t kGdWaitUs = 2'000'000;                  // what submit() waits for one chain

// Why the last submit() (or create_*) failed: failure(); last_submit_failure() gives the source line that gave up, for the log.
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without a colour image of this device, images of different sizes, a gap in the targets, a cleared depth missing
  BadDraw,          // a draw outside a pass or without a pipeline, a vertex buffer a pipeline reads is missing, an index range past its buffer
  StateRefused,     // a descriptor writer refused a state
  TextureRefused,   // a unit the pipeline samples is unbound, or the texture or sampler cannot be described (compare samplers, a target of the pass)
  TooLarge,         // the pass does not fit the arena or the job region
  OutOfMemory,
  SubmitRefused,    // MaliValhallJmDevice::submit did not take a chain
  JobFailed,        // a chain faulted, was cancelled, timed out (the device reset the GPU) or its wait timed out
  Unsupported,      // a command whose feature the device does not offer (queries, compute, copies, resolves, ...)
};
const char* gd_failure_name(GdFailure failure);

class MaliValhallJmGdBuffer;
class MaliValhallJmGdImage;
class MaliValhallJmGdShaderModule;
class MaliValhallJmGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class MaliValhallJmGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class MaliValhallJmGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  MaliValhallJmGraphicsDevice(allocators::IAllocator& allocator, MaliValhallJmDevice& device);
  ~MaliValhallJmGraphicsDevice();
  MaliValhallJmGraphicsDevice(const MaliValhallJmGraphicsDevice&) = delete;
  MaliValhallJmGraphicsDevice& operator=(const MaliValhallJmGraphicsDevice&) = delete;

  // The GPU context, the code buffer, the arena, the static descriptors (local storage, sample positions, the default sampler) and the tiler heap.
  // False: the GPU is not running or memory ran out; nothing stays allocated then and every call fails.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }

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
  // Valhall has no display engine (section 12: the SoC's display controller scans out): present() refuses (Unsupported).
  bool present(graphics::IImage* image) override;
  bool buffers_in_place() const override { return true; }

  // --- For the tests and the log.
  GdFailure failure() const { return failure_; }
  uint64_t chains_submitted() const { return chains_; }
  uint64_t passes_run() const { return passes_; }
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t shader_address(const graphics::IShaderModule* module) const;
  uint64_t arena_address() const { return arena_va_; }
  uint64_t heap_address() const { return heap_va_; }
  uint64_t code_address() const { return code_va_; }
  MaliValhallJmVm* vm() const { return vm_.get(); }
  // The last pass's chain heads (0: none ran) and its framebuffer and tiler context (their descriptors stay in the arena until the next pass).
  uint64_t last_vertex_chain() const { return last_vertex_chain_; }
  uint64_t last_fragment_chain() const { return last_fragment_chain_; }
  uint32_t last_draws() const { return last_draws_; }
  // The shader compiler's message for the last create_shader_module() or pipeline that failed to compile ("" when none did).
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct Pass;
  struct DrawState;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  // Every call that can fail starts with no failure recorded.
  void begin_call() {
    failure_ = GdFailure::None;
    failure_line_ = 0;
  }
  void release_device_memory();
  // Arena allocation in the descriptor part (above the job regions); null view on exhaustion.
  [[nodiscard]] bool arena_alloc(uint64_t bytes, uint64_t align, ByteView* view, uint64_t* va);
  [[nodiscard]] bool compile_into(MaliValhallJmGdShaderModule& module, graphics::ShaderStage stage, ConstByteView text, uint32_t colour_targets);
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool draw(Pass& p, const DrawState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool end_pass(Pass& p);
  [[nodiscard]] bool write_preload(Pass& p, uint64_t* draws);
  [[nodiscard]] bool run_chain(uint32_t slot, const MaliValhallJmChainBuilder& chain);
  [[nodiscard]] bool fau_words(const MaliValhallJmGdShaderModule& module, const DrawState& s, uint64_t* va, uint32_t* words);
  [[nodiscard]] const MaliValhallJmGdShaderModule* preload_program(uint32_t targets);

  allocators::IAllocator& allocator_;
  MaliValhallJmDevice& device_;
  uint8_t arch_ = 0x90;
  UniquePointer<mali_isa::MaliIsaValhallBackend> backend_;
  bool ready_ = false;
  FixedString<48> name_;

  UniquePointer<MaliValhallJmVm> vm_;
  driver::DmaBuffer code_;
  uint64_t code_va_ = 0, code_used_ = 0;
  driver::DmaBuffer arena_;
  uint64_t arena_va_ = 0, arena_used_ = 0;
  driver::DmaBuffer static_;     // Local Storage @0, the default sampler @64, the sample positions @128
  uint64_t static_va_ = 0;
  uint64_t heap_va_ = 0;
  uint32_t texture_features_[4] = {};

  Hive<MaliValhallJmGdBuffer> buffers_;
  Hive<MaliValhallJmGdImage> images_;
  Hive<MaliValhallJmGdShaderModule> modules_;
  Hive<MaliValhallJmGdPipeline> pipelines_;
  Hive<MaliValhallJmGdCommands> recorders_;
  // The pre-frame programs that load 1 to 8 targets (compiled when first needed, kept in modules_).
  MaliValhallJmGdShaderModule* preload_[kGdColourTargets] = {};

  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t chains_ = 0, passes_ = 0;
  uint64_t last_vertex_chain_ = 0, last_fragment_chain_ = 0;
  uint32_t last_draws_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::mali_valhall_jm

#endif  // !defined(__aarch64__)
