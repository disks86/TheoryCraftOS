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

// The 3D device of an Evergreen, Northern Islands or Trinity GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3)
// over the unit's state builders (docs/Hardware/AMD/EvergreenNorthernIslands.md 11: AmdEvergreenStartState, AmdEvergreenFramebuffer,
// AmdEvergreenShaderState), its shader compiler (AmdEvergreenShaderBackend, 11.10) and the GFX ring's indirect buffers (10.5, 10.6).
//
//   - Memory. Buffers, images, shader code, the indirect buffer and the upload area are GTT memory (9.3): system memory the GPU reaches
//     through the GART and the CPU reads and writes in place (snooped). Nothing lives in VRAM, so a suspend loses nothing.
//   - Images. B8G8R8A8Unorm and R8G8B8A8Unorm colour images, linear aligned (9.5) so that the CPU reads and writes their rows
//     (COLOR_8_8_8_8 UNORM; COMP_SWAP ALT for B8G8R8A8 and STD for R8G8B8A8, 11.2; the texture swizzle of 11.7 does the same for
//     sampling); D32Float depth images 1D-tiled (depth surfaces are never linear, 11.3) with Z_32_FLOAT, and with ImageDesc::stencil a
//     STENCIL_8 plane after the depth miptree. One level, one layer, one sample.
//   - Clears. A pass that clears fills the target's memory with CP_DMA (10.2 item 2): the packed colour of every pixel, the depth's
//     float bits, the stencil byte four times. Without HTILE or CMASK (none is allocated) a uniform fill is a valid clear of any layout.
//     The colour and depth caches are flushed before the fill and the CP waits for it (CP_SYNC, PFP_SYNC_ME) before the next draw.
//   - Shaders. TGSI through AmdEvergreenShaderBackend. CONST[n] of both stages is push-constant row n: each draw copies the pushed
//     constants into the upload area and binds them as constant buffer 0 of VS and PS (11.6). IN[i] of the vertex program is VS
//     resource kVertexBufferResource + i, a buffer resource over the attribute's vertex buffer (base = buffer + offset + attribute
//     offset, stride = the slot's stride). SAMP[n] of the fragment program is PS resource n and PS sampler n (texture unit n).
//   - Command buffers. Recorded by graphics::CommandRecorder and translated at submit() into one IB: the start-of-stream state
//     (11.1/11.1a), a cache invalidation, then each pass (clears, colour and depth targets, masks, scissors) and each draw (programs,
//     SPI linkage, constants, resources, samplers, rasterizer, depth/stencil, blend, VGT_PRIMITIVE_TYPE, NUM_INSTANCES, INDEX_TYPE,
//     DRAW_INDEX / DRAW_INDEX_AUTO, 11.8 of R600R700.md), and a closing flush of the colour and depth caches. The IB is the kernel's
//     own (it writes the config registers of the start state and of the GPR split, which the 10.7 check refuses in a client's IB), so it
//     is not put through that check; the tests parse every IB independently instead. When the IB
//     or the upload area fills in the middle of a command buffer the part so far is sent and waited for, and the next IB starts with the
//     start state and the pass's state again (without its clears).
//   - Present. The image's pixels are copied by the CPU to the display set on the backend (IGraphicsProcessingUnit::blit); without one
//     present() refuses (the unit drives no CRTC yet: checklist H5).
//
// What it takes (DeviceInfo): triangle, line and point lists, indexed (16- and 32-bit) or not, any instance count (INSTANCEID; no
// per-instance attributes, so kFeatureInstancing is clear); one to eight colour targets of one format, a depth target with or without
// stencil; the depth test and write with every comparison; the stencil test with separate ops and masks (one state for both faces);
// culling and winding; the scissor and the viewport; blending with every factor (the constant ones through CB_BLEND_RED..ALPHA, not the
// dual-source ones), every operation, the colour write mask; 16 texture units of the colour formats with nearest or linear filtering,
// mipmaps off, and the address modes repeat, mirrored repeat, clamp to edge, clamp to border and mirror once; Float1-Float4 vertex
// attributes from up to 8 vertex buffers (strides up to 2047 bytes); push constants up to 1024 bytes (CONST[0..63]). Conventions are
// Vulkan's: depth 0..1 (DX_CLIP_SPACE_DEF), +Y down (row 0 of an image is the top), winding judged on screen.
//
// Not thread-safe (ScheduledDevice serialises the calls). The interface header has float members that the AArch64 kernel
// (-mgeneral-regs-only) cannot compile: on AArch64 this file is empty and no graphics_device() is offered (status file). No floating
// point is computed: floats are read as their bits and handled with emulation::softfloat, which the RISC-V kernel needs too.
#pragma once

#if !defined(__aarch64__)
#define AMD_EVERGREEN_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStartState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::amd_evergreen {

