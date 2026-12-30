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

// The 3D device of a GC 11 chip (graphics::IGraphicsDevice; docs/Hardware/DriverArchitecture.md 4.3, status file item G8), built on the
// unit's section 11 state (AmdNavi3xState, AmdNavi3xGdState) and the GcnIsa unit's shader backend:
//
//   resources   buffers and images in the GPU memory of the queue (IAmdNavi3xGdQueue; GTT on a running chip): colour images
//               B8G8R8A8Unorm / R8G8B8A8Unorm in the LINEAR mode with an explicit pitch of whole 256-byte rows (11.3: a custom pitch,
//               kGdLinearPitchTexels), read and written by the CPU in place; depth images D32Float in 64KB_Z_X (block 128 x 128 of
//               4-byte elements, 11.3), optionally with an 8-bit stencil plane after the depth plane, also 64KB_Z_X (256 x 256), which
//               only the GPU touches
//   shaders     TGSI compiled for the chip's GC version by AmdIsaShaderBackend: GFX11 / GFX11.5 code from the RDNA 3 compiler on
//               x86-64 (kAbiRdna3Ngg) or from the unit's compiler elsewhere and for GFX11.7 (kAbiTgsiNgg); both NGG passthrough
//               primitive shaders in wave32 with an attribute ring, the code in a 256-byte aligned block of its own
//   pipelines   VGT_SHADER_STAGES_EN and the GS-slot program (11.1 to 11.4 of the GFX10.3 model), the pixel shader and its interface,
//               the 11.14 rasteriser, depth-stencil and blend registers with the RB+ (SX) registers of GFX11, kept as register writes
//   submit()    one IB a submit: ACQUIRE_MEM over everything (the CPU wrote vertices, constants, textures and code), the 11.7 graphics
//               preamble with the occlusion counter set-up, the 11.5 attribute ring, the device's fixed state; per pass colour target
//               0 (11.4), the depth target or none, its clears drawn as a rectangle by the device's own shaders; per draw the
//               descriptor table (V# per attribute, T# and S# per texture unit) and constants in a per-submit block, the user SGPRs,
//               the 11.9 packets; each pass ends with the 11.6 / Navi1x.md 11.10 barrier: RELEASE_MEM CACHE_FLUSH_AND_INV_TS with the
//               GL2 write-back to a counter, WAIT_REG_MEM on it. The queue runs the IB and submit() waits.
//   present()   the image copied into the screen the device was given (IGraphicsProcessingUnit::blit, then present()).
//
// What it offers (DeviceInfo): triangle, line and point lists (lines one pixel wide, points one pixel), indexed (16 and 32-bit) and
// non-indexed draws, vertex attributes of the four 32-bit float formats from up to 8 buffers, push constants (kGdPushConstantBytes), up to
// 16 textures of the two colour formats with nearest and linear filters, every address mode and the three border colours, cull mode and
// front face, the blend state with constant factors, viewport and scissor, a depth test and depth writes on D32Float, and the stencil
// test with one state for both faces on the stencil plane. Draws of several instances draw one (no kFeatureInstancing). Refused
// (status file): depth bias and the rest of kFeature2RasterizerState, multisampling, several colour targets, mipmaps and other texture
// kinds, wider and sRGB formats, queries, compute, streamout, geometry and tessellation shaders.
//
// Conventions are the interface's (Vulkan's). Not thread-safe (ScheduledDevice serialises the calls, contract 4.3). The interface header
// carries floats, which the AArch64 kernel is built without: on AArch64 this file is empty (status file). Floats are read as bit
// patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define AMD_NAVI3X_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGdQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xState.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

inline constexpr uint32_t kGdMaxDimension = 16384;          // the 14-bit sizes of the targets and descriptors (11.4)
inline constexpr uint32_t kGdLinearPitchTexels = 64;        // 256 bytes of 4-byte texels: the custom pitch's unit (11.3)
inline constexpr uint64_t kGdDepthAlignment = 65536;        // a 64 KiB swizzle block
inline constexpr uint32_t kGdPushConstantBytes = 4096;      // 256 rows of four values read through the constant address
inline constexpr uint32_t kGdTextureUnits = 16;             // T# and S# 0 .. 15 of the ABI's table
inline constexpr uint32_t kGdVertexAttributes = 16;         // V# 0 .. 15
inline constexpr uint32_t kGdVaryings = 16;
inline constexpr uint32_t kGdTableBytes = 1024;             // the descriptor table of the ABIs (amd_isa::tgsi_abi::kTableBytes)
inline constexpr uint64_t kGdDataAlignment = 256;
inline constexpr uint32_t kGdCodeAlignment = 256;           // PGM_LO holds address >> 8 (11.2)
inline constexpr uint32_t kGdBorderTableBytes = 4096;       // the border-colour table of TA_BC_BASE_ADDR (zeros: the table colour unused)
inline constexpr uint32_t kGdMaxPipelineWrites = 160;

// The chip the device draws for: its table entry and what the GC bring-up measured (7.3, 7.5).
struct GdChip {
  const ChipInfo* info = nullptr;
  uint32_t shader_engines = 1;           // 1..8
  uint32_t render_backends = 0;          // max_render_backends (the occlusion counter mask, the RB+ cache policy)
  uint32_t good_cus_per_array = 0;       // the fewest good CUs of any active shader array (11.2 late allocation)
  uint64_t l2_bytes = 0;                 // the GL2 size (11.5 attribute ring)
  uint32_t tile_steering_override = 0;   // the kernel's PA_SC_TILE_STEERING_OVERRIDE (11.7)
};

enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,     // not one of this device's command buffers, or its recording failed
  BadPass,         // a pass without a colour image of this device, not ended, nested, or with targets the device does not offer
  BadDraw,         // a draw outside a pass, without a pipeline, without the vertex or index buffer it reads, or reading outside them
  StateRefused,    // a value a register or descriptor field cannot hold
  TextureRefused,  // a texture unit the pipeline samples with nothing (or something not sampleable) bound
  OutOfMemory,
  JobFailed,       // the queue did not run the IB
  Unsupported,     // a command of a feature the device does not offer
};
const char* gd_failure_name(GdFailure failure);

struct GdJobInfo {
  uint32_t ib_dwords = 0;
  uint32_t passes = 0;
  uint32_t draws = 0;
  uint32_t clears = 0;
  uint64_t data_bytes = 0;
  uint64_t ib_address = 0;
  uint64_t data_address = 0;
};

class AmdNavi3xGdBuffer;
class AmdNavi3xGdImage;
class AmdNavi3xGdShaderModule;
class AmdNavi3xGdPipeline;
class AmdNavi3xGdCommands final : public graphics::CommandRecorder {
 public:
  explicit AmdNavi3xGdCommands(allocators::IAllocator& allocator) : graphics::CommandRecorder(allocator, kGdPushConstantBytes) {}
};

class AmdNavi3xGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  AmdNavi3xGraphicsDevice(allocators::IAllocator& allocator, const GdChip& chip, IAmdNavi3xGdQueue& queue);
  ~AmdNavi3xGraphicsDevice();
  AmdNavi3xGraphicsDevice(const AmdNavi3xGraphicsDevice&) = delete;
  AmdNavi3xGraphicsDevice& operator=(const AmdNavi3xGraphicsDevice&) = delete;

  // The ISA target and shader backend, the scratch block (border colours, barrier counter), the attribute ring, the preamble and fixed
  // state, the clear pipelines. False: no chip entry, no compiler for its GC version, a state the registers refuse, or no memory;
  // nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  void set_screen(IGraphicsProcessingUnit* screen) { screen_ = screen; }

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
  const GdJobInfo& last_job() const { return last_job_; }
  uint64_t jobs_run() const { return jobs_; }
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t gpu_address(const graphics::IShaderModule* module) const;
  uint32_t image_pitch(const graphics::IImage* image) const;   // texels
  uint64_t scratch_address() const { return scratch_.gpu; }
  uint64_t attribute_ring_address() const { return ring_.gpu; }
  amd_isa::IsaTarget isa() const { return isa_; }
  const char* last_shader_message() const { return shader_message_; }
  ArrayView<const state::RegWrite> pipeline_registers(const graphics::IPipeline* pipeline) const;
  ArrayView<const uint32_t> last_ib() const { return ib_.view(); }

 private:
  struct Builder;
  struct Bindings;
  friend class AmdNavi3xGdBuffer;
  friend class AmdNavi3xGdImage;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  uint64_t count_data(const AmdNavi3xGdCommands& commands) const;
  [[nodiscard]] bool build(const AmdNavi3xGdCommands& commands, Builder& b);
  [[nodiscard]] bool begin_pass(Builder& b, Bindings& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool end_pass(Builder& b, Bindings& s);
  [[nodiscard]] bool clear_pass(Builder& b, Bindings& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool emit_region(Builder& b, Bindings& s);
  [[nodiscard]] bool draw(Builder& b, Bindings& s, bool indexed, uint32_t count, uint32_t first, int32_t vertex_offset, ConstByteView constants);
  [[nodiscard]] bool vertex_descriptors(Bindings& s, const AmdNavi3xGdPipeline& pipeline, ByteView table, int64_t base_vertex);
  [[nodiscard]] bool texture_descriptors(Bindings& s, const AmdNavi3xGdPipeline& pipeline, ByteView table);
  [[nodiscard]] bool data(Builder& b, uint64_t bytes, ByteView* cpu, uint64_t* gpu);
  [[nodiscard]] bool emit_list(Builder& b, ArrayView<const state::RegWrite> writes);
  [[nodiscard]] bool make_clear_pipelines();
  [[nodiscard]] bool make_fixed_state();
  uint32_t clear_mask(const graphics::RenderPassBegin& pass) const;
  void release_all();

  allocators::IAllocator& allocator_;
  GdChip chip_;
  IAmdNavi3xGdQueue& queue_;
  IGraphicsProcessingUnit* screen_ = nullptr;
  bool ready_ = false;
  amd_isa::IsaTarget isa_{};
  UniquePointer<amd_isa::AmdIsaShaderBackend> backend_;
  GdMemory scratch_{};                // 0: the border-colour table (zeros); then the barrier counter
  GdMemory ring_{};                   // the attribute ring (11.5)
  uint32_t barrier_value_ = 0;
  state::RegWrite fixed_storage_[128] = {};
  uint32_t fixed_count_ = 0;          // the preamble, the attribute ring and the fixed state, at the start of every IB
  graphics::IShaderModule* clear_vs_ = nullptr;
  graphics::IShaderModule* clear_fs_ = nullptr;
  static constexpr uint32_t kClearColour = 1, kClearDepth = 2, kClearStencil = 4, kClearKinds = 8;
  graphics::IPipeline* clear_pipelines_[kClearKinds] = {};
  List<uint32_t> ib_;
  Hive<AmdNavi3xGdBuffer> buffers_;
  Hive<AmdNavi3xGdImage> images_;
  Hive<AmdNavi3xGdShaderModule> modules_;
  Hive<AmdNavi3xGdPipeline> pipelines_;
  Hive<AmdNavi3xGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  GdJobInfo last_job_{};
  const char* shader_message_ = "";
};

}  // namespace hardware::amd_navi3x

#endif  // !__aarch64__
