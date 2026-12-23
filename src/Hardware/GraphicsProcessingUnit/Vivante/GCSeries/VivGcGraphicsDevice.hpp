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

// The 3D device of one GC core (graphics::IGraphicsDevice, contract section 4.3) over the unit's state programming (GCSeries.md section
// 11): buffers and images in the core's address space, shader modules compiled by VivGcShaderBackend, pipelines linked with
// link_shader_interfaces, command buffers recorded by graphics::CommandRecorder and turned into 3D jobs on the core's kernel ring at
// submit().
//
// What a submit() becomes: for each render pass one or more jobs. A job starts with the context initialisation, the multisample tables
// (one sample), the tile status off and the clears of the pass (RS clear, or BLT clear on BLT_ENGINE cores); then, per draw, the
// state-change flushes and whatever changed since the previous draw of the job (shader code and links, rasterizer, pixel engine and
// vertex layout with the pipeline; uniforms with the pipeline or the push constants; samplers; viewport and scissor; the vertex stream and
// index buffer), the vertex-reuse state and the draw. A job ends with the flush that makes the PE's writes visible (GL_FLUSH_CACHE COLOR |
// DEPTH, SEM + STALL RA->PE). A pass that does not fit one job (VivGcCommandArea limits a copy to 256 KiB) is cut between draws, and the
// next job starts again from the context initialisation with every state re-emitted. submit() waits for each job's fence.
//
// What it takes (DeviceInfo): triangles, lines and points (kFeatureLines), blending with every factor but the dual-source ones and the
// depth comparison (kFeatureBlendState, blend constants), one colour target of B8G8R8A8 / R8G8B8A8 (both stored as B8G8R8A8: the CPU
// sees 0xAARRGGBB either way), a D32Float depth target (stored as S8_UINT_Z24_UNORM, the format table's Depth32FAsS8Z24), one vertex
// buffer of float, normalised 8/16-bit, half-float and BGRA8 attributes, the fragment samplers of the core's generation (TE, NTE or
// HALTI5 descriptors), images of one level and one sample, one instance per draw (more are refused). Push constants are the TGSI CONST
// rows, up to 128 bytes. A colour target on a core with two pixel pipes and no SINGLE_BUFFER is in the split layout (each pipe writes its
// half), which the sampler cannot read, so such a target cannot also be sampled there.
//
// Conventions: the interface's are Vulkan's (clip-space depth 0..1, +Y down, winding judged on screen). The viewport is given to the core
// as gallium's half-z form (scale_z = max - min, translate_z = min), which the core's own depth conversion (or the vertex shader's z fix
// on vs_needs_z_div cores) maps onto 0..1; the front face is gallium's front_ccw of the opposite winding, because gallium judges it with
// y up. Both are facts no source states for these cores: the status file's open gaps list them.
//
// Not thread-safe (ScheduledDevice serialises the calls, contract section 4.3). The interface header needs floating-point registers that
// the AArch64 kernel is built without (-mgeneral-regs-only): on AArch64 this file is empty until integration request R4 is resolved, and
// VivGcRegistration offers no graphics_device() there. Nothing here computes in floating point: floats are read as their bit patterns and
// handled with VivGcFloat.hpp (the RISC-V image has no soft-float library).
#pragma once

#if !defined(__aarch64__)
#define VIV_GC_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPixel.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcSampler.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcShaderBackend.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::viv_gc {

inline constexpr uint32_t kGdJobWords = 32768;          // 128 KiB: a job's stream (the copy limit is 256 KiB)
inline constexpr uint32_t kGdMaxDimension = 8192;       // the RS window and the 16-bit BLT fields both take it
inline constexpr uint32_t kGdPushConstantBytes = 128;   // eight vec4 rows of CONST
inline constexpr uint32_t kGdTextureUnits = 8;          // TE's fragment samplers, the smallest generation
inline constexpr uint64_t kGdWaitUs = 10'000'000;       // what submit() waits for one job

// Why the last submit() failed (failure(); last_submit_failure() gives the source line that gave up, for the log).
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,       // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,           // a pass without a colour or depth image of this device, or images of different sizes
  BadDraw,           // a draw outside a pass, without a pipeline or vertex buffer, or reading past its buffers
  StateRefused,      // the core refused a state (a limit or a missing feature the state functions check)
  TextureRefused,    // a bound texture the core's sampler cannot read, or an unbound unit the pipeline samples
  OutOfMemory,
  SubmitRefused,     // VivGcGpu::submit did not take the job
  JobFailed,         // the job hung or faulted (the core was reset), or its wait timed out
  Unsupported,       // a command whose feature the device does not offer (queries, compute, resolves, copies, ...)
};
const char* gd_failure_name(GdFailure failure);

