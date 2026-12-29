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

// The 3D device of a Gen11 GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3; docs/Hardware/Intel/Gen11IceLake.md
// section 11 and the Gen9 pipeline model it refers to), on the render engine of the running GT (IntelIclGt) and the 3D state encoders of
// IntelIcl3d.hpp (checklist R3):
//
//   - Memory: every buffer and image is DMA memory mapped into the address space of the GT's kernel contexts (IntelIclGt::ppgtt(), 9.1:
//     no read-only mappings, the PAT index of a cached page), at addresses from the device's own range [kGdResourceFirst, the platform's
//     PPGTT limit). The CPU reads and writes them in place.
//   - Shader modules are TGSI programs compiled by the EU back end (intel_eu::IntelEuShaderBackend: SIMD8 vertex and fragment kernels)
//     into the instruction heap (instruction base address), 64-byte aligned with the back end's prefetch padding after each kernel.
//   - A render pass is one job: a user batch in the job memory (commands; dynamic state for viewports, blend, colour calculator,
//     samplers, border colours, push constants, the pixel hash table and vertex data; surface state below 64 KiB for the binding tables
//     and RENDER_SURFACE_STATEs) that opens with the 11.4 context initialisation (emit_context_init) and the "set once" 3D packets, clears
//     its targets with a draw (one triangle that covers them, the clear colour from the push constants, depth written with the test
//     Always), then replays the recorded draws with their whole state each time, and ends with a render target, depth and DC flush. The
//     batch runs on RCS0 through IntelIclGt::submit_kernel (the 10.6 invalidate before it, which includes the TLB invalidation that new
//     mappings need, and the flush after it) and is waited for.
//   - present() copies a B8G8R8A8 image to the display (IGraphicsProcessingUnit::blit, then present()).
//
// What it takes (info()): triangle, line and point lists, indexed (16- and 32-bit) or not, instanced (per-instance attributes with any step
// rate); up to eight colour targets of B8G8R8A8Unorm or R8G8B8A8Unorm (linear, the first level of an image whose other levels are
// sampled) and a D32Float depth target (Y-tiled, without stencil, not read back); depth test with any compare function and depth write,
// culling and winding, depth clip or clamp, scissors, the whole blend state per target with the constant colour (not dual-source);
// every vertex format of the interface from eight vertex buffers; sixteen textures of the colour formats with their mip levels, nearest or
// linear filters, every address mode and border colour, LOD bias and bounds; push constants up to 1024 bytes (CONST[0..63]); sixteen
// varyings. Pipelines the device cannot run are refused (nullptr), so that the caller can fall back to the software device.
//
// Not thread-safe (the caller serialises the calls, contract 4.3).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGt.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_icl {

inline constexpr uint32_t kGdMaxDimension = 8192;
inline constexpr uint32_t kGdColourTargets = 8;
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexAttributes = 16;               // IN[0..15] (the parsed TGSI form's inputs)
inline constexpr uint32_t kGdVaryings = 16;                       // 3DSTATE_SBE_SWIZ's 16 attributes
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint32_t kGdPushConstantBytes = 1024;            // CONST[0..63]: the TGSI form's 64 constants
inline constexpr uint32_t kGdMipLevels = 15;                      // RENDER_SURFACE_STATE (Gen9 11.2)

// The device's addresses in the kernel contexts' PPGTT. The job memory and the instruction heap are fixed; buffers, images and scratch
// space come from [kGdResourceFirst, the platform's limit) (36 bits on Elkhart and Jasper Lake, 48 on Ice Lake: ppgtt_limit()).
inline constexpr uint64_t kGdJobAddress = uint64_t{1} << 32;
inline constexpr uint64_t kGdSurfaceBytes = 64 * 1024;            // surface state: binding table pointers reach 64 KiB (11.4 step 6)
inline constexpr uint64_t kGdDynamicBytes = uint64_t{2} << 20;    // dynamic state (viewports ... vertex data of the clears, constants)
inline constexpr uint64_t kGdBatchBytes = uint64_t{2} << 20;      // the commands
inline constexpr uint64_t kGdDynamicOffset = kGdSurfaceBytes;
inline constexpr uint64_t kGdBatchOffset = kGdDynamicOffset + kGdDynamicBytes;
inline constexpr uint64_t kGdJobBytes = kGdBatchOffset + kGdBatchBytes;
inline constexpr uint64_t kGdCodeAddress = kGdJobAddress + (uint64_t{1} << 30);
inline constexpr uint64_t kGdCodeBytes = uint64_t{4} << 20;
inline constexpr uint64_t kGdResourceFirst = uint64_t{8} << 30;
inline constexpr uint64_t kGdWaitUs = 2'000'000;                  // what submit() waits for one job

