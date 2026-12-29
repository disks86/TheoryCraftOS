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

// The 3D device of a V3D 4.2 or 7.1 core (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the unit's parts
// (docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 9-11):
//   - buffers are Vc6V3dDevice buffer objects (9.4), read by the GPU in place;
//   - images are buffer objects laid out by Vc6V3dLayout (9.5): every level tiled as the TMU, the TFU and the tile load/store packets expect it,
//     filled and read by the CPU through the layout's address map; a presentable image's level 0 is UIF (section 12);
//   - shader modules keep the parsed TGSI; a pipeline compiles its vertex (with the coordinate shader) and fragment programs through
//     Vc6V3dShaderBackend with one varying layout for both, and keeps the code in a buffer object of its own;
//   - command buffers are recorded by graphics::CommandRecorder; submit() turns each render pass into binning lists (BinningListBuilder, 11.3),
//     shader state records (encode_shader_state, 11.5/11.6), uniform streams, texture and sampler state, and a rendering list
//     (build_rendering_list, 11.4) with the tile configuration of Vc6V3dTiles, runs them as one bin and render job pair (SUBMIT_CL with the cache
//     clean, 10.1-10.5) and waits for the job's fence. A pass whose draws do not fit the arena is split into several jobs: the later ones load
//     what the earlier ones stored;
//   - generate_mipmaps() runs a TFU job (10.4, 11.8) that rewrites level 0 and makes the levels below it.
//
// What it takes (DeviceInfo): triangle, line and point lists, indexed (16- and 32-bit) or not, instanced (per-vertex and per-instance attributes with
// a step rate); Float1-Float4 attributes from 8 vertex buffers; B8G8R8A8Unorm and R8G8B8A8Unorm colour targets (4 on both versions: 7.1's Load Tile Buffer names RT0-3 only) and a D32Float
// depth image without stencil; depth test and write with every comparison, culling and winding, scissors, viewports with any depth range,
// first or last provoking vertex, depth clipping (and on 7.1 depth clamping instead); the
// blending of the TLB (every factor but the dual-source ones, every operation, independent per target, the blend constant) and write masks;
// 16 textures of the two colour formats (2D, mipmapped, every filter, the five address modes and the three border colours); push constants of
// 64 rows (TgsiShader::kMaxConsts).
//
// Not thread-safe: the caller serialises the calls (ScheduledDevice). The interface header has float members that the AArch64 kernel
// (-mgeneral-regs-only) cannot compile, so on AArch64 this file is empty and the registration offers no graphics_device() (status file, R4).
#pragma once

#if !defined(__aarch64__)
#define VC6_V3D_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dControlLists.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dShaderCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::vc6_v3d {

inline constexpr uint32_t kGdMaxDimension = 4096;               // the 4.2 framebuffer limit (7.1 takes 7680; images stay at the common size)
inline constexpr uint32_t kGdPushConstantBytes = 64 * 16;        // CONST[0..63]
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint32_t kGdVertexAttributes = graphics::kMaxVertexAttributes;
inline constexpr uint64_t kGdArenaBytes = 1u << 20;              // one part of a pass: lists, records, uniforms, texture state
inline constexpr uint64_t kGdWaitUs = 2'000'000;                 // what submit() waits for one job

// Why the last call failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint8_t {
  None = 0,
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without a colour image of this device, images of different sizes, a nested or unended pass, a target sampled in its pass
  BadDraw,          // a draw outside a pass, without a pipeline or a vertex buffer it reads, a pipeline with more targets than the pass, a bad index offset
  TextureRefused,   // an unbound unit the pipeline samples, a sampler state the device does not offer
  TooLarge,         // one draw does not fit an empty arena
  OutOfMemory,
  ListRefused,      // a control-list or shader-state builder refused the state (a value the packets cannot hold)
  SubmitRefused,    // Vc6V3dDevice::submit_cl / submit_tfu did not take the job
  JobFailed,        // the job failed (hang and reset, device lost) or its wait timed out
  Unsupported,      // a command whose feature the device does not offer (queries, compute, copies, resolves, storage, views, ...)
};
const char* gd_failure_name(GdFailure failure);

// Sizes for the tests (to split passes): smaller values are taken, zero ones become the defaults.
struct GdLimits {
  uint64_t arena_bytes = kGdArenaBytes;
};

