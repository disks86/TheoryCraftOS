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

// The 3D device of an R600/R700 GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the unit's command
// stream builder (AmdR600CommandStream, docs/Hardware/AMD/R600R700.md 11.1 to 11.9), its blitter (AmdR600Blitter, 11.15), its fetch
// shader generator and TGSI compiler (AmdR600FetchShader, AmdR600ShaderBackend, 11.10) and the GFX ring's indirect buffers (10.6).
//
//   - Memory. Buffers, images, programs, the IB and the upload area are GTT memory (9.3) the backend hands out: system memory the GPU
//     reaches through the GART and the CPU reads and writes in place. Nothing lives in VRAM, so a suspend loses nothing.
//   - Images. B8G8R8A8Unorm and R8G8B8A8Unorm colour images, linear aligned (9.4) so that the CPU reads and writes their rows (the
//     companion's B8G8R8A8_UNORM / R8G8B8A8_UNORM colour and texture codes, 11.14); D32Float depth images 1D-tiled (a depth buffer is
//     never linear, 11.2) as Z32_FLOAT, or with ImageDesc::stencil as Z32_FLOAT_S8X24_UINT (X24_8_32_FLOAT: depth and stencil in one
//     8-byte element). One level, one layer, one sample, no CMASK, FMASK or HTILE.
//   - Clears. A pass that clears draws one rectangle through the blitter (11.15: the clear program for the colour targets, depth
//     ALWAYS with write, stencil REPLACE), then binds its own state again.
//   - Shaders. TGSI through AmdR600ShaderBackend. A pipeline's code buffer holds the fetch shader of its vertex layout (attribute at
//     location i into R(i + 1), the backend's IN[i]), the vertex and the fragment program, each 256-byte aligned (11.6). CONST[n] of
//     both stages is push-constant row n: each draw copies the pushed constants into the upload area and binds them as constant buffer
//     0 of the vertex and pixel stage (11.7). SAMP[n] of the fragment program is PS resource n and PS sampler n (texture unit n).
//     The vertex outputs and pixel inputs are linked through the backend's semantic ids (SPI_VS_OUT_ID / SPI_PS_INPUT_CNTL).
//   - Command buffers. Recorded by graphics::CommandRecorder and translated at submit() into an AmdR600CommandStream: the start of
//     stream (11.1), the cache invalidation for what the CPU wrote, each pass (clears, targets, framebuffer) and each draw (programs,
//     linkage, constants, vertex buffers, textures and samplers, blend, depth/stencil, rasterizer, viewport and scissor, the 11.8 draw
//     with the section 16 tails), and the closing flush of the colour and depth caches (11.9) and the end of stream. The stream names its
//     buffers through relocations; it is copied into the IB and run through the unit's own command checker (AmdR600Cs, 10.9), which
//     patches the GPU addresses in and checks every packet, register and bound surface, before the backend runs it. When the IB or the
//     upload area fills in the middle of a command buffer the part so far is sent and waited for, and the next IB starts with the
//     start of stream and the pass's targets again (without its clears).
//   - Present. The image's pixels are copied by the CPU to the display the backend names (IGraphicsProcessingUnit::blit); without one
//     present() refuses.
//
// What it takes (DeviceInfo): triangle, line and point lists, indexed (16- and 32-bit) or not, any instance count (INSTANCEID; no
// per-instance attributes, so kFeatureInstancing is clear); one to eight colour targets of one format, a depth target with or without
// stencil; the depth test and write with every comparison; the stencil test with separate ops and masks (one state for both faces);
// culling and winding; the scissor and the viewport; blending with every factor but the dual-source ones (Min and Max with factors
// ONE, 11.4), every operation, the colour write mask, per-target state (kFeatureIndependentBlend) on every chip but R600 itself (no
// PER_MRT_BLEND, 11.4); 16 texture units of the colour formats with nearest or linear filtering, mipmaps off, the address modes repeat,
// mirrored repeat, clamp to edge, clamp to border and mirror once with the three border colours; Float1-Float4 vertex attributes from
// up to 8 vertex buffers (strides up to 2047 bytes, 11.7); push constants up to 1024 bytes (CONST[0..63]). Conventions are Vulkan's:
// depth 0..1 (DX_CLIP_SPACE_DEF), +Y down (row 0 of an image is the top), winding judged on screen.
//
// Not thread-safe (ScheduledDevice serialises the calls). The interface header has float members that the AArch64 kernel
// (-mgeneral-regs-only) cannot compile: on AArch64 this file is empty and no graphics_device() is offered (status file). No floating
// point is computed: floats are read as their bits and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define AMD_R600_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Blit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Command.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Surface.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r600 {

