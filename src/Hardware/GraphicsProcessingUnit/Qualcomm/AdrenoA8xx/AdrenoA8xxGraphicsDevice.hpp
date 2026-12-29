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

// The 3D device of an A8xx (graphics::IGraphicsDevice, contract DriverArchitecture.md 4.3) on the unit's 3D modules (docs/Hardware/Qualcomm/
// AdrenoA8xx.md section 11 over the A6xx 3D sections it keeps): buffers and images in GPU memory laid out by AdrenoA8xxLayout (colour images
// linear with mip levels, depth and stencil TILE6_3), shader modules compiled by the chip's Ir3 backend (make_a8xx_shader_backend), pipelines
// whose state AdrenoA8xxState emits, command buffers recorded by graphics::CommandRecorder and turned into command streams at submit().
//
// A job. submit() makes one job per render pass: the main buffer (IB1) is emit_stream_start() (BR with concurrent binning off, the
// stream_preamble() table, SP_MODE_CNTL), then AdrenoA8xxPass::emit_render_pass(): GMEM rendering without hardware binning in the bins
// gmem_layout() gives for the pass's attachments under the GMEM-mode cache placement, each bin loading or clearing its attachments, calling the
// pass's draw buffer (IB2) and storing them. The draw buffer holds every draw's state (program, raster, blend, viewport, vertex buffers,
// textures and constants that changed) and its draw packet. A job's buffers live in GPU memory allocated for it and released when it is done;
// submit() waits for each job (IAdrenoA8xxGdQueue::run).
//
// The format table (kGdFormats in the .cpp): the colour formats B8G8R8A8Unorm and R8G8B8A8Unorm (FMT6_8_8_8_8_UNORM with the WXYZ and WZYX
// swaps; the CPU sees 0xAARRGGBB in both), rendered into, sampled and presented; D32Float (FMT6_32_FLOAT, DEPTH6_32) with an optional separate
// stencil plane (FMT6_8_UINT), drawn into only. Vertex attributes Float1 .. Float4 (FMT6_32*_FLOAT).
//
// What it takes (DeviceInfo): triangles, lines and points; instanced draws with per-instance attributes and step rates; blending with every
// factor but the dual-source ones, the blend constant; up to 8 colour targets with blend state per target; the depth and stencil tests;
// textures with mip levels, nearest, linear and anisotropic filters, repeat, clamp-to-edge and mirrored repeat; 8 vertex buffers; push constants
// up to 256 vec4. LRZ is not used (every pass writes GRAS_LRZ_CNTL and RB_LRZ_CNTL 0, the depth test runs in the RB): the A8xx LRZ layout's
// per-slice metadata stride is a "needs a hardware test" item of section 19, and a wrong LRZ buffer culls visible pixels (status file).
//
// The queue of a running device (AdrenoA8xxDeviceQueue) keeps the device's GPU memory in an address space of its own (a process table, TTBR0,
// below 2^ias: the 3D packets take 49-bit addresses, the kernel space lies in the TTBR1 half), submitted on ring 0 with the pagetable switch.
//
// Not thread-safe (ScheduledDevice serialises the calls, contract 4.3). The interface header needs floating-point registers that the AArch64
// kernel is built without (-mgeneral-regs-only): on AArch64 this file is empty and the registration offers no graphics_device() (status file,
// integration request). Nothing here computes in floating point: floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define ADRENO_A8XX_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUserInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a8xx {

class AdrenoA8xxDevice;

inline constexpr uint32_t kGdMaxDimension = 16384;          // the 14-bit window and scissor coordinates
inline constexpr uint32_t kGdPushConstantBytes = 256 * 16;  // CONST[0..255]
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexBuffers = 8;             // graphics::kMaxVertexBuffers
inline constexpr uint32_t kGdVaryings = 16;
inline constexpr uint32_t kGdColorTargets = 8;
inline constexpr uint32_t kGdMainIbDwords = 64 * 1024;      // one job's main buffer (reserved once)
// The context number of the 3D device's submissions (non-zero; a context of its own so the submitter switches to its table).
inline constexpr uint32_t kGdContextSeqno = 0x47443031;

