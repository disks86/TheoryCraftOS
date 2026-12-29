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

// The 3D device of an A6xx (graphics::IGraphicsDevice, contract DriverArchitecture.md 4.3), built on the unit's user-space library
// (docs/Hardware/Qualcomm/AdrenoA6xx.md section 11):
//
//   resources       buffers and images in GPU memory; images laid out by AdrenoA6xxLayout (colour TILE6_3 where the part's UBWC row gives the
//                   bank swizzle the CPU copies need, linear otherwise; depth Z32_FLOAT TILE6_3 with the separate S8 plane), uncompressed
//   shaders         TGSI compiled by the Ir3 backend of make_shader_backend()
//   pipelines       the state AdrenoA6xxState emits (program, raster, blend), kept as values and emitted per pass
//   submit()        one job per render pass, in one GPU buffer of its own (the job arena): the draw buffer (the per-draw state as draw-state
//                   groups of 11.2, each body an IB of its own, bound with CP_SET_DRAW_STATE before the draw that needs it, every group at the
//                   first draw so that each bin replays the whole state), the framebuffer registers (AdrenoA6xxFramebuffer), and the pass
//                   itself: GMEM bins (AdrenoA6xxGmem's layout, the bin preamble, hardware binning when 11.3 step 5 allows it, loads, clears and
//                   stores through the resolve event of 11.7) or sysmem rendering (AdrenoA6xxRenderPass, clears with the 2D engine) when the
//                   attachments do not fit GMEM; both start with the state restore of 11.1. submit() waits for each job.
//   VSC overflow    after a binned job the overflow word is read (11.5 step 5.9): the stream pitch grows for later passes and the job runs again,
//                   since its bins missed primitives (at most kGdVscRetries times)
//   present()       the image's pixels to the display set with set_display()
//
// What it offers (DeviceInfo): triangles, lines and points (kFeatureLines); instanced draws with step rates (kFeatureInstancing); blending with
// every factor but the dual-source ones, the blend constant and the depth comparison (kFeatureBlendState); up to 8 colour targets
// (kFeatureMultipleTargets) with blend state per target (kFeatureIndependentBlend); the stencil test on a D32Float image with a stencil plane;
// colour images of B8G8R8A8Unorm or R8G8B8A8Unorm (the CPU sees 0xAARRGGBB in both) sampled with mip levels, nearest or linear filters and
// the repeat, clamp-to-edge and mirrored-repeat modes; vertex attributes Float1 .. Float4 from up to 8 buffers; push constants up to 256 vec4.
// Compute is not offered: the Ir3 backend compiles vertex and fragment shaders only (status file); AdrenoA6xxCommandStream's emit_dispatch is
// the dispatch path it would use.
//
// Conventions: the interface's are Vulkan's (clip-space depth 0..1, +Y down, winding judged on screen). The viewport is scale (w/2, h/2,
// max - min) and offset (x + w/2, y + h/2, min). Nothing here has run on an A6xx (status file).
//
// Not thread-safe (ScheduledDevice serialises the calls, contract 4.3). The interface header needs floating-point registers that the AArch64
// kernel is built without (-mgeneral-regs-only): on AArch64 this file is empty and the instance offers no graphics_device() (integration
// request in the status file). Nothing here computes in floating point: floats are read as bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define ADRENO_A6XX_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGmem.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a6xx {

class AdrenoA6xxGpu;
class AdrenoA6xxGpuMemory;

inline constexpr uint32_t kGdMaxDimension = 16384;             // the 14-bit window, scissor and resolve coordinates
inline constexpr uint32_t kGdPushConstantBytes = 256 * 16;     // CONST[0..255]
inline constexpr uint32_t kGdTextureUnits = 16;                // SB6_FS_TEX
inline constexpr uint32_t kGdVertexBuffers = 8;                // graphics::kMaxVertexBuffers
inline constexpr uint32_t kGdVaryings = 16;
inline constexpr uint32_t kGdColorTargets = 8;
inline constexpr uint32_t kGdMaxDrawStates = 32;               // max_draw_states on A6xx (11.2)
inline constexpr uint64_t kGdArenaStartBytes = 256 * 1024;     // a job's first arena; doubled while a job does not fit
inline constexpr uint64_t kGdArenaMaxBytes = 64ull << 20;
inline constexpr uint32_t kGdVscRetries = 4;
inline constexpr uint32_t kGdBorderColorBytes = 4096;          // TPL1_GFX/CS_BORDER_COLOR_BASE (no custom border colours: zeroes)
inline constexpr uint32_t kGdContextId = 1;                    // the kernel's own submissions (the file contexts start at 16)

