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

// The 3D device of an A4xx (graphics::IGraphicsDevice, contract section 4.3; checklist K2) on the user-side modules of
// docs/Hardware/Qualcomm/AdrenoA4xx.md 11: buffers and images in GPU memory of AdrenoA4xxGpu (linear layout, AdrenoA4xxTexture), shader modules
// compiled by AdrenoA4xxShader (ir3 in its A4xx mode), pipelines whose program registers AdrenoA4xxProgram emits, and command buffers recorded by
// graphics::CommandRecorder and turned into A4xx command streams at submit().
//
// What a render pass becomes. Its clears and draws go into one rendering command buffer (IB2): at its start, and after every clear, every state is
// emitted (the per-bin restore and resolve programs load state of their own). A clear is a rectangle of the solid program of AdrenoA4xxBlit drawn
// over the whole pass, with the colour in its constant, the depth from the viewport's z offset and the stencil with REPLACE.
//
//   - Tiled (GMEM), on parts whose GMEM is on the chip (A405): the bins of AdrenoA4xxBins.layout_bins; with hardware binning (its conditions) every
//     draw is recorded a second time with the binning-pass program into the binning command buffer and the rendering buffer's draw initiators are
//     patched to USE_VISIBILITY. The main buffer (IB1): batch start, tile setup, then per bin in the serpentine order tile prep, the restore of the
//     targets whose contents are needed (a target that the pass does not clear), render prep, a call of the rendering buffer, and the resolve of every
//     target (depth, stencil plane, colour).
//   - System memory (bypass), on the parts whose GMEM is OCMEM (A418, A420, A430), until the OCMEM driver exists (checklist E4): batch start, the
//     system-memory setup with the colour target's address, a call of the rendering buffer. A4xx has no depth buffer in system memory
//     (RB_DEPTH_INFO holds a GMEM offset), so these parts offer no depth images.
//
// A rendering buffer that would pass its size ends the frame there: the frame is run, and the pass goes on in a new frame that restores every target.
// A main buffer that would pass its size is run as a job of its own; the next job starts with the batch start and tile setup again. Every job is one
// submission, and submit() waits for its fence.
//
// What it takes (DeviceInfo): triangles, lines and points (kFeatureLines); blending with every factor but the dual-source ones, the blend constant and
// the depth comparison (kFeatureBlendState); the stencil test on a D32Float image with a stencil plane (Z32_FLOAT with the separate S8 plane, GMEM
// parts only); one colour target of B8G8R8A8 or R8G8B8A8 (the CPU sees 0xAARRGGBB in both: R8G8B8A8 has its red and blue swapped on the way);
// textures of those formats with mip levels, nearest or linear filters and the repeat, clamp-to-edge and mirrored-repeat modes; up to 8 vertex
// buffers of every attribute format the vertex fetcher reads; push constants up to the fragment shader's constant area (248 vec4); one instance
// per draw.
//
// Conventions: the interface's are Vulkan's (clip-space depth 0..1, +Y down, winding judged on screen). The viewport is scale (w/2, h/2, max - min)
// and offset (x + w/2, y + h/2, min) with the [0, 1] depth convention of GRAS_CL_CLIP_CNTL, and FRONT_CW says a clockwise front as the window
// shows it. Neither has run on an A4xx (status file).
//
// Not thread-safe (ScheduledDevice serialises the calls, contract 4.3). The interface header needs floating-point registers that the AArch64 kernel
// is built without (-mgeneral-regs-only): on AArch64 this file is empty and AdrenoA4xxRegistration offers no graphics_device(), as the A2xx and
// VivGc units do (integration request in the status file). Nothing here computes in floating point: floats are read as their bit patterns and
// handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define ADRENO_A4XX_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxBins.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a4xx {

