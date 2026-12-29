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

// The 3D device of an A7xx (graphics::IGraphicsDevice, contract DriverArchitecture.md 4.3) on the unit's 3D modules (docs/Hardware/Qualcomm/
// AdrenoA7xx.md 11 with the A6xx 3D sections it takes): buffers and images in GPU memory (images TILE6_3 as AdrenoA7xxLayout lays them out,
// uncompressed), shader modules compiled by the Ir3 backend of make_shader_backend(), pipelines whose state AdrenoA7xxState emits, command buffers
// recorded by graphics::CommandRecorder and turned into command streams at submit().
//
// A job. submit() makes one job per render pass: the main buffer (IB1) starts with the command-stream start state (7.5, 7.6:
// build_start_state with the chip's static registers), then the pass of AdrenoA7xxPass::emit_render_pass: GMEM rendering without hardware
// binning, in the bins gmem_layout() gives for the pass's attachments (11.3) under the GMEM CCU placement (11.4), each bin loading or clearing
// its attachments, calling the pass's draw buffer (IB2) and storing them. The draw buffer holds every draw's state (the program, raster, blend,
// viewport, vertex buffers, textures and constants that changed) and its draw packet. The job's buffers live in GPU memory allocated for it and
// released when it is done; submit() waits for each job (IAdrenoA7xxGdQueue::run).
//
// What it takes (DeviceInfo): triangles, lines and points (kFeatureLines); instanced draws with per-instance attributes and step rates
// (kFeatureInstancing); blending with every factor but the dual-source ones, the blend constant and the depth comparison (kFeatureBlendState);
// up to 8 colour targets (kFeatureMultipleTargets) with blend state per target (kFeatureIndependentBlend); the stencil test on a D32Float image
// with a stencil plane (Z32_FLOAT with the separate S8 plane); colour images of B8G8R8A8Unorm or R8G8B8A8Unorm (the CPU sees 0xAARRGGBB in
// both), sampled with mip levels, nearest or linear filters and the repeat, clamp-to-edge and mirrored-repeat modes; vertex attributes of
// Float1 .. Float4 from up to 8 buffers; push constants up to 256 vec4. Compute (kFeatureCompute) is not offered: the Ir3 backend compiles
// vertex and fragment shaders only (status file, integration request); AdrenoA7xxPass::emit_dispatch is the dispatch path it would use.
//
// Conventions: the interface's are Vulkan's (clip-space depth 0..1, +Y down, winding judged on screen). The viewport is scale (w/2, h/2,
// max - min) and offset (x + w/2, y + h/2, min); FRONT_CW says a clockwise front as the window shows it. Neither has run on an A7xx (status file).
//
// Not thread-safe (ScheduledDevice serialises the calls, contract 4.3). The interface header needs floating-point registers that the AArch64
// kernel is built without (-mgeneral-regs-only): on AArch64 this file is empty and the registration offers no graphics_device(), as the A4xx and
// A2xx units do (integration request in the status file). Nothing here computes in floating point: floats are read as their bit patterns and
// handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define ADRENO_A7XX_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a7xx {

class AdrenoA7xxDevice;

inline constexpr uint32_t kGdMaxDimension = 16384;          // the 14-bit window and scissor coordinates
inline constexpr uint32_t kGdPushConstantBytes = 256 * 16;  // CONST[0..255]
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexBuffers = 8;             // graphics::kMaxVertexBuffers
inline constexpr uint32_t kGdVaryings = 16;
inline constexpr uint32_t kGdColorTargets = 8;
inline constexpr uint32_t kGdMainIbDwords = 64 * 1024;      // one job's main buffer
inline constexpr uint32_t kGdBorderColorBytes = 4096;       // TPL1_GFX/CS_BORDER_COLOR_BASE (no custom border colours: zeroes)

// Where a job runs: the device's GPU memory and its ring. run() submits the main buffer and waits for it; false when the submission was refused,
// failed, or did not finish in time.
class IAdrenoA7xxGdQueue {
 public:
  virtual adreno_gmu::IAdrenoGmuGpuMemory& memory() = 0;
  [[nodiscard]] virtual bool run(uint64_t address, uint32_t dwords) = 0;

 protected:
  IAdrenoA7xxGdQueue() = default;
  ~IAdrenoA7xxGdQueue() = default;
};

