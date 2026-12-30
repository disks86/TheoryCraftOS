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

// The 3D device of a Maxwell / Pascal GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3; status checklist Q6) over the
// kernel's command submission (NvMaxwellSubmission): the 3D class of 1.3 (MaxwellPascal.Methods3D.md), the copy class
// (MaxwellPascal.MethodsOther.md), the texture headers and samplers of MaxwellPascal.Descriptors.md and the SM 5.x / 6.x compiler of the
// ShaderIsa unit (NvIsaPreVoltaBackend), on one graphics channel and one copy channel of the submission's shared address space.
//
//   buffers          coherent system memory mapped pitch kind into the shared space; the GPU reads them in place (buffers_in_place)
//   images           B8G8R8A8Unorm / R8G8B8A8Unorm colour (target A8R8G8B8 / A8B8G8R8) and D32Float depth (ZF32), Texture2D, one level and
//                    one sample, block-linear with blocks of one GOB (64 bytes x 8 rows) in every direction, mapped with the block-linear
//                    kinds (GENERIC_16BX2 0xfe for colour, ZF32 0x7b for depth: MemoryAndFifo.Tables.md, status file). The CPU never
//                    touches the block-linear bytes: write_pixels / read_pixels go through a pitch staging buffer and a copy-engine
//                    LAUNCH_DMA (pitch <-> block-linear) on the copy channel, so the GOB swizzle (which no document gives) stays the
//                    hardware's. Block-linear because a pitch colour target cannot be combined with a depth target.
//   shader modules   TGSI compiled by NvIsaPreVoltaBackend for the chip's generation; the code (SPH first) placed by place_program in one
//                    code segment (SET_PROGRAM_REGION) of kGdCodeBytes, the last 0x800 bytes left unused (NVC0Fermi.md 11.5).
//   pipelines        vertex attributes (every VertexFormat: COMPONENT_BIT_WIDTHS / NUMERICAL_TYPE / SWAP_R_AND_B), 8 vertex streams with
//                    per-instance streams and step rates, blend state (OGL factors and operations, the blend constant), depth test /
//                    write / compare, cull and front face, the colour write mask.
//   command buffers  graphics::CommandRecorder, turned at submit() into one GF100 method stream for the graphics channel: the pass's
//                    targets and clears (CLEAR_SURFACE), viewport and scissor, the pipeline's state, vertex streams, the push constants
//                    and texture handles written inline into constant buffers (LOAD_CONSTANT_BUFFER, ordered with the draws), the TIC /
//                    TSC entries of the submission's texture binds in the pools, the draws (BEGIN / DRAW_VERTEX_ARRAY or
//                    DRAW_INDEX_BUFFER / END, one BEGIN per instance). submit() waits for the fence (synchronous, as the interface says).
//
// Constant buffers (NvIsaSm70Backend.hpp / NvIsaConstantBuffers.hpp conventions): slot 0 the driver's (kBaseVertex, kBaseInstance), slot
// kTgsiConstantBuffer (1) the push constants (CONST[i] at 16 i), slot kTgsiTextureHandleBuffer (2) the texture handles (word i: the TIC
// index | the TSC index << 20 of SAMP[i]); each bound for the vertex group (0) and the pixel group (4).
//
// Conventions are the interface's (Vulkan's): clip-space depth 0..1 (SET_VIEWPORT_Z_CLIP ZERO_TO_POSITIVE_W), +Y down with the window
// origin upper left, winding judged on screen (counter-clockwise on screen is the hardware's CW with an upper-left origin). Nothing here
// computes in floating point: the interface's floats are read as their bit patterns and handled with emulation::softfloat.
//
// Not thread-safe (ScheduledDevice serialises the calls, contract 4.3). The interface header needs floating-point registers that the
// AArch64 kernel is built without (-mgeneral-regs-only): on AArch64 this file is empty and the instance offers no graphics_device()
// (status file). None of this has run on a Maxwell or Pascal GPU (status file: "Never run on hardware").
#pragma once

