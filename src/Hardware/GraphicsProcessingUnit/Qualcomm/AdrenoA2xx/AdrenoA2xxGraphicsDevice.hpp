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

// The 3D device of an A2xx (graphics::IGraphicsDevice, contract section 4.3) on the GMEM renderer of docs/Hardware/Qualcomm/AdrenoA2xx.md 11:
// buffers and images in the GPU's MH MMU window, shader modules compiled by AdrenoA2xxShaderBackend, pipelines with their vertex fetches patched
// for the vertex layout (L3), command buffers recorded by graphics::CommandRecorder and turned into GMEM frames at submit().
//
// What a render pass becomes. A frame: the pass's clears (A22x, A20x or the A20x fast clear) and its draws go into one draw IB, the resolve of every
// stored surface into one resolve IB, and a main IB holds the restore sequence (7), the frame state and, per tile of the bin plan in serpentine
// order, the tile begin, the restore of the surfaces whose contents are needed (a target that is not cleared), the tile setup and calls of the two
// IBs (AdrenoA2xxTiling). The main IB goes to the ring as one job and submit() waits for its fence. A draw IB that would pass kGdDrawIbDwords ends
// the frame there: the frame is run, and the pass goes on in a new frame that restores every target first. A main IB that would pass kGdMainIbDwords
// is run as a job of its own and the next job starts again with the restore sequence and the frame state. The first draw of a draw IB, and the first
// after a clear, emits every state (the restore and the clears load programs and state of their own).
//
// A20x hardware binning (M1, AdrenoA2xxBinning). A frame of more than 2 tiles in at most 8 pipes bins: each draw that can (automatic indices, not
// points, at most 32766 vertices, a pipeline whose vertex shader has a binning variant) goes into the draw IB as CP_DRAW_INDX_BIN at the frame's
// vertex count so far, and its binning counterpart into the binning IB. The first job of the frame runs the binning pass (the stream and mapping
// constants, then every binned draw with the binning program) before the tiles, and each tile selects its code and its pipe's stream. A frame whose
// vertices pass the streams (kGdBinStreamBytes each) or whose binning IB is full does not bin: its CP_DRAW_INDX_BIN packets are rewritten in place
// into CP_DRAW_INDX, as Mesa does. Indexed, point and split draws are drawn without bin data in a binned frame.
//
// What it takes (DeviceInfo): triangles, lines and points (kFeatureLines); blending with every factor but the dual-source ones, the blend constant,
// the depth comparison (kFeatureBlendState); the stencil test on a depth image with a stencil plane (limits.stencil); one colour target of
// B8G8R8A8 or R8G8B8A8 (both kept as B8G8R8A8: the CPU sees 0xAARRGGBB either way, and a sampler reads them with the BGR swizzle), a D32Float depth
// target kept as 24/8 (D24S8); textures of the colour formats with mip levels, nearest or linear filters, repeat, clamp-to-edge and the two mirror
// modes; one vertex buffer of float, half-float, 8/16-bit normalised and BGRA8 attributes; up to 1024 bytes of push constants (CONST rows); one
// instance per draw.
//
// Conventions: the interface's are Vulkan's (clip-space depth 0..1, +Y down, winding judged on screen). The viewport is given as scale (w/2, h/2,
// max - min) and offset (x + w/2, y + h/2, min) with PA_CL_CLIP_CNTL.DX_CLIP_SPACE_DEF (z clipped to [0, w]); the front face is
// PA_SU_SC_MODE_CNTL.FACE = 1 for a clockwise front, read as the hardware sees the window (y down). Neither has run on an A2xx (status file).
//
// Not thread-safe (ScheduledDevice serialises the calls, contract section 4.3). The interface header needs floating-point registers that the
// AArch64 kernel is built without (-mgeneral-regs-only): on AArch64 this file is empty and AdrenoA2xxRegistration offers no graphics_device(),
// as the VivGc unit does (the integration request in the status file). Nothing here computes in floating point: floats are read as their bit
// patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define ADRENO_A2XX_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxBinning.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxClear.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxInternal.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxTiling.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a2xx {

