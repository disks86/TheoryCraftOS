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

// The 3D device of Navi 1x (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3 and 8 item 3), built on the section 11
// building blocks of the unit and the GcnShaderIsa unit's shader backend:
//
//   resources   buffers and images in the GPU memory the queue gives (IAmdNavi1xGdQueue, GTT on a running chip): colour images
//               B8G8R8A8Unorm / R8G8B8A8Unorm in the linear swizzle mode (11.7 code 0; the pitch the hardware infers for a linear surface
//               is the width rounded up to 64 texels, kGdLinearPitchTexels), read and written by the CPU in place; depth images D32Float
//               in 64KB_Z_X (11.7 code 24, Navi1x.Swizzle.md: a 128 x 128 block of 4-byte elements, pipe-bank XOR 0), which only the GPU
//               reads and writes, optionally with an 8-bit stencil plane (ImageDesc::stencil) after the depth plane, also in 64KB_Z_X (a
//               256 x 256 block of 1-byte elements), 64 KiB aligned, its address in DB_STENCIL_READ/WRITE_BASE (11.7)
//   shaders     TGSI compiled for GFX10.1 by AmdIsaShaderBackend (the legacy wave64 ABI of AmdIsaTgsiCompiler.hpp: user SGPRs s[0:1] the
//               constants, s[2:3] the descriptor table), the code in a 256-byte aligned block of its own
//   pipelines   a legacy VS + PS pipeline (11.1 "Legacy VS only"): the 11.2 program registers (AmdNavi1xShaderState: RSRC1/RSRC2, the
//               late allocation and GE_PC_ALLOC), the 11.3 legacy rows (GE_CNTL, SPI_VS_OUT_CONFIG, SPI_SHADER_POS_FORMAT,
//               PA_CL_VS_OUT_CNTL), the pixel-shader interface (SPI_PS_INPUT_ENA/ADDR, SPI_PS_IN_CONTROL, SPI_PS_INPUT_CNTL_n linked by
//               semantic to the vertex shader's parameter exports, SPI_SHADER_COL_FORMAT / Z_FORMAT, DB_SHADER_CONTROL), and the 11.14
//               rasteriser, depth and blend registers, kept as register values and written when a draw binds the pipeline
//   submit()    one indirect buffer a submit: the 10.4 cache flush, the 11.6 graphics preamble and the fixed state of the device (screen,
//               window and generic scissors, AA masks, the legacy geometry registers), then each render pass: CB_COLOR0 (11.7), the depth
//               target or none, the viewport and scissor of the whole target, its clears drawn as a rectangle by the device's own
//               shaders; each draw with its descriptor table (V# per attribute, T# and S# per texture unit, 11.8) and constants in a
//               per-submit block, the user SGPRs pointing at them, and the 11.9 draw packets; each pass ends with the 11.10 barrier
//               that flushes the colour (and depth) caches and writes GL2 back, so the CPU sees the pixels. The queue runs the IB and
//               submit() waits for it.
//   present()   the image copied into the screen the device was given (IGraphicsProcessingUnit::blit, then present()); false without one.
//
// What it offers (DeviceInfo): triangle, line and point lists (kFeatureLines: lines one pixel wide, points one pixel), indexed (16- and
// 32-bit) and non-indexed draws, vertex attributes of the four 32-bit float formats from up to 8 buffers, push constants (up to
// kGdPushConstantBytes), up to 16 textures of the two colour formats with nearest and linear filters and every address mode with the
// three border colours (kFeatureAddressModes), cull mode and front face, the blend state with constant factors (kFeatureBlendState),
// viewport and scissor, a depth test and depth writes into a D32Float image, and the stencil test (DeviceLimits::stencil: one state for
// both faces, DB_DEPTH_CONTROL / DB_STENCIL_CONTROL / DB_STENCILREFMASK of 11.14) on its stencil plane, which a pass clears with the
// device's own rectangle (the stencil op Replace with the clear value as the reference); kFeature2RasterizerState (wireframe, depth bias,
// no depth clip, separate back-face stencil), up to eight colour targets with independent blending, every vertex format, the sRGB forms
// of both colour formats (kFeatureSrgbFormats: NUMBER_SRGB in CB_COLORn_INFO and 8_8_8_8_SRGB in the image descriptor), logic operations
// (kFeature2LogicOps: CB_COLOR_CONTROL ROP3), point fill and separate front and back fill modes (kFeature3PolygonModes,
// kFeature3SeparateFillModes: POLYMODE_FRONT/BACK_PTYPE) and the last vertex as the provoking one (kFeature3ProvokingVertexLast).
// Draws of several instances draw one, as the interface says for a device without kFeatureInstancing. Not offered (status file):
// multisampling, instancing, mipmaps and other texture kinds, the wider formats, sized points, dual-source blending, queries, compute,
// streamout, geometry and tessellation shaders.
//
// Conventions are the interface's (Vulkan's: clip-space depth 0..1, +Y down, winding judged on screen). Not thread-safe (ScheduledDevice
// serialises the calls, contract 4.3). The interface header carries floats, which the AArch64 kernel is built without: on AArch64 this
// file is empty and the device offers no graphics_device() (status file). Floats are read as bit patterns and handled with
// emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define AMD_NAVI1X_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xConfig.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGdQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateEmit.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kGdMaxDimension = 16384;          // the 14-bit MIP0_WIDTH/HEIGHT and the image descriptor's sizes (11.7, 11.8)
inline constexpr uint32_t kGdLinearPitchTexels = 64;        // 256 bytes of 4-byte texels: the linear pitch (status file, gap G-LINEAR)
inline constexpr uint32_t kGdDepthBlock = 128;              // a 64KB_Z_X block of 4-byte elements is 128 x 128 (Navi1x.Swizzle.md 1)
inline constexpr uint64_t kGdDepthAlignment = 65536;
inline constexpr uint32_t kGdStencilBlock = 256;            // a 64KB_Z_X block of 1-byte elements is 256 x 256 (Navi1x.Swizzle.md 1)
inline constexpr uint32_t kGdPushConstantBytes = 4096;      // 256 rows of four values read through s[0:1]
inline constexpr uint32_t kGdTextureUnits = 16;             // T# and S# 0 .. 15 of the ABI's table
inline constexpr uint32_t kGdVertexAttributes = 16;         // V# 0 .. 15
inline constexpr uint32_t kGdVaryings = 16;                 // the interface's limit (the ABI exports up to 32 parameters)
inline constexpr uint32_t kGdTableBytes = 1024;             // the descriptor table of the ABI (amd_isa::tgsi_abi::kTableBytes)
inline constexpr uint32_t kGdUserSgprs = 4;                 // s[0:1] constants, s[2:3] table (both stages)
inline constexpr uint64_t kGdDataAlignment = 256;
inline constexpr uint32_t kGdCodeAlignment = 256;           // PGM_LO holds address >> 8 (11.2)
inline constexpr uint32_t kGdBorderTableBytes = 4096;       // the border-colour table of TA_BC_BASE_ADDR (zeros: the table colour unused)

