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

// The 3D device of a Kepler GPU (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3; status file H3) on a running
// NvKeplerDevice whose PGRAPH has its context firmware (11.5):
//
//   - one channel VM (9.1-9.5) shared by two channels: a 3D channel on PGRAPH's runlist with its GR context (NvKeplerGrContext: the
//     global buffers, the mmio list and the context from the golden image, 11.2-11.5) and the 3D class bound (11.9 initial state), and a
//     copy channel on a copy engine's runlist with KEPLER_DMA_COPY_A (13.1);
//   - memory: everything lives in VRAM, in the range the owner gives (NvKeplerGdConfig) or by default from the first heap (past the
//     display's scanout area when the display runs) up to the tag RAM. The areas the CPU writes (buffers, the program heap, the TIC/TSC
//     pools, the fence words, the staging area) are also mapped through BAR1 (9.5, NvKeplerInstmem::bar1_map) with kind 0, so the CPU
//     reaches them as plain memory: IBuffer::map() is the BAR1 view (buffers_in_place). Images are block-linear surfaces (9.8: 64-byte by
//     8-row GOBs, 2^h GOBs a block) with the generic colour kind 0xfe or the Z32F kind 0x7b (9.6, NVC0Fermi.md 9.3), never compressed;
//     the CPU never maps them: pixels go through the staging area and the copy engine, which turns block-linear into pitch and back.
//   - programs: TGSI compiled by the ShaderIsa unit's NvIsaPreVoltaBackend (SM 3.0 / SM 3.5, NvKeplerShaders), placed in the program heap
//     with the SPH at 0x30 in a 0x80 block (11.9) and bound with SET_PIPELINE_*; the shader caches are invalidated before the first draw
//     after new code. Constants: TGSI CONST[i] is c[1][16 i] (NvIsaIr kTgsiConstantBuffer), so push constants are constant slot 1 of the
//     vertex (group 0) and pixel (group 4) bindings, loaded inline with LOAD_CONSTANT_BUFFER in stream order. Textures are bindless: the
//     handle of SAMP[i] is word i of constant slot 2 (kTgsiTextureHandleBuffer, SET_BINDLESS_TEXTURE), the TIC and TSC entries fresh ones
//     of the pools per bind (written by the CPU before the kick, the header and sampler caches invalidated in the stream).
//   - submission: a command buffer is recorded by graphics::CommandRecorder and replayed into a push segment (10.7) that goes to the 3D
//     channel's GPFIFO (NvKeplerChannel::submit, 10.6) with the report-semaphore fence of a sequence number after it (11.9: one word once
//     every earlier write completed); the CPU waits for that word through BAR1. A segment that fills up is run and the command sent
//     again. Each copy is one launch with its own one-word semaphore (13.1, FLUSH_ENABLE). submit() returns once the GPU is done, the
//     wait ran out or a channel was recovered (15.7, NvKeplerFifoManager::faulted): the device is then lost and every later call fails.
//   - present(): a copy-engine copy of the image (block linear) into the linear B8G8R8A8 scanout surface the owner names
//     (set_present_surface), mapped into the VM with kind 0.
//   - suspend() / resume() (15.8): VRAM does not survive the sleep, the device's instance heap does (NvKeplerDevice::suspend keeps the
//     channels, the VM and the context). Before the device suspends, every area the device owns is copied into system memory (images and
//     the others through the copy engine and the staging area, the BAR1 areas by the CPU); after it resumed, written back.
//
// Clip space is the interface's (Vulkan's): +Y down with the window origin at the upper left (nvk_3d_init), depth 0..1.
//
// What it offers (DeviceInfo): blending with every factor except the dual-source ones, the constant colour, the depth comparisons
// (kFeatureBlendState); instancing (SET_VERTEX_STREAM_INSTANCE and the divisor); lines and points; the address modes mirror, border and
// mirror once (kFeatureAddressModes); 16 vertex attributes in 8 vertex buffers (the interface's maximum), Float1-Float4; 16-bit and 32-bit indices; 16 textures.
// B8G8R8A8Unorm and R8G8B8A8Unorm colour images (render target, sampled, B8G8R8A8 also presentable) and D32Float depth images, one level,
// one layer, one sample, Texture2D. Not offered (feature bits clear, the call refused): stencil, multisampling, several colour targets,
// mip levels, arrays and other texture kinds, queries, clip distances, geometry, tessellation and compute stages, stream output (the
// parsed TGSI and the ShaderIsa backend have vertex and fragment programs only).
//
// Locking. The calls of graphics::IGraphicsDevice are not thread-safe (ScheduledDevice serialises them), but the NvKeplerDevice below is
// also serviced by the owner's interrupt thread (NvKeplerDevice::poll): with a `lock` the device holds it around every call into the
// NvKeplerDevice, the FIFO, the channels and the VM, and never while it waits for a fence. initialize(), shutdown(), suspend(), resume()
// and set_present_surface() are the owner's calls and take no lock: the owner calls them with its lock held (or with no other thread),
// and with no IGraphicsDevice call in progress (the system quiesces its clients before it sleeps, as for the NV50 unit).
//
// AArch64: the interface header and CommandRecorder have float parameters and members that the AArch64 kernel (-mgeneral-regs-only)
// cannot compile, so there this file is empty and the instance offers no graphics_device() (as the NV50 unit does). Nothing here computes
// in floating point: floats are read as their bit patterns and handled with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define NVK_GRAPHICS_DEVICE 1
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKepler3dMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerCeMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKeplerGdMaxDimension = 8192;        // within the 16-bit clip fields and kNvKepler3dMaxSurface
inline constexpr uint32_t kNvKeplerGdPushConstantBytes = 4096;   // c[1]: 256 vec4
inline constexpr uint32_t kNvKeplerGdTextureUnits = 16;
inline constexpr uint32_t kNvKeplerGdVertexBuffers = graphics::kMaxVertexBuffers;   // SET_VERTEX_STREAM j = 0 .. 7 (the hardware has 32)
inline constexpr uint32_t kNvKeplerGdVaryings = 31;               // generic outputs of the SPH besides the position
inline constexpr uint32_t kNvKeplerGdPoolEntries = 512;           // TIC and TSC entries each (16 KiB a pool)
inline constexpr uint32_t kNvKeplerGdLocalBytesPerThread = 256;   // scratch a program may use per thread (11.9 sizing)
inline constexpr uint32_t kNvKeplerGdConstantSlot = 1;            // c[1]: TGSI's constants
inline constexpr uint32_t kNvKeplerGdHandleSlot = 2;              // c[2]: the bindless texture handles
inline constexpr uint32_t kNvKeplerGdHandleBufferBytes = 256;     // 16 handles, rounded to the 256-byte alignment
inline constexpr uint32_t kNvKeplerGdVertexGroup = 0;             // BIND_GROUP_CONSTANT_BUFFER j of the vertex pipeline
inline constexpr uint32_t kNvKeplerGdPixelGroup = 4;              // ... and of the pixel pipeline
inline constexpr uint8_t kNvKeplerKindPitch = 0x00;               // 9.6
inline constexpr uint8_t kNvKeplerKindGeneric = 0xfe;             // 9.6: generic 16Bx2 block linear, uncompressed
inline constexpr uint8_t kNvKeplerKindZ32f = 0x7b;                // NVC0Fermi.md 9.3: Z32F, uncompressed

