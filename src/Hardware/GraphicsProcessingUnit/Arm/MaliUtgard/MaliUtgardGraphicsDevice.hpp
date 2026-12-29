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

// The 3D device of a Mali Utgard GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the jobs of
// docs/Hardware/Arm/MaliUtgard.md 10 and the descriptors of 11: buffers and images in memory mapped into the device's own GPU address space
// (MaliUtgardDevice::create_buffer), shader modules compiled by MaliUtgardShaderBackend (the GP compiler for vertex programs, the PP compiler for
// fragment programs), pipelines that turn the API state into a render state word (11.5) and the GP's uniform and output layouts (11.1, 11.2), and
// command buffers recorded by graphics::CommandRecorder and turned into jobs at submit().
//
// What a render pass becomes. Each part of a pass is one GP job and one PP job over the whole frame (10.1):
//   - the PLBU list starts with the job head (10.4) and, when the part keeps what the targets hold (a later part, or a target not cleared), the
//     reload draws of 11.10 (colour, and the depth/stencil buffer through the Z24S8_RLD texel format), plus a fill draw (write_fill_draw) for a
//     depth or stencil plane that is cleared while the other is kept; the frame words clear the tile buffer (11.7);
//   - every draw adds one VS draw (10.3: the uniform buffer of 11.2 with the push constants, the viewport transform and the compiler's literals; one
//     attribute descriptor per stream the program reads; the varying descriptors into a GP output buffer of its own) and one PLBU draw (10.4) with a
//     render state word whose varyings are vec4 fp32 at 16-byte steps in the order the fragment program numbers them (RSW type 0), its float16
//     uniform block and its texture list (11.6);
//   - on a pass into 4x images (kFeatureMultisample) every render state has the multisample field 0xD (11.5), the write-back units write the four
//     per-sample copies (MRT bits 0xF and the pitch between them, 9.6 and 11.9) and a reload is one draw per sample with the sample mask 1 << s
//     (11.10); resolve_image() is a PP job of its own into the single-sample image: a rectangle whose fragment program averages the four copies
//     (write_resolve_draw);
//   - the PP job writes the colour target through WB0 and the depth/stencil image (Z24S8) through the next unit (11.9), runs on every PP
//     (Mali-400: one tile stream per PP, 10.7; Mali-450/470: the DLBU over the whole frame, 5.7) with a fragment stack sized for the part's
//     programs (pp_target::kStackSlots, pp_stack_address), and waits for the GP job (submit_pp after_gp).
// A part ends when its command lists, its data region or its draw count (kMaxDrawsPerJob) are full; the next part reloads. Draws of more than
// 65535 vertices are split; an indexed draw's index range must fit 65535 vertices (10.3), else it is refused.
//
// Section 16 workarounds of the draw path: DX920 716303 (Mali-400 r0p0/r0p1 PP): a full-screen transparent quad (write_fill_draw, colour mask 0)
// between a triangle draw and a following point draw of the same job; DX920 724627 (Mali-400 r0p0/r0p1 GP): the last attribute stream is copied
// into the data region as vec4 fp32 with a 16-byte stride, so that no element crosses a 16-byte boundary.
//
// What it takes (DeviceInfo): triangle, line and point lists, indexed (16- and 32-bit) or not; one colour target of B8G8R8A8Unorm or
// R8G8B8A8Unorm (linear, one level; a sampled-only image is u-interleaved tiled, 9.6) and a D32Float depth image with or without stencil (kept
// as Z24S8: depth has 24 bits); depth test and write with every comparison, stencil with both faces, culling and winding, scissors; the blending of
// 11.5 (every factor but the dual-source ones, every operation, the blend constant); Float1 to Float4 vertex attributes; 16 textures with nearest
// or linear filters and the five address modes; push constants up to 4096 bytes. Not offered: instancing (the GP has no instance input, 10.3),
// logic ops, depth bias, mipmaps, several targets. Multisampling is 4x: colour and depth attachments of 4 samples, drawn into with pipelines that
// have multisample on (a 4x pass refuses triangles of a pipeline without it: the document gives the hardware no all-or-nothing-by-centre mode),
// alpha to coverage, and resolve_image with ResolveMode::Average of a colour image (no depth resolve, no other modes). The conventions are Vulkan's: clip-space depth 0..1, +Y down (row 0 first in
// memory), the viewport's y scale +h / 2, winding judged on screen.
//
// Not thread-safe (the caller serialises the calls). The interface header has float members that the AArch64 kernel (-mgeneral-regs-only) cannot
// compile: on AArch64 this file is empty and the registration offers no graphics_device() (status file: integration request on IGraphicsDevice.hpp).
// Nothing here computes in floating point: floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define MALI_UTGARD_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPlbSets.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::mali_utgard {

inline constexpr uint32_t kGdMaxDimension = 4096;                  // 11.11
inline constexpr uint32_t kGdPushConstantBytes = 4096;             // CONST[0..255]
inline constexpr uint32_t kGdTextureUnits = 16;                    // 11.11
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint32_t kGdVaryings = kMaxVaryings;              // 12 besides gl_Position (11.5)
inline constexpr uint32_t kGdMaxPointSize = 100;                   // 11.11
inline constexpr uint64_t kGdJobBytes = 4ull << 20;                // command lists and data of one part
inline constexpr uint32_t kGdListBytes = 256u << 10;               // each of the VS and PLBU lists of one part
inline constexpr uint64_t kGdWaitUs = 2'000'000;                   // what submit() waits for one job

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,          // a pass without an image of this device, images of different sizes, a target sampled in its pass
  BadDraw,          // a draw outside a pass, without a pipeline or vertex buffer, reading outside a buffer, an index range over 65535 vertices
  TextureRefused,   // an unbound unit the pipeline samples, a sampler the texture unit cannot take
  TooLarge,         // one draw does not fit an empty part
  OutOfMemory,
  SubmitRefused,    // MaliUtgardDevice::submit_gp / submit_pp did not take a job
  JobFailed,        // a job failed or timed out (the device reset the GPU), or its wait timed out
  Unsupported,      // a command whose feature the device does not offer (instancing, queries, compute, copies, resolves, ...)
};
const char* gd_failure_name(GdFailure failure);

