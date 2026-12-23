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

// The 3D device of an A3xx (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the GMEM renderer of
// docs/Hardware/Qualcomm/AdrenoA3xx.md 11: buffers and images in GPU memory (AdrenoA3xxMemory, linear layouts of AdrenoA3xxLayout), shader
// modules compiled by the ir3 unit (AdrenoIr3ShaderBackend) and placed in GPU memory, pipelines linked for the pass's targets at each draw
// (AdrenoA3xxProgram), command buffers recorded by graphics::CommandRecorder and turned into GMEM batches at submit().
//
// What a render pass becomes. One batch (AdrenoA3xxGmem): the state restore of 11.2, then the binning pass when hardware binning is used and every
// bin: restore of the targets the pass does not clear, the rendering stream, resolve of every target. The rendering stream starts with the pass's
// clear, a rectangle over the framebuffer drawn with a solid program whose fragment shader writes constant c0 to every target and whose viewport
// puts the clear depth in z (11.11), and holds each draw with every state it needs (program and its code loads, constants, vertex fetch, textures,
// viewport, rasterizer, depth / blend, RB_RENDER_CONTROL with the bin width), since the restore and resolve of each bin change them. With hardware
// binning each draw also goes into the binning stream with the binning program and VIS_CULL ignore, and into the rendering stream with VIS_CULL
// use. A pass whose draws do not fit the streams is split: the batch so far runs, and the next batch restores every target first. A colour-only
// pass on a GPU without usable GMEM (A330 / A305B without OCMEM) is rendered in bypass mode straight to memory. Every batch is one job on the
// ring; submit() waits for its fence (the wait runs the GPU's hang check and power ticks, AdrenoA3xxGpu).
//
// What it takes (DeviceInfo): triangle lists, indexed (16- and 32-bit) or not; up to 4 colour targets of B8G8R8A8Unorm or R8G8B8A8Unorm (linear,
// one level) and a D32Float depth image without stencil; depth test and write with every comparison, culling and winding, scissors; blending with
// every factor but the dual-source ones, every blend op, independent blend per target, the blend constant; Float1-Float4 vertex attributes from up
// to 8 vertex buffers, 16 attributes; up to 16 textures of the colour formats sampled with nearest or linear filters, repeat or clamp-to-edge; push
// constants up to 4096 bytes (CONST[0..255], to both stages). The conventions are Vulkan's: clip-space depth 0..1, +Y down, the viewport's
// y scale +h / 2, winding judged on screen.
//
// Not thread-safe (ScheduledDevice serialises the calls). The interface header has float members that the AArch64 kernel (-mgeneral-regs-only)
// cannot compile: on AArch64 this file is empty and AdrenoA3xxRegistration offers no graphics_device() (status file: integration request R5).
// Nothing here computes in floating point: floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define ADRENO_A3XX_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGmem.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint32_t kGdMaxDimension = 8192;            // the layout limit (9.3) and the 14-bit texture WIDTH / HEIGHT fields
inline constexpr uint32_t kGdPushConstantBytes = 4096;        // 256 vec4: a stage's constant window (11.5)
inline constexpr uint32_t kGdColorTargets = 4;
inline constexpr uint32_t kGdTextureUnits = 16;               // FS texture slots (11.8)
inline constexpr uint32_t kGdVertexBuffers = 8;
inline constexpr uint32_t kGdVaryings = 8;                    // GENERIC vec4 varyings: 8 x 4 components stay within TOTALVSOUTVAR's 31
inline constexpr uint32_t kGdBatchDwords = 64 * 1024;         // the batch IB (restore, binning pass, bins)
inline constexpr uint32_t kGdRenderingDwords = 64 * 1024;     // the rendering stream of one batch
inline constexpr uint32_t kGdBinningDwords = 32 * 1024;       // the binning stream of one batch
inline constexpr uint32_t kGdPipeDataBytes = 32 * 1024;       // each VSC pipe's visibility stream buffer (this unit's choice: status file)
inline constexpr uint64_t kGdWaitUs = 10'000'000;             // what submit() waits for one batch

// Where the parts of a batch lie in the device's stream memory.
inline constexpr uint32_t kGdBatchOffset = 0;
inline constexpr uint32_t kGdRenderingOffset = kGdBatchOffset + kGdBatchDwords * 4;
inline constexpr uint32_t kGdBinningOffset = kGdRenderingOffset + kGdRenderingDwords * 4;
inline constexpr uint32_t kGdStreamBytes = kGdBinningOffset + kGdBinningDwords * 4;
static_assert(kGdRenderingOffset % 4096 == 0 && kGdBinningOffset % 4096 == 0);

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without a colour image of this device, images of different sizes, a gap in the targets, a target sampled in the pass
  BadDraw,          // a draw outside a pass, without a pipeline, vertex buffer or viewport-able target, with a pipeline whose targets the pass lacks
  StateRefused,     // a state the register fields cannot hold, a program that does not link for the pass's formats, a framebuffer GMEM refuses
  TextureRefused,   // an unbound unit the pipeline samples, a texture or sampler the texture unit cannot take
  TooLarge,         // one draw does not fit an empty stream
  OutOfMemory,
  SubmitRefused,    // AdrenoA3xxGpu::submit did not take the job
  JobFailed,        // the job hung or faulted (the GPU was recovered), or its wait timed out
  Unsupported,      // a command whose feature the device does not offer (queries, compute, copies, resolves, instancing, lines, ...)
};
const char* gd_failure_name(GdFailure failure);