enum class NvKeplerGdFailure : uint8_t {
  None = 0,
  NotReady,        // initialize() did not succeed, the device is suspended, or it was lost
  NotRecorded,     // not one of this device's command buffers, or its recording failed
  BadPass,         // a pass without an image of this device, images of different sizes, a target bound as a texture, nesting
  BadDraw,         // a draw outside a pass or without a pipeline, a missing or misaligned vertex or index buffer
  StateRefused,    // a method stream refused a value (NvKeplerStatus), or one command does not fit an empty push segment
  TextureRefused,  // a texture unit the pipeline samples is not bound, or bound to something the device cannot sample
  OutOfMemory,
  GpuFailed,       // a fence did not arrive in time, a submission was refused, or a channel was recovered: the device is lost
  Unsupported,     // a command whose feature the device does not offer
};
const char* nvk_gd_failure_name(NvKeplerGdFailure failure);

struct NvKeplerGdConfig {
  // VRAM for every area of the device; 0 bytes: [first heap start, or the end of the display's scanout area, tag RAM).
  uint64_t vram_start = 0, vram_bytes = 0;
  uint32_t push_words = 0x2000;     // the local push segment per channel (at least 1024 words, at most the channel's push buffer / 4)
  uint32_t code_bytes = 0x40000;    // the program heap (a multiple of 4 KiB)
  uint32_t staging_bytes = 0x40000; // the area pixels and saved contents pass through (a multiple of 4 KiB, at least one row)
  uint64_t wait_us = 2'000'000;     // what one wait for a fence may take
};