// Where a job runs: GPU memory, its cache maintenance and a ring. run() submits the main buffer and waits for it; false when the submission
// was refused, failed, or did not finish in time.
class IAdrenoA8xxGdQueue {
 public:
  virtual adreno_gmu::IAdrenoGmuGpuMemory& memory() = 0;
  // After the CPU wrote what the GPU reads / before the CPU reads what the GPU wrote.
  virtual void clean(ConstByteView bytes) = 0;
  virtual void invalidate(ConstByteView bytes) = 0;
  [[nodiscard]] virtual bool run(uint64_t address, uint32_t dwords) = 0;

 protected:
  IAdrenoA8xxGdQueue() = default;
  ~IAdrenoA8xxGdQueue() = default;
};

// GPU memory in one address space: each buffer its own DMA block mapped with 4 KiB alignment. Any number of buffers (a Hive of them); the
// kernel's AdrenoA8xxGpuMemory keeps a fixed table for the probe-time buffers instead.
class AdrenoA8xxGdMemory final : public adreno_gmu::IAdrenoGmuGpuMemory {
 public:
  AdrenoA8xxGdMemory(allocators::IAllocator& allocator, adreno_cs::AdrenoCsAddressSpace& space) : allocator_(allocator), space_(space), blocks_(allocator) {}
  ~AdrenoA8xxGdMemory() { release_all(); }
  AdrenoA8xxGdMemory(const AdrenoA8xxGdMemory&) = delete;
  AdrenoA8xxGdMemory& operator=(const AdrenoA8xxGdMemory&) = delete;

  [[nodiscard]] bool allocate_read_only(uint64_t bytes, adreno_gmu::GpuBuffer* out) override { return allocate(bytes, adreno_cs::kMapReadOnly, out); }
  // `privileged` is refused: nothing of the 3D device is for the CP's privileged accesses.
  [[nodiscard]] bool allocate_writable(uint64_t bytes, bool privileged, adreno_gmu::GpuBuffer* out) override;
  void release(const adreno_gmu::GpuBuffer& buffer) override;
  void release_all();
  uint64_t live() const { return blocks_.count(); }

 private:
  struct Block {
    driver::DmaBuffer memory;
    uint64_t gpu_address = 0;
  };
  [[nodiscard]] bool allocate(uint64_t bytes, uint32_t flags, adreno_gmu::GpuBuffer* out);

  allocators::IAllocator& allocator_;
  adreno_cs::AdrenoCsAddressSpace& space_;
  Hive<Block> blocks_;
};

// The queue of a running AdrenoA8xxDevice: ring 0, the 3D device's own process address space (TTBR0) with the device's TLB flush, waiting up to
// `timeout_us` for each job. initialize() builds the space; false: out of memory or the device is not running.
class AdrenoA8xxDeviceQueue final : public IAdrenoA8xxGdQueue {
 public:
  AdrenoA8xxDeviceQueue(allocators::IAllocator& allocator, AdrenoA8xxDevice& device, uint64_t timeout_us = 10'000'000);
  ~AdrenoA8xxDeviceQueue();
  AdrenoA8xxDeviceQueue(const AdrenoA8xxDeviceQueue&) = delete;
  AdrenoA8xxDeviceQueue& operator=(const AdrenoA8xxDeviceQueue&) = delete;

  [[nodiscard]] bool initialize();
  adreno_gmu::IAdrenoGmuGpuMemory& memory() override { return *memory_; }
  void clean(ConstByteView bytes) override { driver::dma_clean(bytes); }
  void invalidate(ConstByteView bytes) override { driver::dma_invalidate(bytes); }
  [[nodiscard]] bool run(uint64_t address, uint32_t dwords) override;
  uint64_t ttbr0() const { return space_ ? space_->ttbr() : 0; }
  uint64_t live_buffers() const { return memory_ ? memory_->live() : 0; }

