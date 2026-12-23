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

// The 3D device of a Mali Midgard GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the render passes of
// docs/Hardware/Arm/MaliMidgard.md 10.3, 10.6 and 11 (MaliMidgardPass): buffers and images in DMA memory mapped into the device's own GPU
// address space (MaliMidgardAddressSpace, 9.1 and 9.6), shader modules compiled by the MaliIsa Midgard back end into an executable code
// region, pipelines that turn the API state into renderer state (rsd::FragmentState, blend::translate_target), and command buffers recorded
// by graphics::CommandRecorder and turned into passes at submit().
//
// What a render pass becomes. Its draws are collected (each with its push words resolved from ShaderBinary::uniforms, the viewport rows of
// the vertex shader included, its constant uniform buffer, texture descriptors and samplers in a data region), then laid out by
// pass::PassBuilder in the pass arena and run: the vertex/tiler chain through MaliMidgardDevice::submit and waited for, then the fragment
// chain over the whole frame, waited for too. A pass with more draws than one chain takes (pass::kMaxDraws), or whose draws do not fit the
// arena or the data region, is run in parts: every part after the first loads the targets (preload) where the first cleared them. A pass
// without draws that clears runs as a fragment chain alone over the CPU-initialised polygon list (10.6).
//
// What it takes (DeviceInfo): triangle, line and point lists, indexed (16- and 32-bit) or not, instanced; colour targets of B8G8R8A8Unorm or
// R8G8B8A8Unorm (linear, one level; v5 up to four, v4 one) and a D32Float depth image without stencil; depth test and write with every
// comparison, culling and winding, scissors; the blending of 11.7 that the fixed-function blender does (every factor but the dual-source
// ones, every operation, independent blend per target, the blend constant; a state that needs a blend shader is refused: MaliIsa has no
// Midgard blend-shader generator); Float1 to Float4 vertex attributes from 8 vertex buffers, per vertex or per instance; 16 textures of the
// colour formats with nearest or linear filters and the five address modes; push constants up to 4096 bytes. The conventions are Vulkan's:
// clip-space depth 0..1, +Y down (framebuffer row 0 first in memory), the viewport's y scale +h / 2, winding judged on screen.
//
// Not thread-safe (the caller serialises the calls). The interface header has float members that the AArch64 kernel (-mgeneral-regs-only)
// cannot compile: on AArch64 this file is empty and the registration offers no graphics_device() (status file: integration request on
// IGraphicsDevice.hpp). Nothing here computes in floating point: floats are read as their bit patterns and handled with
// emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define MALI_MIDGARD_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPass.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::mali_midgard {

inline constexpr uint32_t kGdMaxDimension = 4096;
inline constexpr uint32_t kGdPushConstantBytes = 4096;        // CONST[0..255]
inline constexpr uint32_t kGdColorTargetsV5 = 4;
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint32_t kGdVaryings = 32;                   // GENERIC[0..31]: varying records 3 to 34
inline constexpr uint64_t kGdCodeBytes = 1u << 20;            // the executable region all shader code lives in
inline constexpr uint64_t kGdArenaBytes = 8u << 20;           // one part of a pass (PassBuilder's arena)
inline constexpr uint64_t kGdDataBytes = 2u << 20;            // push words, uniform buffers, samplers and textures of one part
inline constexpr uint64_t kGdHeapBytes = 128u << 20;          // the growable tiler heap (10.6)
inline constexpr uint64_t kGdWaitUs = 2'000'000;              // what submit() waits for one chain
inline constexpr uint32_t kGdContext = 0x4D33;                // the context the device's chains run in (MaliMidgardDevice::destroy_context)
inline constexpr uint32_t kGdReplayAttempts = 15;             // 11020/11024: the most times one part's render pass is replayed (section 16)
inline constexpr uint32_t kGdPolygonListReader = 0x03;        // the fault source id of the polygon-list reader (Registers companion)

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without an image of this device, images of different sizes, a gap in the targets, a target sampled in the pass
  BadDraw,          // a draw outside a pass, without a pipeline or vertex buffer, reading outside a buffer, a pipeline whose targets the pass lacks
  StateRefused,     // a state an encoder refused (PassBuilder kRefused or kBadArgument)
  TextureRefused,   // an unbound unit the pipeline samples, a texture or sampler the texture unit cannot take
  TooLarge,         // one draw does not fit an empty arena or data region
  OutOfMemory,
  SubmitRefused,    // MaliMidgardDevice::submit did not take a chain
  JobFailed,        // a chain faulted, was cancelled or timed out (the device reset the GPU), or its wait timed out
  Unsupported,      // a command whose feature the device does not offer (queries, compute, copies, resolves, ...)
};
const char* gd_failure_name(GdFailure failure);