inline constexpr uint32_t kGdTextureUnits = 16;            // PS resources and samplers 0..15 (11.6: 176 resources, 18 samplers)
inline constexpr uint32_t kGdVertexAttributes = 16;        // VS resources 144..159 (AmdEvergreenShaderBackend.hpp)
inline constexpr uint32_t kGdVertexBuffers = 8;
inline constexpr uint32_t kGdColorTargets = 8;             // framebuffer::kFullColorTargets
inline constexpr uint32_t kGdVaryings = 16;                // gcn::TgsiShader::kMaxInputs
inline constexpr uint32_t kGdConstantBytes = gcn::TgsiShader::kMaxConsts * 16;   // CONST[0..63]
inline constexpr uint32_t kGdStreamDwords = 256 * 1024;    // the IB (1 MiB)
inline constexpr uint32_t kGdDrawReserve = 6 * 1024;       // the most one draw's state and packets take: a fuller IB is sent first
inline constexpr uint64_t kGdUploadBytes = 4ull << 20;     // the pushed constants of the draws of one IB
inline constexpr uint32_t kGdMaxStride = 2047;             // SQ_VTX_CONSTANT_WORD2 STRIDE (11 bits)
inline constexpr uint32_t kGdCodeAlignment = 256;          // SQ_PGM_START_* hold address >> 8 (11.6)

// GPU memory the backend hands out: a GTT buffer with its CPU view.
struct AmdEvergreenGdMemory {
  uint64_t gpu_address = 0;
  uint64_t bytes = 0;
  ByteView cpu;
};

// The GPU side of the device.
class AmdEvergreenGdBackend {
 public:
  virtual const AmdEvergreenChip& chip() const = 0;
  // 9.5: the chip's tile_config dword (the tiling of the depth surfaces).
  virtual uint32_t tile_config() const = 0;
  // Whether the GPU takes work now (false while suspended or stopped).
  virtual bool running() = 0;
  // At least `bytes` of GTT memory, 4 KiB aligned, zeroed, with a CPU view; null when there is none.
  virtual AmdEvergreenGdMemory* allocate(uint64_t bytes) = 0;
  virtual void release(AmdEvergreenGdMemory* memory) = 0;
  // Runs the IB `dwords` long at `gpu_address` on the GFX ring and waits for its fence (10.5, 10.6). False when the GPU did not finish.
  [[nodiscard]] virtual bool execute(uint64_t gpu_address, uint32_t dwords) = 0;
  // Where present() shows images (null: present() refuses).
  virtual IGraphicsProcessingUnit* display() = 0;

 protected:
  AmdEvergreenGdBackend() = default;
  ~AmdEvergreenGdBackend() = default;
};

// Why the last submit() (or present()) failed.
enum class AmdEvergreenGdFailure : uint8_t {
  None = 0,
  NotRecorded,     // not one of this device's command buffers
  BadPass,         // no target, targets of different sizes or formats, a target not of this device or of the wrong usage
  BadDraw,         // a draw outside a pass, without a pipeline, without a vertex buffer an attribute reads, more targets than the pass
  StateRefused,    // a state the registers cannot hold (a viewport or scissor out of range, an index buffer offset out of the buffer)
  TextureRefused,  // a unit the fragment program samples has no image, or an image or sampler the texture unit cannot take
  Unsupported,     // a command whose feature the device does not offer (queries, compute, copies, resolves, ...)
  OutOfMemory,
  NotRunning,      // the GPU is suspended or stopped
  GpuFailed,       // the IB did not finish
};
const char* amd_evergreen_gd_failure_name(AmdEvergreenGdFailure failure);

// --- Conversions the device uses, for its tests (pure functions).
namespace gd {
// CB_BLENDn_CONTROL codes of a factor and an operation; false for one the hardware cannot do here (the dual-source factors).
[[nodiscard]] bool blend_factor_code(graphics::BlendFactor factor, bool alpha, uint32_t* code);
uint32_t blend_op_code(graphics::BlendOp op);
// DB_DEPTH_CONTROL function and stencil-op codes (the companion numbers them as CompareOp and StencilOp).
uint32_t compare_code(graphics::CompareOp op);
uint32_t stencil_op_code(graphics::StencilOp op);
// SQ_TEX_SAMPLER_WORD0 CLAMP_* code of an address mode.
uint32_t address_mode_code(graphics::AddressMode mode);
// The FMT_* code of a vertex format (Float1-Float4); false for any other.
[[nodiscard]] bool vertex_format_code(graphics::VertexFormat format, uint32_t* code, uint32_t* components);
// The sampler of a SamplerDesc (11.7). The fields of features the device does not offer keep their defaults.
shader_state::SamplerState sampler_state(const graphics::SamplerDesc& sampler);
// A float (bits) in 1/256 units, truncated and clamped to [low, high]; NaN gives 0 (the sampler's LOD fields).
int32_t lod_fixed(uint32_t value_bits, int32_t low, int32_t high);
// A colour (four IEEE floats as bits, clamped to 0..1) packed as one pixel of `format` in memory order.
uint32_t pack_color(graphics::Format format, const uint32_t rgba_bits[4]);
// PA_CL_VPORT_* (x scale, x offset, y scale, y offset, z scale, z offset) of a viewport given as float bits, Vulkan's mapping.
void viewport_transform(const uint32_t vp_bits[6], uint32_t out[6]);
}  // namespace gd

class AmdEvergreenGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};
class AmdEvergreenGdBuffer;
class AmdEvergreenGdImage;
class AmdEvergreenGdShader;
class AmdEvergreenGdPipeline;

class AmdEvergreenGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `stream_dwords` and `upload_bytes` size the IB and the upload area (smaller values let the tests reach the mid-submit flush).
  AmdEvergreenGraphicsDevice(allocators::IAllocator& allocator, AmdEvergreenGdBackend& backend, uint32_t stream_dwords = kGdStreamDwords,
                             uint64_t upload_bytes = kGdUploadBytes);
  ~AmdEvergreenGraphicsDevice();
  AmdEvergreenGraphicsDevice(const AmdEvergreenGraphicsDevice&) = delete;
  AmdEvergreenGraphicsDevice& operator=(const AmdEvergreenGraphicsDevice&) = delete;

  // Allocates the IB and the upload area and checks the chip's tiling. False (nothing kept) when a step fails.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return surface::kMaxDimension; }
  bool buffers_in_place() const override { return true; }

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
  AmdEvergreenGdFailure failure() const { return failure_; }
  uint64_t submits() const { return submits_; }
  uint64_t batches() const { return batches_; }   // IBs sent (more than submits when the IB or the upload area filled)
  const char* last_shader_message() const { return shader_message_; }
  const AmdEvergreenChip& chip() const { return chip_; }
  const AmdEvergreenGdMemory* memory_of(const graphics::IBuffer* buffer) const;
  const AmdEvergreenGdMemory* memory_of(const graphics::IImage* image) const;
  const AmdEvergreenGdMemory* code_of(const graphics::IPipeline* pipeline) const;
  // The layout of an image of this device (null for another).
  const surface::SurfaceLayout* layout_of(const graphics::IImage* image) const;

 private:
  struct Pass;
  struct Draw;
  friend class AmdEvergreenGdImage;

  bool fail(AmdEvergreenGdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == AmdEvergreenGdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  void release();
  AmdEvergreenGdImage* own_image(graphics::IImage* image);
  AmdEvergreenGdBuffer* own_buffer(graphics::IBuffer* buffer);
  [[nodiscard]] bool translate(const AmdEvergreenGdCommands& commands);
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool emit_clears(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool emit_pass_state(const Pass& p);
  [[nodiscard]] bool emit_draw(Pass& p, Draw& d, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool emit_draw_state(const Pass& p, const Draw& d, uint64_t constants_address);
  [[nodiscard]] bool emit_textures(const AmdEvergreenGdPipeline& pipeline, const Draw& d);
  [[nodiscard]] bool emit_vertex_buffers(const AmdEvergreenGdPipeline& pipeline, const Draw& d);
  // Packs the list into the IB and empties it.
  [[nodiscard]] bool put_writes();
  // Sends the IB when it holds more than the reserve allows (`force`: whatever it holds), then starts the next one with the pass's
  // state again.
  [[nodiscard]] bool flush_if_full(Pass& p, bool force);
  [[nodiscard]] bool begin_stream();
  // Closes and runs the IB, and waits.
  [[nodiscard]] bool flush();
  bool room(uint64_t words) const;

  allocators::IAllocator& allocator_;
  AmdEvergreenGdBackend& backend_;
  AmdEvergreenChip chip_;
  surface::TilingConfig tiling_;
  AmdEvergreenShaderBackend compiler_;
  shader_state::AmdEvergreenCacheFlusher flusher_;
  AmdEvergreenGprAllocator gprs_;
  uint32_t stream_dwords_;
  uint64_t upload_bytes_;
  bool ready_ = false;
  FixedString<64> name_;

  AmdEvergreenGdMemory* ib_ = nullptr;
  AmdEvergreenGdMemory* upload_ = nullptr;
  uint64_t upload_used_ = 0;
  uint32_t used_ = 0;          // words of the IB written
  StateWrites writes_;

  Hive<AmdEvergreenGdBuffer> buffers_;
  Hive<AmdEvergreenGdImage> images_;
  Hive<AmdEvergreenGdShader> shaders_;
  Hive<AmdEvergreenGdPipeline> pipelines_;
  Hive<AmdEvergreenGdCommands> recorders_;
  AmdEvergreenGdFailure failure_ = AmdEvergreenGdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t submits_ = 0, batches_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::amd_evergreen

#endif  // !__aarch64__