inline constexpr uint32_t kGdTextureUnits = 16;            // PS resources and samplers 0..15 (11.7: 160 resources, 18 samplers)
inline constexpr uint32_t kGdVertexAttributes = 16;        // gcn::TgsiShader::kMaxInputs
inline constexpr uint32_t kGdVertexBuffers = 8;            // graphics::kMaxVertexBuffers (FS resources 320..327)
inline constexpr uint32_t kGdColorTargets = 8;
inline constexpr uint32_t kGdVaryings = 16;                // graphics::kMaxVaryings (SPI_PS_INPUT_CNTL holds 32)
inline constexpr uint32_t kGdConstantBytes = gcn::TgsiShader::kMaxConsts * 16;   // CONST[0..63]
inline constexpr uint32_t kGdStreamDwords = 64 * 1024;     // the IB (256 KiB)
inline constexpr uint32_t kGdDrawReserve = 2048;           // more than one draw's or one clear's packets: a fuller IB is sent first
inline constexpr uint64_t kGdUploadBytes = 1ull << 20;     // the pushed constants and the clear rectangles of one IB
inline constexpr uint32_t kGdMaxStride = 2047;             // SQ_VTX_CONSTANT_WORD2 STRIDE (11 bits)
inline constexpr uint32_t kGdMaxBufferBytes = 0xFFFFFFFFu; // a buffer resource holds its size - 1 in 32 bits (11.7)

// GPU memory the backend hands out: a GTT buffer with its CPU view.
struct AmdR600GdMemory {
  uint64_t gpu_address = 0;
  uint64_t bytes = 0;
  ByteView cpu;
  uint32_t tiling = 0;   // the checker's tiling flags of the block (kCsTilingMicro for a depth image); the device sets it
};

// The GPU side of the device.
class AmdR600GdBackend {
 public:
  virtual const AmdR600Chip& chip() const = 0;
  // 7.5 / 7.6: the banks, pipes and group size of the engine set-up (the depth surfaces' 1D tiling and the checker's surface rules).
  virtual AmdR600Tiling tiling() const = 0;
  // Whether the GPU takes work now (false while suspended or stopped).
  virtual bool running() = 0;
  // At least `bytes` of GTT memory, 4 KiB aligned, zeroed, with a CPU view; null when there is none.
  virtual AmdR600GdMemory* allocate(uint64_t bytes) = 0;
  virtual void release(AmdR600GdMemory* memory) = 0;
  // Runs the IB `dwords` long at `gpu_address` on the GFX ring and waits for its fence (10.6). False when the GPU did not finish.
  [[nodiscard]] virtual bool execute(uint64_t gpu_address, uint32_t dwords) = 0;
  // Where present() shows images (null: present() refuses).
  virtual IGraphicsProcessingUnit* display() = 0;

 protected:
  AmdR600GdBackend() = default;
  ~AmdR600GdBackend() = default;
};

