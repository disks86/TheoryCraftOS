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

// The 3D device of a GFX8 GPU (graphics::IGraphicsDevice, contract DriverArchitecture.md 4.3 and 8 item 3), built from
// docs/Hardware/AMD/VolcanicIslandsPolaris.md section 11 and its Descriptors companion:
//
//   resources   buffers and images in GART memory the queue gives (IAmdPolarisGdQueue): colour images B8G8R8A8Unorm / R8G8B8A8Unorm in the
//               chip's linear-aligned tile mode (the GB_TILE_MODE entry whose array mode is ARRAY_LINEAR_ALIGNED, pitch a multiple of 64
//               texels), so that the CPU reads and writes them in place; depth images D32Float (no stencil) 1D thin tiled with depth
//               micro tiles (the chip's table entry 0 .. 7 of that kind), read and written by the CPU through the detiling of
//               SouthernSeaIslands.md 9.9 (read_depth_subresource / write_depth_subresource, level 0)
//   shaders     TGSI compiled for the chip's GFX8 target by the GcnShaderIsa unit's AmdIsaShaderBackend (vertex and fragment), the code in a
//               256-byte aligned buffer of its own
//   pipelines   the program registers (amd_isa::build_program_registers) and the context state of 11.3 (shader interface, rasteriser,
//               blending), kept as register values and emitted when a draw uses the pipeline
//   submit()    one indirect buffer per submit, in a job arena: the 11.2 preamble, a cache invalidation, then each render pass: its clear by
//               CP DMA fills (11.5), the colour target, scissors and viewport registers, and each draw with its descriptor table (V# per
//               vertex attribute, T# and S# per texture unit, Descriptors companion sections 1, 3, 5 and the shader ABI's table layout) and
//               constants in the arena, the user SGPRs pointing at them, and the 11.3 draw packets; with a depth image its DB registers
//               and its clear (a CP DMA fill), and each draw's DB_DEPTH_CONTROL; the pass ends with a barrier that flushes the colour
//               (and depth) caches and writes L2 back (Descriptors 7). copy_image between two colour images of one format: CP DMA (11.5). The queue runs the IB (on hardware: pm4_graphics_job on the
//               graphics ring, with the 10.9 CE/DE metadata in a virtual function) and submit() waits for it.
//   present()   refused (false): the display adapter of IDriverInstance::display() does not exist yet (status file, K1)
//   multisampling (kFeatureMultisample, 2, 4 and 8 samples where the chip's tables and memory rows lay them out): colour images 2D tiled
//               with tile index 14 (SouthernSeaIslands.md 9.8), each with its FMASK and CMASK (9.10) and a single-sample 2D surface the
//               resolve writes; depth images 2D tiled with a depth entry 0 .. 7; per pass the sample locations and centroid priority, per
//               draw PA_SC_AA_CONFIG / DB_EQAA / PA_SC_MODE_CNTL_0.MSAA_ENABLE / DB_ALPHA_TO_MASK; resolve_image a CB_RESOLVE draw into that
//               surface followed by a textured draw into the (linear) destination
//
// What it offers (DeviceInfo): triangle, line and point lists (kFeatureLines: lines one pixel wide by the diamond-exit rule, points one
// pixel), indexed and non-indexed draws, vertex attributes of the 32-bit float, 8-bit and 16-bit normalised and integer formats from up to
// 8 buffers, push constants, textures sampled from the two colour formats with nearest and linear filters and every address mode, cull mode
// and front face, the blend state (kFeatureBlendState) per target (kFeatureIndependentBlend), up to eight colour targets a pass
// (kFeatureMultipleTargets), viewport and scissor, a depth test and depth writes into a D32Float image, image copies on the GPU
// (copies_from) and depth copies (kFeature2DepthCopies: copy_subresource and the depth plane through the CPU). Draws of several instances
// draw one, as the interface says for a device without kFeatureInstancing. Multisampled colour and depth attachments of 2, 4 and 8 samples
// with resolves (kFeatureMultisample). Not offered (status file): stencil, instancing (R9), compute (R8), depth resolves and the other
// resolve modes, COLOR[0] broadcast to several targets with the x86-64 GFX8 compiler (R10).
//
// Conventions are the interface's (Vulkan's: clip-space depth 0..1, +Y down, winding judged on screen). Not thread-safe (ScheduledDevice serialises
// the calls, contract 4.3). The interface header needs floating-point registers the AArch64 kernel is built without: on AArch64 this file is empty
// and the instance offers no graphics_device() (integration request in the status file). Nothing here computes in floating point: floats are read
// as bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define AMD_POLARIS_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBarrier.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPm4.hpp"
#include "ObjectContainer/List.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_polaris {

