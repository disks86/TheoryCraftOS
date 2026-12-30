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

// The 3D device of an AGX GPU (graphics::IGraphicsDevice, contract DriverArchitecture.md 4.3; Agx.md 18), built on the unit's user-space
// side: AgxClient (the render node as Mesa opens it), AgxGraphicsPipeline (shader linking), AgxPassEncoder (one render command) and
// AgxArena (the GPU memory of a submit).
//
//   buffers     VM-private GEM objects in the client's general heap. Their pages are not contiguous for the CPU, so a buffer keeps a CPU copy:
//               map() is the copy, unmap()/unmap_range() write it into the object, read_back() reads the object into it.
//   images      2D colour images of B8G8R8A8Unorm or R8G8B8A8Unorm (GPU-tiled, with mip levels when sampled) and D32Float depth images
//               (Z32_FLOAT, GPU-tiled) with an optional separate S8 stencil image. Colour images are read and written by the CPU level by level
//               through agx_element_offset (0xAARRGGBB in both formats: B8G8R8A8 stores B, G, R, A in memory).
//   shaders     TGSI compiled by AgxShaderBackend: vertex programs standalone, fragment programs as the piece the epilog completes. A
//               fragment module is compiled again for a pipeline with more than one colour target (COLOR[0] written to all).
//   pipelines   AgxGraphicsPipeline (the vertex prolog for the pipeline's attribute formats, the varyings, the fragment variants by the pass's
//               formats) with the raster state of agx_raster_pipeline and the blend state of each target.
//   submit()    each render pass is one SUBMIT of one render command: the pass's setup from its images, each draw resolved from the bindings
//               then in force (agx_resolve_draw) and encoded (AgxPassEncoder), the command buffer submitted and waited for (AgxClient).
//               Binding commands outside a pass carry into the next one.
//   present()   the image's pixels to the display set with set_display().
//
// What it offers (DeviceInfo): triangles, lines and points; instancing with step rates; blending with every factor but the dual-source ones
// and the blend constant; up to 8 colour targets with independent blending; every address mode with the three standard border colours and
// separate magnification filters; fill modes, depth bias, depth clamping and back-face stencil (kFeature2RasterizerState) but not point
// fill; the last vertex as provoking vertex; the stencil test on a D32Float image with a stencil plane. Vertex attributes take the formats
// of the vertex prolog (Float1..4, the 8/16/32-bit integer and normalised types, Half, the 10:10:10:2 formats); the BGRA, BGRX and
// 11:11:10 float formats are refused, so kFeatureVertexFormats is not offered. Nothing else (queries, compute, resolves, copies,
// multisampling, layers, storage) is offered: those commands fail the submit with AgxGdFailure::Unsupported.
//
// Conventions: Vulkan's (clip-space depth 0..1, +Y down, winding judged on screen), as the interface's. Nothing here has run on an AGX GPU
// (status file). Not thread-safe (ScheduledDevice serialises the calls, contract 4.3).
//
// The interface header declares virtual functions with float parameters, which the AArch64 kernel (-mgeneral-regs-only) cannot compile: on
// AArch64 this file is empty until it can (integration request R5 in the status file); the host tests build it. Nothing here computes in
// floating point: floats are read as bit patterns and converted with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define AGX_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxClient.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxCodeHeap.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxLinker.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxGdMaxDimension = kAgxImageMaxDimension;   // 16384 (the pass and the image layouts)
inline constexpr uint32_t kAgxGdPushConstantBytes = 256 * 16;          // CONST[0..255]
inline constexpr uint32_t kAgxGdTextureUnits = graphics::kMaxTextureUnits;
inline constexpr uint32_t kAgxGdColorTargets = kAgxMaxRenderTargets;

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up).
enum class AgxGdFailure : uint8_t {
  None = 0,
  NotRecorded,     // the command buffer is not one of this device's, or its recording failed
  BadPass,         // a pass without a colour image of this device, images of different sizes, a target bound as a texture, a pass not ended
  BadDraw,         // a draw outside a pass, without a pipeline, with fewer targets than its pipeline writes, or reading past its buffers
  StateRefused,    // the pass, the linker or the encoder refused the state (status() says how)
  TextureRefused,  // a bound texture the device cannot sample, or an unbound unit the pipeline samples
  OutOfMemory,
  JobFailed,       // the render command failed or did not complete (status() is its error)
  Unsupported,     // a command or a state whose feature the device does not offer
};
const char* agx_gd_failure_name(AgxGdFailure failure);