inline constexpr uint32_t kGdMaxDimension = 8192;            // the render targets' 14-bit fields and the 15-bit texture fields hold more
inline constexpr uint32_t kGdPushConstantBytes = 248 * 16;   // the fragment shader's constant area (kFsConstantUnits x 4 vec4)
inline constexpr uint32_t kGdTextureUnits = 16;              // kMaxSamplers
inline constexpr uint32_t kGdVertexBuffers = 8;              // graphics::kMaxVertexBuffers
inline constexpr uint32_t kGdVaryings = 16;
inline constexpr uint32_t kGdDrawIbDwords = 64 * 1024;       // a frame's rendering buffer (and its binning buffer)
inline constexpr uint32_t kGdMainIbDwords = 64 * 1024;       // one job's main buffer
inline constexpr uint64_t kGdWaitUs = 10'000'000;            // what submit() waits for one job

// Where the parts of a job lie in the device's stream memory.
inline constexpr uint32_t kGdMainOffset = 0;
inline constexpr uint32_t kGdDrawOffset = kGdMainOffset + kGdMainIbDwords * 4;
inline constexpr uint32_t kGdBinningOffset = kGdDrawOffset + kGdDrawIbDwords * 4;
inline constexpr uint32_t kGdStreamBytes = kGdBinningOffset + kGdDrawIbDwords * 4;
// The helper buffer: the resolve rectangle, the restore coordinates, the clear quad (4 vertices of 4 binary32).
inline constexpr uint32_t kGdRectOffset = 0;
inline constexpr uint32_t kGdCoordinatesOffset = 64;
inline constexpr uint32_t kGdQuadOffset = 128;
inline constexpr uint32_t kGdHelperBytes = 4096;
// The visibility streams: the 4 KiB size buffer, then one 256 KiB stream buffer per VSC pipe.
inline constexpr uint32_t kGdVscBytes = kVscSizeBufferBytes + kVscPipes * kVscPipeDataBytes;

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,     // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,         // a pass without a colour or depth image of this device, images of different sizes, a target bound as a texture
  BadDraw,         // a draw outside a pass, without a pipeline or vertex buffer, or reading past its buffers
  StateRefused,    // a state the hardware fields cannot hold (an emitter refused it), or a draw that does not fit an empty rendering buffer
  TextureRefused,  // a bound texture the sampler cannot read with the given sampler state, or an unbound unit the pipeline samples
  OutOfMemory,
  SubmitRefused,   // AdrenoA4xxGpu::submit did not take the job
  JobFailed,       // the job hung or faulted (the GPU was recovered), or its wait timed out
  Unsupported,     // a command whose feature the device does not offer (queries, compute, resolves, copies, instancing, ...)
};
const char* gd_failure_name(GdFailure failure);

enum class GdMode : uint8_t { Auto, Gmem, SystemMemory };

struct GdOptions {
  // Auto: GMEM where the GMEM is on the chip (A405), system memory where it is OCMEM (ChipInfo::uses_ocmem), which no driver sets up yet (E4).
  GdMode mode = GdMode::Auto;
  // How much one frame and one job may hold: the defaults are the stream memory's sizes; smaller values (the tests use them to split frames and jobs)
  // are taken, larger ones are clamped to the defaults.
  uint32_t draw_ib_dwords = kGdDrawIbDwords;
  uint32_t main_ib_dwords = kGdMainIbDwords;
};

