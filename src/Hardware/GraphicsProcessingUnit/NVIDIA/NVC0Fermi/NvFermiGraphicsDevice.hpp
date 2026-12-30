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

// The 3D device of a Fermi GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3; status file I7) on a driving
// NvFermiDevice whose PGRAPH is up (NVIDIA's context-switch firmware, 7.6, 11.3):
//
//   - one channel with its PGRAPH context (11.2: NvFermiDevice::create_channel with `graph`), the objects bound and the 3D screen setup of
//     11.5 sent (NvFermiScreen: 3D, compute, M2MF, 2D and the software object on subchannels 0, 1, 2, 3 and 7), push constants bound as
//     constant slot 1 (TGSI CONST[i] is c[1][16 i], NvIsaIr kTgsiConstantBuffer) of the vertex (0) and pixel (4) bind groups;
//   - memory: one VRAM block from NvFermiDevice::allocate_vram holds every area of the device, handed out by a first-fit allocator. Areas
//     the CPU writes (buffers, the code segment, the TIC/TSC pool, the fence and runout words) are also mapped into BAR1 (9.5) inside the
//     BAR1 range the owner gives, with kind 0, and the CPU reaches them through the owner's window onto that range (INvFermiBar1Window):
//     IBuffer::map() is that view (buffers_in_place). Images are block-linear surfaces of 9.4 (nvf_bl_layout) with the generic colour
//     kind 0xfe or the Z32F kind 0x7b (9.3), uncompressed; their pixels are moved by the CPU through a BAR1 mapping made for the transfer
//     with the image's own kind, so the memory controller presents the high-level layout (9.4: plain row-by-row GOBs);
//   - programs: TGSI compiled by the ShaderIsa unit's NvIsaPreVoltaBackend for the chip's SM 2.x generation (11.5, nvf_shader_generation),
//     placed in the code segment with nvf_upload_program (0x40-aligned starts) and bound with SET_PIPELINE_*; the shader caches are
//     invalidated before the first draw after new code. Textures are bound by slot (SM 2.x: the texture and sampler of SAMP[i] in slot i):
//     a fresh TIC and TSC entry of the pool per bind (written by the CPU), BIND_GROUP_TEXTURE_HEADER / SAMPLER of slot i in groups 0 and
//     4, and the header and sampler caches invalidated;
//   - submission: a command buffer is recorded by graphics::CommandRecorder and replayed as the method streams of NvFermi3dState /
//     NvFermiTexture / NvFermiShaders, packed into push-buffer words (NvFermiPush, 10.6) and handed to NvFermiDevice::submit as the
//     channel's kernel words, with the 3D report-semaphore fence of a sequence number after them (SET_REPORT_SEMAPHORE: one word once
//     every earlier write completed). The CPU waits for the channel's host fence (NvFermiDevice::wait_fence, 10.10: its release waits for
//     idle) and then checks the 3D fence word. A queue that fills up is run and the command sent again. submit() returns once the GPU is
//     done, the wait ran out or the channel was killed (10.11): the device is then lost and every later call fails;
//   - present(): an M2MF copy (13.2, nvf_m2mf_copy_methods) of the image (block linear) into the linear B8G8R8A8 surface the owner names
//     (set_present_surface: the display's scanout area), mapped into the channel with kind 0.
//
// Clip space is the interface's (Vulkan's): +Y down, depth 0..1. With SCREEN_Y_CONTROL = 0 (11.5 step 8) window row 0 is memory row 0,
// the image's top row, so the viewport transform needs no flip; the rasterizer judges winding with y up, so the interface's
// counter-clockwise is the hardware's clockwise.
//
// What it offers (DeviceInfo): blending with every factor except the dual-source ones, the constant colour, the depth comparisons
// (kFeatureBlendState); instancing (SET_VERTEX_STREAM_INSTANCE and the divisor); lines and points; the address modes mirror, border and
// mirror once (kFeatureAddressModes); 16 vertex attributes in 8 vertex buffers, Float1-Float4; 16-bit and 32-bit indices; 16 textures.
// B8G8R8A8Unorm and R8G8B8A8Unorm colour images (render target, sampled, B8G8R8A8 also presentable) and D32Float depth images, one level,
// one layer, one sample, Texture2D. Not offered (feature bits clear, the call refused): stencil, multisampling, several colour targets,
// mip levels, arrays and other texture kinds, queries, clip distances, geometry, tessellation and compute stages, stream output (the
// parsed TGSI and the ShaderIsa backend have vertex and fragment programs only).
//
// Threads: the calls of graphics::IGraphicsDevice are not thread-safe (ScheduledDevice serialises them). Every call into the NvFermiDevice
// takes the device's own lock there; nothing here holds a lock while it waits for a fence (wait_fence drops it between polls).
// initialize(), shutdown() and set_present_surface() are the owner's calls, with no IGraphicsDevice call in progress.
//
// AArch64: the interface header and CommandRecorder have float parameters and members that the AArch64 kernel (-mgeneral-regs-only)
// cannot compile, so there this file is empty and the instance offers no graphics_device(). Nothing here computes in floating point:
// floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define NVF_GRAPHICS_DEVICE 1
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermi3dState.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBar1Window.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBlockLinear.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_fermi {

inline constexpr uint32_t kNvfGdMaxDimension = 4096;            // 64 MiB per 32-bit image: within BAR1 and the 16-bit clip fields
inline constexpr uint32_t kNvfGdPushConstantBytes = 4096;       // c[1]: 256 vec4
inline constexpr uint32_t kNvfGdTextureUnits = 16;
inline constexpr uint32_t kNvfGdVertexBuffers = graphics::kMaxVertexBuffers;   // SET_VERTEX_STREAM j = 0 .. 7 (the hardware has 32)
inline constexpr uint32_t kNvfGdVaryings = 31;                  // generic outputs of the SPH besides the position
inline constexpr uint32_t kNvfGdLocalBytesPerThread = 256;      // the local memory a program may use per thread (11.5 step 5 lpos)
inline constexpr uint32_t kNvfGdConstantSlot = 1;               // c[1]: TGSI's constants
inline constexpr uint32_t kNvfGdVertexGroup = 0;                // BIND_GROUP_* of the vertex pipeline
inline constexpr uint32_t kNvfGdPixelGroup = 4;                 // ... and of the pixel pipeline
inline constexpr uint8_t kNvfKindPitch = 0x00;                  // 9.3
inline constexpr uint8_t kNvfKindGeneric = 0xfe;                // 9.3: generic block-linear colour, uncompressed
inline constexpr uint8_t kNvfKindZ32f = 0x7b;                   // 9.3: Z32F, uncompressed
// The misc area (4 KiB, CPU-written): the fence word, the vertex runout buffer (11.5 step 5, zero) and the 2D notifier.
inline constexpr uint32_t kNvfGdFenceOffset = 0x000;
inline constexpr uint32_t kNvfGdRunoutOffset = 0x100;
inline constexpr uint32_t kNvfGdNotifyOffset = 0x200;

enum class NvFermiGdFailure : uint8_t {
  None = 0,
  NotReady,        // initialize() did not succeed, or the device was lost
  NotRecorded,     // not one of this device's command buffers, or its recording failed
  BadPass,         // a pass without an image of this device, images of different sizes, a target bound as a texture, nesting
  BadDraw,         // a draw outside a pass or without a pipeline, a missing or misaligned vertex or index buffer
  StateRefused,    // a method stream refused a value (NvFermiStatus), or one command does not fit an empty queue
  TextureRefused,  // a texture unit the pipeline samples is not bound, or bound to something the device cannot sample
  OutOfMemory,
  GpuFailed,       // a fence did not arrive in time, a submission was refused, or the channel was killed: the device is lost
  Unsupported,     // a command whose feature the device does not offer
};
const char* nvf_gd_failure_name(NvFermiGdFailure failure);

struct NvFermiGdConfig {
  uint64_t pool_bytes = 64ull << 20;   // the VRAM block of the device (a multiple of 128 KiB, at least 8 MiB)
  uint64_t bar1_start = 0;             // the BAR1 range the device maps its CPU areas into (4 KiB aligned, above the scanout window)
  uint64_t bar1_bytes = 0;
  uint32_t queue_methods = 0x4000;     // methods one submission carries (the channel's push buffer is sized for twice that in words)
  uint64_t wait_us = 2'000'000;        // what one wait for a fence may take
};

// Where present() copies images: a linear 32-bit B8G8R8A8 surface in VRAM that the display scans out.
struct NvFermiGdPresentSurface {
  uint64_t vram_offset = 0;   // the visible origin, 256-byte aligned
  uint32_t pitch = 0;         // bytes, a multiple of 64
  uint32_t width = 0, height = 0;
  bool operator==(const NvFermiGdPresentSurface& o) const {
    return vram_offset == o.vram_offset && pitch == o.pitch && width == o.width && height == o.height;
  }
};

// A range of the device's VRAM block: mapped into the channel with its kind, and (cpu) into BAR1 with kind 0.
struct NvFermiGdArea {
  uint64_t vram = 0, bytes = 0;
  uint8_t kind = kNvfKindPitch;
  uint64_t va = 0;                 // the channel's address
  NvFermiMapped gpu;
  bool gpu_mapped = false;
  uint64_t bar1 = 0;               // the BAR1 address (cpu areas)
  NvFermiMapped bar1_map;
  bool bar1_mapped = false;
  ByteView cpu;                    // the BAR1 view (empty when not mapped for the CPU)
  bool valid() const { return bytes != 0; }
};

class NvFermiGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class NvFermiGraphicsDevice;

class NvFermiGdBuffer final : public graphics::IBuffer {
 public:
  NvFermiGdBuffer(uint64_t size, uint32_t usage) : size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  // The BAR1 view of the buffer's VRAM (what the GPU reads).
  ByteView map() override { return area_.cpu.first(size_); }
  void unmap() override {}
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused) override {
    (void)offset;
    (void)size;
    (void)others_unused;
  }
  uint64_t va() const { return area_.va; }
  uint64_t vram() const { return area_.vram; }
  uint64_t bar1() const { return area_.bar1; }
  uint32_t usage() const { return usage_; }

 private:
  friend class NvFermiGraphicsDevice;
  uint64_t size_;
  uint32_t usage_;
  NvFermiGdArea area_;
};

