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

// The 3D device of an NV50-family GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3; status file G4) on a running
// Nv50Device: one channel of its own with the M2MF, 2D and 3D objects bound and the initial state of 7.5 sent, the method streams of
// Nv50Graphics, the IB submission of Nv50IbRing, the program linkage of Nv50ShaderLink and the ShaderIsa unit's NV50 compiler.
//
// Memory (9.2, 9.5, 9.6). The channel's own areas (the IB ring, the pushbuffer, the code buffer of 7.5 step 6, the constant buffers, the
// TIC/TSC tables, the fence report, TLS and the stack of 11.6) and every IBuffer are blocks of system memory (DMA memory) mapped into the
// channel VM as snooped system pages: the CPU writes them in place (buffers_in_place). Images are block-linear surfaces in VRAM, mapped
// with their storage kind (0x70 for colour, 0x40 Z32 for depth: 9.5), so the texture units and the ROPs see the GOB layout of 9.6 on every
// chip (G80 cannot render block-linear surfaces in system memory, 9.5). The CPU never touches VRAM: pixels go in and out through a linear
// staging buffer in system memory and an M2MF copy (11.7), which undoes the layout through the kind. VRAM comes from the range the owner
// gives (Nv50GdConfig), by default all of the first heap below the instance heap.
//
// Images. B8G8R8A8Unorm and R8G8B8A8Unorm colour images (render targets, sampled, B8G8R8A8 also presentable) and D32Float depth images,
// one level, one layer, one sample, Texture2D.
//
// Shaders. TGSI text compiled by NvIsaNv50Backend for the chip's generation (vertex and fragment). A pipeline links the pair
// (nv50_link_programs), places each program at a 0x40-aligned offset of its code segment, relocates it there (nv_isa::nv50_relocate) and
// writes it into the code buffer; the next submit sends CODE_CB_FLUSH first (11.2). Push constants are c[1] of both stages (the backend's
// constant buffer): constant slot 123 bound as c[1] of VP and FP, written inline with CB_ADDR / CB_DATA before the draws that read them.
// Textures: unit n is TIC / TSC slot n of the fragment stage; each bind_texture in a submit takes fresh TIC and TSC entries (the CPU writes
// them before the kick), and the texture cache is flushed after a pass the GPU drew (11.3 step 2).
//
// Submission (10.4). A command buffer is recorded by graphics::CommandRecorder; submit() replays it into the pushbuffer, cut into IB
// entries by Nv50IbWriter (index buffers are read in place through their own NOT_MAIN entries, 11.4). A pushbuffer or IB ring that fills
// up is run (fence, kick, wait) and the command sent again into the empty one. The fence (11.8) is the short QUERY report of a sequence
// number into the fence area, which the CPU polls; Nv50Device::kick publishes IB_PUT and the GPU's IB_GET is read back from USERD.
// submit() returns when the GPU has finished (or the wait ran out, or the channel faulted: the device is then lost, every later submit
// fails). present() blits an image into the linear scanout surface the owner names (set_present_surface) with the 2D engine.
//
// Clip space is the interface's (Vulkan's): +Y down with SCREEN_Y_CONTROL = 0 (memory row 0 at the top), depth 0..1.
//
// What it offers (DeviceInfo): blending with every factor except the dual-source ones, the constant colour, the depth comparisons
// (kFeatureBlendState); instancing (VERTEX_ARRAY_PER_INSTANCE and the divisor); lines and points; the address modes mirror, border and
// mirror once (kFeatureAddressModes); up to 16 vertex attributes in 8 vertex buffers, Float1-Float4; 16-bit and 32-bit indices; 16
// textures; 15 varyings. Not offered (feature bits clear, the call refused): stencil, multisampling, several colour targets, mip levels,
// arrays and other texture kinds, queries, clip distances, geometry, tessellation and compute stages, stream output (the parsed TGSI
// and the ShaderIsa NV50 backend have vertex and fragment programs only; status file G4).
//
// Not thread-safe (ScheduledDevice serialises the calls); the Nv50Device below takes its own lock.
//
// AArch64: the interface header and CommandRecorder have float parameters and members that the AArch64 kernel (-mgeneral-regs-only)
// cannot compile, so there this file is empty and the instance offers no graphics_device() (status file: integration request R8).
// Nothing here computes in floating point: floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define NV50_GRAPHICS_DEVICE 1
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Device.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Graphics.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50IbRing.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50ShaderLink.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_nv50 {

// The RAMHT handles of the device's objects (10.7).
inline constexpr uint32_t kNv50GdHandleM2mf = 0xbeef5039, kNv50GdHandle2d = 0xbeef502d, kNv50GdHandle3d = 0xbeef3d00;
inline constexpr uint32_t kNv50GdHandleVm = 0xd0000002;   // the ctxdma over the whole channel VM (every DMA_* method, the notifier too)
// The channel VM range the device allocates from (above 4 GiB, so that every HIGH word is exercised).
inline constexpr uint64_t kNv50GdVaBase = uint64_t{1} << 32, kNv50GdVaBytes = uint64_t{1} << 39;
// A page table holds one page size per 512 MiB (9.2): the 4 KiB mappings (system memory, the present surface) take the lower half of the
// range, the 64 KiB ones (images in VRAM) the upper half, so the two never share a page directory entry.
inline constexpr uint64_t kNv50GdBigVaBase = kNv50GdVaBase + kNv50GdVaBytes / 2;
inline constexpr uint32_t kNv50GdMaxDimension = 8192;      // the viewport and scissor fields' range used by the initial state (7.5)
inline constexpr uint32_t kNv50GdPushConstantBytes = 4096; // 256 vec4 of constant slot 123
inline constexpr uint32_t kNv50GdTextureUnits = 16;        // BIND_TSC takes slots 0-15
inline constexpr uint32_t kNv50GdVaryings = 15;            // 60 interpolant slots after the position, the point size kept free
inline constexpr uint32_t kNv50GdVertexBuffers = 8;
inline constexpr uint32_t kNv50GdTemporaries = 16;         // TLS per thread (11.6): the backend allocates no local memory

enum class Nv50GdFailure : uint8_t {
  None = 0,
  NotReady,        // initialize() did not succeed, or the device was lost
  NotRecorded,     // not one of this device's command buffers, or its recording failed
  BadPass,         // a pass without an image of this device, images of different sizes, a target bound as a texture, nesting
  BadDraw,         // a draw outside a pass or without a pipeline, a missing or misaligned vertex or index buffer
  StateRefused,    // a method stream refused a value (Nv50GfxStatus), or one command does not fit an empty pushbuffer
  TextureRefused,  // a texture unit the pipeline samples is not bound, or bound to something the device cannot sample
  OutOfMemory,
  GpuFailed,       // the fence did not arrive in time, or the channel faulted (14.2, 14.4): the device is lost
  Unsupported,     // a command whose feature the device does not offer
};
const char* nv50_gd_failure_name(Nv50GdFailure failure);

struct Nv50GdConfig {
  uint64_t vram_start = 0, vram_bytes = 0;   // VRAM for images; 0 bytes: [first heap start, instance heap start)
  uint32_t push_words = 64 * 1024;           // the pushbuffer (at least 1024 words)
  uint32_t ib_entries = 1024;                // the IB ring (a power of two, at least 8)
  uint64_t wait_us = 2'000'000;              // what one wait for a fence may take
};

// Where present() copies images: a linear 32-bit B8G8R8A8 surface in VRAM that the display scans out (the display side says where).
struct Nv50GdPresentSurface {
  uint64_t vram_offset = 0;   // offset of the visible origin in VRAM, 256-byte aligned
  uint32_t pitch = 0;         // bytes, a multiple of 64
  uint32_t width = 0, height = 0;
};

class Nv50GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

// A block of system memory mapped into the channel VM.
struct Nv50GdSysmem {
  driver::DmaBuffer dma;
  uint64_t va = 0;      // 0: not mapped
  uint64_t bytes = 0;   // mapped bytes (whole pages)
};
// A range of VRAM mapped into the channel VM.
struct Nv50GdVram {
  uint64_t offset = 0, bytes = 0;
  uint64_t va = 0;      // 0: not mapped
};

class Nv50GraphicsDevice;

class Nv50GdBuffer final : public graphics::IBuffer {
 public:
  Nv50GdBuffer(uint64_t size, uint32_t usage) : size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.dma.view().first(size_); }
  void unmap() override { memory_.dma.clean(); }
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused) override;
  uint64_t va() const { return memory_.va; }
  uint32_t usage() const { return usage_; }

 private:
  friend class Nv50GraphicsDevice;
  uint64_t size_;
  uint32_t usage_;
  Nv50GdSysmem memory_;
};