// The queue of a running AdrenoA7xxDevice: ring 0 in the kernel's address space (section 10.3), waiting up to `timeout_us` for each job.
class AdrenoA7xxDeviceQueue final : public IAdrenoA7xxGdQueue {
 public:
  explicit AdrenoA7xxDeviceQueue(AdrenoA7xxDevice& device, uint64_t timeout_us = 10'000'000) : device_(device), timeout_us_(timeout_us) {}
  adreno_gmu::IAdrenoGmuGpuMemory& memory() override;
  [[nodiscard]] bool run(uint64_t address, uint32_t dwords) override;

 private:
  AdrenoA7xxDevice& device_;
  uint64_t timeout_us_;
};

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,     // the command buffer is not one of this device's, or its recording failed
  BadPass,         // a pass without a colour image of this device, images of different sizes, a target bound as a texture, a pass not ended
  BadDraw,         // a draw outside a pass, without a pipeline or a vertex buffer it reads, or reading past its buffers
  StateRefused,    // a state the hardware fields cannot hold (an emitter refused it), or a pass whose bins do not fit GMEM
  TextureRefused,  // a bound texture the device cannot sample, or an unbound unit the pipeline samples
  OutOfMemory,
  JobFailed,       // the queue did not run the job
  Unsupported,     // a command whose feature the device does not offer (queries, compute, resolves, copies, ...)
};
const char* gd_failure_name(GdFailure failure);

class AdrenoA7xxGdBuffer;
class AdrenoA7xxGdImage;
class AdrenoA7xxGdShaderModule;
class AdrenoA7xxGdPipeline;
class AdrenoA7xxGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class AdrenoA7xxGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  AdrenoA7xxGraphicsDevice(allocators::IAllocator& allocator, const ChipConfig& chip, IAdrenoA7xxGdQueue& queue);
  ~AdrenoA7xxGraphicsDevice();
  AdrenoA7xxGraphicsDevice(const AdrenoA7xxGraphicsDevice&) = delete;
  AdrenoA7xxGraphicsDevice& operator=(const AdrenoA7xxGraphicsDevice&) = delete;

  // The shader backend, the GMEM budget, the tiling parameters and the border-colour buffer. False: the chip is not an A7xx with a CCU
  // placement (A702), or memory ran out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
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
  uint64_t jobs_run() const { return jobs_; }
  const GmemLayout& last_bins() const { return last_bins_; }
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t stencil_address(const graphics::IImage* image) const;
  const SurfaceLayout* layout(const graphics::IImage* image) const;
  const TileSwizzle& swizzle() const { return swizzle_; }
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct PassState;
  friend class AdrenoA7xxGdBuffer;
  friend class AdrenoA7xxGdImage;
  friend class AdrenoA7xxGdShaderModule;
  friend class AdrenoA7xxGdPipeline;

  [[nodiscard]] bool allocate(uint64_t bytes, adreno_gmu::GpuBuffer* out);
  void release(adreno_gmu::GpuBuffer& buffer);
  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass, uint32_t textured_draws);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c);
  [[nodiscard]] bool emit_textures(PassState& s);
  [[nodiscard]] bool run_pass(PassState& s);
  // Releases what a submit() that stops early still holds (the pass's descriptor tables) and gives `ok` back.
  bool done_submit(PassState& s, bool ok);

  allocators::IAllocator& allocator_;
  const ChipConfig& chip_;
  IAdrenoA7xxGdQueue& queue_;
  bool ready_ = false;
  adreno_ir3::ChipInfo isa_{};
  UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> backend_;
  TileSwizzle swizzle_{};
  uint32_t gmem_usable_ = 0;
  adreno_gmu::GpuBuffer border_{};
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  List<uint32_t> main_;
  List<uint32_t> draws_;
  Hive<AdrenoA7xxGdBuffer> buffers_;
  Hive<AdrenoA7xxGdImage> images_;
  Hive<AdrenoA7xxGdShaderModule> modules_;
  Hive<AdrenoA7xxGdPipeline> pipelines_;
  Hive<AdrenoA7xxGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  GmemLayout last_bins_{};
  const char* shader_message_ = "";
};

}  // namespace hardware::adreno_a7xx

#endif  // !__aarch64__
