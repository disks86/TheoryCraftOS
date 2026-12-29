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

// The 3D device of an R300-R500 / RS4xx-RS7xx Radeon (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the
// unit's command layer (docs/Hardware/AMD/R300.md 11: AmdR300State, AmdR300Vertex, AmdR300Texture, AmdR300Pvs, AmdR300Fragment,
// AmdR300FragmentR500), its shader compilers (AmdR300ShaderBackend, 4.4) and the indirect buffers and fences of the device (10.5, 10.6).
//
//   - Memory. Every buffer, image, the indirect buffer and the vertex upload area are GTT buffers (9.6): system memory the GPU reaches
//     through the GART and the CPU reads and writes directly (snooped, so no cache maintenance). The device never keeps anything in video
//     memory, so a suspend loses nothing (the GART table is restored from its shadow on resume, 7.2).
//   - Images. B8G8R8A8Unorm and R8G8B8A8Unorm colour images (RB3D format 6 = ARGB8888; the R8G8B8A8 order through the US_OUT_FMT
//     component selects and the swapped write mask of 11.13, and the texture swizzle of 11.12), linear (no tiling: the CPU reads them);
//     D32Float depth images kept as 24-bit depth with an 8-bit stencil plane (ZB_FORMAT 2). Layouts come from compute_layout (11.18).
//     One level, one layer, one sample.
//   - Shaders. TGSI through AmdR300ShaderBackend. CONST[n] of both stages is push-constant row n: each draw loads the vertex constant
//     image with append_pvs_constants and the fragment constants with append_us_constants / append_r5_constants (the uniform lists the
//     compilers return). A fragment program is compiled again for each pipeline with its colour-target count. On a chip with a vertex
//     engine the vertex program is PVS code with VAP_CNTL's Direct3D clip-space bit (11.5: z from 0 to w); the RS block (11.9) is built
//     from the vertex program's outputs and the fragment program's inputs (GENERIC[n] to GENERIC[n], COLOR[n] to COLOR[n]).
//   - The chips without a vertex engine (RS400, RS480, RS600, RS690, RS740) run the vertex module's function on the CPU
//     (ShaderModuleDesc::vertex_function; GENERIC[n] of the fragment program is varying n): AmdR300SoftVertex clips the primitives and
//     maps them to window coordinates, the vertices go into the upload area and are drawn with VAP_TCL_BYPASS (11.2). x86-64 only (these
//     chips are x86 chipsets).
//   - Command buffers. Recorded by graphics::CommandRecorder and translated at submit() into one command stream in the kernel form of
//     17.2 (each address followed by a relocation naming the buffer), which AmdR300CsChecker then checks and links (17.3: every register
//     against the family's list, every draw against the sizes of the buffers it can touch) before it goes to the GPU as an indirect
//     buffer with a fence; submit() waits for the fence. When the stream or the upload area fills in the middle of a command buffer, the
//     part so far is sent and waited for, and the state is written again; a refusal after that leaves the earlier part executed.
//     Clears are draws of a quad covering the target (depth and stencil with their tests set to "always" and replace).
//   - Present. The image's pixels are copied by the CPU into the display's frame buffer (IGraphicsProcessingUnit::blit), the smaller of
//     the two sizes.
//
// What it takes (DeviceInfo): triangle, line and point lists, indexed (16- and 32-bit, from memory; a 16-bit list starting at an odd
// index through the 11.4 rules or a copy) or not, one instance; one to four colour targets of one format, and a depth target with or
// without stencil; depth test and write with every comparison; the stencil test (one state for both faces); culling and winding; the
// scissor; blending with every factor but the dual-source ones, every operation, the blend constant, the colour write mask; the address
// modes repeat, mirrored repeat, clamp to edge, clamp to border (the three border colours) and mirror once; Float1-Float4 vertex
// attributes from up to 8 vertex buffers (strides and offsets multiples of 4 bytes, strides up to 1020 bytes); 16 texture units of
// the colour formats with nearest or linear filtering; push constants up to kAmdR300GdConstantBytes. Conventions are Vulkan's: depth
// 0..1, +Y down (row 0 of an image is the top), winding judged on screen. Images up to max_render_dimension / max_texture_dimension
// of the chip (2048 before the R500 group: the 11-bit size fields of 11.12).
//
// Not thread-safe (ScheduledDevice serialises the calls); every call that touches GPU memory holds the backend's lock. The interface
// header has float members that the AArch64 kernel (-mgeneral-regs-only) cannot compile: on AArch64 this file is empty and no
// graphics_device() is offered (status file, gaps). Outside the CPU vertex path no floating point is computed: floats are read as
// their bits and handled with emulation::softfloat (AmdR300FloatBits), which the RISC-V kernel (rv64imac, no FPU code) needs.
#pragma once

#if !defined(__aarch64__)
#define AMD_R300_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300CsChecker.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::amd_r300 {

class AmdR300Device;
class AmdR300Buffers;