class Nv50GdImage final : public graphics::IImage {
 public:
  Nv50GdImage(Nv50GraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;

  bool depth() const { return desc_.format == graphics::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  uint64_t va() const { return memory_.va; }
  uint64_t vram_offset() const { return memory_.offset; }
  uint32_t pitch() const { return pitch_; }
  uint32_t tile_mode() const { return tile_mode_; }
  uint8_t kind() const { return kind_; }
  uint64_t bytes() const { return memory_.bytes; }

 private:
  friend class Nv50GraphicsDevice;
  Nv50GraphicsDevice& device_;
  graphics::ImageDesc desc_;
  Nv50GdVram memory_;
  uint32_t pitch_ = 0, tile_mode_ = 0;
  uint8_t kind_ = 0;
  bool gpu_written_ = false;      // drawn into since its texture entries were last flushed
  driver::DmaBuffer saved_;       // its contents while the device is suspended
};

class Nv50GdShaderModule final : public graphics::IShaderModule {
 public:
  Nv50GdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage) : stage_(stage), binary_(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }
  const gpu::ShaderBinary& binary() const { return binary_; }

 private:
  friend class Nv50GraphicsDevice;
  graphics::ShaderStage stage_;
  gpu::ShaderBinary binary_;
};

// What a pipeline sends when it is bound.
struct Nv50GdPipelineState {
  Nv50LinkedPrograms linked;
  Nv50Blend blend;
  bool depth_test = false, depth_write = false;
  uint32_t depth_func = 0x203;
  bool cull = false;
  uint32_t cull_face = 0, front_face = 0;
  uint32_t color_mask = 0;
  Nv50VertexAttrib attribs[graphics::kMaxVertexAttributes];
  uint32_t attrib_count = 0;
  uint32_t strides[kNv50GdVertexBuffers] = {};
  bool per_instance[kNv50GdVertexBuffers] = {};
  uint32_t divisor[kNv50GdVertexBuffers] = {};
  uint32_t slots_used = 0;        // bit n: vertex buffer n is read
  uint32_t texture_count = 0;
};

class Nv50GdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return kNv50GdPushConstantBytes; }
  const Nv50GdPipelineState& state() const { return state_; }
  uint32_t vp_offset() const { return vp_offset_; }
  uint32_t fp_offset() const { return fp_offset_; }

 private:
  friend class Nv50GraphicsDevice;
  Nv50GdPipelineState state_;
  uint32_t vp_offset_ = 0, fp_offset_ = 0;
  uint32_t vp_bytes_ = 0, fp_bytes_ = 0;
};