inline constexpr uint32_t kGdMaxDimension = 16384;             // the 14-bit WIDTH / HEIGHT of the image descriptor and the scissors
inline constexpr uint32_t kGdPushConstantBytes = 4096;         // 256 vec4 read through s[0:1]
inline constexpr uint32_t kGdTextureUnits = 16;                // the ABI's table: T# and S# 0 .. 15
inline constexpr uint32_t kGdVertexAttributes = 16;            // V# 0 .. 15
inline constexpr uint32_t kGdLinearPitchAlign = 64;            // texels (linear-aligned surfaces)
inline constexpr uint64_t kGdArenaStartBytes = 256 * 1024;     // a submit's first arena; doubled while one does not fit
inline constexpr uint64_t kGdArenaMaxBytes = 64ull << 20;
inline constexpr uint32_t kGdTableBytes = 1024;
inline constexpr uint32_t kGdColorTargetStride = 15;          // dwords from CB_COLORn_BASE to CB_COLORn+1_BASE (0x3C bytes, 11.3)
inline constexpr uint32_t kGdHalfPixel12p4 = 8;                // half a pixel in the 12.4 fixed point of PA_SU_POINT_SIZE / PA_SU_LINE_CNTL
inline constexpr uint32_t kGdNoDepthIndex = 0xFF;
inline constexpr uint32_t kGdNoTileIndex = 0xFF;
inline constexpr uint32_t kGdMsaaTileIndex = 14;                 // the GFX7 / GFX8 2D thin entry of colour surfaces and FMASKs (9.8, 9.10)                // the descriptor table of the shader ABIs (V# 16 * i, T# 256 + 32 * i, S# 768 + 16 * i)

// GPU memory as the queue gives it: the CPU view (zeroed; what the CPU writes is seen by the GPU after clean()) and the GPU address
// (4096-byte aligned; release() finds the block by it).
struct GdMemory {
  ByteView cpu;
  uint64_t gpu = 0;
};

// Where the device's work runs. run() executes an IB of `dwords` at `address` and waits for it; false when it was refused, failed or timed out.
class IAmdPolarisGdQueue {
 public:
  [[nodiscard]] virtual bool allocate(uint64_t bytes, GdMemory* out) = 0;
  virtual void release(GdMemory& memory) = 0;
  virtual void clean(ConstByteView bytes) = 0;
  virtual void invalidate(ConstByteView bytes) = 0;
  [[nodiscard]] virtual bool run(uint64_t address, uint32_t dwords) = 0;

 protected:
  IAmdPolarisGdQueue() = default;
  ~IAmdPolarisGdQueue() = default;
};

class AmdPolarisEngines;
class AmdPolarisGartBuffer;

// The queue of running engines: GART buffers (AmdPolarisGartBuffer), the graphics ring, one job a run (pm4_graphics_job: VMID 0, a context
// switch on the first job, its own fence slot; under SR-IOV with the CE/DE metadata of 10.9 in a context-save area, preemptible), waiting
// up to `timeout_us` on the ring's fence.
class AmdPolarisDeviceQueue final : public IAmdPolarisGdQueue {
 public:
  AmdPolarisDeviceQueue(allocators::IAllocator& allocator, AmdPolarisEngines& engines, uint64_t timeout_us = 10'000'000);
  ~AmdPolarisDeviceQueue();
  AmdPolarisDeviceQueue(const AmdPolarisDeviceQueue&) = delete;
  AmdPolarisDeviceQueue& operator=(const AmdPolarisDeviceQueue&) = delete;