// The chip the device draws for: its table entry, the GC configuration the graphics bring-up measured (7.5, 7.7) and the ME microcode's
// feature version (SET_UCONFIG_REG_INDEX needs 26, 11.9).
struct GdChip {
  const ChipInfo* info = nullptr;
  GcConfig config;
  uint32_t me_feature_version = 0;
};

// Why the last submit() failed (failure(); last_submit_failure() gives the source line, for the log).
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

// One query slot of a submit (graphics::kMaxOcclusionQueries of them): its result memory in the submit's data block.
struct GdQuerySlot {
  ByteView cpu;
  uint64_t gpu = 0;
  uint8_t state = 0;       // 0 not begun, 1 open, 2 ended
  bool counted = false;    // an occlusion query (the other kinds are ignored: no kFeatureStatisticsQueries)
};

class AmdNavi1xGdBuffer;
class AmdNavi1xGdImage;
class AmdNavi1xGdShaderModule;
class AmdNavi1xGdPipeline;
class AmdNavi1xGdCommands final : public graphics::CommandRecorder {
 public:
  explicit AmdNavi1xGdCommands(allocators::IAllocator& allocator) : graphics::CommandRecorder(allocator, kGdPushConstantBytes) {}
};

class AmdNavi1xGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  AmdNavi1xGraphicsDevice(allocators::IAllocator& allocator, const GdChip& chip, IAmdNavi1xGdQueue& queue);
  ~AmdNavi1xGraphicsDevice();
  AmdNavi1xGraphicsDevice(const AmdNavi1xGraphicsDevice&) = delete;
  AmdNavi1xGraphicsDevice& operator=(const AmdNavi1xGraphicsDevice&) = delete;

  // The ISA target and shader backend, the scratch memory (border colours, barrier counter), the 11.6 preamble and the clear pipelines.
  // False: the chip has no table entry or no GFX10.1 target, the preamble was refused, or memory ran out; nothing works then and
  // nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // The screen present() copies into (null: present() refuses). Not owned; the caller clears it before the screen goes.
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
  const char* last_shader_message() const { return shader_message_; }
  // The register values a pipeline writes when a draw binds it.
  ArrayView<const RegisterValue> pipeline_registers(const graphics::IPipeline* pipeline) const;
  // The IB words of the last submit (a copy kept for the tests and the log).
  ArrayView<const uint32_t> last_ib() const { return ib_.view(); }

 private:
  struct Builder;
  struct Bindings;
  friend class AmdNavi1xGdBuffer;
  friend class AmdNavi1xGdImage;
  friend class AmdNavi1xGdShaderModule;
  friend class AmdNavi1xGdPipeline;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  [[nodiscard]] bool count_data(const AmdNavi1xGdCommands& commands, uint64_t* bytes);
  [[nodiscard]] bool build(const AmdNavi1xGdCommands& commands, Builder& b);
  [[nodiscard]] bool begin_pass(Builder& b, Bindings& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool end_pass(Builder& b, Bindings& s);
  [[nodiscard]] bool begin_query(Builder& b, Bindings& s, uint32_t slot, uint32_t kind);
  [[nodiscard]] bool end_query(Builder& b, Bindings& s, bool by_slot, uint32_t slot);
  [[nodiscard]] bool finish_queries(Builder& b, Bindings& s);
  [[nodiscard]] bool collect_queries(AmdNavi1xGdCommands& commands);
  uint32_t render_backends() const;
  [[nodiscard]] bool clear_pass(Builder& b, Bindings& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool emit_region(Builder& b, Bindings& s);
  [[nodiscard]] bool draw(Builder& b, Bindings& s, bool indexed, uint32_t count, uint32_t first, int32_t vertex_offset, ConstByteView constants);
  [[nodiscard]] bool vertex_descriptors(Bindings& s, const AmdNavi1xGdPipeline& pipeline, ByteView table, int64_t base_vertex);
  [[nodiscard]] bool texture_descriptors(Bindings& s, const AmdNavi1xGdPipeline& pipeline, ByteView table);
  [[nodiscard]] bool data(Builder& b, uint64_t bytes, ByteView* cpu, uint64_t* gpu);
  [[nodiscard]] bool make_clear_pipelines();
  void release_all();

  allocators::IAllocator& allocator_;
  GdChip chip_;
  IAmdNavi1xGdQueue& queue_;
  IGraphicsProcessingUnit* screen_ = nullptr;
  bool ready_ = false;
  amd_isa::IsaTarget isa_{};
  UniquePointer<amd_isa::AmdIsaShaderBackend> backend_;
  GdMemory scratch_{};                // 0: the border-colour table (kGdBorderTableBytes, zeros); then the barrier counter
  uint32_t barrier_value_ = 0;
  RegisterList<160> fixed_state_;      // the 11.6 preamble and the device's fixed state, written at the start of every IB
  graphics::IShaderModule* clear_vs_ = nullptr;
  graphics::IShaderModule* clear_fs_ = nullptr;
  // The clear pipelines by what they write: bit 0 colour, bit 1 depth (function always), bit 2 stencil (Replace, function always);
  // entry 0 is unused. What a clear does not write it leaves alone (colour mask 0, depth and stencil tests off).
  static constexpr uint32_t kClearColour = 1, kClearDepth = 2, kClearStencil = 4, kClearKinds = 8;
  graphics::IPipeline* clear_pipelines_[kClearKinds] = {};
  uint32_t clear_mask(const graphics::RenderPassBegin& pass) const;
  List<uint32_t> ib_;
  List<GdQuerySlot> query_slots_;      // kFeatureOcclusionQueries: the slots of the submit being built (sized at the first query)
  Hive<AmdNavi1xGdBuffer> buffers_;
  Hive<AmdNavi1xGdImage> images_;
  Hive<AmdNavi1xGdShaderModule> modules_;
  Hive<AmdNavi1xGdPipeline> pipelines_;
  Hive<AmdNavi1xGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  GdJobInfo last_job_{};
  const char* shader_message_ = "";
};

}  // namespace hardware::amd_navi1x

#endif  // !__aarch64__