#if !defined(__aarch64__)
#define NV_MAXWELL_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellSubmission.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kGdMaxDimension = 0x4000;          // 2D images before PASCAL_B (11.6, Mesa's copy-engine limit); PASCAL_B 0x8000
inline constexpr uint32_t kGdMaxDimensionPascalB = 0x8000;
inline constexpr uint32_t kGdPushConstantBytes = 4096;       // one constant buffer of 256 vec4
inline constexpr uint32_t kGdTextureUnits = 16;
inline constexpr uint32_t kGdVertexBuffers = 8;
inline constexpr uint32_t kGdVertexAttributes = 16;
inline constexpr uint32_t kGdVaryings = 16;
inline constexpr uint32_t kGdCodeBytes = 1u << 20;           // the code segment
inline constexpr uint32_t kGdCodeTail = 0x800;               // left unused at its end (instruction prefetch, NVC0Fermi.md 11.5)
inline constexpr uint32_t kGdPoolEntries = 256;              // TIC and TSC entries per submission (the pools' MAXIMUM_INDEX + 1)
inline constexpr uint32_t kGdDescriptorBytes = 32;
// The constant-buffer block: slot 0 (the driver's) at 0, slot 1 (push constants) at 0x1000, slot 2 (texture handles) at 0x2000.
inline constexpr uint32_t kGdDriverCbOffset = 0x0000, kGdDriverCbBytes = 0x800;
inline constexpr uint32_t kGdPushCbOffset = 0x1000, kGdPushCbBytes = kGdPushConstantBytes;
inline constexpr uint32_t kGdHandleCbOffset = 0x2000, kGdHandleCbBytes = 0x100;
inline constexpr uint32_t kGdConstantBytes = 0x3000;
// Local memory (ShaderIsa.md 9, NVC0Fermi.md 11.5 step 5): (128 * 16) * 32 + 0x200 bytes per warp, 64 warps per SM (ShaderIsa.md 4),
// aligned to 0x8000, times the SMs, aligned to 128 KiB; the window at 0xff000000.
inline constexpr uint32_t kGdLocalBytesPerThread = 128 * 16;
inline constexpr uint32_t kGdLocalBytesPerWarp = kGdLocalBytesPerThread * 32 + 0x200;
inline constexpr uint32_t kGdWarpsPerSm = 64;
inline constexpr uint32_t kGdLocalWindow = 0xff000000u;
// Block-linear surfaces with one-GOB blocks: a GOB is 64 bytes by 8 rows (GOB_HEIGHT_FERMI_8).
inline constexpr uint32_t kGdGobBytesWide = 64, kGdGobRows = 8, kGdGobBytes = kGdGobBytesWide * kGdGobRows;
inline constexpr uint8_t kGdKindPitch = 0x00, kGdKindGeneric16Bx2 = 0xfe, kGdKindZf32 = 0x7b;
inline constexpr uint64_t kGdWaitUs = 10'000'000;            // what submit() and a pixel transfer wait for their fence
// Words of one submission of the graphics channel: a stream that grows past it is submitted in parts (the channel keeps the state).
inline constexpr uint32_t kGdStreamWords = kSubmitMaxWords;

// Why the last submit() (or a resource call) failed.
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,     // the command buffer is not one of this device's, or its recording failed (end() false)
  BadPass,         // a pass without a target of this device, targets of different sizes, a target bound as a texture, no pass ended
  BadDraw,         // a draw outside a pass, without a pipeline or a vertex buffer it reads, an index range past its buffer
  TextureRefused,  // an unbound unit the pipeline samples, an image that is not a sampled image of this device, too many binds
  OutOfMemory,
  SubmitRefused,   // NvMaxwellSubmission::submit / open refused (the status is in last_status())
  JobFailed,       // the fence failed (the channel broke and was recovered) or did not pass in kGdWaitUs
  Unsupported,     // a command whose feature the device does not offer (compute, queries, resolves, copies, layered state, ...)
};
const char* gd_failure_name(GdFailure failure);

struct NvMaxwellGdConfig {
  allocators::IAllocator* allocator = nullptr;
  NvMaxwellSubmission* submission = nullptr;   // attached, with PGRAPH (graphics channels)
  NvMaxwellChip chip;                          // the classes of 1.3 and the chipset
  uint32_t sm_count = 0;                       // SMs (TPCs x SMs per TPC): local-memory sizing
  uint8_t copy_engine = 0;                     // the CE the copy channel runs on (PTOP's instance, present after the fuses)
  hardware::IGraphicsProcessingUnit* display = nullptr;   // where present() shows images; null: present() refuses
};

class NvMaxwellGraphicsDevice;

class NvMaxwellGdBuffer final : public graphics::IBuffer {
 public:
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  uint64_t gpu_address() const { return va_; }
  uint32_t usage() const { return usage_; }

 private:
  friend class NvMaxwellGraphicsDevice;
  driver::DmaBuffer memory_;
  uint64_t va_ = 0;
  uint64_t size_ = 0;
  uint32_t usage_ = 0;
};