// Why the last submit() (or create_*) failed: failure(); last_submit_failure() gives the source line that gave up, for the log.
enum class GdFailure : uint32_t {
  None = 0,
  NotReady,         // the GT is not running (or initialize() did not succeed)
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without a colour image of this device, images of different sizes, a target that is not an attachment
  BadDraw,          // a draw outside a pass or without a pipeline, a vertex buffer a pipeline reads is missing, an index range past its buffer
  StateRefused,     // an encoder refused a state (a value outside its field)
  TextureRefused,   // a unit the pipeline samples is unbound, or the image or the sampler cannot be described
  ShaderRefused,    // the EU back end did not compile a program (last_shader_message() says why)
  TooLarge,         // the pass does not fit the job memory, or the code does not fit the instruction heap
  OutOfMemory,
  AddressSpace,     // no room in the device's PPGTT range, or the PPGTT refused a mapping
  SubmitRefused,    // IntelIclGt::submit_kernel did not take the job
  JobFailed,        // the job did not complete (the engine was reset, or the wait timed out)
  Unsupported,      // a command or a value whose feature the device does not offer (queries, compute, copies, resolves, ...)
  NoDisplay,        // present() without a display, or of an image that cannot be shown
};
const char* gd_failure_name(GdFailure failure);

// The free addresses of a range, first fit, page granular. Not synchronized (the device's caller serialises).
class IclGdAddressRange {
 public:
  IclGdAddressRange(allocators::IAllocator& allocator, uint64_t first, uint64_t end) : free_(allocator) { reset(first, end); }
  void reset(uint64_t first, uint64_t end);
  // `bytes` (rounded up to 4 KiB) at an address aligned to `align` (a power of two, at least 4 KiB). False when no free run fits.
  [[nodiscard]] bool take(uint64_t bytes, uint64_t align, uint64_t* address);
  // Gives back what take() returned (the same rounded size); merged with its free neighbours.
  [[nodiscard]] bool give(uint64_t address, uint64_t bytes);
  uint64_t free_bytes() const;
  uint64_t runs() const { return free_.count(); }

 private:
  struct Run {
    uint64_t start, length;
  };
  List<Run> free_;   // sorted by address, never touching
};

// The 2D arrangement of a mip chain (Gen9Skylake.md 11.2): level 0 at the top left, level 1 below it, levels 2 and up stacked below each
// other to the right of level 1; widths and heights aligned to the alignment of a colour surface without an auxiliary surface (4 x 4).
struct IclMipLevel {
  uint32_t x = 0, y = 0;           // its top left, in elements
  uint32_t width = 0, height = 0;  // its size (not aligned)
};
struct IclMipLayout {
  uint32_t levels = 0;
  IclMipLevel level[kGdMipLevels];
  uint32_t width = 0, height = 0;  // the slice, in elements
  uint32_t pitch = 0;              // bytes (a multiple of 64)
  uint64_t bytes = 0;              // pitch x height, plus the page the sampler may overfetch into (11.2)
};
// False for a size of 0 or above kGdMaxDimension, more levels than the size has (or than kGdMipLevels), or a size overflow.
[[nodiscard]] bool icl_mip_layout(uint32_t width, uint32_t height, uint32_t levels, uint32_t bytes_per_element, IclMipLayout* out);
// A Y-tiled D32 depth surface: pitch a multiple of 128 bytes, height a multiple of 32 rows (a 4 KiB tile is 128 bytes x 32 rows).
struct IclDepthLayout {
  uint32_t pitch = 0;
  uint64_t bytes = 0;
};
[[nodiscard]] bool icl_depth_layout(uint32_t width, uint32_t height, IclDepthLayout* out);

// The surface format of a vertex attribute and the components it supplies (VERTEX_ELEMENT_STATE component control: the missing ones are 0
// and the fourth 1, as an integer for integer formats). False for a format the VF cannot read.
struct IclVertexFormat {
  uint32_t format = 0;
  uint32_t components = 0;   // 1 .. 4
  bool integer = false;
};
[[nodiscard]] bool icl_vertex_format(graphics::VertexFormat format, IclVertexFormat* out);

