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

// The 3D device of an A5xx (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3; status checklist J8) over the user-side modules of
// docs/Hardware/Qualcomm/AdrenoA5xx.md 11:
//
//   buffers and images     GPU memory mapped through IAdrenoA5xxGpuMap (AdrenoA5xxGpuBuffer), images laid out by compute_layout (linear)
//   shader modules         TGSI compiled by compile_shader (the ir3 unit in its A5xx mode), the code copied to GPU memory
//   pipelines              the program state of AdrenoA5xxProgram (stage_from_binary, link_varyings, fragment_state_of, emit_graphics_program,
//                          emit_vertex_fetch, emit_stream_out), the depth/stencil and blend state of AdrenoA5xxPipelineState and the rasterizer
//                          state of AdrenoA5xxRaster (GRAS_SU_CNTL, PC_PRIMITIVE_CNTL with STRIDE_IN_VPC and the provoking vertex)
//   command buffers        graphics::CommandRecorder, turned into A5xx command streams at submit()
//
// What a render pass becomes. Its clears and draws go into one draw IB (IB2) of the frame: the clears first, as a draw of a built-in program (a
// quad over the pass, the colour in c0, the depth from the viewport's z offset, the stencil with REPLACE), since emit_sysmem_pass refuses clears and
// the GMEM fast clear refuses Z32F; then the draws, each with the states that changed. The frame's main IB (IB1) is the pass of AdrenoA5xxRender:
// emit_gmem_pass over the bins of compute_bin_layout (no hardware binning: the draw IB is run once per bin), or emit_sysmem_pass. A target the pass
// clears is not loaded. A frame whose draw IB or upload area (border colours) is full is run, and the pass goes on in a new frame that loads every
// target. A pass whose pipeline writes stream output runs in system memory from that draw on (in GMEM the draws would run once per bin). Every frame
// is one job: one submission through AdrenoA5xxDevice::submit on ring 0, waited for with AdrenoA5xxDevice::wait.
//
// What it takes (DeviceInfo): triangle, line and point lists (kFeatureLines); every blend factor but the dual-source ones, the blend constant and the
// depth comparison (kFeatureBlendState); up to 8 colour targets (kFeatureMultipleTargets) with their own blend states (kFeatureIndependentBlend), of
// B8G8R8A8Unorm or R8G8B8A8Unorm (the CPU sees 0xAARRGGBB in both: R8G8B8A8 has red and blue swapped on the way); a D32Float depth image with an
// optional stencil plane (Z32F with the separate S8 surface); 16 textures of those colour formats with mip levels and every address mode with the
// border colours (kFeatureAddressModes); 8 vertex buffers with per-instance attributes and step rates (kFeatureInstancing); push constants up to a
// stage's constant area (448 vec4); occlusion queries (kFeatureOcclusionQueries) and timestamps (kFeatureTimestampQueries, the 19.2 MHz always-on
// counter in nanoseconds); stream output of the vertex shader's outputs into 4 buffers (kFeatureStreamOutput); the last vertex as the provoking one
// (kFeature3ProvokingVertexLast).
//
// Conventions: the interface's are Vulkan's (clip-space depth 0..1, +Y down, winding judged on screen). The viewport is scale (w/2, h/2, max - min) and
// offset (x + w/2, y + h/2, min) with GRAS_CL_CNTL ZERO_GB_SCALE_Z. None of this has run on an A5xx (status file).
//
// Not thread-safe (ScheduledDevice serialises the calls, contract 4.3). The interface header needs floating-point registers that the AArch64 kernel is
// built without (-mgeneral-regs-only): on AArch64 this file is empty and AdrenoA5xxRegistration offers no graphics_device() (integration request in
// the status file). Nothing here computes in floating point: floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define ADRENO_A5XX_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRaster.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRender.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint32_t kGdMaxDimension = 8192;            // (the scissor that hides a draw lies past it: see rasterized_stream)
inline constexpr uint32_t kGdPushConstantBytes = kMaxGraphicsConstVec4 * 16;
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexBuffers = 8;
inline constexpr uint32_t kGdVaryings = 16;
inline constexpr uint32_t kGdColorTargets = 8;
inline constexpr uint32_t kGdDrawIbDwords = 64 * 1024;       // one frame's draw IB
inline constexpr uint32_t kGdMainIbDwords = 256 * 1024;      // one job's main IB (a GMEM pass over many bins is long)
inline constexpr uint32_t kGdUploadBytes = 256 * 1024;       // one job's border-colour tables
inline constexpr uint64_t kGdWaitUs = 10'000'000;            // what submit() waits for one job
inline constexpr uint32_t kGdRing = 0;
inline constexpr uint32_t kGdContext = 1;