class NvFermiGdImage final : public graphics::IImage {
 public:
  NvFermiGdImage(NvFermiGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;

  bool depth() const { return desc_.format == graphics::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  uint64_t va() const { return area_.va; }
  uint64_t vram() const { return area_.vram; }
  uint64_t bytes() const { return area_.bytes; }
  uint8_t kind() const { return area_.kind; }
  uint8_t block_height() const { return layout_.level[0].tile.log2_height; }
  uint32_t pitch() const { return layout_.level[0].pitch; }   // bytes per row of GOBs (width x 4 rounded up to 64)
  const NvFermiBlSurface& layout() const { return layout_; }

 private:
  friend class NvFermiGraphicsDevice;
  NvFermiGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  NvFermiGdArea area_;
  NvFermiBlSurface layout_;
  bool gpu_written_ = false;   // drawn into since its texture entries were last made: the texture caches are invalidated
};

class NvFermiGdShaderModule final : public graphics::IShaderModule {
 public:
  NvFermiGdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage) : stage_(stage), binary_(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }
  const gpu::ShaderBinary& binary() const { return binary_; }

 private:
  friend class NvFermiGraphicsDevice;
  graphics::ShaderStage stage_;
  gpu::ShaderBinary binary_;
};

// What a pipeline sends when it is bound.
struct NvFermiGdPipelineState {
  NvFermi3dProgram vertex, pixel;
  NvFermi3dBlend blend;
  bool depth_test = false, depth_write = false;
  NvFermiCompare depth_func = NvFermiCompare::Less;
  bool cull = false, front_ccw = true;
  NvFermiCullFace cull_face = NvFermiCullFace::Back;
  uint32_t color_mask = 0xf;
  NvFermi3dVertexAttribute attributes[graphics::kMaxVertexAttributes];
  uint32_t strides[kNvfGdVertexBuffers] = {};
  bool per_instance[kNvfGdVertexBuffers] = {};
  uint32_t divisor[kNvfGdVertexBuffers] = {};
  uint32_t slots_used = 0;        // bit n: vertex buffer n is read
  uint32_t texture_count = 0;
};

class NvFermiGdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return kNvfGdPushConstantBytes; }
  const NvFermiGdPipelineState& state() const { return state_; }

 private:
  friend class NvFermiGraphicsDevice;
  NvFermiGdPipelineState state_;
  bool vertex_placed_ = false, pixel_placed_ = false;
};

class NvFermiGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  NvFermiGraphicsDevice(allocators::IAllocator& allocator, NvFermiDevice& device, INvFermiBar1Window& window,
                        const NvFermiGdConfig& config = {});
  ~NvFermiGraphicsDevice() { shutdown(); }
  NvFermiGraphicsDevice(const NvFermiGraphicsDevice&) = delete;
  NvFermiGraphicsDevice& operator=(const NvFermiGraphicsDevice&) = delete;

  // The VRAM block, the channel with its PGRAPH context, the areas, the screen setup of 11.5 and the constant bindings run to their
  // fence. False (status() names the step) when the device does not drive or PGRAPH is not up, the chip has no 3D class or shader
  // generation, the configuration is out of range, memory, BAR1 or address space runs out or the GPU does not answer; nothing is left
  // allocated then.
  [[nodiscard]] bool initialize();
  // Destroys the channel (and its context with it) and gives every area and the VRAM block back; every resource still alive is freed
  // with them. When the NvFermiDevice no longer drives (it was stopped first), only this device's own bookkeeping is dropped.
  void shutdown();
  bool ready() const { return ready_ && !lost_; }
  bool lost() const { return lost_; }
  const char* status() const { return status_; }

  // Where present() copies images. False (nothing changed) for a surface outside VRAM, misaligned, larger than kNvfGdMaxDimension, or
  // when the channel has no room for it.
  [[nodiscard]] bool set_present_surface(const NvFermiGdPresentSurface& surface);
  bool has_present_surface() const { return present_valid_; }
  const NvFermiGdPresentSurface& present_surface() const { return present_; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kNvfGdMaxDimension; }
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
  NvFermiGdFailure failure() const { return failure_; }
  const char* last_message() const { return message_; }
  uint32_t fences_waited() const { return fences_; }
  uint32_t channel() const { return channel_; }
  bool has_channel() const { return channel_live_; }
  uint64_t pool_vram() const { return pool_.address; }
  uint64_t pool_bytes() const { return pool_.bytes; }
  uint64_t pool_free() const { return vram_.free_bytes(); }
  uint64_t fence_va() const { return misc_.va + kNvfGdFenceOffset; }
  uint64_t code_va() const { return code_.va; }
  uint64_t pool_va() const { return pools_.va; }
  ConstByteView pool_cpu() const { return pools_.cpu; }
  uint64_t constants_va() const { return constants_.va; }
  uint64_t local_va() const { return local_.va; }
  uint64_t local_bytes() const { return local_.bytes; }
  uint32_t sequence() const { return sequence_; }

 private:
  friend class NvFermiGdImage;

  bool fail(NvFermiGdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == NvFermiGdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  [[nodiscard]] bool init_fail(const char* step);
  [[nodiscard]] bool lose(const char* message, uint32_t line = __builtin_LINE());
  bool usable() const { return ready_ && !lost_; }

  // Areas (the code segment is always kNvfCodeSegmentDefault, the size SET_CODE_ADDRESS's segment has in 11.5): VRAM from the block, mapped into the channel with `kind` (4 KiB pages), and for the CPU into BAR1 with kind 0.
  [[nodiscard]] bool allocate_area(uint64_t bytes, uint64_t align, uint8_t kind, bool cpu, NvFermiGdArea& out);
  void release_area(NvFermiGdArea& area);
  // A BAR1 mapping of [vram, vram + bytes) with `kind` and the CPU's view of it; unmap_cpu gives it back.
  [[nodiscard]] bool map_cpu(uint64_t vram, uint64_t bytes, uint8_t kind, uint64_t* bar1, NvFermiMapped* mapped, ByteView* view);
  void unmap_cpu(uint64_t bar1, uint64_t bytes, const NvFermiMapped& mapped);

  // The queue: `emit` writes at most `max` methods into the view it is given and sets their count. When the queue cannot take `max`
  // more, what is queued runs first.
  template <typename Emit>
  [[nodiscard]] bool send(uint32_t max, Emit&& emit);
  // One subchannel's (method, value) list (NvFermiMethodWrite streams) appended on `subchannel`.
  template <typename Emit>
  [[nodiscard]] bool send_on(uint8_t subchannel, uint32_t max, Emit&& emit);
  // The fence, the submission and the wait. True when the GPU is done with everything queued (or nothing was queued).
  [[nodiscard]] bool run();
  [[nodiscard]] bool transfer_pixels(NvFermiGdImage& image, ArrayView<uint32_t> out, ArrayView<const uint32_t> in);
  [[nodiscard]] bool replay(NvFermiGdCommands& recording);
  [[nodiscard]] bool bind_texture(uint32_t unit, NvFermiGdImage& image, const graphics::SamplerDesc& sampler, uint32_t* next_entry);
  void release_image(NvFermiGdImage& image);
  void release_pipeline_code(NvFermiGdPipeline& pipeline);
  [[nodiscard]] bool place_program(const gpu::ShaderBinary& binary, uint32_t binding, NvFermi3dProgram* program);

  allocators::IAllocator& allocator_;
  NvFermiDevice& device_;
  INvFermiBar1Window& window_;
  NvFermiGdConfig config_;
  nv_isa::Generation generation_;
  bool ready_ = false, lost_ = false;
  const char* status_ = "not initialised";

  nv_memfifo::NvMemFifoVramBlock pool_;
  bool pool_allocated_ = false;
  uint32_t channel_ = 0;
  bool channel_live_ = false;
  RangeAllocator<1024> vram_;
  RangeAllocator<1024> bar1_;
  NvFermiCodeHeap code_heap_;
  NvFermiGdArea misc_, code_, pools_, constants_, local_, poly_;
  uint32_t sequence_ = 0;
  uint32_t fences_ = 0;
  bool code_dirty_ = false;
  List<NvFermiPushMethod> queue_;
  List<uint32_t> words_;
  List<uint32_t> constant_words_;
  List<NvFermiMethodWrite> scratch_;

  bool present_valid_ = false;
  NvFermiGdPresentSurface present_;
  uint64_t present_va_ = 0, present_first_ = 0, present_span_ = 0;
  NvFermiMapped present_map_;

  Hive<NvFermiGdBuffer> buffers_;
  Hive<NvFermiGdImage> images_;
  Hive<NvFermiGdShaderModule> modules_;
  Hive<NvFermiGdPipeline> pipelines_;
  Hive<NvFermiGdCommands> recorders_;

  NvFermiGdFailure failure_ = NvFermiGdFailure::None;
  uint32_t failure_line_ = 0;
  const char* message_ = "";
};

}  // namespace hardware::nv_fermi

#endif  // !defined(__aarch64__)
