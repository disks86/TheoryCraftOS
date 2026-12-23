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

// The 3D device of a Mali Bifrost GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the parts of section 11: buffers and
// images in the device's context (MaliBifrostDevice buffers, mapped in its GPU address space), shader modules compiled by the MaliIsa Bifrost back end into
// an executable code buffer (MaliBifrostShader), pipelines that turn the interface's state into renderer state (MaliBifrostRendererState, MaliBifrostBlend),
// and command buffers recorded by graphics::CommandRecorder and turned into render passes at submit() (MaliBifrostPass).
//
// What a render pass becomes. Each draw is laid out in the pass arena: its vertex attributes (MaliBifrostAttributes), its varyings in the back end's
// record numbering, the push uniforms of each stage, the texture and sampler arrays, the viewport, the two renderer states (vertex, fragment with one
// blend descriptor per target) and the two Draw descriptors, then a vertex job and a tiler job on the slot-1 chain. At the end of the pass (or when the
// arena or the chain is full) the framebuffer descriptor and the fragment job are written and run: the slot-1 chain through MaliBifrostDevice::submit,
// waited for, then the fragment chain on slot 0. A part after the first, and a pass that does not clear, loads its colour targets with a pre-frame
// shader (section 11 "Framebuffer descriptor": the Frame Shader DCDs) that copies each target into the tile buffer, and its depth with Z Preload.
//
// What it takes (DeviceInfo): triangle, line and point lists, indexed (16- and 32-bit) or not, instanced; up to eight colour targets of B8G8R8A8Unorm or
// R8G8B8A8Unorm (linear, one level, one sample) and a D32Float depth image without stencil; depth test and write with every comparison, culling and
// winding, scissors; the blending the fixed-function unit does (MaliBifrostBlend: a state that needs a blend shader is refused, D11s), independent blend
// per target and the blend constant; Float1 to Float4 vertex attributes from 8 vertex buffers, per vertex or per instance; 16 textures of the colour
// formats with nearest or linear filters and the five address modes; push constants up to 512 bytes (the back end's 32 rows of FAU uniforms).
//
// Not thread-safe (the caller serialises the calls). The interface header has float members that the AArch64 kernel (-mgeneral-regs-only) cannot
// compile: on AArch64 this file is empty and the registration offers no graphics_device() (status file: integration request IR4). Nothing here computes
// with floating-point registers: floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define MALI_BIFROST_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostShader.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kGdMaxDimension = 4096;
inline constexpr uint32_t kGdPushConstantBytes = 512;         // CONST[0..31]: the back end's 64 FAU slots
inline constexpr uint32_t kGdColorTargets = 8;
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint64_t kGdCodeBytes = 1u << 20;            // the executable buffer all shader code lives in
inline constexpr uint64_t kGdArenaBytes = 16u << 20;          // the descriptors, varyings and jobs of one part of a pass
inline constexpr uint64_t kGdHeapBytes = 64u << 20;           // the growable tiler heap (section 9)
inline constexpr uint64_t kGdWaitUs = 2'000'000;              // what submit() waits for one chain

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without an image of this device, images of different sizes, a gap in the targets, a target sampled in the pass
  BadDraw,          // a draw outside a pass, without a pipeline or vertex buffer, a pipeline whose targets the pass lacks, an index range past its buffer
  StateRefused,     // a state a descriptor writer refused
  TextureRefused,   // an unbound unit the pipeline samples, a texture or sampler the texture unit cannot take
  TooLarge,         // one draw does not fit an empty arena
  OutOfMemory,
  SubmitRefused,    // MaliBifrostDevice::submit did not take a chain
  JobFailed,        // a chain faulted, was cancelled or timed out (the device reset the GPU), or its wait timed out
  Unsupported,      // a command whose feature the device does not offer (queries, compute, copies, resolves, ...)
};
const char* gd_failure_name(GdFailure failure);

// Sizes for the tests (to split passes): smaller values are taken, larger or zero ones become the defaults.
struct GdLimits {
  uint64_t arena_bytes = kGdArenaBytes;
};

class MaliBifrostGdBuffer;
class MaliBifrostGdImage;
class MaliBifrostGdShaderModule;
class MaliBifrostGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class MaliBifrostGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class MaliBifrostGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  MaliBifrostGraphicsDevice(allocators::IAllocator& allocator, MaliBifrostDevice& device, const GdLimits& limits = {});
  ~MaliBifrostGraphicsDevice();
  MaliBifrostGraphicsDevice(const MaliBifrostGraphicsDevice&) = delete;
  MaliBifrostGraphicsDevice& operator=(const MaliBifrostGraphicsDevice&) = delete;

  // The context, the code buffer, the arena, the static descriptors (local storage, sample positions) and the tiler heap. False: the GPU is not
  // running or memory ran out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images (Bifrost has no display engine: the SoC's display controller does that, section 12). Null: present() refuses.
  void set_display(hardware::IGraphicsProcessingUnit* display) { display_ = display; }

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
  uint64_t chains_submitted() const { return chains_; }
  uint64_t parts_run() const { return parts_; }
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t shader_address(const graphics::IShaderModule* module) const;
  uint64_t arena_address() const { return arena_ ? arena_->gpu_va : 0; }
  uint64_t heap_address() const { return heap_ ? heap_->gpu_va : 0; }
  uint64_t local_storage_address() const { return static_ ? static_->gpu_va : 0; }
  // The last part's chains (their descriptors stay in the arena until the next part).
  const PassChains& last_chains() const { return last_chains_; }
  uint32_t architecture() const { return arch_; }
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
  void release_device_memory();
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool begin_part(Pass& p);
  [[nodiscard]] bool write_preload(Pass& p, FrameShaders* out);
  [[nodiscard]] bool draw(Pass& p, const DrawState& s, const graphics::RecordedCommand& c, bool indexed);
  // Lays one draw out in the arena. False with no failure set: the arena or the chain is full (the caller runs the part and tries again).
  [[nodiscard]] bool build_draw(Pass& p, const DrawState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool run_part(Pass& p);
  [[nodiscard]] bool run_chain(uint64_t head, bool fragment);
  [[nodiscard]] const MaliBifrostGdShaderModule* preload_program(uint32_t targets);

  allocators::IAllocator& allocator_;
  MaliBifrostDevice& device_;
  GdLimits limits_;
  uint32_t arch_ = 7;
  uint32_t gpu_id_ = 0;
  UniquePointer<mali_isa::MaliIsaBifrostBackend> backend_;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  bool ready_ = false;
  FixedString<48> name_;

  MaliBifrostContext* context_ = nullptr;
  MaliBifrostBuffer* code_ = nullptr;
  MaliBifrostBuffer* arena_ = nullptr;
  MaliBifrostBuffer* static_ = nullptr;   // the Local Storage descriptor @0, the sample positions @64
  MaliBifrostBuffer* heap_ = nullptr;
  ShaderCodeHeap code_heap_;
  DescriptorArena arena_view_;
  UniquePointer<PassBuilder> builder_;
  PassChains last_chains_;

  Hive<MaliBifrostGdBuffer> buffers_;
  Hive<MaliBifrostGdImage> images_;
  Hive<MaliBifrostGdShaderModule> modules_;
  Hive<MaliBifrostGdPipeline> pipelines_;
  Hive<MaliBifrostGdCommands> recorders_;
  // The pre-frame programs that load 1 to 8 targets (compiled when first needed).
  MaliBifrostGdShaderModule* preload_[kGdColorTargets] = {};

  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t chains_ = 0, parts_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::mali_bifrost

#endif  // !defined(__aarch64__)