inline constexpr uint32_t kAmdR300GdTextureUnits = 16;     // 11.12: TX_ENABLE has 16 units
inline constexpr uint32_t kAmdR300GdVaryings = 8;          // 11.9: eight texture-coordinate sets
inline constexpr uint32_t kAmdR300GdAttributes = 16;       // 11.2: sixteen elements
inline constexpr uint32_t kAmdR300GdVertexBuffers = 8;
inline constexpr uint32_t kAmdR300GdColorTargets = 4;      // 11.13
inline constexpr uint32_t kAmdR300GdConstantRows = 32;     // CONST[0..31]: the R300/R400 fragment constant memory (11.10)
inline constexpr uint32_t kAmdR300GdConstantBytes = kAmdR300GdConstantRows * 16;
inline constexpr uint32_t kAmdR300GdStreamDwords = 256 * 1024;     // the indirect buffer (1 MiB)
inline constexpr uint32_t kAmdR300GdDrawReserve = 32 * 1024;       // the most one draw's state and packets take: a fuller stream is sent first
inline constexpr uint64_t kAmdR300GdUploadBytes = 4ull << 20;      // clear quads, copied indices and CPU-transformed vertices
inline constexpr uint32_t kAmdR300GdMaxRelocations = 512;
inline constexpr uint32_t kAmdR300GdMaxDrawCount = 0xFFFF;         // VF_CNTL bits 31:16 (11.4)

// GPU memory the backend hands out: a GTT buffer with its CPU view.
struct AmdR300GdMemory {
  uint64_t gpu_address = 0;
  uint64_t bytes = 0;
  ByteView cpu;
};

// The GPU side of the device.
class AmdR300GdBackend {
 public:
  virtual const AmdR300Chip& chip() const = 0;
  // Whether the GPU takes work now (false while suspended or stopped).
  virtual bool running() = 0;
  // At least `bytes` of GTT memory, 4 KiB aligned, zeroed, with a CPU view; null when there is none.
  virtual AmdR300GdMemory* allocate(uint64_t bytes) = 0;
  virtual void release(AmdR300GdMemory* memory) = 0;
  // Runs the indirect buffer `dwords` long at `gpu_address` and waits for it (10.5, 10.6). False when the GPU did not finish it.
  [[nodiscard]] virtual bool execute(uint64_t gpu_address, uint32_t dwords) = 0;
  // Where present() shows images (null: present() refuses).
  virtual IGraphicsProcessingUnit* display() = 0;
  // The lock around the memory and the submissions (null: the caller serialises).
  virtual kernel::Mutex* lock() = 0;

 protected:
  AmdR300GdBackend() = default;
  ~AmdR300GdBackend() = default;
};

// AmdR300GdBackend over a running AmdR300Device: GTT buffers of its AmdR300Buffers, its indirect buffers and fences, and the screen
// set with set_display().
class AmdR300DeviceGdBackend final : public AmdR300GdBackend {
 public:
  static constexpr uint64_t kExecuteTimeoutUs = 10'000'000;
  explicit AmdR300DeviceGdBackend(AmdR300Device& device);
  ~AmdR300DeviceGdBackend();
  AmdR300DeviceGdBackend(const AmdR300DeviceGdBackend&) = delete;
  AmdR300DeviceGdBackend& operator=(const AmdR300DeviceGdBackend&) = delete;
  void set_display(IGraphicsProcessingUnit* display) { display_ = display; }

  const AmdR300Chip& chip() const override { return chip_; }
  bool running() override;
  AmdR300GdMemory* allocate(uint64_t bytes) override;
  void release(AmdR300GdMemory* memory) override;
  bool execute(uint64_t gpu_address, uint32_t dwords) override;
  IGraphicsProcessingUnit* display() override { return display_; }
  kernel::Mutex* lock() override { return &lock_; }

 private:
  struct Block;
  AmdR300Device& device_;
  AmdR300Chip chip_;
  IGraphicsProcessingUnit* display_ = nullptr;
  Hive<Block> blocks_;
  kernel::Mutex lock_;
};

// Why the last submit() (or present()) failed.
enum class AmdR300GdFailure : uint8_t {
  None = 0,
  NotRecorded,     // not one of this device's command buffers, or its recording failed
  BadPass,         // no target, targets of different sizes or formats, a target not of this device, too many targets, a level or layer
  BadDraw,         // a draw outside a pass, without a pipeline or a vertex buffer, a pipeline wanting more targets than the pass has
  StateRefused,    // a state the registers cannot hold (an offset beyond 32 bits, an index outside its buffer, a viewport that is empty)
  TextureRefused,  // a unit the fragment program samples has no image, a sampler or image a texture unit cannot take
  Unsupported,     // a command whose feature the device does not offer (queries, compute, copies, resolves, instancing, ...)
  OutOfMemory,
  StreamRefused,   // the command-stream checker (17.3) refused the stream: a bug of this device, never the caller's
  NotRunning,      // the device is suspended or stopped
  GpuFailed,       // the indirect buffer did not finish
};
const char* amd_r300_gd_failure_name(AmdR300GdFailure failure);