class AgxGdBuffer;
class AgxGdImage;
class AgxGdShaderModule;
class AgxGdPipeline;
class AgxGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

// What the last pass did (for the tests and the log).
struct AgxGdPassRecord {
  uint32_t draws = 0;              // draws encoded (draws of no vertices or instances are skipped)
  AgxPassInfo info;                // the encoder's (stream, arrays, tile programs, the render command)
};

class AgxGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `client` must be open and stay so while the device lives.
  AgxGraphicsDevice(allocators::IAllocator& allocator, AgxClient& client);
  ~AgxGraphicsDevice();
  AgxGraphicsDevice(const AgxGraphicsDevice&) = delete;
  AgxGraphicsDevice& operator=(const AgxGraphicsDevice&) = delete;

  // Checks the client (open, a generation-13 or later GPU); Invalid otherwise. Nothing is allocated before the first resource.
  [[nodiscard]] Status initialize();
  bool ready() const { return ready_; }
  void set_display(hardware::IGraphicsProcessingUnit* display) { display_ = display; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kAgxGdMaxDimension; }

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

  // --- For the tests and the log.
  AgxGdFailure failure() const { return failure_; }
  Status status() const { return status_; }                    // the unit's error behind the last failure (Ok when none)
  const char* message() const { return message_; }              // the last shader, link or pipeline refusal
  uint64_t passes_run() const { return passes_; }
  const AgxGdPassRecord& last_pass() const { return last_pass_; }
  ConstByteView last_command_buffer() const { return cmdbuf_.view(); }
  const AgxArena& general_arena() const { return general_; }
  const AgxArena& usc_arena() const { return usc_; }
  const AgxCodeHeap& code_heap() const { return heap_; }
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t stencil_address(const graphics::IImage* image) const;
  const AgxImagePlan* plan(const graphics::IImage* image) const;
  const AgxImageDesc* image_desc(const graphics::IImage* image) const;
  uint32_t live_objects() const;   // buffers, images, modules, pipelines and command buffers

 private:
  struct Bindings;
  friend class AgxGdBuffer;
  friend class AgxGdImage;
  friend class AgxGdShaderModule;
  friend class AgxGdPipeline;

  bool fail(AgxGdFailure failure, Status status = Status::Ok, uint32_t line = __builtin_LINE()) {
    if (failure_ == AgxGdFailure::None) {
      failure_ = failure;
      status_ = status;
      failure_line_ = line;
    }
    return false;
  }
  // The failure a unit status maps to (OutOfMemory, Unsupported, otherwise `otherwise`).
  bool fail_status(Status status, AgxGdFailure otherwise, uint32_t line = __builtin_LINE());

  [[nodiscard]] bool bind(Bindings& b, const graphics::RecordedCommand& c, ConstByteView constants);
  [[nodiscard]] bool run_pass(const graphics::RecordedCommands& list, uint64_t begin, uint64_t end, ConstByteView constants, Bindings& b);
  [[nodiscard]] bool draw(AgxPassEncoder& pass, const AgxPassSetup& setup, Bindings& b, const graphics::RecordedCommand& c);

  allocators::IAllocator& allocator_;
  AgxClient& client_;
  AgxShaderBackend backend_;
  AgxCodeHeap heap_;
  AgxArena general_, usc_;
  ByteBuffer cmdbuf_;
  bool ready_ = false;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  Hive<AgxGdBuffer> buffers_;
  Hive<AgxGdImage> images_;
  Hive<AgxGdShaderModule> modules_;
  Hive<AgxGdPipeline> pipelines_;
  Hive<AgxGdCommands> recorders_;
  AgxGdFailure failure_ = AgxGdFailure::None;
  Status status_ = Status::Ok;
  uint32_t failure_line_ = 0;
  const char* message_ = "";
  uint64_t passes_ = 0;
  AgxGdPassRecord last_pass_;
};

}  // namespace hardware::agx

#endif  // !__aarch64__
