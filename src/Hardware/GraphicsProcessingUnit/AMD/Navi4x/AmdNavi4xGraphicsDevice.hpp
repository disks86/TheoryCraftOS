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

// The GFX12 graphics::IGraphicsDevice (H7c-3, docs/Hardware/DriverArchitecture.md 4.3): the kernel's 3D device on a Navi 4x GPU.
//
//   - Memory comes from an IAmdNavi4xGdQueue (H7c-2): buffers, images, shader code and the per-submit data and IB in CPU-visible GART
//     memory inside the shader window, depth images and the geometry rings in GPU-only memory.
//   - Shaders are TGSI text compiled by GcnIsa's AmdIsaShaderBackend for the GFX12 target (the NGG ABI: a passthrough primitive shader
//     in the GS stage with an attribute ring, and a pixel shader), wave32. A pipeline is a register list: the stage registers
//     (AmdNavi4xGdStages), the link of the pixel inputs to the vertex parameters by semantic, and the fixed-function state.
//   - A command buffer is a graphics::CommandRecorder. submit() turns the recording into one IB: the 11.2 preamble, the geometry rings and
//     the fixed point and line state; for each pass the colour and depth targets and, where the pass clears them, a rectangle drawn with
//     the device's own clear shaders; the draws (per draw a 1024-byte descriptor table and the constants in a per-submit data block, the
//     user SGPRs, DRAW_INDEX_AUTO or DRAW_INDEX_2); after each pass a cache flush and invalidate (RELEASE_MEM, WAIT_REG_MEM on its
//     fence, ACQUIRE_MEM). The IB runs on the queue (which waits for its fence), so submit() returns when the GPU is done.
//   - present() is refused: the unit has no display engine yet (H6c).
//
// What it takes: colour images B8G8R8A8Unorm / R8G8B8A8Unorm (linear, pitch the width rounded up to 32 texels; colour attachments,
// sampled, presented), D32Float depth attachments without stencil (64KB_2D in GPU-only memory: not sampled, not read back), one colour
// target per pass, vertex attributes of the four 32-bit float formats from up to 8 buffers, 16 texture units with nearest or bilinear
// filtering and repeat or clamp-to-edge addressing, points, lines and triangles, indexed draws, push constants up to
// kGdPushConstantBytes, alpha blending (source over), the depth test with LessEqual. Everything else is outside the base interface and
// its feature bits are not set (see DeviceInfo), so the fields are ignored as the interface says; what the base interface has but the
// device cannot do (stencil images, other formats, mip levels, multisampling, texture kinds) is refused when the object is made.
//
// The interface carries floats, which the AArch64 kernel is built without: there this header declares nothing (status file). Floats are
// read as bit patterns and computed with emulation::softfloat. The device is not thread-safe: ScheduledDevice serialises the callers.
#pragma once
#include <stdint.h>

#if !defined(__aarch64__)
#define AMD_NAVI4X_GRAPHICS_DEVICE 1

#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdStages.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdState.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

inline constexpr uint32_t kGdPushConstantBytes = 4096;    // 256 rows of four 32-bit values
inline constexpr uint32_t kGdMaxImageDimension = gd::kMaxSurfaceDimension;
inline constexpr uint32_t kGdTableBytes = 1024;           // the compiler's descriptor table (tgsi_abi::kTableBytes)
inline constexpr uint32_t kGdVertexAttributes = 16, kGdTextureUnits = 16, kGdVertexBuffers = 8;
inline constexpr uint32_t kGdDrawDataAlign = 256;
inline constexpr uint32_t kGdIbAlignDwords = 256;         // H7c-2: an IB is a multiple of 256 dwords
inline constexpr uint64_t kGdBorderTableBytes = 4096 * 16;