class Nv50GraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  Nv50GraphicsDevice(allocators::IAllocator& allocator, Nv50Device& device, driver::ITimeSource& time, const Nv50GdConfig& config = {});
  ~Nv50GraphicsDevice() { shutdown(); }
  Nv50GraphicsDevice(const Nv50GraphicsDevice&) = delete;
  Nv50GraphicsDevice& operator=(const Nv50GraphicsDevice&) = delete;

  // The channel with its objects and memory, the initial state of 7.5 run to its fence. False (status() says which step) when the
  // device does not run, the configuration is out of range, memory runs out or the GPU does not answer; nothing is left allocated then.
  [[nodiscard]] bool initialize();
  // Closes the channel and frees everything (every resource must have been destroyed; anything left is freed with it).
  void shutdown();
  bool ready() const { return ready_; }
  const char* status() const { return status_; }
  uint32_t channel() const { return channel_; }

  // 15.5: before Nv50Device::suspend, every image's VRAM is copied into system memory (the device's channel and system memory survive);
  // after Nv50Device::resume, written back. False when a copy could not be made (the device is then lost).
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();

  // Where present() copies images. False (nothing changed) for a surface outside the VRAM the GPU has or misaligned.
  [[nodiscard]] bool set_present_surface(const Nv50GdPresentSurface& surface);

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kNv50GdMaxDimension; }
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
  Nv50GdFailure failure() const { return failure_; }
  const char* last_message() const { return message_; }
  uint32_t fences_waited() const { return fences_; }
  uint32_t sequence() const { return sequence_; }
  uint64_t fence_va() const { return misc_.va; }
  uint64_t code_va() const { return code_.va; }
  uint64_t uniforms_va() const { return uniforms_.va; }
  uint64_t textures_va() const { return textures_.va; }
  uint64_t ib_va() const { return ib_.va; }
  uint64_t push_va() const { return push_.va; }
  ConstByteView code_memory() const { return code_.dma.view(); }
  ConstByteView texture_memory() const { return textures_.dma.view(); }
  const Nv50GfxClasses& classes() const { return classes_; }

 private:
  friend class Nv50GdImage;
  struct Replay;

  bool fail(Nv50GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == Nv50GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  [[nodiscard]] bool init_fail(const char* step);

  // Channel VM allocations.
  [[nodiscard]] bool map_sysmem(uint64_t bytes, Nv50GdSysmem& out);
  void unmap_sysmem(Nv50GdSysmem& memory);
  [[nodiscard]] bool map_vram(uint64_t bytes, uint8_t kind, Nv50GdVram& out);
  void unmap_vram(Nv50GdVram& memory);

  // The command stream: run `emit` on the pushbuffer; when it reports Overflow, run what is queued (wait for it) and try once more.
  template <typename Emit>
  [[nodiscard]] bool send(Emit&& emit);
  // Queues the fence, publishes the IB entries, kicks and waits. True when the GPU is done with everything queued.
  [[nodiscard]] bool run_and_wait();
  [[nodiscard]] bool copy_image(Nv50GdImage& image, Nv50GdSysmem& staging, bool to_image);
  [[nodiscard]] bool copy_linear(uint64_t src, uint64_t dst, uint64_t bytes);
  [[nodiscard]] bool transfer_pixels(Nv50GdImage& image, ArrayView<uint32_t> out, ArrayView<const uint32_t> in);
  [[nodiscard]] bool replay(Nv50GdCommands& recording);
  void release_image_memory(Nv50GdImage& image);
  void release_pipeline_code(Nv50GdPipeline& pipeline);

  allocators::IAllocator& allocator_;
  Nv50Device& device_;
  driver::ITimeSource& time_;
  Nv50GdConfig config_;
  nv_isa::Generation generation_;
  Nv50GfxClasses classes_;
  bool ready_ = false, lost_ = false;
  const char* status_ = "not initialised";
  uint32_t channel_ = 0;
  bool channel_open_ = false;

  RangeAllocator<1024> va_;       // 4 KiB pages
  RangeAllocator<1024> big_va_;   // 64 KiB pages
  RangeAllocator<512> vram_;
  RangeAllocator<256> vp_code_, fp_code_;

  Nv50GdSysmem ib_, push_, misc_, code_, uniforms_, textures_, tls_, stack_;
  UniquePointer<Nv50IbRing> ring_;
  UniquePointer<Nv50PushBuffer> pushbuffer_;
  UniquePointer<Nv50IbWriter> writer_;
  uint32_t sequence_ = 0, fences_ = 0;
  bool code_dirty_ = false;
  List<uint32_t> constant_words_;

  bool present_valid_ = false;
  Nv50GdPresentSurface present_;
  Nv50GdVram present_memory_;

  Hive<Nv50GdBuffer> buffers_;
  Hive<Nv50GdImage> images_;
  Hive<Nv50GdShaderModule> modules_;
  Hive<Nv50GdPipeline> pipelines_;
  Hive<Nv50GdCommands> recorders_;

  Nv50GdFailure failure_ = Nv50GdFailure::None;
  uint32_t failure_line_ = 0;
  const char* message_ = "";
};

}  // namespace hardware::nv_nv50

#endif  // !defined(__aarch64__)