class IntelIclGdBuffer;
class IntelIclGdImage;
class IntelIclGdShaderModule;
class IntelIclGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class IntelIclGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class IntelIclGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `gt` is the started GT, `backend` the EU compiler of this device (IntelIclInstance::shader_backend()); both outlive the device.
  IntelIclGraphicsDevice(allocators::IAllocator& allocator, IntelIclGt& gt, const gpu::IShaderBackend& backend);
  ~IntelIclGraphicsDevice();
  IntelIclGraphicsDevice(const IntelIclGraphicsDevice&) = delete;
  IntelIclGraphicsDevice& operator=(const IntelIclGraphicsDevice&) = delete;

  // The job memory and the instruction heap, mapped; the clear programs compiled. False: the GT is not running, memory or addresses ran
  // out, or the back end did not compile the clear programs; nothing stays allocated or mapped then and every call fails.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images: `source(context)` is asked at each present() (null: no display now). The instance passes its display().
  using DisplaySource = IGraphicsProcessingUnit* (*)(void* context);
  void set_display_source(DisplaySource source, void* context) {
    display_source_ = source;
    display_context_ = context;
  }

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
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  // The kernel offsets (from instruction base) of a module's code.
  uint64_t code_offset(const graphics::IShaderModule* module) const;
  // The commands of the last job that ran (they stay in the job memory until the next one), its draws (the clear included) and its batch
  // address; the job memory as the CPU sees it.
  ConstByteView last_batch() const;
  uint32_t last_draws() const { return last_draws_; }
  ConstByteView job_memory() const { return job_.view(); }
  ConstByteView code_memory() const { return code_.view(); }
  // The shader compiler's message for the last create_shader_module() or pipeline that failed to compile ("" when none did).
  const char* last_shader_message() const { return shader_message_; }
  // The PPGTT range left for resources (for the tests).
  const IclGdAddressRange& addresses() const { return addresses_; }

 private:
  struct Job;
  struct DrawState;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  void begin_call() {
    failure_ = GdFailure::None;
    failure_line_ = 0;
  }
  void release_device_memory();
  [[nodiscard]] bool map_memory(driver::DmaBuffer& memory, uint64_t* address);
  void unmap_memory(const driver::DmaBuffer& memory, uint64_t address);
  [[nodiscard]] bool compile_into(IntelIclGdShaderModule& module, graphics::ShaderStage stage, ConstByteView text, uint32_t colour_targets);
  [[nodiscard]] bool ensure_scratch(uint32_t per_thread_bytes);
  [[nodiscard]] bool begin_job(Job& job, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool clear_targets(Job& job, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool write_draw(Job& job, const DrawState& s, const IntelIclGdPipeline& pipeline, const graphics::RecordedCommand* draw);
  [[nodiscard]] bool end_job(Job& job);
  [[nodiscard]] bool dynamic_alloc(Job& job, uint64_t bytes, uint64_t align, ArrayView<uint32_t>* view, uint32_t* offset);
  [[nodiscard]] bool surface_alloc(Job& job, uint64_t bytes, uint64_t align, ArrayView<uint32_t>* view, uint32_t* offset);

  allocators::IAllocator& allocator_;
  IntelIclGt& gt_;
  const gpu::IShaderBackend& backend_;
  DisplaySource display_source_ = nullptr;
  void* display_context_ = nullptr;
  bool ready_ = false;

  driver::DmaBuffer job_;
  driver::DmaBuffer code_;
  uint64_t code_used_ = 0;
  bool job_mapped_ = false, code_mapped_ = false;
  driver::DmaBuffer scratch_;
  uint64_t scratch_va_ = 0;
  uint32_t scratch_per_thread_ = 0;
  IclGdAddressRange addresses_;

  Hive<IntelIclGdBuffer> buffers_;
  Hive<IntelIclGdImage> images_;
  Hive<IntelIclGdShaderModule> modules_;
  Hive<IntelIclGdPipeline> pipelines_;
  Hive<IntelIclGdCommands> recorders_;
  // The clear programs: the vertex program, and the fragment program for 1 .. 8 targets (compiled when first needed).
  IntelIclGdShaderModule* clear_vs_ = nullptr;
  IntelIclGdShaderModule* clear_fs_[kGdColourTargets] = {};

  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  uint64_t last_batch_dwords_ = 0;
  uint32_t last_draws_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::intel_icl