// Sizes of one part: the defaults; smaller values (the tests use them to split passes) are taken, larger or zero ones become the defaults.
struct GdLimits {
  uint64_t job_bytes = kGdJobBytes;
  uint32_t list_bytes = kGdListBytes;
  uint32_t max_draws = kMaxDrawsPerJob;
  // Mali-450/470: the PPs take their tiles from the DLBU (5.7); false: from per-PP tile streams written through BCAST (10.6, 10.7). Both are
  // what the hardware offers; the default is the DLBU, as Mesa does.
  bool dlbu = true;
};

class MaliUtgardGdBuffer;
class MaliUtgardGdImage;
class MaliUtgardGdShaderModule;
class MaliUtgardGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class MaliUtgardGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class MaliUtgardGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  MaliUtgardGraphicsDevice(allocators::IAllocator& allocator, MaliUtgardDevice& device, const GdLimits& limits = {});
  ~MaliUtgardGraphicsDevice();
  MaliUtgardGraphicsDevice(const MaliUtgardGraphicsDevice&) = delete;
  MaliUtgardGraphicsDevice& operator=(const MaliUtgardGraphicsDevice&) = delete;

  // The address space, the static buffer (11.10), the part's memory and the PLB with its growable heap. False: the GPU is not running or memory
  // ran out; nothing works then and nothing stays allocated.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images (Utgard has no display engine: the SoC's display controller does that). Null: present() refuses.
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
  uint64_t parts_run() const { return parts_; }
  uint64_t resolves_run() const { return resolves_; }
  uint64_t guard_draws() const { return guards_; }          // DX920 716303 quads written
  uint64_t stream_copies() const { return stream_copies_; } // DX920 724627 streams copied
  bool erratum_716303() const { return erratum_716303_; }
  bool erratum_724627() const { return erratum_724627_; }
  uint32_t gpu_address(const graphics::IBuffer* buffer) const;
  uint32_t gpu_address(const graphics::IImage* image) const;
  bool image_tiled(const graphics::IImage* image) const;
  // The memory word of pixel (x, y) of one sample: 0xAARRGGBB for colour, depth | stencil << 24 for a depth image. False outside the image.
  [[nodiscard]] bool sample_word(const graphics::IImage* image, uint32_t x, uint32_t y, uint32_t sample, uint32_t* out);
  MaliUtgardAddressSpace* address_space() { return space_.get(); }
  const char* last_shader_message() const { return shader_message_; }
  // For GdFailure::JobFailed: the pipe whose job failed, what its wait returned and why the device says it failed.
  Pipe last_job_pipe() const { return last_job_pipe_; }
  driver::FenceStatus last_wait() const { return last_wait_; }
  JobFailure last_job_failure() const { return last_job_failure_; }

 private:
  struct Pass;
  struct DrawState;
  struct Part;
  struct Chunk;
  enum class Emit : uint8_t { Written, Full, Failed };

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  void release_device_memory();
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool start_part(Pass& p);
  [[nodiscard]] bool run_part(Pass& p);
  [[nodiscard]] bool draw(Pass& p, const DrawState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool emit_chunk(Pass& p, const DrawState& s, const Chunk& chunk);
  [[nodiscard]] Emit try_emit(Pass& p, const DrawState& s, const Chunk& chunk);
  // A 64-byte (or `alignment`) aligned piece of the part's data region; false when it is full.
  [[nodiscard]] bool take(uint32_t bytes, uint32_t alignment, ByteView* out, uint32_t* va);
  [[nodiscard]] bool wait_job(const MaliUtgardJobHandle& handle);
  [[nodiscard]] bool resolve(const graphics::RecordedCommand& c);
  [[nodiscard]] bool compile_resolve_program();

  allocators::IAllocator& allocator_;
  MaliUtgardDevice& device_;
  GdLimits limits_;
  UniquePointer<MaliUtgardShaderBackend> backend_;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  bool ready_ = false;
  bool erratum_716303_ = false, erratum_724627_ = false;
  bool use_dlbu_ = false;
  uint32_t max_blocks_ = 0;
  FixedString<48> name_;

  UniquePointer<MaliUtgardAddressSpace> space_;
  MaliUtgardBuffer static_;   // 11.10
  MaliUtgardBuffer job_;      // the VS list, the PLBU list and the data region of a part
  MaliUtgardPlbSets plb_;
  uint32_t data_used_ = 0;    // bytes of the data region taken in this part
  MaliUtgardBuffer resolve_program_;   // the fragment program that averages four samples (resolve())
  uint32_t resolve_first_length_ = 0;
  uint8_t resolve_color_register_ = 0;

  Hive<MaliUtgardGdBuffer> buffers_;
  Hive<MaliUtgardGdImage> images_;
  Hive<MaliUtgardGdShaderModule> modules_;
  Hive<MaliUtgardGdPipeline> pipelines_;
  Hive<MaliUtgardGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t parts_ = 0, guards_ = 0, stream_copies_ = 0, resolves_ = 0;
  const char* shader_message_ = "";
  Pipe last_job_pipe_ = Pipe::Gp;
  driver::FenceStatus last_wait_ = driver::FenceStatus::Done;
  JobFailure last_job_failure_ = JobFailure::None;
};

}  // namespace hardware::mali_utgard

#endif  // !__aarch64__