// Sizes of the regions one part of a pass uses: the defaults; smaller values (the tests use them to split passes) are taken, larger or zero
// ones become the defaults.
struct GdLimits {
  uint64_t arena_bytes = kGdArenaBytes;
  uint64_t data_bytes = kGdDataBytes;
  uint32_t max_draws = pass::kMaxDraws;   // draws per part
};

class MaliMidgardGdBuffer;
class MaliMidgardGdImage;
class MaliMidgardGdShaderModule;
class MaliMidgardGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class MaliMidgardGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class MaliMidgardGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  MaliMidgardGraphicsDevice(allocators::IAllocator& allocator, MaliMidgardDevice& device, const GdLimits& limits = {});
  ~MaliMidgardGraphicsDevice();
  MaliMidgardGraphicsDevice(const MaliMidgardGraphicsDevice&) = delete;
  MaliMidgardGraphicsDevice& operator=(const MaliMidgardGraphicsDevice&) = delete;

  // The address space, the code region, the arena, the data region and the tiler heap. False: the GPU is not running or memory ran out;
  // nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images (Midgard has no display engine: the SoC's display controller does that, section 12). Null: present() refuses.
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
  uint64_t replays() const { return replays_; }   // render passes replayed for 11020/11024
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t texture_descriptor_address(const graphics::IImage* image) const;
  uint64_t shader_address(const graphics::IShaderModule* module) const;
  uint64_t arena_address() const { return arena_va_; }
  uint64_t heap_address() const { return heap_va_; }
  MaliMidgardAddressSpace& address_space() { return space_; }
  // The shader compiler's message for the last create_shader_module() or pipeline that failed to compile ("" when none did).
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct Pass;
  struct DrawState;
  struct DrawSlot;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  void release_device_memory();
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool draw(Pass& p, const DrawState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool prepare_stage(const DrawState& s, const MaliMidgardGdShaderModule& module, const rsd::ShaderState& shader,
                                   ConstByteView constants, uint32_t width, uint32_t height, pass::StageResources* out, DrawSlot& slot,
                                   bool fragment);
  [[nodiscard]] bool run_part(Pass& p);
  [[nodiscard]] bool run_draws(Pass& p, uint32_t first, uint32_t count);
  [[nodiscard]] bool run_chain(uint64_t head, ChainKind kind, Words fragment_job);
  // 11020/11024: whether the failed fragment job's header (written back by the GPU) shows a corrupted tile list: DATA_INVALID_FAULT from
  // the polygon-list reader, or JOB_WRITE_FAULT.
  [[nodiscard]] static bool tile_list_corrupted(Words fragment_job);
  pass::Arena data_region() const;   // a fresh arena over the data region
  framebuffer::Pass framebuffer_of(const Pass& p) const;

  allocators::IAllocator& allocator_;
  MaliMidgardDevice& device_;
  GdLimits limits_;
  uint8_t architecture_ = 0;
  uint32_t color_targets_ = 1;
  UniquePointer<mali_isa::MaliIsaMidgardBackend> backend_;
  UniquePointer<pass::PassBuilder> builder_;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  bool ready_ = false;
  FixedString<48> name_;

  MaliMidgardAddressSpace space_;
  driver::DmaBuffer code_, arena_, data_;
  uint64_t code_va_ = 0, arena_va_ = 0, data_va_ = 0, heap_va_ = 0;
  RangeAllocator<256> code_ranges_;

  // The draws of the current part: the calls PassBuilder takes, and the CPU storage their views point into. Both are sized once at
  // initialize() and never grow, so the views stay valid.
  List<pass::DrawCall> calls_;
  List<DrawSlot> slots_;
  uint32_t call_count_ = 0;
  pass::Arena data_arena_{Words(), 0};   // over the data region; restarted for each part

  Hive<MaliMidgardGdBuffer> buffers_;
  Hive<MaliMidgardGdImage> images_;
  Hive<MaliMidgardGdShaderModule> modules_;
  Hive<MaliMidgardGdPipeline> pipelines_;
  Hive<MaliMidgardGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t chains_ = 0, parts_ = 0, replays_ = 0;
  bool replay_tile_list_ = false;   // the part has erratum 11020 or 11024
  const char* shader_message_ = "";
};

}  // namespace hardware::mali_midgard

#endif  // !__aarch64__