// How much one batch may hold: the defaults are the stream memory's sizes; smaller values (the tests use them to split passes after a few draws)
// are taken, larger ones are clamped.
struct GdLimits {
  uint32_t rendering_dwords = kGdRenderingDwords;
  uint32_t binning_dwords = kGdBinningDwords;
  bool allow_binning = true;   // false: every draw is replayed in every bin without the VSC (11.10)
};

class AdrenoA3xxGdBuffer;
class AdrenoA3xxGdImage;
class AdrenoA3xxGdShaderModule;
class AdrenoA3xxGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class AdrenoA3xxGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class AdrenoA3xxGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `gmem_bytes`: the GMEM the batches may use (the chip's, or 0 when an A330 / A305B got none from OCMEM: bypass rendering only).
  AdrenoA3xxGraphicsDevice(allocators::IAllocator& allocator, AdrenoA3xxGpu& gpu, const ChipConfig& chip, uint32_t gmem_bytes, const GdLimits& limits = {});
  ~AdrenoA3xxGraphicsDevice();
  AdrenoA3xxGraphicsDevice(const AdrenoA3xxGraphicsDevice&) = delete;
  AdrenoA3xxGraphicsDevice& operator=(const AdrenoA3xxGraphicsDevice&) = delete;

  // Compiles the internal programs (solid, blit, depth blit, the clears) and allocates the stream memory and the kernel buffers. False: the GPU is
  // not running, a program did not compile or memory ran out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images (the A3xx has no display engine: the SoC's MDP does that, section 12). Null: present() refuses.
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
  uint64_t jobs_submitted() const { return jobs_; }
  uint64_t batches_bypass() const { return bypass_batches_; }
  uint64_t batches_binned() const { return binned_batches_; }
  uint32_t gpu_address(const graphics::IBuffer* buffer) const;
  uint32_t gpu_address(const graphics::IImage* image) const;
  uint32_t stream_address() const { return streams_.gpu_address(); }
  // The shader compiler's message for the last create_shader_module() that failed ("" when none did).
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
  [[nodiscard]] bool compile_internal(const char* text, gpu::ShaderBackendStage stage, GpuBuffer& code, gpu::ShaderMetadata& metadata,
                                      ShaderInfo& info);

  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool start_batch(Pass& p, bool first);
  [[nodiscard]] bool emit_clear(Pass& p);
  [[nodiscard]] bool draw(Pass& p, const DrawState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool emit_draw_state(adreno_cs::StreamWriter& out, Pass& p, const DrawState& s, const ProgramState& program, bool binning);
  [[nodiscard]] bool run_batch(Pass& p);
  [[nodiscard]] bool run_job(uint32_t dwords);

  allocators::IAllocator& allocator_;
  AdrenoA3xxGpu& gpu_;
  ChipConfig chip_;
  uint32_t gmem_bytes_;
  GdLimits limits_;
  adreno_ir3::AdrenoIr3ShaderBackend backend_;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  bool ready_ = false;
  FixedString<40> name_;

  // The internal programs (AdrenoA3xxGmem's blit shaders and the clears: COLOR[0..n-1] = c0 for n targets).
  static constexpr uint32_t kInternalShaders = 5 + kGdColorTargets;
  GpuBuffer internal_code_[kInternalShaders];
  gpu::ShaderMetadata internal_metadata_[kInternalShaders];
  ShaderInfo internal_info_[kInternalShaders];
  GmemShaders gmem_shaders_;
  GpuBuffer blit_vertices_, scratch_, vsc_size_;
  GpuBuffer pipe_data_[kVscPipes];
  uint32_t pipe_addresses_[kVscPipes] = {};
  GpuBuffer streams_;   // batch IB, rendering stream, binning stream
  List<uint32_t> batch_;
  List<uint32_t> rendering_;
  List<uint32_t> binning_;
  List<uint32_t> scratch_words_;     // one draw's rendering packets before they join the stream
  List<uint32_t> scratch_binning_;   // and its binning packets
  uint32_t constant_words_[kStageConstantVec4 * 4] = {};   // one stage's push constants as dwords

  Hive<AdrenoA3xxGdBuffer> buffers_;
  Hive<AdrenoA3xxGdImage> images_;
  Hive<AdrenoA3xxGdShaderModule> modules_;
  Hive<AdrenoA3xxGdPipeline> pipelines_;
  Hive<AdrenoA3xxGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0, bypass_batches_ = 0, binned_batches_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::adreno_a3xx

#endif  // !__aarch64__