class Vc6V3dGdBuffer;
class Vc6V3dGdImage;
class Vc6V3dGdShaderModule;
class Vc6V3dGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class Vc6V3dGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

// What the last part of a pass handed to the GPU, for the tests (addresses in the GPU's space; the arena's CPU view is arena_view()).
struct GdPartRecord {
  uint32_t bcl_start = 0, bcl_end = 0, rcl_start = 0, rcl_end = 0;
  uint32_t tile_alloc = 0, tile_alloc_bytes = 0, tile_state = 0;
  uint32_t draws = 0;
  bool loaded = false;               // the part loads its targets (a pass's later part, or one that does not clear)
};

class Vc6V3dGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `device` is started; `backend` compiles for its core (version 42 or 71). Both must outlive this object.
  Vc6V3dGraphicsDevice(allocators::IAllocator& allocator, Vc6V3dDevice& device, const Vc6V3dShaderBackend& backend, const GdLimits& limits = {});
  ~Vc6V3dGraphicsDevice();
  Vc6V3dGraphicsDevice(const Vc6V3dGraphicsDevice&) = delete;
  Vc6V3dGraphicsDevice& operator=(const Vc6V3dGraphicsDevice&) = delete;

  // The arena and the dummy-attribute block. False: the device is not started, the core is neither 4.2 nor 7.1, or memory ran out; nothing works
  // then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images (V3D has no display: section 12; the HVS of the Vc4Display unit does that). Null: present() refuses.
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
  uint32_t version() const { return version_; }
  uint64_t jobs_submitted() const { return jobs_; }
  uint64_t tfu_jobs() const { return tfu_jobs_; }
  const GdPartRecord& last_part() const { return last_part_; }
  uint32_t arena_address() const { return arena_.gpu_address; }
  ConstByteView arena_view() const { return arena_.view(); }
  uint32_t gpu_address(const graphics::IBuffer* buffer) const;
  uint32_t gpu_address(const graphics::IImage* image) const;          // of the image's buffer object (level 0 is at level_offset(0))
  const ImageLayout* layout(const graphics::IImage* image) const;
  // The pipeline's code buffer (vertex shader at 0, the coordinate shader after it, the fragment shader after both, 8-byte aligned).
  uint32_t code_address(const graphics::IPipeline* pipeline) const;
  ConstByteView code_view(const graphics::IPipeline* pipeline) const;
  // The CPU's view of [gpu_address, +bytes) in any memory this device owns (arena, buffers, images, code). Empty when it is none of those.
  ConstByteView cpu_view(uint32_t gpu_address, uint64_t bytes) const;
  // The shader compiler's message for the last module or pipeline that failed to compile ("" when none did).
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
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool begin_part(Pass& p);
  [[nodiscard]] bool draw(Pass& p, const DrawState& s, const graphics::RecordedCommand& c, bool indexed);
  // Lays one draw out. False with no failure set: the arena is full (the caller runs the part and tries again).
  [[nodiscard]] bool build_draw(Pass& p, const DrawState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool run_part(Pass& p);
  [[nodiscard]] bool ensure_tile_buffers(uint32_t tiles_x, uint32_t tiles_y, uint32_t draws, uint64_t* alloc_bytes);
  [[nodiscard]] bool wait_job(const Vc6V3dSubmitted& done);
  [[nodiscard]] bool generate_mipmaps(Vc6V3dGdImage& image);
  friend class Vc6V3dGdImage;

  allocators::IAllocator& allocator_;
  Vc6V3dDevice& device_;
  const Vc6V3dShaderBackend& backend_;
  GdLimits limits_;
  uint32_t version_ = 0;
  Vc6V3dFeatures features_;
  uint32_t vpm_bytes_ = 0;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  bool ready_ = false;
  FixedString<32> name_;

  Vc6V3dBuffer arena_;
  Vc6V3dBuffer static_;                 // default attributes, the dummy attribute, the texture of an unbound unit
  Vc6V3dBuffer tile_alloc_, tile_state_;
  GdPartRecord last_part_;

  Hive<Vc6V3dGdBuffer> buffers_;
  Hive<Vc6V3dGdImage> images_;
  Hive<Vc6V3dGdShaderModule> modules_;
  Hive<Vc6V3dGdPipeline> pipelines_;
  Hive<Vc6V3dGdCommands> recorders_;

  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0, tfu_jobs_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::vc6_v3d

#endif  // !defined(__aarch64__)