// Where the parts of a job lie in the device's stream memory.
inline constexpr uint32_t kGdMainOffset = 0;
inline constexpr uint32_t kGdDrawOffset = kGdMainOffset + kGdMainIbDwords * 4;
inline constexpr uint32_t kGdUploadOffset = kGdDrawOffset + kGdDrawIbDwords * 4;
inline constexpr uint32_t kGdStreamBytes = kGdUploadOffset + kGdUploadBytes;
// The helper buffer: the clear quad (4 vertices of 4 binary32), the render context's timestamp.
inline constexpr uint32_t kGdQuadOffset = 0;
inline constexpr uint32_t kGdTimestampOffset = 64;
inline constexpr uint32_t kGdHelperBytes = 4096;
// The query memory: one QuerySlots block (start, end, result, 16 bytes each) per slot.
inline constexpr uint32_t kGdQueryBytes = 48;
inline constexpr uint32_t kGdQueryMemory = graphics::kMaxOcclusionQueries * kGdQueryBytes;
// Always-on counter ticks (19.2 MHz) to nanoseconds: 1e9 / 19.2e6 = 625 / 12.
inline constexpr uint64_t kGdTickNsNumerator = 625, kGdTickNsDenominator = 12;

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,     // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,         // a pass without a target of this device, targets of different sizes, a target bound as a texture, a pass never ended
  BadDraw,         // a draw outside a pass, without a pipeline or a vertex buffer it reads, an index range past its buffer
  StateRefused,    // a state the hardware fields cannot hold (an emitter refused it), or a draw that does not fit an empty frame
  TextureRefused,  // a bound texture this device cannot sample with the given sampler, or an unbound unit the pipeline samples
  OutOfMemory,
  SubmitRefused,   // AdrenoA5xxDevice::submit did not take the job
  JobFailed,       // the job hung or faulted (the GPU was recovered), or its wait timed out
  Unsupported,     // a command whose feature the device does not offer (compute, resolves, copies, layered and multi-viewport state, ...)
};
const char* gd_failure_name(GdFailure failure);

enum class GdMode : uint8_t { Auto, Gmem, SystemMemory };

struct GdOptions {
  // Auto: GMEM when the pass's targets fit the bins of compute_bin_layout, else system memory.
  GdMode mode = GdMode::Auto;
  // How much one frame's draw IB and one job's upload area may hold: the defaults are the stream memory's sizes; smaller values (the tests use them to
  // split frames) are taken, larger ones are clamped to the defaults.
  uint32_t draw_ib_dwords = kGdDrawIbDwords;
  uint32_t upload_bytes = kGdUploadBytes;
};

struct GdConfig {
  allocators::IAllocator* allocator = nullptr;
  AdrenoA5xxDevice* device = nullptr;
  IAdrenoA5xxGpuMap* map = nullptr;
  const ChipInfo* chip = nullptr;
  uint8_t highest_bank_bit = 0;
  GdOptions options;
};