// Where present() copies images: a linear 32-bit B8G8R8A8 surface in VRAM that the display scans out.
struct NvKeplerGdPresentSurface {
  uint64_t vram_offset = 0;   // the visible origin, 256-byte aligned
  uint32_t pitch = 0;         // bytes, a multiple of 64
  uint32_t width = 0, height = 0;
  bool operator==(const NvKeplerGdPresentSurface& o) const {
    return vram_offset == o.vram_offset && pitch == o.pitch && width == o.width && height == o.height;
  }
};

// A range of VRAM the device owns: mapped into the channel VM with its kind, and (cpu) through BAR1 with kind 0.
struct NvKeplerGdArea {
  uint64_t vram = 0, bytes = 0;
  uint8_t kind = kNvKeplerKindPitch;
  NvKeplerMapping map;              // the channel VM
  bool bar1_mapped = false;
  uint64_t bar1 = 0;
  ByteView cpu;                     // the BAR1 view (empty when not mapped for the CPU)
  driver::DmaBuffer saved;          // its contents while the device is suspended
  bool valid() const { return bytes != 0; }
  uint64_t va() const { return map.va; }
};

class NvKeplerGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class NvKeplerGraphicsDevice;

class NvKeplerGdBuffer final : public graphics::IBuffer {
 public:
  NvKeplerGdBuffer(uint64_t size, uint32_t usage) : size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  // The BAR1 view of the buffer's VRAM (what the GPU reads).
  ByteView map() override { return area_.cpu.first(size_); }
  void unmap() override {}
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused) override {
    (void)offset;
    (void)size;
    (void)others_unused;
  }
  uint64_t va() const { return area_.va(); }
  uint64_t vram() const { return area_.vram; }
  uint32_t usage() const { return usage_; }

 private:
  friend class NvKeplerGraphicsDevice;
  uint64_t size_;
  uint32_t usage_;
  NvKeplerGdArea area_;
};

class NvKeplerGdImage final : public graphics::IImage {
 public:
  NvKeplerGdImage(NvKeplerGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;

  bool depth() const { return desc_.format == graphics::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  uint64_t va() const { return area_.va(); }
  uint64_t vram() const { return area_.vram; }
  uint64_t bytes() const { return area_.bytes; }
  uint8_t kind() const { return area_.kind; }
  uint32_t block_height() const { return block_height_; }
  uint32_t row_bytes() const { return row_bytes_; }   // width x 4 rounded up to whole GOBs

 private:
  friend class NvKeplerGraphicsDevice;
  NvKeplerGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  NvKeplerGdArea area_;
  uint32_t block_height_ = 0, row_bytes_ = 0;
  bool gpu_written_ = false;   // drawn or copied into since its texture entries were last read: the data cache is invalidated
};

class NvKeplerGdShaderModule final : public graphics::IShaderModule {
 public:
  NvKeplerGdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage) : stage_(stage), binary_(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }
  const gpu::ShaderBinary& binary() const { return binary_; }

 private:
  friend class NvKeplerGraphicsDevice;
  graphics::ShaderStage stage_;
  gpu::ShaderBinary binary_;
};

// What a pipeline sends when it is bound.
struct NvKeplerGdPipelineState {
  NvKepler3dProgram vertex, pixel;
  NvKepler3dBlend blend;
  bool depth_test = false, depth_write = false;
  uint32_t depth_func = 0x203;
  bool cull = false;
  uint32_t cull_face = 0x405, front_face = 0x901;
  uint32_t color_mask = 0xf;
  NvKepler3dVertexAttribute attributes[graphics::kMaxVertexAttributes];
  uint32_t strides[kNvKeplerGdVertexBuffers] = {};
  bool per_instance[kNvKeplerGdVertexBuffers] = {};
  uint32_t divisor[kNvKeplerGdVertexBuffers] = {};
  uint32_t slots_used = 0;        // bit n: vertex buffer n is read
  uint32_t texture_count = 0;
};

class NvKeplerGdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return kNvKeplerGdPushConstantBytes; }
  const NvKeplerGdPipelineState& state() const { return state_; }
  uint64_t vertex_offset() const { return vertex_at_; }   // program-heap offsets of the two allocations
  uint64_t pixel_offset() const { return pixel_at_; }

 private:
  friend class NvKeplerGraphicsDevice;
  NvKeplerGdPipelineState state_;
  uint64_t vertex_at_ = 0, pixel_at_ = 0;
  bool vertex_placed_ = false, pixel_placed_ = false;
};

class NvKeplerGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  NvKeplerGraphicsDevice(allocators::IAllocator& allocator, NvKeplerDevice& device, driver::ITimeSource& time, kernel::Mutex* lock = nullptr,
                         const NvKeplerGdConfig& config = {});
  ~NvKeplerGraphicsDevice() { shutdown(); }
  NvKeplerGraphicsDevice(const NvKeplerGraphicsDevice&) = delete;
  NvKeplerGraphicsDevice& operator=(const NvKeplerGraphicsDevice&) = delete;

  // The VM, both channels with the 3D channel's GR context, the areas, the 3D and copy classes bound and the initial state of 11.9 run to
  // its fence. False (status() names the step) when the device does not run or has no context firmware, the chip has no 3D class or shader
  // generation, no copy engine has a runlist, the configuration is out of range, memory runs out or the GPU does not answer; nothing is
  // left allocated then.
  [[nodiscard]] bool initialize();
  // Destroys both channels, the context and the VM and gives every area back (every resource still alive is freed with them). When the
  // FIFO is suspended (a resume that failed, while the device tears down), nothing is written to the hardware: the channels stay with
  // the FIFO, whose stop takes them back, and only this device's own bookkeeping is dropped.
  void shutdown();
  bool ready() const { return ready_ && !lost_; }
  bool lost() const { return lost_; }
  const char* status() const { return status_; }

  // 15.8: before NvKeplerDevice::suspend, every area is copied into system memory; after NvKeplerDevice::resume, written back. False when
  // a copy could not be made or memory ran out (the device is then lost: the owner shuts it down).
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();
  bool suspended() const { return suspended_; }

  // Where present() copies images. False (nothing changed) for a surface outside VRAM, misaligned, larger than kNvKeplerGdMaxDimension,
  // or when the VM has no room for it.
  [[nodiscard]] bool set_present_surface(const NvKeplerGdPresentSurface& surface);
  bool has_present_surface() const { return present_valid_; }
  const NvKeplerGdPresentSurface& present_surface() const { return present_; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kNvKeplerGdMaxDimension; }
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
  NvKeplerGdFailure failure() const { return failure_; }
  const char* last_message() const { return message_; }
  uint32_t fences_waited() const { return fences_; }
  uint32_t copies() const { return copies_; }
  // Channels that shutdown() could not destroy even after the device recovered them (the hardware kept them).
  uint32_t retire_failures() const { return retire_failures_; }
  const NvKeplerChannel* graphics_channel() const { return gr_.channel.get(); }
  const NvKeplerChannel* copy_channel() const { return ce_.channel.get(); }
  const NvKeplerGrContext* context() const { return context_.get(); }
  uint64_t fence_va() const { return misc_.va(); }
  uint64_t code_va() const { return code_.va(); }
  uint64_t code_vram() const { return code_.vram; }
  uint64_t pools_va() const { return pools_.va(); }
  uint64_t pools_vram() const { return pools_.vram; }
  uint64_t constants_va() const { return constants_.va(); }
  uint64_t vram_start() const { return vram_start_; }
  uint64_t vram_end() const { return vram_end_; }
  uint64_t vram_free() const { return vram_.free_bytes(); }
  const NvKeplerChip& chip() const { return device_.chip(); }

 private:
  friend class NvKeplerGdImage;
  // One channel and the push segment it is fed from.
  struct Lane {
    UniquePointer<NvKeplerChannel> channel;
    List<uint32_t> words;
    Optional<nv_memfifo::NvMemFifoPushWriter> push;
    uint32_t sequence = 0;
    uint32_t fence_offset = 0;   // the lane's fence word in the misc area
    explicit Lane(allocators::IAllocator& allocator) : words(allocator) {}
  };
  // The owner's lock while the device calls into the NvKeplerDevice and what it owns.
  class Guard {
   public:
    explicit Guard(kernel::Mutex* lock) : lock_(lock) {
      if (lock_ != nullptr) lock_->lock();
    }
    ~Guard() {
      if (lock_ != nullptr) lock_->unlock();
    }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

   private:
    kernel::Mutex* lock_;
  };

  bool fail(NvKeplerGdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == NvKeplerGdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  [[nodiscard]] bool init_fail(const char* step);
  [[nodiscard]] bool lose(const char* message, uint32_t line = __builtin_LINE());
  bool usable() const { return ready_ && !lost_ && !suspended_; }
  // The owner's calls run with its lock held: the device then takes no lock of its own.
  kernel::Mutex* guard_lock() const { return owner_call_ ? nullptr : lock_; }
  class OwnerCall {
   public:
    explicit OwnerCall(bool& flag) : flag_(flag), old_(flag) { flag_ = true; }
    ~OwnerCall() { flag_ = old_; }
    OwnerCall(const OwnerCall&) = delete;
    OwnerCall& operator=(const OwnerCall&) = delete;

   private:
    bool& flag_;
    bool old_;
  };

  // Areas: VRAM from the range, mapped in the VM (page_shift 0: big pages when aligned), and for the CPU through BAR1.
  [[nodiscard]] bool allocate_area(uint64_t bytes, uint64_t align, uint8_t kind, bool cpu, NvKeplerGdArea& out);
  void release_area(NvKeplerGdArea& area);
  [[nodiscard]] bool create_lane(Lane& lane, NvKeplerEngineKind kind, uint32_t fence_offset);

  // The command stream of a lane: run `emit` on its push segment; when it reports OutOfMemory, run what is queued (wait for it) and
  // try once more.
  template <typename Emit>
  [[nodiscard]] bool send(Lane& lane, Emit&& emit);
  // The 3D lane's fence, the submission and the wait. True when the GPU is done with everything queued (or nothing was queued).
  [[nodiscard]] bool run_graphics();
  // One copy-engine launch with its semaphore, and the wait.
  [[nodiscard]] bool run_copy(NvKeplerCeCopy copy);
  [[nodiscard]] bool submit_and_wait(Lane& lane, ArrayView<const uint32_t> words);
  [[nodiscard]] bool copy_rows(NvKeplerGdImage& image, uint32_t first_row, uint32_t rows, bool to_image);
  [[nodiscard]] bool copy_linear(uint64_t src_va, uint64_t dst_va, uint64_t bytes);
  [[nodiscard]] bool transfer_pixels(NvKeplerGdImage& image, ArrayView<uint32_t> out, ArrayView<const uint32_t> in);
  [[nodiscard]] bool save_area(NvKeplerGdArea& area);
  [[nodiscard]] bool restore_area(NvKeplerGdArea& area);
  [[nodiscard]] bool replay(NvKeplerGdCommands& recording);
  void release_image(NvKeplerGdImage& image);
  void release_pipeline_code(NvKeplerGdPipeline& pipeline);
  [[nodiscard]] bool place_program(const gpu::ShaderBinary& binary, uint32_t binding, NvKepler3dProgram* program, uint64_t* at);

  allocators::IAllocator& allocator_;
  NvKeplerDevice& device_;
  driver::ITimeSource& time_;
  kernel::Mutex* lock_;
  NvKeplerGdConfig config_;
  nv_isa::Generation generation_;
  bool ready_ = false, lost_ = false, suspended_ = false;
  bool owner_call_ = false;
  bool forget_ = false;   // shutdown on a suspended FIFO: nothing is written to the hardware
  const char* status_ = "not initialised";

  UniquePointer<NvKeplerVm> vm_;
  Lane gr_, ce_;
  UniquePointer<NvKeplerGrContext> context_;
  uint64_t vram_start_ = 0, vram_end_ = 0;
  RangeAllocator<1024> vram_;
  RangeAllocator<256> code_heap_;
  NvKeplerGdArea code_, pools_, constants_, misc_, scratch_, vab_, staging_;
  uint32_t sm_count_ = 0;
  uint32_t fences_ = 0, copies_ = 0;
  uint32_t retire_failures_ = 0;
  bool code_dirty_ = false;
  List<uint32_t> constant_words_;

  bool present_valid_ = false;
  NvKeplerGdPresentSurface present_;
  NvKeplerMapping present_map_;
  uint64_t present_first_ = 0;   // the VRAM page the mapping starts at

  Hive<NvKeplerGdBuffer> buffers_;
  Hive<NvKeplerGdImage> images_;
  Hive<NvKeplerGdShaderModule> modules_;
  Hive<NvKeplerGdPipeline> pipelines_;
  Hive<NvKeplerGdCommands> recorders_;

  NvKeplerGdFailure failure_ = NvKeplerGdFailure::None;
  uint32_t failure_line_ = 0;
  const char* message_ = "";
};

}  // namespace hardware::nv_kepler

#endif  // !defined(__aarch64__)