  [[nodiscard]] bool allocate(uint64_t bytes, GdMemory* out) override;
  void release(GdMemory& memory) override;
  void clean(ConstByteView bytes) override;
  void invalidate(ConstByteView bytes) override;
  [[nodiscard]] bool run(uint64_t address, uint32_t dwords) override;
  uint64_t jobs() const { return jobs_; }

 private:
  [[nodiscard]] bool prepare();
  allocators::IAllocator& allocator_;
  AmdPolarisEngines& engines_;
  uint64_t timeout_us_;
  Hive<AmdPolarisGartBuffer> buffers_;
  GdMemory fence_{};    // the job fence slot (8 bytes) and, from 4096, the context-save area of a virtual function
  bool prepared_ = false;
  bool first_job_ = true;
  uint64_t jobs_ = 0;
};

// The chip the device draws for.
struct GdChip {
  const ChipInfo* info = nullptr;
  GfxConfig gfx;                  // the engine counts (1.4)
  RasterPair raster;              // PA_SC_RASTER_CONFIG / _1 as the kernel programmed them
  uint32_t row_size_kib = 0;      // the memory row (GB_ADDR_CONFIG ROW_SIZE: 1, 2 or 4 KiB); 2D surfaces need it, so 0 offers no multisampling
};

// Why the last submit() failed (failure(); last_submit_failure() gives the source line, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,     // not one of this device's command buffers
  BadPass,         // a pass without a colour image of this device, or not ended, or drawing into a texture it samples
  BadDraw,         // a draw outside a pass, without a pipeline, a vertex or index buffer it reads, or reading outside them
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
  uint32_t copies = 0;
  uint32_t resolves = 0;
  uint64_t arena_bytes = 0;
  uint64_t ib_address = 0;
};