 private:
  allocators::IAllocator& allocator_;
  AdrenoA8xxDevice& device_;
  uint64_t timeout_us_;
  UniquePointer<adreno_cs::AdrenoCsAddressSpace> space_;
  UniquePointer<AdrenoA8xxGdMemory> memory_;
};

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,     // the command buffer is not one of this device's, or its recording failed
  BadPass,         // a pass without a colour image of this device, images of different sizes, a target bound as a texture, a pass not ended
  BadDraw,         // a draw outside a pass, without a pipeline or a vertex buffer it reads, or reading past its buffers
  StateRefused,    // a state the hardware fields cannot hold (an emitter refused it), or a pass whose bins do not fit GMEM
  TextureRefused,  // a bound texture the device cannot sample, or an unbound unit the pipeline samples
  OutOfMemory,
  JobFailed,       // the queue did not run the job
  Unsupported,     // a command whose feature the device does not offer (queries, compute, resolves, copies, ...)
};
const char* gd_failure_name(GdFailure failure);

// One row of the format table: what an image of a graphics::Format is on the A8xx.
struct GdFormat {
  graphics::Format format;
  uint8_t fmt6;        // a6xx_format
  uint8_t swap;        // a3xx_color_swap of the memory surface
  uint8_t cpp;
  bool color;          // rendered into as a colour target, sampled, presented, read and written by the CPU
  bool depth;          // a depth attachment (with an optional separate FMT6_8_UINT stencil plane)
};
// The row of `format`; null for a format the device does not offer.
const GdFormat* gd_format(graphics::Format format);

class AdrenoA8xxGdBuffer;
class AdrenoA8xxGdImage;
class AdrenoA8xxGdShaderModule;
class AdrenoA8xxGdPipeline;
class AdrenoA8xxGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class AdrenoA8xxGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `chip_id` with the slice nibble (AdrenoA8xxDevice::chip_id()), `gmem_bytes` the GMEM of the enabled slices (AdrenoA8xxDevice::gmem_bytes()).
  AdrenoA8xxGraphicsDevice(allocators::IAllocator& allocator, uint32_t chip_id, uint32_t gmem_bytes, IAdrenoA8xxGdQueue& queue);
  ~AdrenoA8xxGraphicsDevice();
  AdrenoA8xxGraphicsDevice(const AdrenoA8xxGraphicsDevice&) = delete;
  AdrenoA8xxGraphicsDevice& operator=(const AdrenoA8xxGraphicsDevice&) = delete;

  // The user device entry, the shader backend and the GMEM-mode cache placement. False: a chip without a Mesa device entry or an Ir3 entry
  // (the A845 and A850), GMEM too small for its caches, or memory ran out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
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
  uint64_t jobs_run() const { return jobs_; }
  const GmemLayout& last_bins() const { return last_bins_; }
  const GmemCacheLayout& caches() const { return caches_; }
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  uint64_t stencil_address(const graphics::IImage* image) const;
  const SurfaceLayout* layout(const graphics::IImage* image) const;
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct PassState;
  friend class AdrenoA8xxGdBuffer;
  friend class AdrenoA8xxGdImage;
  friend class AdrenoA8xxGdShaderModule;
  friend class AdrenoA8xxGdPipeline;

  [[nodiscard]] bool allocate(uint64_t bytes, adreno_gmu::GpuBuffer* out);
  void release(adreno_gmu::GpuBuffer& buffer);
  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }

  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass, uint32_t textured_draws);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c);
  [[nodiscard]] bool emit_textures(PassState& s);
  [[nodiscard]] bool run_pass(PassState& s);
  // Releases what a submit() that stops early still holds (the pass's descriptor tables) and gives `ok` back.
  bool done_submit(PassState& s, bool ok);

  allocators::IAllocator& allocator_;
  uint32_t chip_id_;
  uint32_t gmem_bytes_;
  IAdrenoA8xxGdQueue& queue_;
  bool ready_ = false;
  const UserDevice* device_ = nullptr;
  adreno_ir3::ChipInfo isa_{};
  UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> backend_;
  GmemCacheLayout caches_{};
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  List<uint32_t> main_;
  List<uint32_t> draws_;
  Hive<AdrenoA8xxGdBuffer> buffers_;
  Hive<AdrenoA8xxGdImage> images_;
  Hive<AdrenoA8xxGdShaderModule> modules_;
  Hive<AdrenoA8xxGdPipeline> pipelines_;
  Hive<AdrenoA8xxGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  GmemLayout last_bins_{};
  const char* shader_message_ = "";
};

}  // namespace hardware::adreno_a8xx

#endif  // !__aarch64__