// Why the last submit() (or present()) failed.
enum class AmdR600GdFailure : uint8_t {
  None = 0,
  NotRecorded,     // not one of this device's command buffers, or one whose recording failed
  BadPass,         // no target, targets of different sizes or formats, a target not of this device or of the wrong usage, a nested pass
  BadDraw,         // a draw outside a pass, without a pipeline, without a vertex buffer an attribute reads, more targets than the pass
  StateRefused,    // a state the registers cannot hold (a viewport that is not a number, an index range outside the buffer), or a stream
                   // the command checker refused
  TextureRefused,  // a unit the fragment program samples has no image, or an image or view the texture unit cannot take
  Unsupported,     // a command whose feature the device does not offer (queries, compute, copies, resolves, ...)
  OutOfMemory,
  NotRunning,      // the GPU is suspended or stopped
  GpuFailed,       // the IB did not finish
};
const char* amd_r600_gd_failure_name(AmdR600GdFailure failure);

// --- Conversions the device uses, for its tests (pure functions).
namespace gd {
// CB_BLENDn_CONTROL factor code (StateRegisters companion, BLEND_*); false for a dual-source factor. For the alpha factors the
// colour forms of a constant mean its alpha.
[[nodiscard]] bool blend_factor_code(graphics::BlendFactor factor, bool alpha, uint8_t* code);
uint8_t blend_op_code(graphics::BlendOp op);
// The target's blend words of a BlendState (11.4: Min and Max take factors ONE). False for a dual-source factor.
[[nodiscard]] bool blend_of(const graphics::BlendState& state, AmdR600Blend* out);
// DB_DEPTH_CONTROL function (FRAG_NEVER .. FRAG_ALWAYS, numbered as CompareOp) and stencil-op codes.
uint8_t compare_code(graphics::CompareOp op);
uint8_t stencil_op_code(graphics::StencilOp op);
// SQ_TEX_SAMPLER_WORD0 CLAMP_* code of an address mode.
uint8_t address_mode_code(graphics::AddressMode mode);
// The sampler words of a SamplerDesc (11.7). The fields of features the device does not offer keep their defaults.
AmdR600Sampler sampler_of(const graphics::SamplerDesc& sampler);
// The DI_PT_* code of a topology; false for one the device does not draw.
[[nodiscard]] bool primitive_code(graphics::PrimitiveTopology topology, uint32_t* code);
// The companion's format name of a vertex format (Float1-Float4); null for any other.
const char* vertex_format_name(graphics::VertexFormat format);
// A float's bits (the interface carries floats; nothing is computed with them).
inline uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }
}  // namespace gd

class AmdR600GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};
class AmdR600GdBuffer;
class AmdR600GdImage;
class AmdR600GdShader;
class AmdR600GdPipeline;