class AdrenoA5xxGdBuffer;
class AdrenoA5xxGdImage;
class AdrenoA5xxGdShaderModule;
class AdrenoA5xxGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class AdrenoA5xxGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class AdrenoA5xxGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  explicit AdrenoA5xxGraphicsDevice(const GdConfig& config);
  ~AdrenoA5xxGraphicsDevice();
  AdrenoA5xxGraphicsDevice(const AdrenoA5xxGraphicsDevice&) = delete;
  AdrenoA5xxGraphicsDevice& operator=(const AdrenoA5xxGraphicsDevice&) = delete;

  // The clear program, the helper buffer, the stream memory and the query memory. False: the config is incomplete, the GPU is not running, the
  // programs did not compile, or memory ran out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images (A5xx has no display engine: the SoC's display controller is another device). Null: present() refuses.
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

  void interrupt_clock() override { clock_interrupted_ = true; }
  bool submit(graphics::ICommandBuffer* commands) override;
  uint32_t last_submit_failure() const override { return failure_line_; }
  bool present(graphics::IImage* image) override;
  bool buffers_in_place() const override { return true; }

  // --- For the tests and the log.
  GdFailure failure() const { return failure_; }
  uint64_t jobs_submitted() const { return jobs_; }
  uint64_t frames_run() const { return frames_; }
  bool last_frame_gmem() const { return last_gmem_; }
  uint32_t last_bins() const { return last_bins_; }
  // The GPU address of a resource of this device (0 for anything else); of a depth image the depth plane, stencil_address() its S8 plane.
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t stencil_address(const graphics::IImage* image) const;
  uint64_t stream_address() const { return streams_.gpu_address(); }
  uint64_t helper_address() const { return helper_.gpu_address(); }
  uint64_t query_address() const { return queries_.gpu_address(); }
  // The shader compiler's message for the last create_shader_module() that failed ("" when none did).
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct PassState;
  enum class Built : uint8_t { Ok, NoRoom, Failed };
  friend class AdrenoA5xxGdBuffer;
  friend class AdrenoA5xxGdImage;
  friend class AdrenoA5xxGdShaderModule;

  [[nodiscard]] bool allocate(uint64_t bytes, AdrenoA5xxGpuBuffer* out);
  void release(AdrenoA5xxGpuBuffer& buffer);
  void release_device_memory();
  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass);
  // Starts a frame of the pass: system memory or GMEM, which targets are loaded, the clears (`clears`: the pass whose clears the frame starts with, its
  // first frame only), the begins of the occlusion queries that are open.
  [[nodiscard]] bool start_frame(PassState& s, const graphics::RenderPassBegin* clears);
  // Ends the frame (the ends of its occlusion queries, the pass into the main IB) and runs the job.
  [[nodiscard]] bool end_frame(PassState& s);
  [[nodiscard]] bool run_job();
  // Builds a part of the frame (into scratch_) with `build` and appends it, ending the frame and starting another when it does not fit.
  template <typename Build>
  [[nodiscard]] bool append(PassState& s, Build&& build);
  [[nodiscard]] Built build_clear(adreno_cs::StreamWriter& w, PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] Built build_draw(adreno_cs::StreamWriter& w, PassState& s, const graphics::RecordedCommand& c, uint32_t* so_primitives);
  [[nodiscard]] Built build_textures(adreno_cs::StreamWriter& w, PassState& s);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c);
  [[nodiscard]] bool begin_query(PassState& s, uint32_t slot, graphics::QueryKind kind);
  [[nodiscard]] bool end_query(PassState& s, uint32_t slot);
  [[nodiscard]] bool read_queries(PassState& s, AdrenoA5xxGdCommands& recorder);
  QuerySlots query_slots(uint32_t slot) const;
  // Bytes of the upload area (aligned to `alignment`), at *gpu; false when the job's area is full.
  [[nodiscard]] bool upload(uint32_t bytes, uint32_t alignment, ByteView* cpu, uint64_t* gpu);

  allocators::IAllocator& allocator_;
  AdrenoA5xxDevice* device_;
  IAdrenoA5xxGpuMap* map_;
  const ChipInfo* chip_;
  uint8_t hbb_;
  GdMode mode_;
  uint32_t draw_ib_dwords_, upload_bytes_;
  adreno_ir3::ChipInfo ir3_{};
  bool ready_ = false;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  // The clear program (built-in TGSI: the position as given, the colour in c0 written to every target).
  gpu::ShaderBinary clear_vs_, clear_fs_;
  StageState clear_vs_state_, clear_fs_state_;
  Linkage clear_linkage_;
  uint8_t clear_position_regid_ = 0, clear_position_mask_ = 0;
  AdrenoA5xxGpuBuffer code_;      // the clear program's code
  AdrenoA5xxGpuBuffer helper_;    // clear quad, render-context timestamp
  AdrenoA5xxGpuBuffer streams_;   // main IB, draw IB, upload area
  AdrenoA5xxGpuBuffer queries_;   // query slots
  RenderContext render_;
  List<uint32_t> main_;
  List<uint32_t> draws_;
  List<uint32_t> scratch_;
  List<uint8_t> constants_;       // one stage's constants padded to its constlen
  uint32_t upload_used_ = 0;
  uint32_t occlusion_end_dwords_ = 0;   // what one occlusion end takes in a draw IB (the reserve at a frame's end)
  Hive<AdrenoA5xxGdBuffer> buffers_;
  Hive<AdrenoA5xxGdImage> images_;
  Hive<AdrenoA5xxGdShaderModule> modules_;
  Hive<AdrenoA5xxGdPipeline> pipelines_;
  Hive<AdrenoA5xxGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  uint64_t frames_ = 0;
  bool last_gmem_ = false;
  uint32_t last_bins_ = 0;
  bool clock_interrupted_ = false;
  uint64_t clock_epoch_ = 0;      // the device's recoveries and runtime suspends at the end of the last submit
  const char* shader_message_ = "";
};

}  // namespace hardware::adreno_a5xx

#endif  // !__aarch64__