class VivGcGdBuffer;
class VivGcGdImage;
class VivGcGdShaderModule;
class VivGcGdPipeline;
// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class VivGcGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class VivGcGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  VivGcGraphicsDevice(allocators::IAllocator& allocator, VivGcGpu& gpu, const VivGcShaderBackend& backend);
  ~VivGcGraphicsDevice();
  VivGcGraphicsDevice(const VivGcGraphicsDevice&) = delete;
  VivGcGraphicsDevice& operator=(const VivGcGraphicsDevice&) = delete;

  // The dummy target the PE gets when a pass has no colour image, and the job buffer. False: the core is not started, has no 3D pipe, or
  // memory ran out; nothing else works then.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Where present() shows images (the GC has no display controller of its own: the SoC's display unit). Null: present() refuses.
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
  // The line of this device's source where the last failed submit gave up (0: it did not fail); failure() says why.
  uint32_t last_submit_failure() const override { return failure_line_; }
  bool present(graphics::IImage* image) override;
  bool buffers_in_place() const override { return true; }

  // --- For the tests and the log.
  GdFailure failure() const { return failure_; }
  uint64_t jobs_submitted() const { return jobs_; }
  // The GPU address of a resource of this device (0 for anything else).
  uint32_t gpu_address(const graphics::IBuffer* buffer) const;
  uint32_t gpu_address(const graphics::IImage* image) const;
  // The shader compiler's message for the last create_shader_module() that failed ("" when none did).
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct JobBuilder;
  struct DrawState;
  friend class VivGcGdBuffer;
  friend class VivGcGdImage;
  friend class VivGcGdPipeline;

  // A resource's memory, mapped into the core's address space.
  [[nodiscard]] bool allocate_mapped(uint64_t bytes, uint64_t alignment, driver::DmaBuffer* memory, uint32_t* gpu_address);
  void release_mapped(driver::DmaBuffer& memory, uint32_t gpu_address);
  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    failure_ = failure;
    failure_line_ = line;
    return false;
  }
  [[nodiscard]] bool begin_pass(DrawState& s, const graphics::RenderPassBegin& pass);
  // A job: the context initialisation, the tile status off, the clears of the pass (`clears`, first job of a pass only).
  [[nodiscard]] bool start_job(DrawState& s, const graphics::RenderPassBegin* clears);
  [[nodiscard]] bool emit_clears(VivGcCommandWriter& w, const DrawState& s, const graphics::RenderPassBegin& pass);
  // Appends what `w` wrote to the job; false when it does not fit (the closing flush kept free).
  [[nodiscard]] bool append(DrawState& s, const VivGcCommandWriter& w);
  [[nodiscard]] bool draw(DrawState& s, const graphics::RecordedCommand& c);
  [[nodiscard]] bool emit_draw_states(VivGcCommandWriter& w, DrawState& s, const VivGcDraw& draw);
  [[nodiscard]] bool emit_textures(VivGcCommandWriter& w, DrawState& s);
  // The closing flush, then the job on the ring and its fence waited for.
  [[nodiscard]] bool finish_job(DrawState& s);
  [[nodiscard]] bool run_job(ArrayView<const uint32_t> stream);

  allocators::IAllocator& allocator_;
  VivGcGpu& gpu_;
  const VivGcShaderBackend& backend_;
  VivGc3dCaps caps_;
  LayoutCaps layout_caps_;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  bool ready_ = false;
  driver::DmaBuffer dummy_;
  uint32_t dummy_address_ = 0;
  driver::DmaBuffer descriptors_;   // HALTI5: the sampler descriptors of a job
  uint32_t descriptors_address_ = 0;
  List<uint32_t> job_;              // kGdJobWords
  List<uint32_t> scratch_;          // one draw's states before they go into the job
  List<uint32_t> relocations_;      // MMUv1: the address words of a job (VivGcGpu checks the stream against them)
  Hive<VivGcGdBuffer> buffers_;
  Hive<VivGcGdImage> images_;
  Hive<VivGcGdShaderModule> modules_;
  Hive<VivGcGdPipeline> pipelines_;
  Hive<VivGcGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t jobs_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::viv_gc

#endif  // !__aarch64__