inline constexpr uint32_t kGdMaxDimension = 8192;          // RB_COPY_DEST_OFFSET's 13 bits and the 2D texture WIDTH field
inline constexpr uint32_t kGdPushConstantBytes = 1024;     // 64 CONST rows (rows 64-66 are the reserved ones the compiler skips)
inline constexpr uint32_t kGdTextureUnits = 16;            // pixel-shader samplers read texture constants 0-15 (AdrenoA2xxCompiler)
inline constexpr uint32_t kGdVaryings = 14;                // GENERIC[0..13] (link locations 2-15)
inline constexpr uint32_t kGdDrawIbDwords = 64 * 1024;     // a frame's draw IB
inline constexpr uint32_t kGdMainIbDwords = 64 * 1024;     // one job's main IB
inline constexpr uint32_t kGdResolveIbDwords = 4 * 1024;   // the resolve IB (about 200 dwords are used)
inline constexpr uint32_t kGdTexcoordTiles = 4096;         // restore texture coordinates of one job's tiles (24 bytes each)
inline constexpr uint32_t kGdBinIbDwords = 64 * 1024;      // a frame's binning IB (the stream and mapping constants, then one entry per binned draw)
inline constexpr uint32_t kGdBinStreamBytes = 0x10000;     // one pipe's stream: the binned vertices of one frame (one byte each)
inline constexpr uint64_t kGdWaitUs = 10'000'000;          // what submit() waits for one job

// Where the parts of a job lie in the device's stream memory (read-only to the GPU).
inline constexpr uint32_t kGdMainOffset = 0;
inline constexpr uint32_t kGdDrawOffset = kGdMainOffset + kGdMainIbDwords * 4;
inline constexpr uint32_t kGdResolveOffset = kGdDrawOffset + kGdDrawIbDwords * 4;
inline constexpr uint32_t kGdTexcoordOffset = kGdResolveOffset + kGdResolveIbDwords * 4;
inline constexpr uint32_t kGdBinOffset = kGdTexcoordOffset + kGdTexcoordTiles * kHelperTexcoordsBytes;
inline constexpr uint32_t kGdStreamBytes = kGdBinOffset + kGdBinIbDwords * 4;
static_assert(kGdDrawOffset % 4096 == 0 && kGdResolveOffset % 4096 == 0 && kGdTexcoordOffset % 4096 == 0 && kGdBinOffset % 4096 == 0);

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,       // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,           // a pass without a colour or depth image of this device, images of different sizes, a target bound as a texture
  BadDraw,           // a draw outside a pass, without a pipeline or vertex buffer, or reading past its buffers
  StateRefused,      // a state the hardware fields cannot hold (a packet builder refused it), or a draw that does not fit an empty draw IB
  TextureRefused,    // a bound texture the sampler cannot read with the given sampler state, or an unbound unit the pipeline samples
  OutOfMemory,
  SubmitRefused,     // AdrenoA2xxGpu::submit did not take the job
  JobFailed,         // the job hung or faulted (the GPU was recovered), or its wait timed out
  Unsupported,       // a command whose feature the device does not offer (queries, compute, resolves, copies, instancing, ...)
};
const char* gd_failure_name(GdFailure failure);

// How much one frame and one job may hold: the defaults are the stream memory's sizes; smaller values (the tests use them to split frames and
// jobs with few draws and tiles) are taken, larger ones are clamped to the defaults.
struct GdLimits {
  uint32_t draw_ib_dwords = kGdDrawIbDwords;
  uint32_t main_ib_dwords = kGdMainIbDwords;
  uint32_t texcoord_tiles = kGdTexcoordTiles;
  uint32_t bin_ib_dwords = kGdBinIbDwords;
  uint32_t bin_vertices = kGdBinStreamBytes;   // binned vertices a frame may hold
  bool binning = true;                         // A20x hardware binning where a frame allows it
};