struct GdDeviceConfig {
  uint32_t gc_major = 12, gc_minor = 0, gc_revision = 0;   // the GC IP version (12.0.0 Navi 44, 12.0.1 Navi 48)
  uint32_t shader_engines = 1;
  uint64_t rb_mask = 1;          // the render backends that exist
  uint32_t cu_mask = 0xFFFF;     // the compute units enabled in each shader array
  const char* name = "AMD Radeon RX 9000 (GFX12)";
};

enum class GdDeviceStatus : uint8_t {
  kOk,
  kNoTarget,      // no GcnIsa target or compiler for the GC version
  kNoMemory,      // the queue's memory or the allocator ran out
  kShaders,       // the device's own clear shaders did not compile or link
  kState,         // the preamble or ring registers were refused (a layout outside the shader window, a bad SE count)
};

class AmdNavi4xGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  AmdNavi4xGraphicsDevice(allocators::IAllocator& allocator, IAmdNavi4xGdQueue& queue, const GdDeviceConfig& config);
  ~AmdNavi4xGraphicsDevice();
  AmdNavi4xGraphicsDevice(const AmdNavi4xGraphicsDevice&) = delete;
  AmdNavi4xGraphicsDevice& operator=(const AmdNavi4xGraphicsDevice&) = delete;

  // Compiles the clear shaders and takes the fixed memory (border colours, geometry rings). Nothing else works before it succeeded.
  [[nodiscard]] GdDeviceStatus initialize();
  bool usable() const { return ready_; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kGdMaxImageDimension; }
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

  // What the last refused call or submit said ("" when it worked), the IBs run and the draws in them (clears included).
  const char* last_error() const { return error_; }
  uint64_t submits() const { return submits_; }
  uint64_t draws() const { return draws_; }
  uint32_t live_objects() const;

  // ---- the objects (public so that the Hives can hold them; reached through the interface pointers only)
  class Buffer final : public graphics::IBuffer {
   public:
    Buffer(IAmdNavi4xGdQueue& queue, const GdMemory& memory, uint64_t size, uint32_t usage) : queue_(queue), memory_(memory), size_(size), usage_(usage) {}
    ~Buffer() { queue_.release(memory_); }
    uint64_t size() const override { return size_; }
    ByteView map() override;
    void unmap() override {}
    uint64_t gpu() const { return memory_.gpu; }
    uint32_t usage() const { return usage_; }

   private:
    IAmdNavi4xGdQueue& queue_;
    GdMemory memory_;
    uint64_t size_;
    uint32_t usage_;
  };

  class Image final : public graphics::IImage {
   public:
    Image(IAmdNavi4xGdQueue& queue, const GdMemory& memory, const graphics::ImageDesc& desc, uint32_t pitch_texels)
        : queue_(queue), memory_(memory), extent_(desc.extent), format_(desc.format), usage_(desc.usage), pitch_(pitch_texels) {}
    ~Image() { queue_.release(memory_); }
    graphics::Extent2D extent() const override { return extent_; }
    graphics::Format format() const override { return format_; }
    bool read_pixels(ArrayView<uint32_t> out) override;
    bool write_pixels(ArrayView<const uint32_t> pixels) override;
    bool write_rect(const graphics::Rect2D& rect, ArrayView<const uint32_t> pixels, uint32_t pitch) override;
    bool depth() const { return format_ == graphics::Format::D32Float; }
    uint64_t gpu() const { return memory_.gpu; }
    uint32_t pitch_texels() const { return pitch_; }
    uint32_t usage() const { return usage_; }

   private:
    IAmdNavi4xGdQueue& queue_;
    GdMemory memory_;
    graphics::Extent2D extent_;
    graphics::Format format_;
    uint32_t usage_;
    uint32_t pitch_;
  };

  class ShaderModule final : public graphics::IShaderModule {
   public:
    ShaderModule(IAmdNavi4xGdQueue& queue, const GdMemory& code, const gpu::ShaderMetadata& metadata, graphics::ShaderStage stage)
        : queue_(queue), code_(code), metadata_(metadata), stage_(stage) {}
    ~ShaderModule() { queue_.release(code_); }
    graphics::ShaderStage stage() const override { return stage_; }
    const gpu::ShaderMetadata& metadata() const { return metadata_; }
    uint64_t code_address() const { return code_.gpu; }

   private:
    IAmdNavi4xGdQueue& queue_;
    GdMemory code_;
    gpu::ShaderMetadata metadata_;
    graphics::ShaderStage stage_;
  };

  struct PipelineAttribute {
    uint32_t location = 0, offset = 0, slot = 0;
    gd::BufferFormat format = gd::BufferFormat::k32_32_32_32Float;
    uint8_t components = 4;
  };

  class Pipeline final : public graphics::IPipeline {
   public:
    explicit Pipeline(allocators::IAllocator& allocator) : registers(allocator) {}
    uint32_t constant_bytes() const override { return kGdPushConstantBytes; }
    gd::RegList registers;               // stages, link, raster state (in that order)
    PipelineAttribute attributes[kGdVertexAttributes];
    uint32_t attribute_count = 0;
    uint32_t strides[kGdVertexBuffers] = {};
    uint32_t texture_count = 0;
    uint32_t constant_rows = 0;          // the most rows either stage reads
    uint32_t parameters = 0;             // the vertex stage's attribute-ring parameters
    uint32_t color_format = 0;           // SPI_SHADER_COL_FORMAT of the pixel stage
    uint32_t depth_control = 0;          // DB_DEPTH_CONTROL of the raster state
    uint32_t target_mask = 0;            // CB_TARGET_MASK of the raster state
  };

  class Commands final : public graphics::CommandRecorder {
   public:
    explicit Commands(allocators::IAllocator& allocator) : graphics::CommandRecorder(allocator, kGdPushConstantBytes) {}
  };

 private:
  struct Encoder;

  [[nodiscard]] bool fail(uint32_t line, const char* why) {
    failure_line_ = line;
    error_ = why;
    return false;
  }
  template <class T>
  T* refuse(uint32_t line, const char* why) {
    (void)fail(line, why);
    return nullptr;
  }
  [[nodiscard]] bool compile(const char* tgsi, graphics::ShaderStage stage, ShaderModule** out);
  [[nodiscard]] bool build_pipeline(const ShaderModule& vs, const ShaderModule& ps, const gd::RasterState& raster, Pipeline& out);
  // Walks the recording: with Encoder::emit clear it checks everything and adds up the data and the IB bound, with it set it writes.
  [[nodiscard]] bool walk(Commands& commands, Encoder& encoder);
  Buffer* own_buffer(graphics::IBuffer* buffer) const;
  Image* own_image(graphics::IImage* image) const;

  allocators::IAllocator& allocator_;
  IAmdNavi4xGdQueue& queue_;
  GdDeviceConfig config_;
  amd_isa::IsaTarget target_;
  UniquePointer<amd_isa::AmdIsaShaderBackend> backend_;
  Hive<Buffer> buffers_;
  Hive<Image> images_;
  Hive<ShaderModule> modules_;
  Hive<Pipeline> pipelines_;
  Hive<Commands> command_buffers_;
  gd::RegList fixed_;                  // preamble, rings, points and lines: the start of every IB
  gd::RegList clear_stages_;           // the clear shaders' stage and link registers
  uint32_t clear_color_format_ = 0;
  GdMemory border_colors_;
  GdMemory rings_;
  gd::GeometryRingLayout ring_layout_;
  ShaderModule* clear_vs_ = nullptr;
  ShaderModule* clear_ps_ = nullptr;
  bool ready_ = false;
  uint32_t failure_line_ = 0;
  const char* error_ = "";
  uint64_t submits_ = 0, draws_ = 0;
};

}  // namespace hardware::amd_navi4x

#endif  // !__aarch64__