// Where a job runs: GPU memory, the CPU cache maintenance of its CPU view, and the ring. run() submits the main buffer and waits for it; false
// when the submission was refused, failed, or did not finish in time.
class IAdrenoA6xxGdQueue {
 public:
  virtual adreno_gmu::IAdrenoGmuGpuMemory& memory() = 0;
  virtual void clean(ConstByteView bytes) = 0;        // CPU writes made visible to the GPU
  virtual void invalidate(ConstByteView bytes) = 0;   // GPU writes made visible to the CPU
  [[nodiscard]] virtual bool run(uint64_t address, uint32_t dwords) = 0;

 protected:
  IAdrenoA6xxGdQueue() = default;
  ~IAdrenoA6xxGdQueue() = default;
};

// The queue of a running AdrenoA6xxGpu: ring 0 in the kernel's address space (10.2), context kGdContextId, waiting up to `timeout_us` for
// each job; the CPU view of AdrenoA6xxGpuMemory is cacheable, so clean() and invalidate() are the DMA cache operations.
class AdrenoA6xxDeviceQueue final : public IAdrenoA6xxGdQueue {
 public:
  AdrenoA6xxDeviceQueue(AdrenoA6xxGpu& gpu, AdrenoA6xxGpuMemory& memory, uint64_t timeout_us = 10'000'000)
      : gpu_(gpu), memory_(memory), timeout_us_(timeout_us) {}
  adreno_gmu::IAdrenoGmuGpuMemory& memory() override;
  void clean(ConstByteView bytes) override;
  void invalidate(ConstByteView bytes) override;
  [[nodiscard]] bool run(uint64_t address, uint32_t dwords) override;

 private:
  AdrenoA6xxGpu& gpu_;
  AdrenoA6xxGpuMemory& memory_;
  uint64_t timeout_us_;
};

// The part the device draws on.
struct GdChip {
  const ChipEntry* entry = nullptr;   // the catalog row (revn, GMEM, quirks)
  uint32_t chip_id = 0;
  UbwcConfig ubwc;                    // the SoC's UBWC row (version none: colour images are linear, no bank swizzle is known)
};

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,     // the command buffer is not one of this device's, or its recording failed
  BadPass,         // a pass without a colour image of this device, images of different sizes, a target bound as a texture, a pass not ended
  BadDraw,         // a draw outside a pass, without a pipeline or a vertex buffer it reads, or reading past its buffers
  StateRefused,    // a state the hardware fields cannot hold (an emitter refused it)
  TextureRefused,  // a bound texture the device cannot sample, or an unbound unit the pipeline samples
  OutOfMemory,
  JobFailed,       // the queue did not run the job, or the VSC streams kept overflowing
  Unsupported,     // a command whose feature the device does not offer (queries, compute, resolves, copies, layers, levels ...)
};
const char* gd_failure_name(GdFailure failure);

// How passes render: Auto takes GMEM bins and falls back to sysmem when the attachments do not fit GMEM (Turnip's TU_DEBUG=sysmem and
// =gmem are the other two, for tests and bring-up).
enum class GdRendering : uint8_t { Auto, Sysmem, Gmem };

// What the last job did (for the tests and the log).
struct GdJobInfo {
  bool gmem = false;
  BinLayout bins;            // GMEM mode
  bool binning = false;
  uint32_t vsc_retries = 0;
  uint64_t arena_bytes = 0;
  uint32_t draws = 0;
  uint32_t state_groups = 0; // CP_SET_DRAW_STATE bindings written
};