class AmdPolarisGdBuffer;
class AmdPolarisGdImage;
class AmdPolarisGdShaderModule;
class AmdPolarisGdPipeline;
class AmdPolarisGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class AmdPolarisGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  AmdPolarisGraphicsDevice(allocators::IAllocator& allocator, const GdChip& chip, IAmdPolarisGdQueue& queue);
  ~AmdPolarisGraphicsDevice();
  AmdPolarisGraphicsDevice(const AmdPolarisGraphicsDevice&) = delete;
  AmdPolarisGraphicsDevice& operator=(const AmdPolarisGraphicsDevice&) = delete;

  // The ISA target, the shader backend, the linear tile index, the scratch memory (border colours, barrier counters). False: the chip has
  // no ISA target or no linear-aligned tile mode, or memory ran out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }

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
  uint32_t linear_tile_index() const { return linear_index_; }
  uint32_t depth_tile_index() const { return depth_index_; }   // kGdNoDepthIndex: the chip's table has none the DB can name
  uint32_t msaa_tile_index() const { return msaa_index_; }     // kGdNoTileIndex: no multisampling
  // The 2D thin depth entry (0 .. 7) of `samples` (2, 4, 8), kGdNoTileIndex for none.
  uint32_t msaa_depth_tile_index(uint32_t samples) const;
  uint32_t sample_counts() const { return sample_counts_; }     // bit n: n samples
  uint64_t gpu_address_fmask(const graphics::IImage* image) const;
  uint64_t gpu_address_cmask(const graphics::IImage* image) const;
  uint64_t gpu_address_resolve(const graphics::IImage* image) const;
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint32_t image_pitch(const graphics::IImage* image) const;   // texels
  const char* last_shader_message() const { return shader_message_; }
  // The IB words of the last submit (a copy kept for the tests and the log).
  ArrayView<const uint32_t> last_ib() const { return ib_.view().first(last_job_.ib_dwords < ib_.view().size() ? last_job_.ib_dwords : ib_.view().size()); }

 private:
  struct Bindings;
  struct Builder;
  struct DrawArgs {
    bool indexed = false;
    uint32_t count = 0, first = 0;
    int32_t vertex_offset = 0;
  };
  friend class AmdPolarisGdBuffer;
  friend class AmdPolarisGdImage;
  friend class AmdPolarisGdShaderModule;
  friend class AmdPolarisGdPipeline;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  // One attempt at building the submit into an arena of `bytes`; `overflow` set when only room ran out.
  [[nodiscard]] bool build(const AmdPolarisGdCommands& commands, Builder& b, bool* overflow);
  [[nodiscard]] bool begin_pass(Builder& b, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool depth_target(AmdPolarisCommandWriter& w, const AmdPolarisGdImage* depth, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool draw(Builder& b, Bindings& s, const DrawArgs& c, ConstByteView constants);
  // The CB_COLORn registers of a colour surface (11.3, Descriptors 6.2); the pass's sample locations (11.3); a pass's clear of one target.
  [[nodiscard]] bool colour_target(AmdPolarisCommandWriter& w, uint32_t n, const AmdPolarisGdImage* image, bool resolve_surface);
  [[nodiscard]] bool sample_locations(AmdPolarisCommandWriter& w, uint32_t samples);
  // resolve_image (kFeatureMultisample, Average): a CB_RESOLVE draw from the source into its resolve surface, then a textured draw of that
  // surface into the destination.
  [[nodiscard]] bool resolve(Builder& b, Bindings& s, const graphics::RecordedCommand& c);
  // The shaders, pipelines and the vertex buffer of the two draws of a resolve (made by initialize; without them no multisampling).
  [[nodiscard]] bool prepare_blit();
  // Whether the chip's tables lay out colour, FMASK, resolve and depth surfaces of `samples`.
  [[nodiscard]] bool layouts_for(uint32_t samples) const;
  [[nodiscard]] bool copy(Builder& b, const graphics::RecordedCommand& c);
  // IImage::copy_subresource of two depth images (kFeature2DepthCopies): a job of its own on the queue, the bytes by CP DMA (11.5).
  [[nodiscard]] bool copy_surface(uint64_t destination, uint64_t source, uint64_t bytes);

  allocators::IAllocator& allocator_;
  GdChip chip_;
  IAmdPolarisGdQueue& queue_;
  bool ready_ = false;
  amd_isa::IsaTarget isa_{};
  UniquePointer<amd_isa::AmdIsaShaderBackend> backend_;
  uint32_t linear_index_ = 0;
  uint32_t depth_index_ = kGdNoDepthIndex;   // the 1D thin depth entry of the tile table (0 .. 7), or none: no depth images
  uint32_t depth_tile_word_ = 0;              // its GB_TILE_MODE word
  uint32_t msaa_index_ = kGdNoTileIndex;      // kGdMsaaTileIndex when it is a 2D thin entry of thin micro tiles
  uint32_t sample_counts_ = 0;
  graphics::IShaderModule* blit_vs_ = nullptr;
  graphics::IShaderModule* blit_fs_ = nullptr;       // the colour of its vertices (the resolve draw: what it exports is not written)
  graphics::IShaderModule* blit_fs_tex_ = nullptr;   // texture unit 0
  graphics::IPipeline* blit_resolve_ = nullptr;
  graphics::IPipeline* blit_copy_ = nullptr;
  graphics::IBuffer* blit_vertices_ = nullptr;
  GdMemory scratch_{};     // 0: border colours (4 KiB, zero); 4096: barrier counter; 4104: the EOP-bug dword
  BarrierState barrier_{};
  List<uint32_t> ib_;      // the IB being built (copied into the arena)
  uint64_t arena_bytes_ = kGdArenaStartBytes;
  Hive<AmdPolarisGdBuffer> buffers_;
  Hive<AmdPolarisGdImage> images_;
  Hive<AmdPolarisGdShaderModule> modules_;
  Hive<AmdPolarisGdPipeline> pipelines_;
  Hive<AmdPolarisGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  GdJobInfo last_job_{};
  const char* shader_message_ = "";
};

}  // namespace hardware::amd_polaris

#endif  // !__aarch64__