class NvMaxwellGdImage final : public graphics::IImage {
 public:
  graphics::Extent2D extent() const override { return extent_; }
  graphics::Format format() const override { return format_; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;
  bool copies_from(const graphics::IImage&) const override { return false; }

  uint64_t gpu_address() const { return va_; }
  uint32_t usage() const { return usage_; }
  bool depth() const { return format_ == graphics::Format::D32Float; }
  uint32_t pitch_bytes() const { return pitch_; }     // the surface's row of GOBs, in bytes (SET_*_WIDTH of the copy class)
  uint32_t rows() const { return rows_; }             // rows rounded to the GOB height
  uint64_t surface_bytes() const { return uint64_t{pitch_} * rows_; }

 private:
  friend class NvMaxwellGraphicsDevice;
  NvMaxwellGraphicsDevice* device_ = nullptr;
  driver::DmaBuffer memory_;
  uint64_t va_ = 0;
  graphics::Extent2D extent_;
  graphics::Format format_ = graphics::Format::B8G8R8A8Unorm;
  uint32_t usage_ = 0;
  uint32_t pitch_ = 0, rows_ = 0;
};

class NvMaxwellGdShader final : public graphics::IShaderModule {
 public:
  graphics::ShaderStage stage() const override { return stage_; }
  uint32_t program_offset() const { return program_offset_; }   // SET_PIPELINE_PROGRAM (the header's offset in the code segment)
  uint32_t register_count() const { return registers_; }
  uint32_t samplers_used() const { return samplers_; }
  uint32_t attributes_used() const { return attributes_; }

 private:
  friend class NvMaxwellGraphicsDevice;
  graphics::ShaderStage stage_ = graphics::ShaderStage::Vertex;
  uint64_t allocation_ = 0;          // the code segment range (RangeAllocator start)
  uint32_t program_offset_ = 0;
  uint32_t registers_ = 0;
  uint32_t samplers_ = 0, attributes_ = 0, constant_rows_ = 0;
};

class NvMaxwellGdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return constant_bytes_; }

 private:
  friend class NvMaxwellGraphicsDevice;
  const NvMaxwellGdShader* vertex_ = nullptr;
  const NvMaxwellGdShader* fragment_ = nullptr;
  uint32_t texture_count_ = 0;
  uint32_t constant_bytes_ = 0;
  uint32_t slots_used_ = 0;            // vertex buffer slots an attribute reads
  uint32_t slot_instanced_ = 0;        // slots whose attributes step with the instance
  uint32_t strides_[kGdVertexBuffers] = {};
  uint32_t step_rates_[kGdVertexBuffers] = {};
  // The method words the pipeline sets (pairs of method offset and data), emitted whole at each bind.
  static constexpr uint32_t kMaxStateWords = 96;
  uint32_t state_[kMaxStateWords * 2] = {};
  uint32_t state_count_ = 0;
};

// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class NvMaxwellGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class NvMaxwellGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  explicit NvMaxwellGraphicsDevice(const NvMaxwellGdConfig& config);
  ~NvMaxwellGraphicsDevice() { release(); }
  NvMaxwellGraphicsDevice(const NvMaxwellGraphicsDevice&) = delete;
  NvMaxwellGraphicsDevice& operator=(const NvMaxwellGraphicsDevice&) = delete;

  // The code segment, the pools, the constant buffers and local memory (all mapped into the shared space), the graphics and the copy
  // channel and their initial state. False: the config is incomplete, the submission is not attached or has no PGRAPH, memory ran
  // out, or a channel could not be opened or did not take its first submission; nothing stays allocated or open then.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Every resource of the device must have been destroyed first; closes the channels and gives the device memory back.
  void release();

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return max_dimension_; }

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
  NvMaxwellStatus last_status() const { return last_status_; }
  void clear_failure() {
    failure_ = GdFailure::None;
    failure_line_ = 0;
  }
  uint32_t graphics_channel() const { return gr_channel_; }
  uint32_t copy_channel() const { return copy_channel_; }
  uint64_t code_address() const { return code_va_; }
  uint64_t constant_address() const { return constants_va_; }
  uint64_t tic_address() const { return tic_va_; }
  uint64_t tsc_address() const { return tsc_va_; }
  uint64_t local_memory_address() const { return local_va_; }
  uint64_t local_memory_bytes() const { return local_.size(); }
  // The pools as the CPU wrote them (entry i of the last submission's binds).
  ConstByteView tic_pool() const { return ConstByteView(pools_.view().first(kGdPoolEntries * kGdDescriptorBytes)); }
  ConstByteView tsc_pool() const { return ConstByteView(pools_.view().subview(kGdPoolEntries * kGdDescriptorBytes)); }
  uint64_t submissions() const { return submissions_; }
  uint64_t transfers() const { return transfers_; }
  uint32_t channel_reopens() const { return reopens_; }
  const char* last_shader_message() const { return shader_message_; }

 private:
  struct PassState;
  friend class NvMaxwellGdImage;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  [[nodiscard]] bool allocate_mapped(driver::DmaBuffer& memory, uint64_t bytes, uint8_t kind, uint64_t* va);
  void free_mapped(driver::DmaBuffer& memory, uint64_t va);
  [[nodiscard]] bool open_channels();
  void close_channels();
  // The graphics channel's state set once per channel (pools, code segment, constant buffers, local memory, fixed raster state).
  void emit_init(List<uint32_t>& words);
  void word(List<uint32_t>& list, uint32_t value) {
    if (!list.push_back(value)) [[unlikely]] lost_ = true;
  }
  // Runs `words` on `channel` and waits for the fence. A dead channel is reopened (with its initial state) for the next call.
  [[nodiscard]] bool run(uint32_t channel, ArrayView<const uint32_t> words);
  [[nodiscard]] bool flush_stream();
  [[nodiscard]] bool ensure_channels();
  // Pitch <-> block-linear copies between the staging buffer and an image.
  [[nodiscard]] bool transfer(NvMaxwellGdImage& image, bool to_image);
  [[nodiscard]] bool ensure_staging(uint64_t bytes);

  // Command translation.
  [[nodiscard]] bool begin_pass(PassState& s, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool bind_pipeline(PassState& s, const graphics::IPipeline* pipeline);
  [[nodiscard]] bool bind_texture(PassState& s, const graphics::RecordedCommand& c);
  [[nodiscard]] bool write_texture(PassState& s, uint32_t unit, const NvMaxwellGdImage* image, const graphics::SamplerDesc& sampler);
  [[nodiscard]] bool push_constants(PassState& s, ConstByteView bytes);
  [[nodiscard]] bool set_viewport(PassState& s, const graphics::Viewport& v);
  [[nodiscard]] bool set_scissor(PassState& s, const graphics::Rect2D& r);
  [[nodiscard]] bool draw(PassState& s, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool reserve(uint32_t words);
  void method(uint32_t subchannel, uint32_t offset, uint32_t data);
  void methods(uint32_t subchannel, uint32_t offset, ArrayView<const uint32_t> data);   // increasing
  void constant_upload(uint32_t cb_offset, uint32_t cb_bytes, uint32_t at, ArrayView<const uint32_t> data);

  allocators::IAllocator& allocator_;
  NvMaxwellSubmission* submission_;
  NvMaxwellChip chip_;
  uint32_t sm_count_;
  uint8_t copy_engine_;
  hardware::IGraphicsProcessingUnit* display_;
  nv_isa::Generation generation_{};
  Optional<nv_isa::NvIsaPreVoltaBackend> backend_;
  uint32_t max_dimension_ = kGdMaxDimension;
  bool pascal_ = false;
  bool ready_ = false;

  uint32_t gr_channel_ = 0, copy_channel_ = 0;
  driver::DmaBuffer code_, pools_, constants_, local_, staging_;
  uint64_t code_va_ = 0, pools_va_ = 0, tic_va_ = 0, tsc_va_ = 0, constants_va_ = 0, local_va_ = 0, staging_va_ = 0;
  RangeAllocator<256> code_ranges_;
  List<uint32_t> stream_;          // the graphics channel's words being built
  List<uint32_t> scratch_;         // the copy channel's words; the init state
  bool lost_ = false;              // a word could not be appended (memory ran out): the stream is not submitted
  Hive<NvMaxwellGdBuffer> buffers_;
  Hive<NvMaxwellGdImage> images_;
  Hive<NvMaxwellGdShader> shaders_;
  Hive<NvMaxwellGdPipeline> pipelines_;
  Hive<NvMaxwellGdCommands> recorders_;
  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  NvMaxwellStatus last_status_ = NvMaxwellStatus::Ok;
  uint64_t submissions_ = 0, transfers_ = 0;
  uint32_t reopens_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::nv_maxwell

#endif  // !__aarch64__