class AmdR300GdBuffer;
class AmdR300GdImage;
class AmdR300GdShader;
class AmdR300GdPipeline;
class AmdR300GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class AmdR300GraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `stream_dwords` and `upload_bytes` size the indirect buffer and the upload area (smaller values let the tests reach the
  // mid-submit flush).
  AmdR300GraphicsDevice(allocators::IAllocator& allocator, AmdR300GdBackend& backend, uint32_t stream_dwords = kAmdR300GdStreamDwords,
                        uint64_t upload_bytes = kAmdR300GdUploadBytes);
  ~AmdR300GraphicsDevice();
  AmdR300GraphicsDevice(const AmdR300GraphicsDevice&) = delete;
  AmdR300GraphicsDevice& operator=(const AmdR300GraphicsDevice&) = delete;

  // Allocates the indirect buffer and the upload area and compiles the clear programs. False (nothing kept) when a step fails.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override;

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
  AmdR300GdFailure failure() const { return failure_; }
  CsCheckResult last_check() const { return last_check_; }
  uint64_t submits() const { return submits_; }
  uint64_t batches() const { return batches_; }   // indirect buffers sent (more than submits when the stream or upload area filled)
  const char* last_shader_message() const { return shader_message_; }
  const AmdR300Chip& chip() const { return chip_; }
  const AmdR300GdMemory* memory_of(const graphics::IBuffer* buffer) const;
  const AmdR300GdMemory* memory_of(const graphics::IImage* image) const;
  // The pitch in bytes of an image of this device (0 for another).
  uint32_t pitch_of(const graphics::IImage* image) const;

 private:
  struct Draw;
  struct Pass;
  friend class AmdR300GdImage;

  bool fail(AmdR300GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == AmdR300GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  void release();
  [[nodiscard]] bool compile(const char* text, gpu::ShaderBackendStage stage, uint32_t color_targets, gpu::ShaderBinary& out);
  // The relocation index of `memory` in the current stream (17.2), added on first use.
  [[nodiscard]] bool reloc(AmdR300GdMemory* memory, int32_t* index);
  [[nodiscard]] bool translate(const AmdR300GdCommands& commands);
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool emit_pass_state(const Pass& p);
  [[nodiscard]] bool emit_clear(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool emit_draw(Pass& p, Draw& d, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool emit_state(const Pass& p, Draw& d);
  [[nodiscard]] bool emit_constants(const AmdR300GdPipeline& pipeline, ConstByteView constants, bool vertex);
  [[nodiscard]] bool emit_textures(const AmdR300GdPipeline& pipeline, const Pass& p, Draw& d);
  [[nodiscard]] bool emit_vertices_gpu(Pass& p, Draw& d, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool emit_vertices_cpu(Pass& p, Draw& d, const graphics::RecordedCommand& c, bool indexed);
  // Room in the upload area for `bytes` (16-byte aligned): flushes the stream first when it is full. `*offset` is where they go.
  [[nodiscard]] bool upload_room(Pass& p, Draw& d, uint64_t bytes, uint64_t* offset);
  // Sends the stream as it is when it holds more than the reserve allows (`force`: whatever it holds), then starts the next one with
  // the pass state again and every draw state marked to be written.
  [[nodiscard]] bool flush_if_full(Pass& p, Draw& d, bool force);
  // Checks, links and runs the stream (17.3, 10.5), and waits.
  [[nodiscard]] bool flush();
  void begin_stream();

  allocators::IAllocator& allocator_;
  AmdR300GdBackend& backend_;
  AmdR300Chip chip_;
  AmdR300ShaderBackend compiler_;
  AmdR300CsChecker checker_;
  uint32_t stream_dwords_;
  uint64_t upload_bytes_;
  bool ready_ = false;
  FixedString<64> name_;

  AmdR300GdMemory* ib_ = nullptr;
  AmdR300GdMemory* upload_ = nullptr;
  uint64_t upload_used_ = 0;
  List<uint32_t> stream_;
  List<AmdR300GdMemory*> relocs_;
  List<CsBuffer> cs_buffers_;
  List<uint32_t> reloc_words_;
  uint32_t constant_words_[kAmdR300GdConstantRows * 4] = {};

  // The clear programs: a pass-through vertex program (chips with a vertex engine) and a fragment program writing CONST[0], one per
  // colour-target count (index 0: no colour target).
  AmdR300GdShader* clear_vs_ = nullptr;
  AmdR300GdShader* clear_fs_ = nullptr;
  AmdR300GdPipeline* clear_pipeline_[kAmdR300GdColorTargets + 1] = {};

  Hive<AmdR300GdBuffer> buffers_;
  Hive<AmdR300GdImage> images_;
  Hive<AmdR300GdShader> shaders_;
  Hive<AmdR300GdPipeline> pipelines_;
  Hive<AmdR300GdCommands> recorders_;
  AmdR300GdFailure failure_ = AmdR300GdFailure::None;
  uint32_t failure_line_ = 0;
  CsCheckResult last_check_;
  uint64_t submits_ = 0, batches_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::amd_r300

#endif  // !__aarch64__