class AdrenoA2xxGdBuffer;
class AdrenoA2xxGdImage;
class AdrenoA2xxGdShaderModule;
class AdrenoA2xxGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class AdrenoA2xxGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class AdrenoA2xxGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  AdrenoA2xxGraphicsDevice(allocators::IAllocator& allocator, AdrenoA2xxGpu& gpu, const AdrenoA2xxShaderBackend& backend, const GdLimits& limits = {});
  ~AdrenoA2xxGraphicsDevice();
  AdrenoA2xxGraphicsDevice(const AdrenoA2xxGraphicsDevice&) = delete;
  AdrenoA2xxGraphicsDevice& operator=(const AdrenoA2xxGraphicsDevice&) = delete;

  // The internal programs, the helper buffer and the stream memory, mapped. False: the GPU is not running, or memory ran out; nothing works then and
  // nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images (A2xx has no display engine: the SoC's display controller, section 12). Null: present() refuses.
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
  uint64_t frames_binned() const { return frames_binned_; }
  uint32_t bin_stream_address() const { return bin_streams_address_; }
  // The GPU address of a resource of this device (0 for anything else).
  uint32_t gpu_address(const graphics::IBuffer* buffer) const;
  uint32_t gpu_address(const graphics::IImage* image) const;
  uint32_t helper_address() const { return helper_address_; }
  uint32_t stream_address() const { return stream_address_; }
  // The shader compiler's message for the last create_shader_module() that failed ("" when none did).
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct PassState;
  friend class AdrenoA2xxGdBuffer;
  friend class AdrenoA2xxGdImage;

  // A resource's memory below 4 GiB, mapped into the GPU's window; false (nothing kept) when memory or address space ran out.
  [[nodiscard]] bool allocate_mapped(uint64_t bytes, Access access, driver::DmaBuffer* memory, uint32_t* gpu_address);
  void release_mapped(driver::DmaBuffer& memory, uint32_t gpu_address);
  void release_device_memory();
  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass);
  // Plans the frame (bins, surfaces) for the pass's targets. `clears`: the pass whose clears the frame starts with (its first frame only); null for
  // a frame that goes on with the pass and restores every target.
  [[nodiscard]] bool plan_frame(PassState& s, const graphics::RenderPassBegin* clears);
  [[nodiscard]] bool emit_clears(PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c);
  // The draw's packets into `w`; a binned draw also writes its binning-IB entry into bin_scratch_ and sets `bin_at` to the CP_DRAW_INDX_BIN's dword
  // in `w` (UINT32_MAX for a draw without bin data).
  [[nodiscard]] bool emit_draw_states(StreamWriter& w, PassState& s, const graphics::RecordedCommand& c, bool indexed, uint32_t& bin_at);
  [[nodiscard]] bool emit_bin_entry(PassState& s, const DrawCall& draw, const VertexBuffer* stream);
  // A stage's constant rows (CONST from the push constants, the literals; the reserved rows 0) into `values` (256 rows); false when they do not fit.
  [[nodiscard]] bool stage_constants(const PassState& s, bool vertex, ArrayView<uint32_t> values, uint64_t& rows) const;
  [[nodiscard]] bool emit_textures(StreamWriter& w, PassState& s);
  // Runs the frame built so far (nothing when it neither clears nor draws); with `more` the pass goes on in a new frame that restores its targets.
  [[nodiscard]] bool run_frame(PassState& s, bool more);
  [[nodiscard]] bool run_job(uint32_t main_dwords);

  allocators::IAllocator& allocator_;
  AdrenoA2xxGpu& gpu_;
  const AdrenoA2xxShaderBackend& backend_;
  const ChipInfo* chip_ = nullptr;
  uint32_t draw_ib_dwords_, main_ib_dwords_, texcoord_tiles_;
  InternalPrograms programs_;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  bool ready_ = false;
  driver::DmaBuffer helper_;     // the 72-byte helper buffer (read and written by the CP)
  uint32_t helper_address_ = 0;
  driver::DmaBuffer streams_;    // main IB, draw IB, resolve IB, the tiles' texture coordinates
  uint32_t stream_address_ = 0;
  driver::DmaBuffer dummy_;      // the colour surface of a depth-only pass (never restored or stored)
  uint32_t dummy_address_ = 0;
  driver::DmaBuffer bin_streams_;// A20x: the 8 pipes' bin streams (written by the binning pass)
  uint32_t bin_streams_address_ = 0;
  uint32_t bin_ib_dwords_, bin_vertices_;
  bool binning_;
  List<uint32_t> main_;
  List<uint32_t> draws_;
  List<uint32_t> resolve_;
  List<uint32_t> scratch_;       // one draw's packets before they go into draws_
  List<uint32_t> tile_;          // one tile's packets before they go into main_
  List<uint32_t> bin_;           // the binning IB's draw entries
  List<uint32_t> bin_scratch_;   // one draw's binning entry before it goes into bin_
  List<uint32_t> bin_head_;      // the binning IB's frame constants
  List<uint32_t> bin_program_;   // a binning program ended after the frame's pipes
  List<uint32_t> bin_positions_; // the CP_DRAW_INDX_BIN headers in draws_
  Hive<AdrenoA2xxGdBuffer> buffers_;
  Hive<AdrenoA2xxGdImage> images_;
  Hive<AdrenoA2xxGdShaderModule> modules_;
  Hive<AdrenoA2xxGdPipeline> pipelines_;
  Hive<AdrenoA2xxGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  uint64_t frames_ = 0;
  uint64_t frames_binned_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::adreno_a2xx

#endif  // !__aarch64__