class AdrenoA6xxGdBuffer;
class AdrenoA6xxGdImage;
class AdrenoA6xxGdShaderModule;
class AdrenoA6xxGdPipeline;
class AdrenoA6xxGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class AdrenoA6xxGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  AdrenoA6xxGraphicsDevice(allocators::IAllocator& allocator, const GdChip& chip, IAdrenoA6xxGdQueue& queue);
  ~AdrenoA6xxGraphicsDevice();
  AdrenoA6xxGraphicsDevice(const AdrenoA6xxGraphicsDevice&) = delete;
  AdrenoA6xxGraphicsDevice& operator=(const AdrenoA6xxGraphicsDevice&) = delete;

  // The device-table row, the stream device, the shader backend, the tiling parameters and the border-colour buffer. False: the chip has no
  // device-table or Ir3 row, its UBWC row is unusable, or memory ran out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  void set_display(hardware::IGraphicsProcessingUnit* display) { display_ = display; }
  void set_rendering(GdRendering rendering) { rendering_ = rendering; }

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
  const GdJobInfo& last_job() const { return last_job_; }
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t stencil_address(const graphics::IImage* image) const;
  const SurfaceLayout* layout(const graphics::IImage* image) const;
  const SurfaceLayout* stencil_layout(const graphics::IImage* image) const;
  const TilingConfig& tiling() const { return tiling_; }
  bool tiled_colour() const { return tiled_colour_; }
  const StreamDevice& stream_device() const { return device_; }
  const adreno_cs::VscLayout& vsc() const { return vsc_; }
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct Bindings;
  struct Pass;
  struct Arena;
  friend class AdrenoA6xxGdBuffer;
  friend class AdrenoA6xxGdImage;
  friend class AdrenoA6xxGdShaderModule;
  friend class AdrenoA6xxGdPipeline;

  [[nodiscard]] bool allocate(uint64_t bytes, adreno_gmu::GpuBuffer* out);
  void release(adreno_gmu::GpuBuffer& buffer);
  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }

  // Applies a command that is not a draw to the bindings (pipeline, buffers, textures, viewport, scissor, topology, constants). False with the
  // failure recorded for a command this device refuses.
  [[nodiscard]] bool bind(Bindings& b, const graphics::RecordedCommand& c, ConstByteView constants);
  // Runs the render pass of commands (begin, end) of `list` with the bindings at its start; `b` holds those at its end afterwards.
  [[nodiscard]] bool run_pass(const graphics::RecordedCommands& list, uint64_t begin, uint64_t end, ConstByteView constants, Bindings& b);
  // One attempt at building the pass's job in an arena of `bytes`; `overflow` is set when it did not fit (nothing else failed).
  [[nodiscard]] bool build_pass(Pass& p, Arena& a, const graphics::RecordedCommands& list, uint64_t begin, uint64_t end, ConstByteView constants,
                                Bindings& b);
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass, bool has_draws);
  [[nodiscard]] bool draw(Pass& p, Arena& a, Bindings& b, const graphics::RecordedCommand& c);
  [[nodiscard]] bool emit_pass_textures(Pass& p, Arena& a, const Bindings& b, uint64_t* textures, uint64_t* samplers);
  [[nodiscard]] bool finish_pass(Pass& p, Arena& a);

  allocators::IAllocator& allocator_;
  GdChip chip_;
  IAdrenoA6xxGdQueue& queue_;
  bool ready_ = false;
  GdRendering rendering_ = GdRendering::Auto;
  StreamDevice device_{};
  const tables::DeviceProperties* properties_ = nullptr;
  LayoutDevice layout_device_{};
  TilingConfig tiling_{};
  bool tiled_colour_ = false;
  adreno_ir3::ChipInfo isa_{};
  UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> backend_;
  uint32_t gmem_usable_ = 0;
  adreno_cs::VscLayout vsc_{};     // the stream pitches grown by overflows (pipes set per pass)
  adreno_gmu::GpuBuffer border_{};
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  List<uint32_t> draws_;   // the pass's draw buffer
  List<uint32_t> body_;    // one IB being built (a group body, the framebuffer, a resolve)
  List<uint32_t> main_;
  Hive<AdrenoA6xxGdBuffer> buffers_;
  Hive<AdrenoA6xxGdImage> images_;
  Hive<AdrenoA6xxGdShaderModule> modules_;
  Hive<AdrenoA6xxGdPipeline> pipelines_;
  Hive<AdrenoA6xxGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  uint64_t arena_bytes_ = kGdArenaStartBytes;
  GdJobInfo last_job_{};
  const char* shader_message_ = "";
};

}  // namespace hardware::adreno_a6xx

#endif  // !__aarch64__