class AdrenoA4xxGdBuffer;
class AdrenoA4xxGdImage;
class AdrenoA4xxGdShaderModule;
class AdrenoA4xxGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class AdrenoA4xxGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class AdrenoA4xxGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  AdrenoA4xxGraphicsDevice(allocators::IAllocator& allocator, AdrenoA4xxGpu& gpu, const GdOptions& options = {});
  ~AdrenoA4xxGraphicsDevice();
  AdrenoA4xxGraphicsDevice(const AdrenoA4xxGraphicsDevice&) = delete;
  AdrenoA4xxGraphicsDevice& operator=(const AdrenoA4xxGraphicsDevice&) = delete;

  // The restore and resolve programs, the helper buffer, the stream memory and (GMEM) the visibility streams. False: the GPU is not running, the
  // programs did not compile, or memory ran out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  bool tiled() const { return gmem_; }
  // Where present() shows images (A4xx has no display engine: the SoC's display controller, section 12). Null: present() refuses.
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
  uint64_t frames_run() const { return frames_; }
  uint32_t last_bins() const { return last_bins_; }           // bins of the last tiled frame
  bool last_binning() const { return last_binning_; }         // whether it used hardware binning
  // The GPU address of a resource of this device (0 for anything else); of a depth image the depth plane, stencil_address() its S8 plane.
  uint32_t gpu_address(const graphics::IBuffer* buffer) const;
  uint32_t gpu_address(const graphics::IImage* image) const;
  uint32_t stencil_address(const graphics::IImage* image) const;
  uint32_t stream_address() const { return streams_.gpu; }
  uint32_t helper_address() const { return helper_.gpu; }
  // The shader compiler's message for the last create_shader_module() that failed ("" when none did).
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct PassState;
  friend class AdrenoA4xxGdBuffer;
  friend class AdrenoA4xxGdImage;
  friend class AdrenoA4xxGdShaderModule;

  [[nodiscard]] bool allocate(uint64_t bytes, GpuBuffer* out);
  void release(GpuBuffer& buffer);
  void release_device_memory();
  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass);
  // Starts a frame of the pass: the bins (GMEM) and which targets are restored. `clears`: the pass whose clears the frame starts with (its first frame
  // only); null for a frame that goes on with the pass and restores every target.
  [[nodiscard]] bool plan_frame(PassState& s, const graphics::RenderPassBegin* clears);
  [[nodiscard]] bool emit_clear(PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c);
  // One draw's packets (states that are dirty, the vertex fetch, the draw) for the rendering or the binning buffer.
  [[nodiscard]] bool emit_draw_packets(adreno_cs::StreamWriter& w, PassState& s, const graphics::RecordedCommand& c, bool binning, DrawPositions* positions);
  [[nodiscard]] bool emit_clear_packets(adreno_cs::StreamWriter& w, PassState& s, const graphics::RenderPassBegin& pass, bool binning,
                                        DrawPositions* positions);
  // Appends what `build` writes to the rendering (and with binning the binning) buffer, running the frame first when it does not fit.
  template <typename Build>
  [[nodiscard]] bool append_to_frame(PassState& s, Build&& build, bool is_clear);
  [[nodiscard]] bool run_frame(PassState& s, bool more);
  [[nodiscard]] bool run_tiled(PassState& s);
  [[nodiscard]] bool run_job(uint32_t main_dwords);

  allocators::IAllocator& allocator_;
  AdrenoA4xxGpu& gpu_;
  GdMode mode_;
  uint32_t draw_ib_dwords_, main_ib_dwords_;
  const ChipInfo* chip_ = nullptr;
  bool gmem_ = false;
  bool ready_ = false;
  AdrenoA4xxBlitPrograms programs_;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  GpuBuffer code_;      // the restore and resolve programs
  GpuBuffer helper_;    // rectangle, restore coordinates, clear quad
  GpuBuffer streams_;   // main, rendering and binning buffers
  GpuBuffer vsc_;       // GMEM: the visibility streams
  List<uint32_t> main_;
  List<uint32_t> draws_;
  List<uint32_t> binning_;
  List<uint32_t> scratch_;          // one draw's rendering packets before they go into draws_
  List<uint32_t> scratch_binning_;  // ... and its binning packets
  List<uint32_t> tile_;             // one bin's packets before they go into main_
  DrawPositions positions_;         // the rendering buffer's draw initiators
  DrawPositions scratch_positions_;
  List<Bin> bins_;
  Hive<AdrenoA4xxGdBuffer> buffers_;
  Hive<AdrenoA4xxGdImage> images_;
  Hive<AdrenoA4xxGdShaderModule> modules_;
  Hive<AdrenoA4xxGdPipeline> pipelines_;
  Hive<AdrenoA4xxGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  uint64_t frames_ = 0;
  uint32_t last_bins_ = 0;
  bool last_binning_ = false;
  const char* shader_message_ = "";
};

}  // namespace hardware::adreno_a4xx

#endif  // !__aarch64__