class AmdR600GraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `stream_dwords` and `upload_bytes` size the IB and the upload area (smaller values let the tests reach the mid-submit flush).
  AmdR600GraphicsDevice(allocators::IAllocator& allocator, AmdR600GdBackend& backend, uint32_t stream_dwords = kGdStreamDwords,
                        uint64_t upload_bytes = kGdUploadBytes);
  ~AmdR600GraphicsDevice();
  AmdR600GraphicsDevice(const AmdR600GraphicsDevice&) = delete;
  AmdR600GraphicsDevice& operator=(const AmdR600GraphicsDevice&) = delete;

  // Builds the blit programs, allocates the IB, the upload area and the blit code, and checks the tiling. False (nothing kept) when a
  // step fails.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kMaxSurfaceDimension; }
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
  AmdR600GdFailure failure() const { return failure_; }
  AmdR600CmdStatus stream_failure() const { return stream_failure_; }   // the builder's status when it refused a value
  AmdR600CsResult check_failure() const { return check_failure_; }      // the checker's result when it refused the stream
  uint64_t submits() const { return submits_; }
  uint64_t batches() const { return batches_; }   // IBs sent (more than submits when the IB or the upload area filled)
  const char* last_shader_message() const { return shader_message_; }
  const AmdR600Chip& chip() const { return chip_; }
  const AmdR600GdMemory* memory_of(const graphics::IBuffer* buffer) const;
  const AmdR600GdMemory* memory_of(const graphics::IImage* image) const;
  const AmdR600GdMemory* code_of(const graphics::IPipeline* pipeline) const;
  // The layout of an image of this device (null for another).
  const AmdR600SurfaceLayout* layout_of(const graphics::IImage* image) const;

 private:
  struct Pass;
  struct Draw;

  bool fail(AmdR600GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == AmdR600GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  void release();
  AmdR600GdImage* own_image(graphics::IImage* image);
  AmdR600GdBuffer* own_buffer(graphics::IBuffer* buffer);
  // The stream's handle of `memory` (its index in the batch's relocation list), added on first use; false when the list cannot grow.
  [[nodiscard]] bool handle(const AmdR600GdMemory* memory, uint32_t* out);
  [[nodiscard]] bool ref(const AmdR600GdMemory* memory, uint64_t offset, AmdR600BufferRef* out);
  [[nodiscard]] bool translate(const AmdR600GdCommands& commands);
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool emit_clears(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool emit_pass_state(const Pass& p);
  [[nodiscard]] bool emit_draw(Pass& p, const Draw& d, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool emit_programs(const AmdR600GdPipeline& pipeline);
  [[nodiscard]] bool emit_constants(const AmdR600GdPipeline& pipeline, const Draw& d);
  [[nodiscard]] bool emit_vertex_buffers(const AmdR600GdPipeline& pipeline, const Draw& d);
  [[nodiscard]] bool emit_textures(const AmdR600GdPipeline& pipeline, const Draw& d);
  [[nodiscard]] bool emit_fixed_state(const Pass& p, const AmdR600GdPipeline& pipeline, const Draw& d);
  // The blitter's view of a pass target.
  [[nodiscard]] bool blit_surface(const AmdR600GdImage& image, AmdR600BlitSurface* out);
  // Sends the IB when it holds more than the reserve allows (`force`: whatever it holds), then starts the next one with the pass's
  // targets again.
  [[nodiscard]] bool flush_if_full(Pass& p, bool force);
  [[nodiscard]] bool begin_stream();
  // Closes the stream, copies it into the IB, has the checker patch and check it, runs it and waits.
  [[nodiscard]] bool flush();
  [[nodiscard]] bool stream_ok();
  bool room() const;

  allocators::IAllocator& allocator_;
  AmdR600GdBackend& backend_;
  const AmdR600Chip& chip_;
  AmdR600Tiling tiling_;
  AmdR600ShaderBackend compiler_;
  AmdR600BlitShaders blit_shaders_;
  UniquePointer<AmdR600Blitter> blitter_;
  uint32_t stream_dwords_;
  uint64_t upload_bytes_;
  bool ready_ = false;
  FixedString<64> name_;
  // The formats of the companion the device uses.
  AmdR600FormatId bgra8_ = 0, rgba8_ = 0, z32_ = 0, z32s8_ = 0;

  AmdR600GdMemory* ib_ = nullptr;
  AmdR600GdMemory* upload_ = nullptr;
  AmdR600GdMemory* blit_code_ = nullptr;
  AmdR600UploadArena arena_;
  UniquePointer<AmdR600CommandStream> stream_;
  List<const AmdR600GdMemory*> referenced_;   // handle i: referenced_[i]
  List<AmdR600CsRelocation> relocations_;

  Hive<AmdR600GdBuffer> buffers_;
  Hive<AmdR600GdImage> images_;
  Hive<AmdR600GdShader> shaders_;
  Hive<AmdR600GdPipeline> pipelines_;
  Hive<AmdR600GdCommands> recorders_;
  AmdR600GdFailure failure_ = AmdR600GdFailure::None;
  uint32_t failure_line_ = 0;
  AmdR600CmdStatus stream_failure_ = AmdR600CmdStatus::Ok;
  AmdR600CsResult check_failure_;
  uint64_t submits_ = 0, batches_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::amd_r600

#endif  // !__aarch64__
